// Route tokens and overlap expert reads with CPU and device work.
#define _GNU_SOURCE
#include "internal.h"

// l: expert cache layer (0..47, n_layer for the MTP layer)
// A prompt gives us a frequency sample before the first generated token. Fill
// open device slots from the most frequently routed experts in each layer.
static void seed_prompt_experts(asterism_engine *e, const unit *units, int nu, int layer, int n, int budget) {
    int head[Q_MAX_T + 1], next[Q_N_EXPERT];
    memset(head, -1, (n + 1) * sizeof(*head));
    for (int i = nu - 1; i >= 0; i--) {
        int count = units[i].ntok;
        next[i] = head[count];
        head[count] = i;
    }
    for (int count = n; count >= 2 && budget; count--) {
        for (int i = head[count]; i >= 0 && budget; i = next[i]) {
            int key = layer * Q_N_EXPERT + units[i].expert;
            if (gpu_expert_cached(e->gpu_experts, key)) continue;
            const void *blob = ec_peek_full(e->ec, key);
            if (blob) {
                gpu_expert_admit(e->gpu_experts, key, blob, true);
                budget--;
            }
        }
    }
}

static void shared_down(asterism_engine *e, const q_layer *L, float *GU, int n, float *D) {
    for (int t = 0; t < n; t++) {
        float *r = GU + (size_t)t * 2 * Q_SHARED_FF;
        for (int c = 0; c < Q_SHARED_FF; c++) r[c] = siluf(r[c]) * r[Q_SHARED_FF + c];
    }
    fwd_lin_mm(e, &L->sh_down, GU, 2 * Q_SHARED_FF, n, D, Q_H);
}

