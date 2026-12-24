// Gather token embeddings and apply the per-layer n-gram convolution.
#define _GNU_SOURCE
#include "internal.h"

// one row of the quantized table, read from the file (the 1.3 GB table never needs to be resident)
static void embed_row(asterism_engine *e, int tok, float *out) {
    if (e->embed_type == ASTERISM_T_F16) {
        uint16_t h[Q_H];
        if (asterism_pread(e->embed_fd, h, sizeof(h), (off_t)(e->embed_offset + (uint64_t)tok * sizeof(h))) != (ssize_t)sizeof(h))
            asterism_die("embedding read failed (token %d)", tok);
        for (int i = 0; i < Q_H; i++) out[i] = asterism_f16_to_f32(h[i]);
        return;
    }
    const asterism_qmat *m = &e->embed;
    const int ng = m->ngroups;
    const size_t qb = (size_t)ng * m->qbytes, db = (size_t)ng * 2;
    uint8_t q[Q_H];
    uint16_t d[Q_H / ASTERISM_GROUP];
    const uint64_t qoff = e->embed_offset + (uint64_t)((const uint8_t *)m->q - e->embed_hdr) + (uint64_t)tok * qb;
    const uint64_t doff = e->embed_offset + (uint64_t)((const uint8_t *)m->d - e->embed_hdr) + (uint64_t)tok * db;
    if (asterism_pread(e->embed_fd, q, qb, (off_t)qoff) != (ssize_t)qb || asterism_pread(e->embed_fd, d, db, (off_t)doff) != (ssize_t)db)
        asterism_die("embedding read failed (token %d)", tok);
    asterism_qmat row = *m;
    row.rows = 1;
    row.q = q;
    row.d = d;
    asterism_dequantize_row(&row, 0, out);  // embeddings are never rotated
}

// the input of the token at slot p: its row of the table, or for an image token its picture's embedding
void fwd_embed_at(asterism_engine *e, int p, int tok, float *out) {
    if (q_is_image(tok)) q_image_embedding(e, p, out);
    else embed_row(e, tok, out);
}

// token at position p - s, or EOS when the shift crosses an end-of-text (or the start of the sequence)
static int64_t shifted(const int32_t *hist, int p, int s) {
    for (int k = 1; k <= s; k++)
        if (p - k < 0 || hist[p - k] == Q_EOS) return Q_EOS;
    return hist[p - s];
}

typedef struct { asterism_engine *e; int n, p0; float *X, *E, *K, *V, *G; } ple_job;

// gather the 16 rows of every token (random 160-byte reads of the mapped table: in parallel, so the page faults
// of cold rows overlap on the SSD)
static void ple_gather_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    ple_job *j = ctx;
    const q_ple *P = &j->e->ple;
    for (int64_t i = b; i < e_; i++) {
        const int t = (int)(i / Q_NG_HEADS), h = (int)(i % Q_NG_HEADS), p = j->p0 + t;
        const int32_t *hist = j->e->hist;
        const int64_t t0 = q_text_id(hist[p]), t1 = q_text_id(shifted(hist, p, 1)), t2 = q_text_id(shifted(hist, p, 2));
        // products stay below 2^63 (multipliers < 2^63 / vocab), so int64 is exact; ids are non-negative
        int64_t mixed = (t0 * P->mult[0]) ^ (t1 * P->mult[1]);
        if (h >= Q_NG_HEADS / 2) mixed ^= t2 * P->mult[2];
        const uint8_t *row = P->table + (uint64_t)(mixed % P->prime[h] + P->offset[h]) * Q_NG_DIM;
        float *dst = j->E + (size_t)t * Q_H + h * Q_NG_DIM;
        for (int c = 0; c < Q_NG_DIM; c++) dst[c] = j->e->e4m3[row[c]] * P->scale;
    }
}

