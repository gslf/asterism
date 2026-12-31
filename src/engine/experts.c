// Budget and warm the embedding and expert caches.
#define _GNU_SOURCE
#include "internal.h"

void eng_setup_embed(asterism_engine *e) {
    const gguf_tensor *t = gguf_find_tensor(e->g, "token_embd.weight");
    if (!t) asterism_die("model: missing token_embd.weight");
    e->embed_fd = open(e->g->path, O_RDONLY | ASTERISM_BINARY);
    e->embed_offset = e->g->data_offset + t->offset;
    e->embed_type = (int)t->type;
    if (t->type == ASTERISM_T_F16) {
        if (t->ne[0] != Q_H || t->ne[1] != Q_VOCAB) asterism_die("model: token_embd.weight is not %dx%d", Q_VOCAB, Q_H);
        return;
    }
    e->embed_hdr = asterism_malloc(sizeof(asterism_qhdr));
    if (asterism_pread(e->embed_fd, e->embed_hdr, sizeof(asterism_qhdr), (off_t)e->embed_offset) != (ssize_t)sizeof(asterism_qhdr))
        asterism_die("model: cannot read embedding header");
    // geometry only: q/d offsets relative to the header locate rows for pread
    if (!asterism_qmat_view(&e->embed, e->embed_hdr) || e->embed.rows != Q_VOCAB || e->embed.cols != Q_H || e->embed.rot_block)
        asterism_die("model: token_embd.weight must be an unrotated quantized %dx%d matrix", Q_VOCAB, Q_H);
}

static bool device_cached(void *ctx, int key) {
    asterism_engine *e = ctx;
    return !e->cpu_decode_step && gpu_expert_cached(e->gpu_experts,key);
}

static void warm_cuda_expert(void *ctx, int key, const void *blob) {
    gpu_expert_admit(((asterism_engine *)ctx)->gpu_experts, key, blob, true);
}

