#include "internal.h"

asterism_engine *engine_open(const asterism_opts *o, char *err, size_t cap) {
    gguf_file *g = gguf_open(o->model_path,err,cap);
    if (!g) return NULL;
    if (strcmp(gguf_get_str(g,"general.architecture",""),"nemochonk") ||
        strcmp(gguf_get_str(g,"asterism.source_revision",""),"001e8a39c5a0559a4da5683056bcc5547f0a2a18") ||
        gguf_get_int(g,"nemochonk.block_count",0) != 41 ||
        (float)gguf_get_f(g,"nemochonk.attention.layer_norm_rms_epsilon",0) != Q_RMS_EPS ||
        (float)gguf_get_f(g,"nemochonk.attention.layer_norm_epsilon",0) != 1e-6f ||
        gguf_get_int(g,"nemochonk.attention.indexer.top_k",0) != KEEP ||
        gguf_get_int(g,"nemochonk.expert_used_count",0) != SEL ||
        strcmp(gguf_get_str(g,"nemochonk.router_bias_space",""),"score") ||
        o->spec_k < 0 || o->spec_k > 3 || o->ctx < 1 || o->ctx > 1048576 || o->threads > TP_MAX) {
        snprintf(err,cap,"expected Nano Asterism GGUF, valid thread count and context in [1,1048576]");
        gguf_close(g);
        return NULL;
    }
    asterism_engine *e = asterism_calloc(1,sizeof(*e));
    e->file = g;
    e->opt = *o;
    e->tok = nano_tokenizer(g);
    e->ctx = o->ctx;
    e->history = asterism_calloc(e->ctx,sizeof(int32_t));
    e->logits = asterism_malloc(sizeof(float)*VOC*4);
    tp_topology topo;
    int cpus[TP_MAX];
    tp_detect_topology(&topo);
    int nt = tp_default_cpus(&topo,cpus,TP_MAX);
    // On the 2P+8E+2LP topology, both P-core siblings improve Nano
    // throughput, while the two low-power cores increase barrier latency.
    if (!o->threads && topo.n_p_cores == 2 && topo.n_p == 4 && topo.n_e == 8 && topo.n_lp == 2)
        for (int i = 0; i < topo.n_cpu; ++i)
            if (!topo.cpu_class[i] && !topo.first_sibling[i]) cpus[nt++] = topo.cpu_id[i];
    e->pool = o->threads > 0 ? tp_create(o->threads,NULL) : tp_create(nt,cpus);
    if (!e->pool) asterism_die("Nano: cannot create CPU pool");
    nano_load(e);
    e->state = "idle";
    LOGI("Nano: native CPU, %d threads, %d context, %s",tp_size(e->pool),e->ctx,o->spec ? "MTP" : "no MTP");
    return e;
}

void engine_close(asterism_engine *e) {
    if (!e) return;
    tp_destroy(e->pool);
    nano_free(e);
    gguf_close(e->file);
    tok_free(e->tok);
    free(e->history);
    free(e->logits);
    free(e);
}

static void reset(asterism_engine *e) {
    for (int l = 0; l < LAYERS; ++l)
        if (e->layers[l].conv) memset(e->layers[l].bank[0],0,sizeof(recurrent));
    e->past = e->draft_past = 0;
}

static void head(asterism_engine *e, float *hidden, int n, float *out) {
    double start = asterism_now();
    nano_mm(e,e->head,hidden,H,n,out,VOC);
    e->elapsed[4] += asterism_now()-start;
}

float *engine_eval_logits_ex(asterism_engine *e, const int32_t *ids, int n, int last, bool stepwise) {
    if (n <= 0 || n > e->ctx) asterism_die("invalid Nano evaluation length");
    reset(e);
    int from = last > 0 && last < n ? n-last : 0;
    float *out = asterism_malloc((size_t)(n-from)*VOC*sizeof(float));
    float hidden[B][H];
    for (int p = 0; p < n;) {
        int count = stepwise ? 1 : ASTERISM_MIN(n-p,B);
        nano_forward(e,p,ids+p,count,*hidden);
        int start = ASTERISM_MAX(p,from);
        if (start < p+count) head(e,hidden[start-p],p+count-start,out+(size_t)(start-from)*VOC);
        p += count;
    }
    reset(e);
    return out;
}

float *engine_eval_logits(asterism_engine *e, const int32_t *ids, int n) {
    return engine_eval_logits_ex(e,ids,n,0,false);
}

float *engine_eval_snapshots(asterism_engine *e, const int32_t *ids, int n, int last) {
    // Deliberately reject each second position. The next step must recompute
    // from the first position's intact bank, including its convolution taps.
    if (n <= 0 || n > e->ctx) asterism_die("invalid Nano snapshot length");
    reset(e);
    int from = last > 0 && last < n ? n-last : 0;
    float *out = asterism_malloc((size_t)(n-from)*VOC*sizeof(float));
    float hidden[4][H];
    for (int p = 0; p < n; ++p) {
        nano_forward(e,p,ids+p,ASTERISM_MIN(4,n-p),*hidden);
        if (p >= from) head(e,*hidden,1,out+(size_t)(p-from)*VOC);
    }
    reset(e);
    return out;
}