void fwd_moe_block(asterism_engine *e, const q_layer *L, int l, int n, const float *xin, float *y) {
    const uint64_t io_start = ec_read_bytes(e->ec);
    e->imx_layer = l;
    float *logits = e->tmp;                     // [n][512]
    uint64_t t0 = diag_tsc();
    fwd_lin_mm(e, &L->router, xin, Q_H, n, logits, Q_N_EXPERT);
    unit *units = e->units;
    int uid[Q_N_EXPERT];
    for (int x = 0; x < Q_N_EXPERT; x++) uid[x] = -1;
    int nu = 0;
    for (int t = 0; t < n; t++) {
        float *pr = logits + (size_t)t * Q_N_EXPERT;
        softmax_inplace(pr, Q_N_EXPERT);
        int32_t sel[Q_TOPK];
        float w[Q_TOPK], sum = 0;
        topk_f32(pr, Q_N_EXPERT, Q_TOPK, sel);
        for (int k = 0; k < Q_TOPK; k++) {
            w[k] = pr[sel[k]];
            sum += w[k];
        }
        if (e->inspect_routing && l < Q_N_LAYER) {
            memcpy(e->inspect_routing->ids[l], sel, sizeof(sel));
            memcpy(e->inspect_routing->weights[l], w, sizeof(w));
            e->inspect_routing->layers = l + 1;
        }
        diag_routing(l, sel, w, Q_TOPK, e->n_past + t);
        if (n == 1 && e->pred_valid[l]) {         // how well the previous layer's lookahead predicted this routing
            int covered = 0;
            for (int k = 0; k < Q_TOPK; k++)
                for (int q = 0; q < Q_TOPK; q++) if (e->pred[l][q] == sel[k]) { covered++; break; }
#ifdef ASTERISM_QWEN4
            // Evaluate skipped predictions as well, so the policy can adapt
            // when the conversation changes domain. Only learn about misses.
            for (int q = 0; q < Q_TOPK; ++q) if (e->absent[l] & (1u << q)) {
                if (e->trials[l][q] == 64) {
                    e->hits[l][q] /= 2;
                    e->trials[l][q] /= 2;
                }
                ++e->trials[l][q];
                for (int k = 0; k < Q_TOPK; ++k)
                    if (e->pred[l][q] == sel[k]) ++e->hits[l][q];
            }
#endif
            g_diag.pred_needed += Q_TOPK;
            g_diag.pred_covered += (uint64_t)covered;
            g_diag.pred_hits += (uint64_t)covered;
            e->pred_valid[l] = false;
        }
        for (int k = 0; k < Q_TOPK; k++) {
            const int x = sel[k];
            if (uid[x] < 0) { uid[x] = nu; units[nu].expert = x; units[nu].ntok = 0; nu++; }
            unit *u = &units[uid[x]];
            u->tok[u->ntok] = t;
            u->slot[u->ntok] = t * Q_TOPK + k;
            u->w[u->ntok] = w[k] / sum;
            u->ntok++;
        }
    }
    diag_add(DG_ROUTER, l, t0, q_lin_bytes(&L->router), 2ull * n * Q_N_EXPERT * Q_H);
    memset(y, 0, sizeof(float) * (size_t)n * Q_H);
    // routed experts: read requests for every missing one first, then the next layer's predicted experts
    // (decode), then compute the resident ones while the SSD works, then the rest as they arrive
    bool done[Q_N_EXPERT] = {0};
    int left = nu, lvl;
    asterism_gpu_route *routes = e->expert_jobs;
    _Static_assert(Q_MAX_T <= ASTERISM_MOE_TOKENS && Q_MAX_T*Q_TOPK <= ASTERISM_MOE_ROUTES, "expert dispatch capacity");
    bool on_gpu[Q_N_EXPERT] = {0};
    int nr = 0;
    bool shared_gpu = e->gpu_experts && L->gpu_shared && !e->cpu_decode_step && n < GEMM_MIN_T;
    if (e->gpu_experts && n <= ASTERISM_MOE_TOKENS) {
        uint64_t dispatch_start = diag_tsc();
        for (int i = 0; i < nu; i++) {
            const unit *u = &units[i];
            int slot = gpu_expert_slot(e->gpu_experts, l * Q_N_EXPERT + u->expert);
            // For longer per-expert batches the CPU uses a distinct GEMM quantizer.
            if (slot < 0 || e->cpu_decode_step || u->ntok >= GEMM_MIN_T) continue;
            for (int j = 0; j < u->ntok; j++)
                routes[nr++] = (asterism_gpu_route){slot, u->tok[j], u->slot[j], u->w[j]};
            done[i] = on_gpu[i] = true;
            left--;
        }
        if (shared_gpu) for (int t = 0; t < n; t++)
            routes[nr++] = (asterism_gpu_route){-1-l,t,-1-t,1};
        if (nr && !gpu_experts_submit(e->gpu_experts, routes, nr, xin, n)) {
            LOGI("CUDA expert dispatch failed, retrying on CPU");
            gpu_experts_close(e->gpu_experts); e->gpu_experts = NULL;
            memset(done, 0, sizeof(done)); nr = 0; left = nu; shared_gpu = false;
        }
        if (nr) diag_add(DG_GPU_EXPERT, l, dispatch_start, 0, 0);
    }
    int device_units = nu - left;
    // Pin hits before allocating misses so a full cache cannot evict this
    // layer's own inputs. The cache holds at least one layer. Weight prompt
    // accesses by the number of tokens routed to each expert.
    const uint8_t *ready[Q_N_EXPERT];
    for (int i = 0; i < nu; i++) {
        if (done[i]) continue;
        ready[i] = ec_try_acquire(e->ec, l, units[i].expert, n > 8 ? units[i].ntok : 1, EC_FULL, &lvl);
    }
    for (int i = 0; i < nu; i++)
        if (!done[i] && !ready[i])
            ec_request(e->ec, l, units[i].expert, n > 8 ? units[i].ntok : 1, EC_FULL);
    // Compute the shared expert while the requested experts are arriving. Its gate|up runs in one dispatch with the
    // lookahead: the residual drifts slowly, so this layer's MoE input through the next layer's router predicts
    // the next layer's experts.
    const bool look = n <= 8 && e->opt.lookahead > 0 && l + 1 < e->n_layer && !e->ec_all_resident;
    t0 = diag_tsc();
    float *GU = e->big, *D = e->tmp2, *lg2 = e->tmp + (size_t)n * Q_N_EXPERT;
    const lin *W[2] = {&L->sh_gu, look ? &e->L[l + 1].router : NULL};
    float *Y[2] = {GU, lg2};
    const int ldy[2] = {2 * Q_SHARED_FF, Q_N_EXPERT};
    if (!shared_gpu) fwd_lin_mm_group(e, W, Y, ldy, look ? 2 : 1, xin, Q_H, n);
    else if (look) fwd_lin_mm(e, W[1], xin, Q_H, n, lg2, Q_N_EXPERT);
    diag_add(DG_SHARED, l, t0, (shared_gpu ? 0 : q_lin_bytes(&L->sh_gu)) + (look ? q_lin_bytes(&e->L[l + 1].router) : 0), 0);
    if (look) {
        const uint64_t tl = diag_tsc();
#ifdef ASTERISM_QWEN4
        // Cold start with two reads at most. A correct prediction saves
        // a stall, a wrong one consumes SSD bandwidth and a cache slot.
        // Lookahead 2 is the unfiltered control for experiments.
        unsigned mask = (1u << Q_TOPK) - 1;
        if (n == 1) e->absent[l + 1] = 0;
        if (e->opt.lookahead == 1) {
            for (int k = 0; k < Q_TOPK; ++k) {
                unsigned samples = e->trials[l + 1][k];
                if (samples < 4 ? k >= 2 : 2u * e->hits[l + 1][k] < samples) mask &= ~(1u << k);
            }
        }
#else
        // Destination layer, bit k = predict router rank k+1. Keep ranks whose
        // smoothed hit rate on absent experts reached 32% (20 prior samples
        // per rank). Only speculative reads are filtered, never demand loads.
        static const uint16_t ranks[Q_N_LAYER] = {
            0x000, 0x001, 0x00f, 0x007, 0x01f, 0x01f, 0x07f, 0x1ff,
            0x07f, 0x0df, 0x07f, 0x01f, 0x01f, 0x07f, 0x00f, 0x00b,
            0x01f, 0x07f, 0x00b, 0x01f, 0x05f, 0x01f, 0x01f, 0x003,
            0x03f, 0x0ff, 0x05f, 0x07f, 0x00f, 0x0ff, 0x02f, 0x003,
            0x007, 0x0ff, 0x00f, 0x057, 0x00f, 0x02f, 0x01f, 0x001,
            0x0bf, 0x00f, 0x00f, 0x01f, 0x007, 0x00f, 0x00b, 0x027,
        };
        const unsigned mask = e->snap_n && q_cpu_screen(e) ? ranks[l + 1] : (1u << Q_TOPK) - 1;
#endif
        for (int t = 0; t < n; t++) {
            const float *lg = lg2 + (size_t)t * Q_N_EXPERT;
            int32_t ps[Q_TOPK];
            topk_f32(lg, Q_N_EXPERT, Q_TOPK, ps);
            for (int k = 0; k < Q_TOPK; k++) {
#ifdef ASTERISM_QWEN4
                if (n == 1 && !ec_is_resident(e->ec, l + 1, ps[k])) e->absent[l + 1] |= 1u << k;
#endif
                if (!(mask & (1u << k))) continue;
                if (e->gpu_experts && !e->cpu_decode_step && gpu_expert_cached(e->gpu_experts,(l+1)*Q_N_EXPERT+ps[k])) continue;
                ec_prefetch(e->ec, l + 1, ps[k], 0.5f, EC_FULL);
            }
            if (n == 1) { memcpy(e->pred[l + 1], ps, sizeof(ps)); e->pred_valid[l + 1] = true; g_diag.pred_total += Q_TOPK; }
        }
        diag_add(DG_PREFETCH, l, tl, 0, 0);
    }
    t0 = diag_tsc();
    if (!shared_gpu) shared_down(e,L,GU,n,D);
    diag_add(DG_SHARED, l, t0, shared_gpu ? 0 : q_lin_bytes(&L->sh_down), 0);
    t0 = diag_tsc();
    const bool batch = n <= 8 && nu <= EB_MAX && !e->imx_exp && e->expert_type != ASTERISM_T_F16 && e->expert_type != ASTERISM_T_F32;
    const unit *bu[EB_MAX];
    const uint8_t *bb[EB_MAX];
    int nb = 0;
    for (int i = 0; i < nu; i++) {
        if (done[i]) continue;
        const uint8_t *b = ready[i];
        if (!b) continue;
        if (batch) { bu[nb] = &units[i]; bb[nb++] = b; }
        else {
            fwd_expert_compute(e, b, &units[i], xin, e->moe_out);
            ec_release(e->ec, l, units[i].expert);
            if (n > 8) ec_poll(e->ec);
        }
        done[i] = true;
        left--;
    }
    if (nb) {
        fwd_experts_batch(e, bu, bb, nb, n, xin);
        for (int i = 0; i < nb; i++) ec_release(e->ec, l, bu[i]->expert);
    }
    diag_add(DG_EXPERT_HIT, l, t0, (uint64_t)(nu - left - device_units) * e->blob_bytes, 0);
    t0 = diag_tsc();
    while (left > 0) {
        // Refill the queue even when computation covers a full wave of reads.
        ec_poll(e->ec);
        bool progress = false;
        nb = 0;
        for (int i = 0; i < nu; i++) {
            if (done[i]) continue;
            const uint8_t *b = ec_try_acquire(e->ec, l, units[i].expert, 0, EC_FULL, &lvl);
            if (!b) continue;
            if (batch) { bu[nb] = &units[i]; bb[nb++] = b; }
            else {
                fwd_expert_compute(e, b, &units[i], xin, e->moe_out);
                ec_release(e->ec, l, units[i].expert);
                if (n > 8) ec_poll(e->ec);
            }
            done[i] = true;
            left--;
            progress = true;
        }
        if (nb) {
            fwd_experts_batch(e, bu, bb, nb, n, xin);
            for (int i = 0; i < nb; i++) ec_release(e->ec, l, bu[i]->expert);
        }
        if (progress || left == 0) continue;
        diag_add(DG_EXPERT_MISS, l, t0, 0, 0);
        t0 = diag_tsc();
        if (!ec_wait_any(e->ec)) {              // nothing in flight: fall back to a blocking read
            for (int i = 0; i < nu; i++)
                if (!done[i]) {
                    const uint8_t *b = ec_acquire(e->ec, l, units[i].expert, 0, EC_FULL, &lvl);
                    diag_add(DG_EXPERT_WAIT, l, t0, 0, 0);
                    t0 = diag_tsc();
                    fwd_expert_compute(e, b, &units[i], xin, e->moe_out);
                    ec_release(e->ec, l, units[i].expert);
                    done[i] = true;
                    left--;
                    diag_add(DG_EXPERT_MISS, l, t0, e->blob_bytes, 0);
                    t0 = diag_tsc();
                    break;
                }
        }
        diag_add(DG_EXPERT_WAIT, l, t0, 0, 0);
        t0 = diag_tsc();
    }
    diag_add(DG_EXPERT_MISS, l, t0, 0, 0);
    if (nr) {
        uint64_t wait_start = diag_tsc();
        const float *values = gpu_experts_finish(e->gpu_experts);
        if (values) {
            for (int j = 0; j < nr; j++) {
                if (routes[j].output < 0) {
                    memcpy(D + (size_t)routes[j].token*Q_H,values + (size_t)j*Q_H,sizeof(float)*Q_H);
                    continue;
                }
                float *dst = e->moe_out + (size_t)routes[j].output * Q_H;
                const float *src = values + (size_t)j * Q_H;
                for (int c = 0; c < Q_H; c++) dst[c] = routes[j].weight * src[c];
            }
            if (shared_gpu) { nr -= n; e->gpu_shared_routes += n; }
            for (int i = 0; i < nu; i++) if (on_gpu[i]) ec_device_hit(e->ec, l*Q_N_EXPERT + units[i].expert);
        } else {
            LOGI("CUDA expert execution failed, recomputing batch on CPU");
            gpu_experts_close(e->gpu_experts); e->gpu_experts = NULL;
            for (int i = 0; i < nu; i++) if (on_gpu[i]) {
                const uint8_t *b = ec_acquire(e->ec, l, units[i].expert, 1.0f, EC_FULL, &lvl);
                fwd_expert_compute(e, b, &units[i], xin, e->moe_out);
                ec_release(e->ec, l, units[i].expert);
            }
            if (shared_gpu) {
                fwd_lin_mm(e,&L->sh_gu,xin,Q_H,n,GU,2*Q_SHARED_FF);
                shared_down(e,L,GU,n,D);
            }
            nr = 0;
        }
        diag_add(DG_GPU_EXPERT, l, wait_start, 0, 0);
    }
    e->gpu_routes += nr;
    e->cpu_routes += (uint64_t)n * Q_TOPK - nr;
    if (e->gpu_experts && n >= GEMM_MIN_T) {
        int budget = gpu_expert_prefill_budget(e->gpu_experts);
        if (budget) seed_prompt_experts(e, units, nu, l, n, budget);
    }
    if (e->gpu_experts && !(e->cpu_decode_step && e->measuring_placement) && n <= ASTERISM_MOE_TOKENS)
        for (int i = 0; i < nu; i++) if (!on_gpu[i]) {
            int key = l * Q_N_EXPERT + units[i].expert;
            const void *blob = ec_peek_full(e->ec, key);
            if (blob) gpu_expert_admit(e->gpu_experts, key, blob, false);
        }
    for (int t = 0; t < n; t++) {                // routed outputs in rank order: deterministic
        float *yt = y + (size_t)t * Q_H;
        for (int k = 0; k < Q_TOPK; k++) {
            const float *o = e->moe_out + ((size_t)t * Q_TOPK + k) * Q_H;
            for (int c = 0; c < Q_H; c++) yt[c] += o[c];
        }
    }
    // shared expert: y += sigmoid(sh_gate . x) * down(silu(gate x) * up x)
    t0 = diag_tsc();
    for (int t = 0; t < n; t++) {
        const float sg = sigmoidf(dot_f32(L->sh_gate, xin + (size_t)t * Q_H, Q_H));
        float *yt = y + (size_t)t * Q_H;
        const float *dt = D + (size_t)t * Q_H;
        for (int c = 0; c < Q_H; c++) yt[c] += sg * dt[c];
    }
    diag_add(DG_SHARED, l, t0, 0, 0);
    diag_add_ssd(DG_PREFETCH, l, ec_read_bytes(e->ec) - io_start);
}
