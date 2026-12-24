// Apply transformer blocks to the patch sequence.
#define _GNU_SOURCE
#include "internal.h"

typedef struct {
    int P, Pp, gw;              // patches, padded to the key tile, patch grid width
    float *X, *Xn, *QKV, *U;    // [P][1152], [P][1152], [P][3456], [P][4352]
    float *Q, *Kt, *V;          // per head: Q [P][72], K transposed [72][Pp], V [Pp][72]
    float *A;                   // attention output [P][1152]
    const float *w, *b;         // layer norm weights
    float **scr;                // per thread: scores [V_QB][Pp]
} venc;

static void layer_norm(float *y, const float *x, const float *w, const float *b) {
    double s = 0, ss = 0;
    for (int i = 0; i < V_H; i++) s += x[i];
    const double mean = s / V_H;
    for (int i = 0; i < V_H; i++) ss += (x[i] - mean) * (x[i] - mean);
    const float r = (float)(1.0 / sqrt(ss / V_H + V_EPS));
    for (int i = 0; i < V_H; i++) y[i] = (float)(x[i] - mean) * r * w[i] + b[i];
}

static void ln_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    venc *v = ctx;
    for (int64_t t = b; t < e_; t++) layer_norm(v->Xn + (size_t)t * V_H, v->X + (size_t)t * V_H, v->w, v->b);
}

// patch (r, c) of the grid, from its index in the merger's order
static void patch_rc(int k, int gw, int *r, int *c) {
    const int blk = k / 4, in = k % 4, bw = gw / 2;
    *r = blk / bw * 2 + in / 2;
    *c = blk % bw * 2 + in % 2;
}

// q and k: bias, 2D rotary (dims [0, 18) turn with the row, [18, 36) with the column, each paired with the dim 36
// further), then q per head and k transposed per head; v per head
static float g_vinv[V_HD / 4];

static void qkv_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    venc *v = ctx;
    for (int64_t t = b; t < e_; t++) {
        int r, c;
        patch_rc((int)t, v->gw, &r, &c);
        float cs[V_HD / 2], sn[V_HD / 2];
        for (int i = 0; i < V_HD / 2; i++) {
            const float a = (float)(i < V_HD / 4 ? r : c) * g_vinv[i % (V_HD / 4)];
            cs[i] = cosf(a);
            sn[i] = sinf(a);
        }
        const float *row = v->QKV + (size_t)t * 3 * V_H;
        for (int h = 0; h < V_NH; h++) {
            const float *q = row + h * V_HD, *k = row + V_H + h * V_HD, *vv = row + 2 * V_H + h * V_HD;
            float *qo = v->Q + ((size_t)h * v->P + t) * V_HD;
            float *kt = v->Kt + (size_t)h * V_HD * v->Pp;
            float *vo = v->V + ((size_t)h * v->Pp + t) * V_HD;
            for (int i = 0; i < V_HD / 2; i++) {
                const int j = i + V_HD / 2;
                qo[i] = q[i] * cs[i] - q[j] * sn[i];
                qo[j] = q[j] * cs[i] + q[i] * sn[i];
                kt[(size_t)i * v->Pp + t] = k[i] * cs[i] - k[j] * sn[i];
                kt[(size_t)j * v->Pp + t] = k[j] * cs[i] + k[i] * sn[i];
            }
            memcpy(vo, vv, sizeof(float) * V_HD);
        }
    }
}