static void remember(asterism_engine *e, int id, const float *hidden) {
    e->history[e->past] = id;
    memcpy(e->previous[e->past&3],hidden,H*sizeof(float));
    e->past++;
}

static int predict(asterism_engine *e, int32_t *ids, int k, bool adaptive) {
    double start = asterism_now();
    // Refresh all accepted positions with true trunk states. Recursive
    // proposals use temporary MTP keys which this pass overwrites.
    int n = e->past - e->draft_past;
    if (n < 1 || n > 4) asterism_die("Nano: invalid draft position");
    int32_t tokens[4];
    float prev[4][H], hidden[H];
    for (int i = 0; i < n; ++i) {
        int p = e->draft_past+i;
        tokens[i] = i+1 == n ? ids[0] : e->history[p+1];
        memcpy(prev[i],e->previous[p&3],H*sizeof(float));
    }
    nano_draft(e,e->draft_past,tokens,n,*prev,hidden);
    e->draft_past = e->past;
    // The target always evaluates all 262144 logits, including on misses.
    for (int i = 0; i < k; ++i) {
        if (i) nano_draft(e,e->past+i-1,ids+i,1,hidden,hidden);
        float margin;
        ids[i+1] = nano_propose(e,hidden,adaptive ? &margin : NULL);
        // Long chains pay for a fresh set of experts at every position.
        // Cut before a weak continuation, and only recurse on a clear lead.
        if (adaptive) {
            if (i && margin < 0.8f) { k = i; break; }
            if (margin < 1.8f + i) { k = i+1; break; }
        }
    }
    e->elapsed[5] += asterism_now()-start;
    return k;
}

static bool emit(const gen_opts *g, gen_cb cb, void *ud, gen_result *r, int id) {
    for (int i = 0; i < g->n_stop; ++i) if (g->stop_ids[i] == id) { r->finish_reason = "stop"; return false; }
    r->gen_tokens++;
    if (cb && !cb(ud,id)) { r->finish_reason = "stop"; return false; }
    return r->gen_tokens < g->max_tokens;
}

int engine_generate(asterism_engine *e, const int32_t *ids, int n, const gen_opts *g,
                    gen_cb cb, void *ud, gen_result *r) {
    *r = (gen_result){.seq=++e->seq,.prompt_tokens=n,.finish_reason="length"};
    if (n <= 0 || n >= e->ctx) return -1;
    const bool spec = (g->spec || g->read_only) && e->opt.spec;
    double start = asterism_now();
    memset(e->elapsed,0,sizeof(e->elapsed));
    e->linear_bytes = e->routed_bytes = e->routed_saved = 0;
    memset(e->verify_width,0,sizeof(e->verify_width));
    e->state = "prefill";
    if (e->past > n || (e->past == n && g->first_routing) || memcmp(e->history,ids,e->past*sizeof(int32_t)) ||
        (spec && e->past-e->draft_past > 4)) reset(e);
    r->cached_tokens = e->past;
    float hidden[B][H], prev[B][H], draft[H];
    if (spec && e->past > e->draft_past+1) {
        // A stop after an accepted draft can leave temporary keys in MTP.
        int gap = e->past-1-e->draft_past;
        for (int i = 0; i < gap; ++i)
            memcpy(prev[i],e->previous[(e->draft_past+i)&3],sizeof(prev[i]));
        nano_draft(e,e->draft_past,ids+e->draft_past+1,gap,*prev,draft);
        e->draft_past += gap;
    }
    while (e->past < n) {
        if (g->cancelled && g->cancelled(ud)) goto cancelled;
        int p = e->past, count = ASTERISM_MIN(n-p,B);
        e->routing = p+count == n ? g->first_routing : NULL;
        nano_forward(e,p,ids+p,count,*hidden);
        e->routing = NULL;
        if (spec && p+count > 1) {
            int m = 0;
            if (p) memcpy(prev[m++],e->previous[(p-1)&3],sizeof(prev[0]));
            for (int t = 0; t < count-1; t++) memcpy(prev[m++],hidden[t],sizeof(prev[0]));
            nano_draft(e,e->draft_past,ids+e->draft_past+1,m,*prev,draft);
            e->draft_past += m;
        }
        for (int i = 0; i < count; ++i) remember(e,ids[p+i],hidden[i]);
        if (g->on_prefill) g->on_prefill(ud,e->past-r->cached_tokens,n-r->cached_tokens);
    }
    if (g->read_only) { r->t_prefill = asterism_now()-start; r->finish_reason = "stop"; goto done; }
    head(e,e->previous[(n-1)&3],1,e->logits);
    if (g->first_logits) memcpy(g->first_logits,e->logits,VOC*sizeof(float));
    sampler sm;
    sampler_init(&sm,&g->sp,VOC);
    r->ttft = r->t_prefill = asterism_now()-start;
    e->state = "decode";
    memset(e->elapsed,0,sizeof(e->elapsed));
    e->linear_bytes = e->routed_bytes = e->routed_saved = 0;
    start = asterism_now();
    int id = sampler_sample(&sm,e->logits,e->history,e->past);
    int limit = g->thinking_limit;
    while (e->past < e->ctx && r->gen_tokens < g->max_tokens) {
        if (g->cancelled && g->cancelled(ud)) { sampler_free(&sm); goto cancelled; }
        if (limit && r->gen_tokens >= limit) id = g->thinking_end;
        if (id == g->thinking_end) limit = 0;
        if (!emit(g,cb,ud,r,id)) break;
        if (e->past+1 >= e->ctx) break;
        bool adaptive = spec && !e->opt.spec_k && g->sp.temperature <= 0;
        int k = adaptive ? 3 : spec ? (e->opt.spec_k ? e->opt.spec_k : 1) : 0;
        k = ASTERISM_MIN(k, ASTERISM_MIN(e->ctx-e->past-2, g->max_tokens-r->gen_tokens-1));
        int32_t batch[4] = {id};
        if (k) k = predict(e,batch,k,adaptive);
        e->verify_width[k]++;
        nano_forward(e,e->past,batch,k+1,*hidden);
        head(e,*hidden,k+1,e->logits);
        r->drafted += k;
        for (int i = 0; i <= k; i++) {
            remember(e,batch[i],hidden[i]);
            // Sample exactly once per output from the target. On a miss
            // the next call resumes at the corresponding bank and KV slot.
            id = sampler_sample(&sm,e->logits+i*VOC,e->history,e->past);
            if (i == k || id != batch[i+1] || (limit && r->gen_tokens >= limit)) break;
            if (id == g->thinking_end) limit = 0;
            if (!emit(g,cb,ud,r,id)) goto finished;
            r->accepted++;
        }
    }
finished:
    r->t_decode = asterism_now()-start;
    sampler_free(&sm);
done:
    e->last = *r;
    e->state = "idle";
    return 0;
cancelled:
    r->finish_reason = "cancelled";
    e->state = "idle";
    return -1;
}

