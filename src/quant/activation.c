// Rotate and quantize activations for single-token and tiled projections.
#include "internal.h"

/* ------------------------------------------------------------------ */
/* Randomized Hadamard rotation                                        */
/* ------------------------------------------------------------------ */

static inline float rot_sign(uint32_t seed, uint32_t i) {
    uint32_t h = (i + 1) * 0x9E3779B1u ^ seed;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return (h & 1) ? -1.0f : 1.0f;
}

static void fwht(float *x, int n) {
    // in-place unnormalized Walsh-Hadamard transform, n power of 2
    // The first three butterflies fit within one AVX register. Preserve
    // the scalar addition/subtraction order, including for sliced rotations.
    if (n >= 8) for (int i = 0; i < n; i += 8) {
        __m256 v = _mm256_loadu_ps(x + i);
        __m256 a = _mm256_moveldup_ps(v), b = _mm256_movehdup_ps(v);
        v = _mm256_blend_ps(_mm256_add_ps(a,b), _mm256_sub_ps(a,b), 0xaa);
        a = _mm256_permute_ps(v, 0x44);
        b = _mm256_permute_ps(v, 0xee);
        v = _mm256_blend_ps(_mm256_add_ps(a,b), _mm256_sub_ps(a,b), 0xcc);
        a = _mm256_permute2f128_ps(v, v, 0x00);
        b = _mm256_permute2f128_ps(v, v, 0x11);
        _mm256_storeu_ps(x + i, _mm256_blend_ps(_mm256_add_ps(a,b), _mm256_sub_ps(a,b), 0xf0));
    }
    for (int len = n >= 8 ? 8 : 1; len < n; len <<= 1) {
        if (len >= 8) {
            for (int i = 0; i < n; i += len << 1) {
                for (int j = i; j < i + len; j += 8) {
                    __m256 a = _mm256_loadu_ps(x + j), b = _mm256_loadu_ps(x + j + len);
                    _mm256_storeu_ps(x + j, _mm256_add_ps(a, b));
                    _mm256_storeu_ps(x + j + len, _mm256_sub_ps(a, b));
                }
            }
        } else {
            for (int i = 0; i < n; i += len << 1)
                for (int j = i; j < i + len; j++) {
                    float a = x[j], b = x[j + len];
                    x[j] = a + b;
                    x[j + len] = a - b;
                }
        }
    }
}

void asterism_rotate(float *x, int n, int block, uint32_t seed) {
    if (block <= 1) return;
    const float norm = 1.0f / sqrtf((float)block);
    for (int i = 0; i < n; i++) x[i] *= rot_sign(seed, (uint32_t)i);
    for (int b = 0; b < n; b += block) {
        fwht(x + b, block);
        for (int i = 0; i < block; i++) x[b + i] *= norm;
    }
}

void asterism_unrotate(float *x, int n, int block, uint32_t seed) {
    if (block <= 1) return;
    const float norm = 1.0f / sqrtf((float)block);
    for (int b = 0; b < n; b += block) {
        fwht(x + b, block);
        for (int i = 0; i < block; i++) x[b + i] *= norm;
    }
    for (int i = 0; i < n; i++) x[i] *= rot_sign(seed, (uint32_t)i);
}