// one head, V_QB queries: scores against every key (4 x 16 tiles over K transposed), softmax, weighted values
static void att_task(void *ctx, int64_t b, int64_t e_, int tid) {
    venc *v = ctx;
    const int nqb = (v->P + V_QB - 1) / V_QB, Pp = v->Pp;
    const float scale = 1.0f / sqrtf((float)V_HD);
    float *S = v->scr[tid];
    for (int64_t task = b; task < e_; task++) {
        const int h = (int)(task / nqb), q0 = (int)(task % nqb) * V_QB;
        const int nq = v->P - q0 < V_QB ? v->P - q0 : V_QB;
        const float *Q = v->Q + ((size_t)h * v->P + q0) * V_HD, *Kt = v->Kt + (size_t)h * V_HD * Pp;
        const float *Vh = v->V + (size_t)h * Pp * V_HD;
        float q[V_QB][V_HD];
        for (int i = 0; i < V_QB; i++)
            for (int d = 0; d < V_HD; d++) q[i][d] = i < nq ? Q[(size_t)i * V_HD + d] * scale : 0;
        for (int k0 = 0; k0 < Pp; k0 += V_KB) {
            __m256 acc[V_QB][2];
            for (int i = 0; i < V_QB; i++) acc[i][0] = acc[i][1] = _mm256_setzero_ps();
            for (int d = 0; d < V_HD; d++) {
                const __m256 k0v = _mm256_loadu_ps(Kt + (size_t)d * Pp + k0), k1v = _mm256_loadu_ps(Kt + (size_t)d * Pp + k0 + 8);
                for (int i = 0; i < V_QB; i++) {
                    const __m256 qv = _mm256_set1_ps(q[i][d]);
                    acc[i][0] = _mm256_fmadd_ps(qv, k0v, acc[i][0]);
                    acc[i][1] = _mm256_fmadd_ps(qv, k1v, acc[i][1]);
                }
            }
            for (int i = 0; i < V_QB; i++) {
                _mm256_storeu_ps(S + (size_t)i * Pp + k0, acc[i][0]);
                _mm256_storeu_ps(S + (size_t)i * Pp + k0 + 8, acc[i][1]);
            }
        }
        for (int i = 0; i < nq; i++) {
            float *s = S + (size_t)i * Pp;
            softmax_inplace(s, v->P);   // the padded keys are left out
            __m256 o[V_HD / 8];
            for (int d = 0; d < V_HD / 8; d++) o[d] = _mm256_setzero_ps();
            for (int k = 0; k < v->P; k++) {
                const __m256 w = _mm256_set1_ps(s[k]);
                const float *vr = Vh + (size_t)k * V_HD;
                for (int d = 0; d < V_HD / 8; d++) o[d] = _mm256_fmadd_ps(w, _mm256_loadu_ps(vr + d * 8), o[d]);
            }
            float *out = v->A + (size_t)(q0 + i) * V_H + h * V_HD;
            for (int d = 0; d < V_HD / 8; d++) _mm256_storeu_ps(out + d * 8, o[d]);
        }
    }
}

typedef struct { float *Y; int ld, n; const float *bias; int act; } bias_job;   // act: 0 none, 1 gelu tanh, 2 gelu erf

static void bias_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    bias_job *j = ctx;
    for (int64_t t = b; t < e_; t++) {
        float *y = j->Y + (size_t)t * j->ld;
        for (int i = 0; i < j->n; i++) {
            const float x = y[i] + j->bias[i];
            if (j->act == 1) y[i] = 0.5f * x * (1.0f + tanhf(0.7978845608028654f * (x + 0.044715f * x * x * x)));
            else if (j->act == 2) y[i] = 0.5f * x * (1.0f + erff(x * 0.7071067811865476f));
            else y[i] = x;
        }
    }
}

// Y = X W^T (+ bias, activation) for n rows, in chunks the matrix kernels take
static void vmm(asterism_engine *e, const lin *W, const float *X, int ldx, int n, float *Y, int ldy, const float *bias, int act) {
    for (int r = 0; r < n; r += Q_MAX_T)
        q_lin_mm(e, W, X + (size_t)r * ldx, ldx, n - r < Q_MAX_T ? n - r : Q_MAX_T, Y + (size_t)r * ldy, ldy);
    bias_job j = {Y, ldy, W->rows, bias, act};
    tp_for(e->tp, n, 8, bias_task, &j);
}

typedef struct { float *X; const float *D; int n; } add_job;
static void add_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    add_job *j = ctx;
    for (int64_t i = b; i < e_; i++) j->X[i] += j->D[i];
}

