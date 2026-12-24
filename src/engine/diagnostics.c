// Publish engine, cache and memory counters as JSON.
#define _GNU_SOURCE
#include "internal.h"

void engine_diag_json(asterism_engine *e, jw *w) {
    jw_obj(w);
    jw_kstr(w, "state", e->state);
    jw_kstr(w, "model", e->model_name);
    jw_kstr(w, "recipe", gguf_get_str(e->g, "asterism.recipe", ""));
    jw_kstr(w, "isa", asterism_kernel_isa());
    jw_kint(w, "cuda_resident_experts", gpu_expert_resident(e->gpu_experts));
    jw_kint(w, "cuda_attention_calls", e->gpu_att_calls);
    jw_kint(w, "cuda_shared_routes", e->gpu_shared_routes);
    jw_kint(w, "cuda_expert_routes", e->gpu_routes);
    jw_kint(w, "cpu_expert_routes", e->cpu_routes);
    jw_kint(w, "cuda_projections", (e->gpu_head != NULL) + (e->gpu_candidates != NULL));
    const int drafts = eng_fixed_drafts(e);
    const char *placement = !e->gpu_head && !e->gpu_experts ? "cpu" : !e->benchmark_cuda ? "hybrid" : !e->placement[drafts].decided
        ? "calibrating" : e->placement[drafts].prefer_cpu ? "cpu" : "hybrid";
    jw_kstr(w, "decode_backend", placement);
    jw_kint(w, "threads", tp_size(e->tp));
    jw_kint(w, "n_past", e->n_past);
    jw_kint(w, "ctx", e->ctx);
    jw_kint(w, "checkpoint", e->ck_pos);
    jw_kint(w, "message_checkpoint", e->cm_pos);
    jw_key(w, "prefix_cache");
    jw_arr(w);
    for (int i = 0; i < e->n_psnap; i++) {
        if (!e->psnap[i].n) continue;
        jw_obj(w);
        jw_kint(w, "tokens", e->psnap[i].n);
        jw_kint(w, "hits", (int64_t)e->psnap[i].hits);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_key(w, "read_ahead");
    jw_obj(w);
    jw_kint(w, "runs", (int64_t)e->ahead_runs);
    jw_kint(w, "used", (int64_t)e->ahead_hits);
    jw_kint(w, "tokens", (int64_t)e->ahead_tokens);
    jw_kint(w, "tokens_used", (int64_t)e->ahead_used);
    jw_obj_end(w);
    jw_key(w, "disk_states");
    jw_obj(w);
    jw_kint(w, "files", e->n_dsnap);
    jw_kint(w, "saved", (int64_t)e->dsnap_saved);
    jw_kint(w, "restored", (int64_t)e->dsnap_loaded);
    jw_kint(w, "tokens_skipped", (int64_t)e->dsnap_tokens);
    jw_obj_end(w);
    jw_key(w, "message_states");
    jw_obj(w);
    jw_kint(w, "files", e->n_rmark);
    jw_kint(w, "saved", (int64_t)e->rmark_saved);
    jw_kint(w, "restored", (int64_t)e->rmark_loaded);
    jw_kint(w, "tokens_skipped", (int64_t)e->rmark_tokens);
    jw_obj_end(w);
    jw_key(w, "diag");
    diag_write_json(w);
    if (e->ec) {
        const ec_stats *st = ec_get_stats(e->ec);
        static uint64_t prev_lookups, prev_hits;
        static double prev_t;
        const double now = asterism_now();
        const double recent = st->lookups > prev_lookups ? (double)(st->hits - prev_hits) / (double)(st->lookups - prev_lookups)
                                                         : (st->lookups ? (double)st->hits / st->lookups : 0);
        if (now - prev_t > 2.0) { prev_lookups = st->lookups; prev_hits = st->hits; prev_t = now; }
        jw_key(w, "cache");
        jw_obj(w);
        jw_kint(w, "slots", (int64_t)st->slots);
        jw_kint(w, "resident", (int64_t)st->resident);
        jw_kint(w, "lookups", (int64_t)st->lookups);
        jw_kint(w, "hits", (int64_t)st->hits);
        jw_kint(w, "misses", (int64_t)st->misses);
        jw_knum(w, "hit_rate", st->lookups ? (double)st->hits / st->lookups : 0);
        jw_knum(w, "hit_rate_recent", recent);
        jw_kint(w, "bytes_read", (int64_t)st->bytes_read);
        jw_kint(w, "reads", (int64_t)st->reads);
        jw_knum(w, "read_lat_avg_us", st->reads ? st->read_lat_sum_s / st->reads * 1e6 : 0);
        jw_knum(w, "stall_s", st->stall_s);
        jw_kint(w, "evictions", (int64_t)st->evictions);
        jw_key(w, "latency_hist_us_log2");
        jw_arr(w);
        for (int i = 0; i < 16; i++) jw_int(w, (int64_t)st->lat_hist[i]);
        jw_arr_end(w);
        jw_key(w, "layer_hit_rate");
        jw_arr(w);
        for (int l = 0; l < e->n_layer; l++) {
            const uint64_t h = st->layer_hits[l], m = st->layer_misses[l];
            jw_num(w, h + m ? (double)h / (h + m) : 0);
        }
        jw_arr_end(w);
        jw_obj_end(w);
    }
    jw_key(w, "head");
    jw_obj(w);
    jw_kbool(w, "two_stage", e->two_stage);
    jw_knum(w, "screen_sigma", e->head_sigma);
    jw_knum(w, "avg_candidates", e->head_rows ? (double)e->head_cands / (double)e->head_rows : 0);
    jw_obj_end(w);
    jw_key(w, "memory");
    jw_obj(w);
    jw_knum(w, "rss_gb", asterism_rss() / 1e9);
    jw_knum(w, "available_gb", asterism_mem_available() / 1e9);
    jw_knum(w, "dense_gb", e->dense_bytes / 1e9);
    jw_knum(w, "cache_gb", e->ec ? ec_slot_count(e->ec) * (double)e->blob_bytes / 1e9 : 0);
    jw_knum(w, "recurrent_state_gb", (double)(S_FLOATS + CONV_FLOATS + PLE_FLOATS) * 4 / 1e9);
    jw_knum(w, "kv_gb", (double)e->n_past * Q_N_ATTN * (2.0 * Q_KV * 2 + Q_IDX_HD * 4 + Q_IDX_HD) / 1e9);
    jw_obj_end(w);
    const tp_stats *ts = tp_get_stats(e->tp);
    jw_key(w, "thread_busy_s");
    jw_arr(w);
    for (int i = 0; i < tp_size(e->tp); i++) jw_num(w, ts->busy_s[i]);
    jw_arr_end(w);
    jw_obj_end(w);
}
