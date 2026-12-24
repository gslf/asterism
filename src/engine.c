// Create and release the model, caches and thread pool.
#define _GNU_SOURCE
#include "engine/internal.h"

void asterism_opts_default(asterism_opts *o) {
    memset(o, 0, sizeof(*o));
    // the recommended recipe (README), in the models folder beside the program
    static char model[4200];
    snprintf(model, sizeof(model), "%s/models/%s", asterism_model_root(), catalog_default_file());
    o->model_path = model;
    o->ctx = 32768;
    o->ram_reserve_gb = 0;    // auto: max(10 GB, 30% of RAM)
    o->cache_decay = 0.01f;
    o->sqpoll_cpu = -2;       // auto: a low-power E-core
    o->spec = true;
    o->spec_k = 0;           // automatic for greedy CPU decoding
    o->lookahead = 1;
    o->prefix_cache = 2;      // agent harnesses: one opening for tool calls, one spare
    o->read_ahead = true;
    o->state_dir = "auto";    // ~/.cache/asterism/state
    o->state_space_gb = 16;
    o->hotlist = "auto";      // ~/.cache/asterism/<model file>.<size>.scores
}

asterism_engine *engine_open(const asterism_opts *o, char *err, size_t errlen) {
    asterism_engine *e = asterism_calloc(1, sizeof(*e));
    e->opt = *o;
    e->state = "loading";
    e->g = gguf_open(o->model_path, err, errlen);
    if (!e->g) { free(e); return NULL; }
    const char *arch = gguf_get_str(e->g, "general.architecture", "");
    if (strcmp(arch, Q_ARCH) || !*gguf_get_str(e->g, "asterism.version", "") ||
        !*gguf_get_str(e->g, "asterism.recipe", "") || gguf_get_int(e->g, "asterism.expert_blob_bytes", 0) <= 0) {
        snprintf(err, errlen, "%s: asterism-inferenz requires a custom %s Asterism GGUF", o->model_path, Q_ARCH);
        gguf_close(e->g);
        free(e);
        return NULL;
    }
    e->n_layer = (int)gguf_get_int(e->g, "asterism.n_layer", Q_N_LAYER);
    if (e->n_layer < 1 || e->n_layer > Q_N_LAYER || gguf_get_int(e->g, "asterism.n_embd", 0) != Q_H) {
        snprintf(err, errlen, "%s: unexpected shapes (n_layer %d)", o->model_path, e->n_layer);
        gguf_close(e->g);
        free(e);
        return NULL;
    }
    e->opt.hotlist = eng_hotlist_path(o->hotlist, o->model_path, e->g->size);
    e->imx_path = getenv("ASTERISM_IMATRIX");
    if (e->imx_path && !*e->imx_path) e->imx_path = NULL;
    snprintf(e->model_name, sizeof(e->model_name), "qwen3.8-flash-next");
    e->chat_template = gguf_get_str(e->g, "tokenizer.chat_template", NULL);
    if (eng_build_tokenizer(e) != 0) { snprintf(err, errlen, "tokenizer metadata missing"); gguf_close(e->g); free(e); return NULL; }
    // threads: P + E cores by default (LP-E cores serve I/O and HTTP)
    tp_topology topo;
    tp_detect_topology(&topo);
    int cpus[256], nt;
    if (o->threads > 0) { nt = o->threads; e->tp = tp_create(nt, NULL); }
    else { nt = tp_default_cpus(&topo, cpus, 256); e->tp = tp_create(nt, cpus); }
    if (!e->tp) asterism_die("cannot allocate worker pool");
    nt = tp_size(e->tp);
    LOGI("threads: %d of %d cpus (P %d threads on %d cores, E %d, LP-E %d kept for I/O), kernels %s", nt, topo.n_cpu,
         topo.n_p, topo.n_p_cores, topo.n_e, topo.n_lp, asterism_kernel_isa());
    // io_uring submission thread on the last low-power core when there is one
    if (e->opt.sqpoll_cpu == -2) {
        e->opt.sqpoll_cpu = -1;
        for (int i = topo.n_cpu - 1; i >= 0; i--) if (topo.cpu_class[i] == 2) { e->opt.sqpoll_cpu = topo.cpu_id[i]; break; }
    }
    diag_probe_ram(e->tp);
    diag_init(Q_N_LAYER + 1, Q_N_EXPERT, Q_TOPK);  // + the MTP layer
    if (o->route_trace) g_diag.route_trace = fopen(o->route_trace, "w");
    LOGI("RAM bandwidth probe: %.1f GB/s", g_diag.peak_ram_gbs);
    eng_load_dense(e);
    eng_setup_embed(e);
    e->ctx = o->ctx > 0 ? (o->ctx + Q_IDX_BLOCK - 1) / Q_IDX_BLOCK * Q_IDX_BLOCK : 32768;
    eng_state_alloc(e);
    q_scratch_alloc(e);
    const char *cuda = getenv("ASTERISM_CUDA");
    e->benchmark_cuda = cuda && !strcmp(cuda, "benchmark");
    q_gpu_init(e);
    q_state_reset(e);
    if (e->imx_path) {
        const size_t nl = (size_t)e->n_layer + (e->mtp.present ? 1 : 0);
        e->imx_exp = asterism_calloc(nl * Q_N_EXPERT * (Q_H + Q_FF), sizeof(double));
        e->imx_exp_n = asterism_calloc(nl * Q_N_EXPERT, sizeof(uint64_t));
        LOGI("imatrix: collecting input statistics into %s", e->imx_path);
    }
    // state pages are touched lazily; budget the full context so the cache never starves long chats
    eng_setup_experts(e, e->state_bytes + (2ull << 30) + (e->imx_path ? (uint64_t)Q_N_LAYER * Q_N_EXPERT * (Q_H + Q_FF) * 8 : 0));
    int32_t ids[8];
    const int nid = tok_encode(e->tok, "<|im_start|>user\n", 17, true, ids, 8);
    e->tok_user = nid >= 2 ? ids[1] : -1;
    e->tok_tool_response = tok_find(e->tok, "<tool_response>");
    eng_dsnap_init(e);
    e->tail_at = e->ahead_from = -1;
    // the vision encoder: its own file, beside the model
    pthread_mutex_init(&e->img_mu, NULL);
    char vpath[4096];
    const char *slash = strrchr(o->model_path, '/'), *back = strrchr(o->model_path, '\\');
    if (back > slash) slash = back;
    snprintf(vpath, sizeof(vpath), "%.*s" Q_ARCH "-vision.asterism.gguf", slash ? (int)(slash - o->model_path + 1) : 0, o->model_path);
    struct stat vst;
    if (stat(vpath, &vst) == 0) {
        char verr[512];
        if (q_vision_open(e, vpath, verr, sizeof(verr))) LOGI("vision encoder: %s", vpath);
        else LOGI("no vision: %s", verr);
    }
    e->t_loaded = asterism_now();
    e->state = "idle";
    return e;
}