// embeddings [rows * cols][Q_H] of a picture resized to rows x cols blocks of 32 pixels
float *vit_encode(asterism_engine *e, const uint8_t *rgb, int rows, int cols) {
    const q_vision *w = e->vision;
    if (!g_vinv[0])
        for (int i = 0; i < V_HD / 4; i++) g_vinv[i] = (float)(1.0 / pow(V_ROPE_THETA, (double)(2 * i) / (V_HD / 2)));
    venc v = {0};
    v.P = rows * cols * 4;
    v.Pp = (v.P + V_KB - 1) / V_KB * V_KB;
    v.gw = cols * 2;
    const int P = v.P, gh = rows * 2;
    float *pix = vit_patches(rgb, rows, cols);
    v.X = asterism_malloc(sizeof(float) * (size_t)P * V_H);
    v.Xn = asterism_malloc(sizeof(float) * (size_t)P * V_H);
    v.A = asterism_malloc(sizeof(float) * (size_t)P * V_H);
    v.QKV = asterism_malloc(sizeof(float) * (size_t)P * 3 * V_H);
    v.U = asterism_malloc(sizeof(float) * (size_t)P * V_FF);
    v.Q = asterism_malloc(sizeof(float) * (size_t)V_NH * P * V_HD);
    v.Kt = asterism_calloc((size_t)V_NH * V_HD * v.Pp, sizeof(float));
    v.V = asterism_calloc((size_t)V_NH * v.Pp * V_HD, sizeof(float));
    const int nthr = tp_size(e->tp);
    v.scr = asterism_calloc((size_t)nthr, sizeof(float *));
    for (int i = 0; i < nthr; i++) v.scr[i] = asterism_aligned(64, sizeof(float) * V_QB * v.Pp);

    // patches, then the learned positions resampled to the grid (bilinear, corners aligned)
    vmm(e, &w->patch, pix, V_PIN, P, v.X, V_H, w->patch_b, 0);
    free(pix);
    for (int k = 0; k < P; k++) {
        int r, c;
        patch_rc(k, v.gw, &r, &c);
        const float sr = gh > 1 ? (float)r * (V_POS_SIDE - 1) / (gh - 1) : 0, sc = v.gw > 1 ? (float)c * (V_POS_SIDE - 1) / (v.gw - 1) : 0;
        const int r0 = (int)floorf(sr), c0 = (int)floorf(sc);
        const float fr = sr - r0, fc = sc - c0;
        const int r1 = r0 + 1 < V_POS_SIDE ? r0 + 1 : V_POS_SIDE - 1, c1 = c0 + 1 < V_POS_SIDE ? c0 + 1 : V_POS_SIDE - 1;
        const float *p00 = w->pos + ((size_t)r0 * V_POS_SIDE + c0) * V_H, *p01 = w->pos + ((size_t)r0 * V_POS_SIDE + c1) * V_H;
        const float *p10 = w->pos + ((size_t)r1 * V_POS_SIDE + c0) * V_H, *p11 = w->pos + ((size_t)r1 * V_POS_SIDE + c1) * V_H;
        const float w00 = (1 - fr) * (1 - fc), w01 = (1 - fr) * fc, w10 = fr * (1 - fc), w11 = fr * fc;
        float *x = v.X + (size_t)k * V_H;
        for (int i = 0; i < V_H; i++) x[i] += w00 * p00[i] + w01 * p01[i] + w10 * p10[i] + w11 * p11[i];
    }
    const int nqb = (P + V_QB - 1) / V_QB;
    for (int l = 0; l < V_DEPTH; l++) {
        const v_block *B = &w->B[l];
        v.w = B->ln1_w;
        v.b = B->ln1_b;
        tp_for(e->tp, P, 8, ln_task, &v);
        vmm(e, &B->qkv, v.Xn, V_H, P, v.QKV, 3 * V_H, B->qkv_b, 0);
        tp_for(e->tp, P, 8, qkv_task, &v);
        tp_for(e->tp, (int64_t)V_NH * nqb, 2, att_task, &v);
        vmm(e, &B->o, v.A, V_H, P, v.Xn, V_H, B->o_b, 0);
        add_job aj = {v.X, v.Xn, 0};
        tp_for(e->tp, (int64_t)P * V_H, 4096, add_task, &aj);
        v.w = B->ln2_w;
        v.b = B->ln2_b;
        tp_for(e->tp, P, 8, ln_task, &v);
        vmm(e, &B->up, v.Xn, V_H, P, v.U, V_FF, B->up_b, 1);
        vmm(e, &B->down, v.U, V_FF, P, v.Xn, V_H, B->down_b, 0);
        tp_for(e->tp, (int64_t)P * V_H, 4096, add_task, &aj);
    }
    // merger: every patch normalized, each 2 x 2 block as one row of 4608
    v.w = w->mln_w;
    v.b = w->mln_b;
    tp_for(e->tp, P, 8, ln_task, &v);
    const int T = P / 4;
    vmm(e, &w->mup, v.Xn, V_MH, T, v.U, V_MH, w->mup_b, 2);
    float *out = asterism_malloc(sizeof(float) * (size_t)T * Q_H);
    vmm(e, &w->mdown, v.U, V_MH, T, out, Q_H, w->mdown_b, 0);

    for (int i = 0; i < nthr; i++) asterism_aligned_free(v.scr[i]);
    free(v.scr);
    free(v.X); free(v.Xn); free(v.A); free(v.QKV); free(v.U); free(v.Q); free(v.Kt); free(v.V);
    return out;
}
