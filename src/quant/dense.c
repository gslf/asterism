// Float, bfloat16 and half-precision matrix products.
#include "internal.h"

/* ---- float matvecs (norms, small projections, routers) ---- */

void asterism_matvec_f32_rows(const float *W, int cols, const float *x, float *y, int r0, int r1) {
    for (int r = r0; r < r1; r++) {
        const float *w = W + (size_t)r * cols;
        const bool pf = r + 1 < r1;  // the next row, ahead of the hardware prefetcher
        __m256 a0 = _mm256_setzero_ps(), a1 = _mm256_setzero_ps();
        int j = 0;
        for (; j + 16 <= cols; j += 16) {
            if (pf) _mm_prefetch((const char *)(w + cols + j), _MM_HINT_T0);
            a0 = _mm256_fmadd_ps(_mm256_loadu_ps(w + j), _mm256_loadu_ps(x + j), a0);
            a1 = _mm256_fmadd_ps(_mm256_loadu_ps(w + j + 8), _mm256_loadu_ps(x + j + 8), a1);
        }
        float s = hsum8(_mm256_add_ps(a0, a1));
        for (; j < cols; j++) s += w[j] * x[j];
        y[r] = s;
    }
}

void asterism_matvec_bf16_rows(const uint16_t *W, int cols, const float *x, float *y, int r0, int r1) {
    for (int r = r0; r < r1; r++) {
        const uint16_t *w = W + (size_t)r * cols;
        __m256 a0 = _mm256_setzero_ps(), a1 = _mm256_setzero_ps();
        int j = 0;
        for (; j + 16 <= cols; j += 16) {
            __m256i h = _mm256_loadu_si256((const __m256i *)(w + j));
            __m256 lo = _mm256_castsi256_ps(_mm256_slli_epi32(_mm256_cvtepu16_epi32(_mm256_castsi256_si128(h)), 16));
            __m256 hi = _mm256_castsi256_ps(_mm256_slli_epi32(_mm256_cvtepu16_epi32(_mm256_extracti128_si256(h, 1)), 16));
            a0 = _mm256_fmadd_ps(lo, _mm256_loadu_ps(x + j), a0);
            a1 = _mm256_fmadd_ps(hi, _mm256_loadu_ps(x + j + 8), a1);
        }
        float s = hsum8(_mm256_add_ps(a0, a1));
        for (; j < cols; j++) s += asterism_bf16_to_f32(w[j]) * x[j];
        y[r] = s;
    }
}

// One 8-wide accumulator per row, in the same order as asterism_matmul_f16_rows, so one token gives bit-identical
// results either way (decode vs speculative verify). Still bandwidth-bound: 8 FMAs per 16 bytes of weights.
void asterism_matvec_f16_rows(const uint16_t *W, int cols, const float *x, float *y, int r0, int r1) {
    for (int r = r0; r < r1; r++) {
        const uint16_t *w = W + (size_t)r * cols;
        const bool pf = r + 1 < r1;  // the next row, ahead of the hardware prefetcher
        __m256 a0 = _mm256_setzero_ps();
        int j = 0;
        for (; j + 8 <= cols; j += 8) {
            if (pf && !(j & 31)) _mm_prefetch((const char *)(w + cols + j), _MM_HINT_T0);
            a0 = _mm256_fmadd_ps(_mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(w + j))), _mm256_loadu_ps(x + j), a0);
        }
        float s = hsum8(a0);
        for (; j < cols; j++) s += asterism_f16_to_f32(w[j]) * x[j];
        y[r] = s;
    }
}

static inline __attribute__((always_inline)) void mm_f16_small(const uint16_t *W, int K, const float *X, int ldx,
                                                              int n, float *Y, int ldy, int r0, int r1) {
    for (int r = r0; r < r1; r++) {
        const uint16_t *w = W + (size_t)r * K;
        const bool pf = r + 1 < r1;  // the next row, as in asterism_matvec_f16_rows
        __m256 acc[3];
        for (int t = 0; t < n; t++) acc[t] = _mm256_setzero_ps();
        int k = 0;
        for (; k + 8 <= K; k += 8) {
            if (pf && !(k & 31)) _mm_prefetch((const char *)(w + K + k), _MM_HINT_T0);
            const __m256 v = _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(w + k)));
            for (int t = 0; t < n; t++)
                acc[t] = _mm256_fmadd_ps(v, _mm256_loadu_ps(X + (size_t)t * ldx + k), acc[t]);
        }
        for (int t = 0; t < n; t++) {
            float sum = hsum8(acc[t]);
            for (int j = k; j < K; j++) sum += asterism_f16_to_f32(w[j]) * X[(size_t)t * ldx + j];
            Y[(size_t)t * ldy + r] = sum;
        }
    }
}