void engine_close(asterism_engine *e) {
    if (!e) return;
    if (e->imx_path) q_imx_write(e);
    eng_dsnap_save_mark(e);  // the conversation in progress survives a restart
    eng_rmark_clear(e);
    if (e->ec && e->opt.hotlist && ec_save_scores(e->ec, e->opt.hotlist)) LOGI("expert scores saved to %s", e->opt.hotlist);
    ec_close(e->ec);
    gpu_experts_close(e->gpu_experts);
    free(e->expert_jobs);
    q_gpu_close(e);
    q_vision_close(e);
    pthread_mutex_destroy(&e->img_mu);
    q_scratch_free(e);
    eng_state_free(e);
    asterism_munmap(e->dense_mem, e->dense_bytes);
    if (e->embed_fd > 0) close(e->embed_fd);
    if (e->head_fd > 0) close(e->head_fd);
    free(e->embed_hdr);
    tok_free(e->tok);
    tp_destroy(e->tp);
    if (g_diag.route_trace) fclose(g_diag.route_trace);
    gguf_close(e->g);
    free(e);
}

tokenizer *engine_tokenizer(asterism_engine *e) { return e->tok; }
const char *engine_model_name(asterism_engine *e) { return e->model_name; }
const char *engine_chat_template(asterism_engine *e) { return e->chat_template; }
const int32_t *engine_history(const asterism_engine *e, int *n, int *capacity) {
    *n = e->n_past;
    *capacity = e->ctx;
    return e->hist;
}

int engine_eos(asterism_engine *e) { (void)e; return Q_IM_END; }
int engine_eot(asterism_engine *e) { (void)e; return Q_EOS; }
const char *engine_state(asterism_engine *e) { return e->state; }
int engine_vocab(void) { return Q_VOCAB; }
