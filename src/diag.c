// Record timing, token and routing counters.
#define _GNU_SOURCE
#include "diag.h"

#include "simd.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "util.h"

diag_state g_diag;

static double measure_tsc_hz(void) {
    double t0 = asterism_now();
    uint64_t c0 = diag_tsc();
    while (asterism_now() - t0 < 0.05) _mm_pause();
    double t1 = asterism_now();
    uint64_t c1 = diag_tsc();
    return (double)(c1 - c0) / (t1 - t0);
}

void diag_init(int n_layers, int n_experts, int topk) {
    free(g_diag.sel_hist);
    free(g_diag.prev_sel);
    free(g_diag.prev_valid);
    double ram = g_diag.peak_ram_gbs, ssd = g_diag.peak_ssd_gbs;
    memset(&g_diag, 0, sizeof(g_diag));
    g_diag.peak_ram_gbs = ram;
    g_diag.peak_ssd_gbs = ssd;
    g_diag.tsc_hz = measure_tsc_hz();
    g_diag.n_layers = n_layers;
    g_diag.n_experts = n_experts;
    g_diag.topk = topk;
    g_diag.sel_hist = asterism_calloc((size_t)n_layers * n_experts, sizeof(uint64_t));
    g_diag.prev_sel = asterism_calloc((size_t)n_layers * topk, sizeof(int32_t));
    g_diag.prev_valid = asterism_calloc((size_t)n_layers, sizeof(bool));
}

void diag_reset(void) {
    memset(g_diag.stage, 0, sizeof(g_diag.stage));
    memset(g_diag.layer, 0, sizeof(g_diag.layer));
    memset(g_diag.phase_tokens, 0, sizeof(g_diag.phase_tokens));
    g_diag.tokens_decoded = g_diag.tokens_prefilled = g_diag.tokens_drafted = g_diag.tokens_accepted = 0;
    g_diag.verify_steps = 0;
    g_diag.win_n = g_diag.win_pos = 0;
    memset(g_diag.adj_pairs, 0, sizeof(g_diag.adj_pairs));
    memset(g_diag.adj_overlap, 0, sizeof(g_diag.adj_overlap));
    if (g_diag.sel_hist) memset(g_diag.sel_hist, 0, sizeof(uint64_t) * (size_t)g_diag.n_layers * g_diag.n_experts);
    g_diag.miss_skipped = g_diag.miss_rerouted = g_diag.miss_deferred = g_diag.miss_waited = 0;
    g_diag.pred_total = g_diag.pred_hits = g_diag.pred_needed = g_diag.pred_covered = 0;
}

void diag_add(diag_stage s, int layer, uint64_t t0, uint64_t bytes, uint64_t flops) {
    uint64_t t1 = diag_tsc();
    uint64_t dt = t1 - t0;
    diag_counter *c = &g_diag.stage[g_diag.phase][s];
    c->cycles += dt;
    c->calls++;
    c->bytes += bytes;
    c->flops += flops;
    if (layer >= 0 && layer < DIAG_MAX_LAYERS && (g_diag.phase == PH_DECODE || g_diag.phase == PH_VERIFY)) {
        diag_counter *l = &g_diag.layer[layer][s];
        l->cycles += dt;
        l->calls++;
        l->bytes += bytes;
        l->flops += flops;
    }
    if (trace_active()) trace_event(diag_stage_name(s), 0, t0, t1, layer);
}

void diag_add_ssd(diag_stage s, int layer, uint64_t bytes) {
    g_diag.stage[g_diag.phase][s].ssd_bytes += bytes;
    if (layer >= 0 && layer < DIAG_MAX_LAYERS && (g_diag.phase == PH_DECODE || g_diag.phase == PH_VERIFY))
        g_diag.layer[layer][s].ssd_bytes += bytes;
}

void diag_token_emitted(void) {
    double now = asterism_now();
    if (g_diag.last_token_time > 0) {
        g_diag.win_t[g_diag.win_pos] = now - g_diag.last_token_time;
        g_diag.win_pos = (g_diag.win_pos + 1) % DIAG_WINDOW;
        if (g_diag.win_n < DIAG_WINDOW) g_diag.win_n++;
    }
    g_diag.last_token_time = now;
    g_diag.tokens_decoded++;
    trace_token_boundary();
}

void diag_routing(int layer, const int32_t *sel, const float *w, int k, int64_t pos) {
    if (layer < 0 || layer >= g_diag.n_layers || !g_diag.sel_hist) return;
    for (int i = 0; i < k; i++)
        if (sel[i] >= 0 && sel[i] < g_diag.n_experts) g_diag.sel_hist[(size_t)layer * g_diag.n_experts + sel[i]]++;
    int32_t *prev = g_diag.prev_sel + (size_t)layer * g_diag.topk;
    if (g_diag.prev_valid[layer] && k == g_diag.topk) {
        int inter = 0;
        for (int a = 0; a < k; a++)
            for (int b = 0; b < k; b++)
                if (prev[a] == sel[b]) { inter++; break; }
        g_diag.adj_pairs[layer]++;
        g_diag.adj_overlap[layer] += (double)inter / k;
    }
    if (k == g_diag.topk) {
        memcpy(prev, sel, sizeof(int32_t) * k);
        g_diag.prev_valid[layer] = true;
    }
    if (g_diag.route_trace) {
        // "pos layer e1 .. ek | w1 .. wk" (weights as used by the FFN, including the routed scale)
        fprintf(g_diag.route_trace, "%lld %d", (long long)pos, layer);
        for (int i = 0; i < k; i++) fprintf(g_diag.route_trace, " %d", sel[i]);
        fputs(" |", g_diag.route_trace);
        for (int i = 0; i < k; i++) fprintf(g_diag.route_trace, " %.4f", w[i]);
        fputc('\n', g_diag.route_trace);
    }
}
