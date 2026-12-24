// Expose counter snapshots as JSON and Prometheus metrics.
#define _GNU_SOURCE
#include "../diag.h"

#include "../simd.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../util.h"

static const char *stage_names[DG_N_STAGES] = {
    "embed", "attn_norm", "attn_qkv", "attn_index", "attn_core", "attn_out", "ffn_norm", "router",
    "prefetch", "expert_hit", "expert_wait", "expert_miss", "shared_expert", "dense_ffn", "lm_head",
    "sample", "draft", "verify_extra", "other", "cuda_experts"};

const char *diag_stage_name(diag_stage s) { return s < DG_N_STAGES ? stage_names[s] : "?"; }

static const char *phase_names[DG_N_PHASES] = {"prefill", "decode", "verify", "draft"};
const char *diag_phase_name(diag_phase p) { return p < DG_N_PHASES ? phase_names[p] : "?"; }

// Tokens per second over the last `last` tokens, extended backwards until the window spans at least 2 s:
// speculative decoding emits accepted drafts in bursts, and a few near-zero intervals alone would read as
// hundreds of tokens per second.
static double win_tps(int last) {
    if (g_diag.win_n == 0) return 0;
    int n = 0;
    double s = 0;
    while (n < g_diag.win_n && (n < last || s < 2.0)) {
        s += g_diag.win_t[(g_diag.win_pos - 1 - n + DIAG_WINDOW) % DIAG_WINDOW];
        n++;
    }
    return s > 0.25 ? n / s : 0;
}

void diag_request_start(void) { g_diag.last_token_time = 0; }