int asterism_auto_rot_block(int cols) {
    for (int b = 256; b >= ASTERISM_GROUP; b >>= 1)
        if (cols % b == 0) return b;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Activations                                                         */
/* ------------------------------------------------------------------ */

void asterism_act_alloc(asterism_act *a, int n) {
    memset(a, 0, sizeof(*a));
    a->n = n;
    a->ng = n / ASTERISM_GROUP;
    a->q = asterism_aligned(64, (size_t)n + 64);
    a->s = asterism_aligned(64, sizeof(float) * (a->ng + 8));
    a->bsum = asterism_aligned(64, sizeof(float) * (a->ng + 8));
    a->xrot = asterism_aligned(64, sizeof(float) * (size_t)n + 64);
    a->nb4 = asterism_aligned(64, sizeof(int32_t) * ((size_t)n / 4 + 16));
}

void asterism_act_free(asterism_act *a) {
    asterism_aligned_free(a->q); asterism_aligned_free(a->s); asterism_aligned_free(a->bsum); asterism_aligned_free(a->xrot); asterism_aligned_free(a->nb4);
    memset(a, 0, sizeof(*a));
}

static inline int32_t sum_i32x8(__m256i v) {
    __m128i s = _mm_add_epi32(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
    s = _mm_add_epi32(s, _mm_srli_si128(s, 8));
    return _mm_cvtsi128_si32(_mm_add_epi32(s, _mm_srli_si128(s, 4)));
}

// groups [g0, g1) of the (rotated) input src, which starts at group g0
static void act_quantize_groups(asterism_act *a, const float *src, int g0, int g1) {
    for (int g = g0; g < g1; g++) {
        const float *xg = src + (size_t)(g - g0) * ASTERISM_GROUP;
        __m256 mx = _mm256_setzero_ps();
        const __m256 absmask = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
        for (int j = 0; j < ASTERISM_GROUP; j += 8) mx = _mm256_max_ps(mx, _mm256_and_ps(_mm256_loadu_ps(xg + j), absmask));
        float amax = absmax4(_mm_max_ps(_mm256_castps256_ps128(mx), _mm256_extractf128_ps(mx, 1)));
        float s = amax / 127.0f;
        const __m256 inv = _mm256_set1_ps(s > 0 ? 1.0f / s : 0);
        __m256i sums = _mm256_setzero_si256();
        for (int j = 0; j < ASTERISM_GROUP; j += 32) {
            __m256i v[4];
            for (int h = 0; h < 4; h++)
                v[h] = _mm256_cvtps_epi32(_mm256_mul_ps(_mm256_loadu_ps(xg + j + h * 8), inv));
            __m256i q = _mm256_packs_epi16(_mm256_packs_epi32(v[0], v[1]), _mm256_packs_epi32(v[2], v[3]));
            // Undo the lane-local packing, then sum each four signed bytes
            // once for both the Q4N correction and the group bias.
            q = _mm256_permutevar8x32_epi32(q, _mm256_setr_epi32(0,4,1,5,2,6,3,7));
            _mm256_store_si256((__m256i *)(a->q + g * ASTERISM_GROUP + j), q);
            __m256i pairs = _mm256_maddubs_epi16(_mm256_set1_epi8(1), q);
            __m256i four = _mm256_madd_epi16(pairs, _mm256_set1_epi16(1));
            _mm256_store_si256((__m256i *)(a->nb4 + (g * ASTERISM_GROUP + j) / 4),
                               _mm256_mullo_epi32(four, _mm256_set1_epi32(-ASTERISM_LUT_BIAS)));
            sums = _mm256_add_epi32(sums, four);
        }
        int sum = sum_i32x8(sums);
        a->s[g] = s;
        a->bsum[g] = s * (float)sum;
    }
}

void asterism_act_begin(asterism_act *a, int n, int rot_block, uint32_t rot_seed) {
    a->n = n;
    a->ng = n / ASTERISM_GROUP;
    a->rot_block = rot_block;
    a->rot_seed = rot_seed;
}

void asterism_act_quantize(asterism_act *a, const float *x, int n, int rot_block, uint32_t rot_seed) {
    asterism_act_begin(a, n, rot_block, rot_seed);
    const float *src = x;
    if (rot_block > 1) {
        memcpy(a->xrot, x, sizeof(float) * n);
        asterism_rotate(a->xrot, n, rot_block, rot_seed);
        src = a->xrot;
    }
    act_quantize_groups(a, src, 0, a->ng);
}

void asterism_act_quantize_part(asterism_act *a, const float *x, int i0, int i1) {
    const float *src = x + i0;
    const int block = a->rot_block;
    if (block > 1) {  // asterism_rotate on [i0, i1) only: the same operations on every element
        float *r = a->xrot + i0;
        const float norm = 1.0f / sqrtf((float)block);
        for (int i = i0; i < i1; i++) r[i - i0] = x[i] * rot_sign(a->rot_seed, (uint32_t)i);
        for (int b = 0; b < i1 - i0; b += block) {
            fwht(r + b, block);
            for (int i = 0; i < block; i++) r[b + i] *= norm;
        }
        src = r;
    }
    act_quantize_groups(a, src, i0 / ASTERISM_GROUP, i1 / ASTERISM_GROUP);
}

void asterism_xq_alloc(asterism_xq *x, int n, int K) {
    memset(x, 0, sizeof(*x));
    x->cap = n;
    x->K = K;
    x->nkb = (K + ASTERISM_KB - 1) / ASTERISM_KB;
    x->q = asterism_aligned(64, (size_t)n * K + 64);
    x->s = asterism_aligned(64, sizeof(float) * (size_t)n * x->nkb + 64);
    x->sum = asterism_aligned(64, sizeof(int32_t) * (size_t)n * x->nkb + 64);
    x->tmp = asterism_aligned(64, sizeof(float) * (size_t)K + 64);
}

void asterism_xq_free(asterism_xq *x) {
    asterism_aligned_free(x->q); asterism_aligned_free(x->s); asterism_aligned_free(x->sum); asterism_aligned_free(x->tmp);
    memset(x, 0, sizeof(*x));
}

void asterism_xq_begin(asterism_xq *x, int n, int K, int rot_block, uint32_t rot_seed) {
    if (n > x->cap) asterism_die("xq: capacity exceeded");
    x->n = n;
    x->K = K;
    x->nkb = (K + ASTERISM_KB - 1) / ASTERISM_KB;
    x->rot_block = rot_block;
    x->rot_seed = rot_seed;
}

void asterism_xq_quantize(asterism_xq *x, const float *X, int ldx, int n, int K, int rot_block, uint32_t rot_seed) {
    asterism_xq_begin(x, n, K, rot_block, rot_seed);
    asterism_xq_rows(x, X, ldx, 0, n, x->tmp);
}

void asterism_xq_rows(asterism_xq *x, const float *X, int ldx, int t0, int t1, float *tmp) {
    const int K = x->K, rot_block = x->rot_block;
    const uint32_t rot_seed = x->rot_seed;
    for (int t = t0; t < t1; t++) {
        const float *src = X + (size_t)t * ldx;
        if (rot_block > 1) {
            memcpy(tmp, src, sizeof(float) * K);
            asterism_rotate(tmp, K, rot_block, rot_seed);
            src = tmp;
        }
        int8_t *q = x->q + (size_t)t * K;
        for (int b = 0; b < x->nkb; b++) {
            const int k0 = b * ASTERISM_KB, k1 = k0 + ASTERISM_KB < K ? k0 + ASTERISM_KB : K;
            __m256 mx = _mm256_setzero_ps();
            int k = k0;
            for (; k + 8 <= k1; k += 8)
                mx = _mm256_max_ps(mx, _mm256_andnot_ps(_mm256_set1_ps(-0.0f), _mm256_loadu_ps(src + k)));
            float amax = absmax4(_mm_max_ps(_mm256_castps256_ps128(mx), _mm256_extractf128_ps(mx, 1)));
            for (; k < k1; k++) amax = fmaxf(amax, fabsf(src[k]));
            const float sc = amax / 127.0f, inv = sc > 0 ? 1.0f / sc : 0;
            // Same rounding mode as lrintf. Pack the two lanes in input order.
            __m256i sums = _mm256_setzero_si256();
            for (k = k0; k + 8 <= k1; k += 8) {
                __m256i v = _mm256_cvtps_epi32(_mm256_mul_ps(_mm256_loadu_ps(src + k), _mm256_set1_ps(inv)));
                sums = _mm256_add_epi32(sums, v);
                __m128i h = _mm_packs_epi32(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
                _mm_storel_epi64((__m128i *)(q + k), _mm_packs_epi16(h, h));
            }
            int32_t sum = sum_i32x8(sums);
            for (; k < k1; k++) { int v = (int)lrintf(src[k] * inv); q[k] = (int8_t)v; sum += v; }
            x->s[(size_t)t * x->nkb + b] = sc;
            x->sum[(size_t)t * x->nkb + b] = sum;
        }
    }
}

size_t asterism_gemm_tilebuf_bytes(int K) {
    int nkb = (K + ASTERISM_KB - 1) / ASTERISM_KB;
    // packed tile | row scales | one decoded float row
    // packed tile | row scales | scratch (staging tile + per-group factors; formerly one float row)
    return (size_t)GT_ROWS * K + sizeof(float) * (size_t)GT_ROWS * nkb + sizeof(float) * ((size_t)K + 64) + 4096 +
           (size_t)GT_ROWS * 64 + (size_t)GT_ROWS * (K / ASTERISM_GROUP) * 2 * 4;
}
