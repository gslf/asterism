// Normalize and mix gated residual streams around each block.
#define _GNU_SOURCE
#include "internal.h"

typedef struct { const hcw *w; const float *X; float *Xn; const float *m; float *xin, *inj; } hc_job;

static void hc_norm_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    hc_job *j = ctx;
    for (int64_t t = b; t < e_; t++)
        for (int s = 0; s < Q_HC; s++)
            rmsnorm(j->Xn + (size_t)t * Q_HCW + s * Q_H, j->X + (size_t)t * Q_HCW + s * Q_H, j->w->norm + s * Q_H, Q_H);
}

static void hc_mix_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    hc_job *j = ctx;
    const __m256 quarter = _mm256_set1_ps(1.0f / Q_HC);
    for (int64_t t = b; t < e_; t++) {
        const float *mt = j->m + (size_t)t * Q_HCW, *xt = j->Xn + (size_t)t * Q_HCW;
        float *o = j->xin + (size_t)t * Q_H;
        for (int i = 0; i < Q_H; i += 8) {
            __m256 acc = _mm256_setzero_ps();
            for (int s = 0; s < Q_HC; s++)
                acc = _mm256_fmadd_ps(sigmoid256(_mm256_loadu_ps(mt + s * Q_H + i)), _mm256_loadu_ps(xt + s * Q_H + i), acc);
            _mm256_storeu_ps(o + i, _mm256_mul_ps(acc, quarter));
        }
        if (j->inj)
            for (int s = 0; s < Q_HC; s++)
                j->inj[t * Q_HC + s] = 2.0f * sigmoidf(dot_f32(j->w->inject + (size_t)s * Q_HCW, xt, Q_HCW) / Q_HC);
    }
}

// Xn = group_rmsnorm(X) * norm; xin = mean_s(sigmoid(up . silu(down . Xn / 4))_s * Xn_s); inj = 2 sigmoid(inject . Xn / 4)
void fwd_hc_in(asterism_engine *e, const hcw *w, int n, const float *X, float *xin, float *inj) {
    float *d = e->tmp, *m = e->big;             // [n][320], [n][4H]
    hc_job j = {w, X, e->Xn, m, xin, inj};
    tp_for(e->tp, n, 1, hc_norm_task, &j);
    if (w->gpu_id && e->gpu_experts && !e->cpu_decode_step && n<=8) {
        if (gpu_mixer_submit(e->gpu_experts,w->gpu_id,e->Xn,n)) {
            if (inj) for (int t=0;t<n;t++) for (int s=0;s<Q_HC;s++)
                inj[t*Q_HC+s]=2.0f*sigmoidf(dot_f32(w->inject+(size_t)s*Q_HCW,e->Xn+(size_t)t*Q_HCW,Q_HCW)/Q_HC);
            const float *result=gpu_experts_finish(e->gpu_experts);
            if (result) { memcpy(xin,result,(size_t)n*Q_H*sizeof(float)); return; }
        }
        LOGI("CUDA mixer failed, continuing on CPU");
        gpu_experts_close(e->gpu_experts); e->gpu_experts=NULL;
    }
    fwd_lin_mm(e, &w->down, e->Xn, Q_HCW, n, d, Q_HC_RANK);
    for (int i = 0; i < n * Q_HC_RANK; i++) d[i] = siluf(d[i] / Q_HC);
    fwd_lin_mm(e, &w->up, d, Q_HC_RANK, n, m, Q_HCW);
    tp_for(e->tp, n, 1, hc_mix_task, &j);
}

// X_s += inj_s * y
void fwd_hc_out(int n, float *X, const float *inj, const float *y) {
    for (int t = 0; t < n; t++)
        for (int s = 0; s < Q_HC; s++) {
            float *x = X + (size_t)t * Q_HCW + s * Q_H;
            const float *yt = y + (size_t)t * Q_H;
            const float w = inj[t * Q_HC + s];
            for (int i = 0; i < Q_H; i++) x[i] += w * yt[i];
        }
}
