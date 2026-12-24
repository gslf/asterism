// Gated DeltaNet convolution, recurrence and output projection.
#define _GNU_SOURCE
#include "internal.h"

// causal depthwise conv (kernel 4) over q | k | v, silu, l2-normalized q (scaled by 1/sqrt(dk)) and k; decay and
// update strength. Tokens are independent here: the conv reads raw inputs, from the chunk or the saved state.
static void dn_prep_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    dn_job *j = ctx;
    const q_layer *L = j->L;
    const float *cs = j->e->st.conv + (size_t)j->li * (Q_DN_KS - 1) * Q_DN_CONV;  // last 3 inputs, oldest first
    const int ratio = Q_DN_NV / Q_DN_NK;
    for (int64_t item = b; item < e_; item++) {
        const int t = (int)(item / Q_DN_NK), h = (int)(item % Q_DN_NK);
        const float *tap[4];
        for (int k = 0; k < 3; k++) {
            const int d = 3 - k;
            tap[k] = t >= d ? j->qkv + (size_t)(t - d) * Q_DN_CONV : cs + (size_t)(3 - d + t) * Q_DN_CONV;
        }
        tap[3] = j->qkv + (size_t)t * Q_DN_CONV;
        float *cv = j->cv + (size_t)t * Q_DN_CONV;
        for (int part = 0; part < 3; part++) {
            const int first = part < 2 ? part * Q_DN_KEY + h * Q_DN_DK : 2 * Q_DN_KEY + h * ratio * Q_DN_DV;
            const int count = part < 2 ? Q_DN_DK : ratio * Q_DN_DV;
            for (int c = first; c < first + count; c++) {
                const float *w = L->dn_conv + (size_t)c * Q_DN_KS;
                cv[c] = siluf(w[0] * tap[0][c] + w[1] * tap[1][c] + w[2] * tap[2][c] + w[3] * tap[3][c]);
            }
        }
        float *qh = cv + h * Q_DN_DK, *kh = cv + Q_DN_KEY + h * Q_DN_DK;
        const float sq = 1.0f / sqrtf(dot_f32(qh, qh, Q_DN_DK) + 1e-6f) / sqrtf((float)Q_DN_DK);
        const float sk = 1.0f / sqrtf(dot_f32(kh, kh, Q_DN_DK) + 1e-6f);
        for (int i = 0; i < Q_DN_DK; i++) { qh[i] *= sq; kh[i] *= sk; }
        const float *ab = j->ab + (size_t)t * 2 * Q_DN_NV;
        for (int v = h * ratio; v < (h + 1) * ratio; v++) {
            j->g[t * Q_DN_NV + v] = L->dn_negA[v] * softplusf(ab[v] + L->dn_dt[v]);
            j->beta[t * Q_DN_NV + v] = sigmoidf(ab[Q_DN_NV + v]);
        }
    }
}

// one V head (QK head h / 3) through all n tokens: S *= exp(g); d = beta (v - S^T k); S += k d^T; o = S^T q.
// The head's 64 KB state stays in L2 for the whole chunk.
void fwd_dn_scan_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    dn_job *j = ctx;
    asterism_engine *e = j->e;
    const size_t hs = (size_t)Q_DN_DK * Q_DN_DV;
    for (int64_t h = b; h < e_; h++) {
        const size_t offset = ((size_t)j->li * Q_DN_NV + h) * hs;
        float *S = e->st.S + offset;
        const int kh = (int)h / (Q_DN_NV / Q_DN_NK);
        for (int t = 0; t < j->n; t++) {
            const float *cv = j->cv + (size_t)t * Q_DN_CONV;
            const float *q = cv + kh * Q_DN_DK, *k = cv + Q_DN_KEY + kh * Q_DN_DK, *v = cv + 2 * Q_DN_KEY + h * Q_DN_DV;
            const __m256 dv = _mm256_set1_ps(expf(j->g[t * Q_DN_NV + h]));
            const float beta = j->beta[t * Q_DN_NV + h];
            // After the first token, leave each verified state intact and write
            // the next one directly into a spare buffer. Prefill stays in place.
            float *target = t && e->snap_n ? e->snap[t - 1].S + offset : S;
            float kv[Q_DN_DV] = {0}, d[Q_DN_DV], o[Q_DN_DV] = {0};
            for (int r = 0; r < Q_DN_DK; r++) {
                float *Sr = S + (size_t)r * Q_DN_DV;
                const __m256 kr = _mm256_set1_ps(k[r]);
                for (int c = 0; c < Q_DN_DV; c += 8) {
                    const __m256 sv = _mm256_mul_ps(_mm256_loadu_ps(Sr + c), dv);
                    _mm256_storeu_ps(target + (size_t)r * Q_DN_DV + c, sv);
                    _mm256_storeu_ps(kv + c, _mm256_fmadd_ps(sv, kr, _mm256_loadu_ps(kv + c)));
                }
            }
            S = target;
            for (int c = 0; c < Q_DN_DV; c++) d[c] = (v[c] - kv[c]) * beta;
            for (int r = 0; r < Q_DN_DK; r++) {
                float *Sr = S + (size_t)r * Q_DN_DV;
                const __m256 kr = _mm256_set1_ps(k[r]), qr = _mm256_set1_ps(q[r]);
                for (int c = 0; c < Q_DN_DV; c += 8) {
                    const __m256 sv = _mm256_fmadd_ps(kr, _mm256_loadu_ps(d + c), _mm256_loadu_ps(Sr + c));
                    _mm256_storeu_ps(Sr + c, sv);
                    _mm256_storeu_ps(o + c, _mm256_fmadd_ps(sv, qr, _mm256_loadu_ps(o + c)));
                }
            }
            memcpy(j->o + (size_t)t * Q_DN_VAL + h * Q_DN_DV, o, sizeof(o));
        }
    }
}