void diag_write_json(jw *w) {
    const double hz = g_diag.tsc_hz > 0 ? g_diag.tsc_hz : 1e9;
    jw_obj(w);
    jw_knum(w, "peak_ram_gbs", g_diag.peak_ram_gbs);
    jw_knum(w, "peak_ssd_gbs", g_diag.peak_ssd_gbs);
    jw_kint(w, "tokens_decoded", (int64_t)g_diag.tokens_decoded);
    jw_kint(w, "tokens_prefilled", (int64_t)g_diag.tokens_prefilled);
    jw_kint(w, "tokens_drafted", (int64_t)g_diag.tokens_drafted);
    jw_kint(w, "tokens_accepted", (int64_t)g_diag.tokens_accepted);
    jw_kint(w, "verify_steps", (int64_t)g_diag.verify_steps);
    jw_knum(w, "decode_tps_8", win_tps(8));
    jw_knum(w, "decode_tps_64", win_tps(64));
    jw_knum(w, "prefill_tps_last", g_diag.prefill_tps_last);
    jw_knum(w, "ttft_last", g_diag.ttft_last);
    jw_key(w, "phases");
    jw_obj(w);
    for (int ph = 0; ph < DG_N_PHASES; ph++) {
        double total = 0;
        for (int s = 0; s < DG_N_STAGES; s++) total += (double)g_diag.stage[ph][s].cycles;
        if (total == 0) continue;
        jw_key(w, phase_names[ph]);
        jw_obj(w);
        jw_knum(w, "seconds", total / hz);
        jw_kint(w, "tokens", (int64_t)g_diag.phase_tokens[ph]);
        jw_key(w, "stages");
        jw_arr(w);
        for (int s = 0; s < DG_N_STAGES; s++) {
            diag_counter *c = &g_diag.stage[ph][s];
            if (!c->calls) continue;
            double sec = (double)c->cycles / hz;
            jw_obj(w);
            jw_kstr(w, "name", stage_names[s]);
            jw_knum(w, "seconds", sec);
            jw_knum(w, "share", (double)c->cycles / total);
            jw_kint(w, "calls", (int64_t)c->calls);
            jw_knum(w, "ms_per_token", g_diag.phase_tokens[ph] ? sec * 1e3 / g_diag.phase_tokens[ph] : 0);
            jw_knum(w, "gb", (double)c->bytes / 1e9);
            jw_knum(w, "ssd_gb", (double)c->ssd_bytes / 1e9);
            jw_knum(w, "gbs", sec > 0 ? (double)c->bytes / sec / 1e9 : 0);
            jw_knum(w, "roofline", sec > 0 && g_diag.peak_ram_gbs > 0 ? (double)c->bytes / sec / 1e9 / g_diag.peak_ram_gbs : 0);
            jw_knum(w, "gflops", sec > 0 ? (double)c->flops / sec / 1e9 : 0);
            jw_obj_end(w);
        }
        jw_arr_end(w);
        jw_obj_end(w);
    }
    jw_obj_end(w);
    // per-layer: time share of attention / experts / wait
    jw_key(w, "layers");
    jw_arr(w);
    for (int l = 0; l < g_diag.n_layers && l < DIAG_MAX_LAYERS; l++) {
        double attn = 0, exp_ = 0, wait = 0, other = 0;
        for (int s = 0; s < DG_N_STAGES; s++) {
            double sec = (double)g_diag.layer[l][s].cycles / hz;
            if (s >= DG_ATTN_NORM && s <= DG_ATTN_OUT) attn += sec;
            else if (s == DG_EXPERT_HIT || s == DG_EXPERT_MISS || s == DG_GPU_EXPERT) exp_ += sec;
            else if (s == DG_EXPERT_WAIT) wait += sec;
            else other += sec;
        }
        jw_obj(w);
        jw_knum(w, "attn", attn);
        jw_knum(w, "experts", exp_);
        jw_knum(w, "wait", wait);
        jw_knum(w, "other", other);
        jw_knum(w, "adj_overlap", g_diag.adj_pairs[l] ? g_diag.adj_overlap[l] / g_diag.adj_pairs[l] : 0);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_key(w, "miss_policy");
    jw_obj(w);
    jw_kint(w, "waited", (int64_t)g_diag.miss_waited);
    jw_kint(w, "skipped", (int64_t)g_diag.miss_skipped);
    jw_kint(w, "rerouted", (int64_t)g_diag.miss_rerouted);
    jw_kint(w, "deferred", (int64_t)g_diag.miss_deferred);
    jw_obj_end(w);
    jw_key(w, "lookahead");
    jw_obj(w);
    jw_knum(w, "precision", g_diag.pred_total ? (double)g_diag.pred_hits / g_diag.pred_total : 0);
    jw_knum(w, "recall", g_diag.pred_needed ? (double)g_diag.pred_covered / g_diag.pred_needed : 0);
    jw_obj_end(w);
    jw_obj_end(w);
}

char *diag_prometheus(void) {
    const double hz = g_diag.tsc_hz > 0 ? g_diag.tsc_hz : 1e9;
    size_t cap = 16384, n = 0;
    char *b = asterism_malloc(cap);
#define P(...) do { int k = snprintf(b + n, cap - n, __VA_ARGS__); if (k > 0) n += (size_t)k; if (n >= cap - 512) { cap *= 2; b = realloc(b, cap); } } while (0)
    P("# HELP asterism_tokens_total Tokens processed\n# TYPE asterism_tokens_total counter\n");
    P("asterism_tokens_total{kind=\"decode\"} %llu\n", (unsigned long long)g_diag.tokens_decoded);
    P("asterism_tokens_total{kind=\"prefill\"} %llu\n", (unsigned long long)g_diag.tokens_prefilled);
    P("asterism_tokens_total{kind=\"drafted\"} %llu\n", (unsigned long long)g_diag.tokens_drafted);
    P("asterism_tokens_total{kind=\"accepted\"} %llu\n", (unsigned long long)g_diag.tokens_accepted);
    P("# TYPE asterism_decode_tps gauge\nasterism_decode_tps %.3f\n", win_tps(64));
    P("# TYPE asterism_stage_seconds_total counter\n");
    for (int ph = 0; ph < DG_N_PHASES; ph++)
        for (int s = 0; s < DG_N_STAGES; s++)
            if (g_diag.stage[ph][s].calls)
                P("asterism_stage_seconds_total{phase=\"%s\",stage=\"%s\"} %.6f\n", phase_names[ph], stage_names[s],
                  (double)g_diag.stage[ph][s].cycles / hz);
    P("# TYPE asterism_stage_bytes_total counter\n");
    for (int ph = 0; ph < DG_N_PHASES; ph++)
        for (int s = 0; s < DG_N_STAGES; s++)
            if (g_diag.stage[ph][s].calls)
                P("asterism_stage_bytes_total{phase=\"%s\",stage=\"%s\",src=\"ram\"} %llu\n"
                  "asterism_stage_bytes_total{phase=\"%s\",stage=\"%s\",src=\"ssd\"} %llu\n",
                  phase_names[ph], stage_names[s], (unsigned long long)g_diag.stage[ph][s].bytes, phase_names[ph],
                  stage_names[s], (unsigned long long)g_diag.stage[ph][s].ssd_bytes);
#undef P
    return b;
}