const char *engine_model_name(asterism_engine *e) { return NANO_ID; }
const char *engine_chat_template(asterism_engine *e) { return gguf_get_str(e->file,"tokenizer.chat_template",""); }
tokenizer *engine_tokenizer(asterism_engine *e) { return e->tok; }
const char *engine_state(asterism_engine *e) { return e->state; }
const int32_t *engine_history(const asterism_engine *e, int *n, int *cap) {
    *n = e->past; *cap = e->ctx;
    return e->history;
}
int engine_eos(asterism_engine *e) { return 2; }
int engine_eot(asterism_engine *e) { return 2; }
int engine_vocab(void) { return VOC; }
bool engine_has_vision(asterism_engine *e) { return false; }
int engine_image(asterism_engine *e, const uint8_t *d, size_t n, int32_t *ids, int cap, char *err, size_t len) {
    snprintf(err,len,"Nano text worker has no vision encoder");
    return -1;
}
void engine_images_done(asterism_engine *e, const int32_t *ids, int n) {}
void engine_save_state(asterism_engine *e) {}
void engine_realign(asterism_engine *e, uint64_t seq, const int32_t *reply, int n) {}

void engine_diag_json(asterism_engine *e, jw *w) {
    const char *names[] = {"attention","shared_dense","router_latent","experts","head","draft_inclusive"};
    jw_obj(w);
    jw_kstr(w,"model",NANO_ID);
    jw_kstr(w,"state",e->state);
    jw_kstr(w,"recipe",gguf_get_str(e->file,"asterism.recipe",""));
    jw_kstr(w,"decode_backend","cpu");
    jw_kint(w,"threads",tp_size(e->pool));
    jw_kint(w,"ctx",e->ctx);
    jw_kint(w,"n_past",e->past);
    jw_key(w,"diag"); jw_obj(w);
    jw_kint(w,"tokens_decoded",e->last.gen_tokens);
    jw_kint(w,"tokens_prefilled",e->last.prompt_tokens-e->last.cached_tokens);
    jw_kint(w,"tokens_drafted",e->last.drafted);
    jw_kint(w,"tokens_accepted",e->last.accepted);
    jw_knum(w,"decode_tps_64",e->last.t_decode ? e->last.gen_tokens/e->last.t_decode : 0);
    jw_knum(w,"ttft_last",e->last.ttft);
    // Logical reads by the matvec kernels, not physical DRAM or SSD counters.
    jw_kint(w,"linear_weight_bytes",e->linear_bytes);
    jw_kint(w,"expert_weight_bytes",e->routed_bytes);
    jw_kint(w,"expert_weight_bytes_saved",e->routed_saved);
    jw_key(w,"target_batch_counts"); jw_arr(w);
    for (int i = 0; i < 4; ++i) jw_int(w,e->verify_width[i]);
    jw_arr_end(w);
    jw_key(w,"seconds"); jw_obj(w);
    for (int i = 0; i < 6; i++) jw_knum(w,names[i],e->elapsed[i]);
    jw_obj_end(w); jw_obj_end(w); jw_obj_end(w);
}