// Multi-token F16 matmul for the exact recipe: 3 weight rows x 4 tokens of accumulators in registers, tokens in
// blocks of 32 so the activations of a block stay in L2 while the thread's rows stream past them. K % 8 == 0.
void asterism_matmul_f16_rows(const uint16_t *W, int K, const float *X, int ldx, int n, float *Y, int ldy, int r0, int r1) {
    if (n == 2) { mm_f16_small(W, K, X, ldx, 2, Y, ldy, r0, r1); return; }
    if (n == 3) { mm_f16_small(W, K, X, ldx, 3, Y, ldy, r0, r1); return; }
#define CV(p) _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(p)))
    for (int tb = 0; tb < n; tb += 32) {
        const int te = tb + 32 < n ? tb + 32 : n;
        int r = r0;
        for (; r + 3 <= r1; r += 3) {
            const uint16_t *w0 = W + (size_t)r * K, *w1 = w0 + K, *w2 = w1 + K;
            int t = tb;
            for (; t + 4 <= te; t += 4) {
                const float *x0 = X + (size_t)t * ldx, *x1 = x0 + ldx, *x2 = x1 + ldx, *x3 = x2 + ldx;
                __m256 a00 = _mm256_setzero_ps(), a01 = a00, a02 = a00, a03 = a00, a10 = a00, a11 = a00, a12 = a00, a13 = a00;
                __m256 a20 = a00, a21 = a00, a22 = a00, a23 = a00;
                for (int k = 0; k < K; k += 8) {
                    const __m256 b0 = CV(w0 + k), b1 = CV(w1 + k), b2 = CV(w2 + k);
                    __m256 x = _mm256_loadu_ps(x0 + k);
                    a00 = _mm256_fmadd_ps(b0, x, a00); a10 = _mm256_fmadd_ps(b1, x, a10); a20 = _mm256_fmadd_ps(b2, x, a20);
                    x = _mm256_loadu_ps(x1 + k);
                    a01 = _mm256_fmadd_ps(b0, x, a01); a11 = _mm256_fmadd_ps(b1, x, a11); a21 = _mm256_fmadd_ps(b2, x, a21);
                    x = _mm256_loadu_ps(x2 + k);
                    a02 = _mm256_fmadd_ps(b0, x, a02); a12 = _mm256_fmadd_ps(b1, x, a12); a22 = _mm256_fmadd_ps(b2, x, a22);
                    x = _mm256_loadu_ps(x3 + k);
                    a03 = _mm256_fmadd_ps(b0, x, a03); a13 = _mm256_fmadd_ps(b1, x, a13); a23 = _mm256_fmadd_ps(b2, x, a23);
                }
                float *y = Y + (size_t)t * ldy + r;
                y[0] = hsum8(a00); y[1] = hsum8(a10); y[2] = hsum8(a20); y += ldy;
                y[0] = hsum8(a01); y[1] = hsum8(a11); y[2] = hsum8(a21); y += ldy;
                y[0] = hsum8(a02); y[1] = hsum8(a12); y[2] = hsum8(a22); y += ldy;
                y[0] = hsum8(a03); y[1] = hsum8(a13); y[2] = hsum8(a23);
            }
            for (; t < te; t++) asterism_matvec_f16_rows(W, K, X + (size_t)t * ldx, Y + (size_t)t * ldy, r, r + 3);
        }
        for (int t = tb; t < te && r < r1; t++) asterism_matvec_f16_rows(W, K, X + (size_t)t * ldx, Y + (size_t)t * ldy, r, r1);
    }
#undef CV
}