// G_s = sigmoid(g_s) V with g_s = signed sqrt of <norm_key(K)_s, norm_query(X)_s> / sqrt(H); then K := norm_conv(G)
static void ple_gate_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    ple_job *j = ctx;
    const q_ple *P = &j->e->ple;
    float kn[Q_H], qn[Q_H];
    for (int64_t t = b; t < e_; t++) {
        float *gt = j->G + (size_t)t * Q_HCW, *kt = j->K + (size_t)t * Q_HCW;
        const float *v = j->V + (size_t)t * Q_H;
        for (int s = 0; s < Q_HC; s++) {
            rmsnorm(kn, kt + s * Q_H, P->norm_key + s * Q_H, Q_H);
            rmsnorm(qn, j->X + (size_t)t * Q_HCW + s * Q_H, P->norm_query + s * Q_H, Q_H);
            float g = dot_f32(kn, qn, Q_H) / sqrtf((float)Q_H);
            g = sqrtf(fabsf(g) > 1e-6f ? fabsf(g) : 1e-6f) * (g > 0 ? 1.0f : g < 0 ? -1.0f : 0.0f);
            const float sg = sigmoidf(g);
            for (int i = 0; i < Q_H; i++) gt[s * Q_H + i] = sg * v[i];
        }
        for (int s = 0; s < Q_HC; s++) rmsnorm(kt + s * Q_H, gt + s * Q_H, P->norm_conv + s * Q_H, Q_H);
    }
}

// X += G + silu(depthwise conv of the normalized G), kernel 4, dilation 3: taps at p - 9, p - 6, p - 3, p
static void ple_conv_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    ple_job *j = ctx;
    const q_ple *P = &j->e->ple;
    const float *hist = j->e->st.ple_conv;      // normalized G of the 9 positions before the chunk, oldest first
    for (int64_t t = b; t < e_; t++) {
        const float *tap[4];
        for (int k = 0; k < 3; k++) {
            const int d = 9 - 3 * k;
            tap[k] = t >= d ? j->K + (size_t)(t - d) * Q_HCW : hist + (size_t)(9 - d + t) * Q_HCW;
        }
        tap[3] = j->K + (size_t)t * Q_HCW;
        float *x = j->X + (size_t)t * Q_HCW;
        const float *gt = j->G + (size_t)t * Q_HCW;
        for (int c = 0; c < Q_HCW; c++) {
            const float *w = P->conv + (size_t)c * Q_PLE_CONV_K;
            x[c] += gt[c] + siluf(w[0] * tap[0][c] + w[1] * tap[1][c] + w[2] * tap[2][c] + w[3] * tap[3][c]);
        }
    }
}

void fwd_ple_forward(asterism_engine *e, int n, int p0, float *X) {
    q_ple *P = &e->ple;
    ple_job j = {e, n, p0, X, e->tmp2, e->big, e->tmp, e->Xn};  // E [n][H], K [n][4H], V [n][H], G [n][4H]
    tp_for(e->tp, (int64_t)n * Q_NG_HEADS, 4, ple_gather_task, &j);
    const lin *W[2] = {&P->key, &P->value};
    float *Y[2] = {j.K, j.V};
    const int ldy[2] = {Q_HCW, Q_H};
    fwd_lin_mm_group(e, W, Y, ldy, 2, j.E, Q_H, n);
    tp_for(e->tp, n, 1, ple_gate_task, &j);    // K now holds norm_conv(G)
    tp_for(e->tp, n, 1, ple_conv_task, &j);
    // the conv history becomes the last 9 normalized rows (part of the old history when the chunk is short)
    float *hist = e->st.ple_conv;
    for (int s = 0; s < e->snap_n && s < n; s++)   // and, for speculative verify, the history after token s
        for (int i = 0; i < 9; i++) {
            const int src = s + 1 - 9 + i;
            memcpy(e->snap[s].ple_conv + (size_t)i * Q_HCW, src >= 0 ? j.K + (size_t)src * Q_HCW : hist + (size_t)(i + s + 1) * Q_HCW,
                   sizeof(float) * Q_HCW);
        }
    for (int i = 0; i < 9; i++) {
        const int src = n - 9 + i;
        if (src >= 0) memcpy(hist + (size_t)i * Q_HCW, j.K + (size_t)src * Q_HCW, sizeof(float) * Q_HCW);
        else memmove(hist + (size_t)i * Q_HCW, hist + (size_t)(i + n) * Q_HCW, sizeof(float) * Q_HCW);
    }
}