// RMSNormGated per head: rmsnorm(o) * w * sigmoid(z), in place
static void dn_out_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    dn_job *j = ctx;
    for (int64_t item = b; item < e_; item++) {
        const int t = (int)(item / Q_DN_NV), h = (int)(item % Q_DN_NV);
        float *ot = j->o + (size_t)t * Q_DN_VAL + h * Q_DN_DV;
        const float *zt = j->z + (size_t)t * Q_DN_VAL + h * Q_DN_DV;
        rmsnorm(ot, ot, j->L->dn_norm, Q_DN_DV);
        for (int i = 0; i < Q_DN_DV; i++) ot[i] *= sigmoidf(zt[i]);
    }
}

void fwd_dn_block(asterism_engine *e, int l, int n, const float *xin, float *y) {
    q_layer *L = &e->L[l];
    const int li = q_dn_index(l);
    float *qkv = e->big, *z = e->tmp2, *o = e->tmp, *cv = e->Xn;  // [n][10240], [n][6144], [n][6144], [n][10240]
    lin abl;
    q_bind_lin(&abl, ASTERISM_T_F32, 2 * Q_DN_NV, Q_H, (const uint8_t *)L->dn_ab);
    float *abm = e->dn_ab, *g = e->dn_g, *beta = e->dn_beta;
    const lin *W[3] = {&L->dn_qkv, &L->dn_z, &abl};
    float *Y[3] = {qkv, z, abm};
    const int ldy[3] = {Q_DN_CONV, Q_DN_VAL, 2 * Q_DN_NV};
    if (!fwd_attention_input(e, &L->gpu_att_in, W, Y, 2, &abl, abm, xin, n))
        fwd_lin_mm_group(e, W, Y, ldy, 3, xin, Q_H, n);
    dn_job j = {e, L, li, n, qkv, cv, abm, g, beta, o, z};
    tp_for(e->tp, (int64_t)n * Q_DN_NK, 1, dn_prep_task, &j);
    tp_for(e->tp, Q_DN_NV, 1, fwd_dn_scan_task, &j);
    tp_for(e->tp, (int64_t)n * Q_DN_NV, 2, dn_out_task, &j);
    // conv state: the last 3 raw inputs (part of the old state when the chunk is short); speculative snapshots
    // take the state after each draft position
    float *cs = e->st.conv + (size_t)li * (Q_DN_KS - 1) * Q_DN_CONV;
    const size_t cz = (size_t)(Q_DN_KS - 1) * Q_DN_CONV;
    for (int s = 0; s < e->snap_n && s < n; s++)
        for (int i = 0; i < 3; i++) {
            const int src = s + 1 - 3 + i;
            memcpy(e->snap[s].conv + (size_t)li * cz + (size_t)i * Q_DN_CONV,
                   src >= 0 ? qkv + (size_t)src * Q_DN_CONV : cs + (size_t)(i + s + 1) * Q_DN_CONV, sizeof(float) * Q_DN_CONV);
        }
    for (int i = 0; i < 3; i++) {
        const int src = n - 3 + i;
        if (src >= 0) memcpy(cs + (size_t)i * Q_DN_CONV, qkv + (size_t)src * Q_DN_CONV, sizeof(float) * Q_DN_CONV);
        else memmove(cs + (size_t)i * Q_DN_CONV, cs + (size_t)(i + n) * Q_DN_CONV, sizeof(float) * Q_DN_CONV);
    }
    fwd_attention_output(e, &L->gpu_att_out, &L->dn_out, o, n, y);
}
