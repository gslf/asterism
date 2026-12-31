// Sparse attention block selection and per-head reduction.
#define _GNU_SOURCE
#include "internal.h"

typedef struct {
    asterism_engine *e;
    int ai, n, p0;
    const float *q, *iq, *gate;  // [n][24][256], [n][4][128], [n][24][256]
    float *out;                  // [n][24 * 256]
} qsa_job;

// k-th largest of a[0..n) (k >= 1), reordering a: Wirth's selection, linear on average
static float kth_largest(float *a, int n, int k) {
    int lo = 0, hi = n - 1;
    const int target = k - 1;
    while (lo < hi) {
        const float pivot = a[(lo + hi) >> 1];
        int i = lo, j = hi;
        do {
            while (a[i] > pivot) i++;
            while (a[j] < pivot) j--;
            if (i <= j) { const float t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
        } while (i <= j);
        if (j < target) lo = i;
        if (target < i) hi = j;
    }
    return a[target];
}

// token selection: the top-512 complete blocks by sum_h relu(iq_h . kblock) / sqrt(128), then the incomplete tail
static void qsa_select_task(void *ctx, int64_t b, int64_t e_, int tid) {
    qsa_job *j = ctx;
    asterism_engine *e = j->e;
    const float *BK = e->st.bk + (size_t)j->ai * (e->ctx / Q_IDX_BLOCK) * Q_IDX_HD;
    float *pairs = e->att_scr[tid];             // [nblk][2] (score, block)
    for (int64_t t = b; t < e_; t++) {
        const int p = j->p0 + (int)t, nblk = (p + 1) / Q_IDX_BLOCK;
        int32_t *sel = e->att_sel + (size_t)t * Q_SEL_MAX;
        int ns = 0;
        if (nblk > Q_IDX_TOPK) {
            const float *iq = j->iq + (size_t)t * Q_IDX_NH * Q_IDX_HD;
            float *sc = pairs, *tmp = pairs + nblk;   // scores, and a copy the selection reorders
            for (int bi = 0; bi < nblk; bi++) {
                const float *k = BK + (size_t)bi * Q_IDX_HD;
                float s = 0;
                for (int h = 0; h < Q_IDX_NH; h++) {
                    const float d = dot_f32(iq + h * Q_IDX_HD, k, Q_IDX_HD);
                    s += d > 0 ? d : 0;
                }
                sc[bi] = tmp[bi] = s / sqrtf((float)Q_IDX_HD);
            }
            // the 512 best blocks (a set: order does not matter); ties at the threshold go to the earliest blocks
            const float thr = kth_largest(tmp, nblk, Q_IDX_TOPK);
            int above = 0;
            for (int bi = 0; bi < nblk; bi++) above += sc[bi] > thr;
            int ties = Q_IDX_TOPK - above;
            for (int bi = 0; bi < nblk; bi++)
                if (sc[bi] > thr || (sc[bi] == thr && ties-- > 0))
                    for (int k = 0; k < Q_IDX_BLOCK; k++) sel[ns++] = bi * Q_IDX_BLOCK + k;
        } else {
            // every complete block is selected (the order of the selection does not matter)
            for (int x = 0; x < nblk * Q_IDX_BLOCK; x++) sel[ns++] = x;
        }
        for (int x = nblk * Q_IDX_BLOCK; x <= p; x++) sel[ns++] = x;
        e->att_nsel[t] = ns;
    }
}

// one (token, head) pair: softmax(q k^T / 16) v over the selected tokens, times sigmoid(gate)
static void qsa_head_task(void *ctx, int64_t b, int64_t e_, int tid) {
    qsa_job *j = ctx;
    asterism_engine *e = j->e;
    const uint16_t *K = e->st.k + (size_t)j->ai * e->ctx * Q_KV, *V = e->st.v + (size_t)j->ai * e->ctx * Q_KV;
    float *sc = e->att_scr[tid];
    for (int64_t th = b; th < e_; th++) {
        const int t = (int)(th / Q_NH), h = (int)(th % Q_NH), g = h / (Q_NH / Q_NKV);
        const int32_t *sel = e->att_sel + (size_t)t * Q_SEL_MAX;
        const int ns = e->att_nsel[t];
        const float *qh = j->q + ((size_t)t * Q_NH + h) * Q_HD;
        for (int i = 0; i < ns; i++) sc[i] = dot_f16(K + (size_t)sel[i] * Q_KV + g * Q_HD, qh, Q_HD) / 16.0f;
        softmax_inplace(sc, ns);
        float o[Q_HD] = {0};
        for (int i = 0; i < ns; i++) axpy_f16(o, sc[i], V + (size_t)sel[i] * Q_KV + g * Q_HD, Q_HD);
        const float *gt = j->gate + ((size_t)t * Q_NH + h) * Q_HD;
        float *dst = j->out + (size_t)t * Q_NH * Q_HD + h * Q_HD;
        for (int d = 0; d < Q_HD; d++) dst[d] = o[d] * sigmoidf(gt[d]);
    }
}

// ai: attention cache index (0..11 for the model's QSA layers, Q_N_ATTN for the MTP layer)
void fwd_qsa_block(asterism_engine *e, q_layer *L, int ai, int n, int p0, const float *xin, float *y) {
    float *qg = e->big;                         // [n][12288]: per head q (256) | gate (256)
    float *kv = e->tmp;                         // [n][1024]: k | v
    float *idx = e->tmp2;                       // [n][640]: 4 index query heads | index key
    const lin *W[3] = {&L->at_q, &L->at_kv, &L->at_idx};
    float *Y[3] = {qg, kv, idx};
    const int ldy[3] = {Q_QPROJ, 2 * Q_KV, Q_IDX_PROJ};
    // Until the first over-budget block all keys are selected. Keep writing
    // raw keys for later prompts and snapshots, but omit unused query rows.
    const bool need_queries = fwd_need_index_queries(p0 + n);
    if (!fwd_attention_input(e, &L->gpu_att_in, W, Y, 3, NULL, NULL, xin, n)) {
        lin keys;
        if (!need_queries && L->at_idx.type == ASTERISM_T_Q8G && !L->at_idx.imx) {
            keys = fwd_index_keys(L->at_idx);
            W[2] = &keys;
            Y[2] += Q_IDX_NH * Q_IDX_HD;
        }
        fwd_lin_mm_group(e, W, Y, ldy, 3, xin, Q_H, n);
    }
    float *q = e->Xn;                           // [n][24][256] (Xn is free inside a block)
    float *gate = e->Xn + (size_t)Q_MAX_T * Q_NH * Q_HD;
    float *iq = e->y;                           // [n][4][128] (y is written only by o_proj, at the end)
    q_state *st = &e->st;
    uint16_t *K = st->k + (size_t)ai * e->ctx * Q_KV, *V = st->v + (size_t)ai * e->ctx * Q_KV;
    float *IK = st->ik + (size_t)ai * e->ctx * Q_IDX_HD;
    float *BK = st->bk + (size_t)ai * (e->ctx / Q_IDX_BLOCK) * Q_IDX_HD;
    for (int t = 0; t < n; t++) {
        const int p = p0 + t;
        for (int h = 0; h < Q_NH; h++) {
            const float *src = qg + (size_t)t * Q_QPROJ + h * 2 * Q_HD;
            float *qh = q + ((size_t)t * Q_NH + h) * Q_HD;
            rmsnorm(qh, src, L->q_norm, Q_HD);
            fwd_rope3(qh, pos_at(e, p));
            memcpy(gate + ((size_t)t * Q_NH + h) * Q_HD, src + Q_HD, sizeof(float) * Q_HD);
        }
        float kk[Q_KV];
        for (int g = 0; g < Q_NKV; g++) {
            rmsnorm(kk + g * Q_HD, kv + (size_t)t * 2 * Q_KV + g * Q_HD, L->k_norm, Q_HD);
            fwd_rope3(kk + g * Q_HD, pos_at(e, p));
        }
        f32_to_f16(K + (size_t)p * Q_KV, kk, Q_KV);
        f32_to_f16(V + (size_t)p * Q_KV, kv + (size_t)t * 2 * Q_KV + Q_KV, Q_KV);
        const float *it = idx + (size_t)t * Q_IDX_PROJ;
        for (int h = 0; need_queries && h < Q_IDX_NH; h++) {
            float *dst = iq + ((size_t)t * Q_IDX_NH + h) * Q_IDX_HD;
            rmsnorm(dst, it + h * Q_IDX_HD, L->iq_norm, Q_IDX_HD);
            fwd_rope3(dst, pos_at(e, p));
        }
        memcpy(IK + (size_t)p * Q_IDX_HD, it + Q_IDX_NH * Q_IDX_HD, sizeof(float) * Q_IDX_HD);
        if ((p + 1) % Q_IDX_BLOCK == 0) {       // a block completes: mean of raw keys, normalize, RoPE at its start
            const int bi = p / Q_IDX_BLOCK;
            float pool[Q_IDX_HD];
            for (int d = 0; d < Q_IDX_HD; d++) {
                float s = 0;
                for (int k = 0; k < Q_IDX_BLOCK; k++) s += IK[(size_t)(bi * Q_IDX_BLOCK + k) * Q_IDX_HD + d];
                pool[d] = s / Q_IDX_BLOCK;
            }
            rmsnorm(BK + (size_t)bi * Q_IDX_HD, pool, L->ik_norm, Q_IDX_HD);
            fwd_rope3(BK + (size_t)bi * Q_IDX_HD, pos_at(e, bi * Q_IDX_BLOCK));
        }
    }
    float *att = e->big;                        // [n][6144] (q | gate were copied out of big)
    qsa_job j = {e, ai, n, p0, q, iq, gate, att};
    tp_for(e->tp, n, 1, qsa_select_task, &j);
    tp_for(e->tp, (int64_t)n * Q_NH, 1, qsa_head_task, &j);
    fwd_attention_output(e, &L->gpu_att_out, &L->at_o, att, n, y);
}
