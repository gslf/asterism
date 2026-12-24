#ifndef ASTERISM_QUANT_INTERNAL_H
#define ASTERISM_QUANT_INTERNAL_H

#include "../quant.h"

#include <float.h>
#include "../simd.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../util.h"
#include <omp.h>

#define QMAGIC 0x51545341u  // "ASTQ"
#define GT_ROWS 16
#define GT_TOK 6
static inline float absmax4(__m128 v) {
    v = _mm_andnot_ps(_mm_set1_ps(-0.0f), v);
    v = _mm_max_ps(v, _mm_movehl_ps(v, v));
    return _mm_cvtss_f32(_mm_max_ss(v, _mm_movehdup_ps(v)));
}

static inline float hsum8(__m256 v) {
    __m128 lo = _mm256_castps256_ps128(v), hi = _mm256_extractf128_ps(v, 1);
    lo = _mm_add_ps(lo, hi);
    lo = _mm_add_ps(lo, _mm_movehl_ps(lo, lo));
    lo = _mm_add_ss(lo, _mm_movehdup_ps(lo));
    return _mm_cvtss_f32(lo);
}

static inline void unpack_group(int type, const uint8_t *src, uint8_t *idx) {
    switch (type) {
    case ASTERISM_T_Q4L:
        for (int i = 0; i < 32; i++) { idx[i] = src[i] & 15; idx[i + 32] = src[i] >> 4; }
        break;
    case ASTERISM_T_Q2L:
        for (int i = 0; i < 16; i++) {
            idx[i] = src[i] & 3; idx[i + 16] = (src[i] >> 2) & 3;
            idx[i + 32] = (src[i] >> 4) & 3; idx[i + 48] = (src[i] >> 6) & 3;
        }
        break;
    case ASTERISM_T_Q3L: {
        for (int i = 0; i < 16; i++) {
            idx[i] = src[i] & 3; idx[i + 16] = (src[i] >> 2) & 3;
            idx[i + 32] = (src[i] >> 4) & 3; idx[i + 48] = (src[i] >> 6) & 3;
        }
        for (int i = 0; i < 64; i++) idx[i] |= (uint8_t)(((src[16 + i % 8] >> (i / 8)) & 1) << 2);
        break;
    }
    case ASTERISM_T_Q8G:
        for (int i = 0; i < 64; i++) idx[i] = src[i];
        break;
    }
}

double quantize_q4n(const float *weights, int rows, int cols, void *out);

#endif