void eng_setup_experts(asterism_engine *e, uint64_t other_bytes) {
    gguf_file *g = e->g;
    e->expert_type = (int)gguf_get_int(g, "asterism.expert_type", ASTERISM_T_Q8G);
    e->blob_bytes = (uint64_t)gguf_get_int(g, "asterism.expert_blob_bytes", 0);
    e->gu_bytes = asterism_mat_bytes(e->expert_type, 2 * Q_FF, Q_H);
    if (e->gu_bytes + asterism_mat_bytes(e->expert_type, Q_H, Q_FF) > e->blob_bytes || e->blob_bytes % 4096)
        asterism_die("model: expert blob size %llu does not fit type %s", (unsigned long long)e->blob_bytes, asterism_qtype_name(e->expert_type));
    const int nl = e->n_layer + (e->mtp.present ? 1 : 0);  // the MTP layer's experts are layer n_layer
    uint64_t *off = asterism_malloc(sizeof(uint64_t) * (size_t)nl * Q_N_EXPERT);
    for (int l = 0; l < nl; l++) {
        char name[64];
        if (l < e->n_layer) snprintf(name, sizeof(name), "blk.%d.experts", l);
        else snprintf(name, sizeof(name), "mtp.experts");
        const gguf_tensor *t = gguf_find_tensor(g, name);
        if (!t || t->nbytes < e->blob_bytes * Q_N_EXPERT) asterism_die("model: missing or short %s", name);
        for (int x = 0; x < Q_N_EXPERT; x++) off[(size_t)l * Q_N_EXPERT + x] = g->data_offset + t->offset + (uint64_t)x * e->blob_bytes;
    }
    const uint64_t total = (uint64_t)nl * Q_N_EXPERT * e->blob_bytes;
    uint64_t budget = e->opt.cache_bytes;
    if (!budget) {
        // The engine's whole footprint stays within MemTotal - reserve. The reserve keeps the desktop and the page
        // cache out of swap (measured on the 62 GB laptop: sizing from MemAvailable minus 3 GB swapped 12 GB of
        // other programs out and once got the server OOM-killed). MemAvailable alone is not a safe base: right
        // after another program was swapped out it looks free.
        uint64_t reserve = (uint64_t)(e->opt.ram_reserve_gb * 1073741824.0);
        const uint64_t ram = asterism_mem_total(), rss = asterism_rss(), avail = asterism_mem_available();
        if (!reserve) {
            reserve = ram / 10 * 3;
            if (reserve < (10ull << 30)) reserve = 10ull << 30;
        }
        const uint64_t cap = ram > reserve + rss + other_bytes ? ram - reserve - rss - other_bytes : 0;
        const uint64_t now = avail > other_bytes + (2ull << 30) ? avail - other_bytes - (2ull << 30) : 0;
        budget = cap < now ? cap : now;
    }
    const bool all = budget >= total;
    e->ec_all_resident = all;
    e->gpu_experts = gpu_experts_open(e, nl * Q_N_EXPERT, all ? total : budget);
    if (e->gpu_experts) e->expert_jobs = asterism_malloc(ASTERISM_MOE_ROUTES * sizeof(*e->expert_jobs));
    ec_config cfg = {.warm_observer = e->gpu_experts ? warm_cuda_expert : NULL, .warm_context = e,
                     .device_cached = e->gpu_experts ? device_cached : NULL, .path = g->path, .n_layer = nl,
                     .n_expert = Q_N_EXPERT, .offset = off, .blob_bytes = e->blob_bytes,
                     .cache_bytes = all ? total : budget, .queue_depth = 64, .sqpoll_cpu = e->opt.sqpoll_cpu,
                     .decay = e->opt.cache_decay, .all_resident = all};
    char err[256];
    e->ec = ec_open(&cfg, err, sizeof(err));
    free(off);
    if (!e->ec) asterism_die("expert cache: %s", err);
    LOGI("experts: %s, %.2f MiB each, %d layers x %d = %.1f GiB on SSD, cache %.1f GiB (%.0f%%)", asterism_qtype_name(e->expert_type),
         e->blob_bytes / 1048576.0, nl, Q_N_EXPERT, total / 1073741824.0, ec_slot_count(e->ec) * (double)e->blob_bytes / 1073741824.0,
         100.0 * ec_slot_count(e->ec) / (double)(nl * Q_N_EXPERT));
    if (!all) {
        g_diag.peak_ssd_gbs = ec_probe_bandwidth(e->ec, 24);
        LOGI("SSD expert-read bandwidth probe: %.2f GB/s", g_diag.peak_ssd_gbs);
        if (e->opt.hotlist) {
            const double t0 = asterism_now();
            const int n = ec_load_and_preload(e->ec, e->opt.hotlist);
            if (n) LOGI("warm start: preloaded %d experts from %s in %.1f s", n, e->opt.hotlist, asterism_now() - t0);
        }
    } else {
#if defined(ASTERISM_QWEN4) && !defined(_WIN32)
        // The F16 candidate rows are one page each. With room for the full
        // cache, queue sequential reads before the expert load. This avoids
        // thousands of random faults during the first turn. Pages stay reclaimable.
        if (e->two_stage && e->head.h && asterism_mem_available() > total + (10ull << 30) &&
            !getenv("ASTERISM_HEAD_COLD")) {
            const size_t size = (size_t)Q_VOCAB * Q_H * sizeof(uint16_t);
            const size_t chunk = 1u << 20;
            for (size_t off = 0; off < size; off += chunk)
                posix_fadvise(e->head_fd, e->head_off + off, ASTERISM_MIN(chunk, size - off), POSIX_FADV_WILLNEED);
        }
#endif
        int32_t *pairs = asterism_malloc(sizeof(int32_t) * 2 * (size_t)nl * Q_N_EXPERT);
        int k = 0;
        for (int l = 0; l < nl; l++)
            for (int x = 0; x < Q_N_EXPERT; x++) { pairs[2 * k] = l; pairs[2 * k + 1] = x; k++; }
        const double t0 = asterism_now();
        ec_preload(e->ec, pairs, k);
        LOGI("all experts resident (%.1f s)", asterism_now() - t0);
        free(pairs);
    }
}
