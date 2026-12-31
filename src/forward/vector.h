#ifndef ASTERISM_FORWARD_VECTOR_H
#define ASTERISM_FORWARD_VECTOR_H

// Inline vector math used inside the token and attention loops.
static inline float dot_f32(const float *a, const float *b, int n) {
    __m256 s0 = _mm256_setzero_ps(), s1 = _mm256_setzero_ps();
    int i = 0;
    for (; i + 16 <= n; i += 16) {
        s0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i), s0);
        s1 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i + 8), _mm256_loadu_ps(b + i + 8), s1);
    }
    float s = hsum256_ps(_mm256_add_ps(s0, s1));
    for (; i < n; i++) s += a[i] * b[i];
    return s;
}

// out = x * rsqrt(mean(x^2) + eps) * w; w already holds the +1 of zero-centered norms (NULL: no weight)
static inline void rmsnorm(float *out, const float *x, const float *w, int n) {
    const float r = 1.0f / sqrtf(dot_f32(x, x, n) / n + Q_RMS_EPS);
    for (int i = 0; i < n; i++) out[i] = x[i] * r * (w ? w[i] : 1.0f);
}

static inline float sigmoidf(float x) { return 1.0f / (1.0f + expf(-x)); }
static inline float siluf(float x) { return x / (1.0f + expf(-x)); }
static inline float softplusf(float x) { return x > 20.0f ? x : log1pf(expf(x)); }  // torch threshold 20

static inline void f32_to_f16(uint16_t *dst, const float *src, int n) {
    int i = 0;
    for (; i + 8 <= n; i += 8) _mm_storeu_si128((__m128i *)(dst + i), _mm256_cvtps_ph(_mm256_loadu_ps(src + i), 0));
    for (; i < n; i++) dst[i] = asterism_f32_to_f16(src[i]);
}

static inline float dot_f16(const uint16_t *a, const float *b, int n) {  // n multiple of 16
    __m256 s0 = _mm256_setzero_ps(), s1 = _mm256_setzero_ps();
    for (int i = 0; i < n; i += 16) {
        s0 = _mm256_fmadd_ps(_mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(a + i))), _mm256_loadu_ps(b + i), s0);
        s1 = _mm256_fmadd_ps(_mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(a + i + 8))), _mm256_loadu_ps(b + i + 8), s1);
    }
    return hsum256_ps(_mm256_add_ps(s0, s1));
}

static inline void axpy_f16(float *y, float w, const uint16_t *x, int n) {  // y += w * x, n multiple of 8
    const __m256 vw = _mm256_set1_ps(w);
    for (int i = 0; i < n; i += 8)
        _mm256_storeu_ps(y + i, _mm256_fmadd_ps(vw, _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(x + i))), _mm256_loadu_ps(y + i)));
}

#ifndef ASTERISM_NANO
static inline const int32_t *pos_at(const asterism_engine *e, int p) { return e->rpos[p - e->rpos_base]; }
static inline bool float_act(int type) { return type == ASTERISM_T_F32 || type == ASTERISM_T_F16; }
#endif
static inline __m256 sigmoid256(__m256 x) {
    const __m256 one = _mm256_set1_ps(1.0f);
    return _mm256_div_ps(one, _mm256_add_ps(one, exp256_ps(_mm256_sub_ps(_mm256_setzero_ps(), x))));
}

#endif
