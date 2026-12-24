// Instantiate LUT and Q8G row kernels for the selected instruction set.
#define DEFINE_MV_LUT(NAME, DECODE, GB, LUTOFF)                                                                   \
    static void NAME(const asterism_qmat *m, const asterism_act *a, float *y, int r0, int r1) {                     \
        const __m256i lut = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)(m->lut + LUTOFF)));         \
        const int ng = m->ngroups, ng8 = ng & ~7;                                                         \
        const float bias = (float)ASTERISM_LUT_BIAS;                                                           \
        const __m256i perm[8] = {_mm256_set1_epi32(0), _mm256_set1_epi32(1), _mm256_set1_epi32(2),        \
                                 _mm256_set1_epi32(3), _mm256_set1_epi32(4), _mm256_set1_epi32(5),        \
                                 _mm256_set1_epi32(6), _mm256_set1_epi32(7)};                             \
        int r = r0;                                                                                       \
        for (; r + 2 <= r1; r += 2) {                                                                     \
            const uint8_t *q0 = m->q + (size_t)r * ng * GB, *q1 = q0 + (size_t)ng * GB;                   \
            const uint8_t *f0 = m->f ? m->f + (size_t)r * ng * 8 : NULL, *f1 = f0 ? f0 + (size_t)ng * 8 : NULL; \
            (void)f0; (void)f1;                   \
            const uint16_t *d0 = m->d + (size_t)r * ng, *d1 = d0 + ng;                                    \
            /* the next row pair starts a new pair of streams the hardware prefetcher has not seen yet */ \
            const bool pf = r + 4 <= r1;                                                                  \
            const uint8_t *pq = q0 + (size_t)2 * ng * GB, *pfn = f0 ? f0 + (size_t)2 * ng * 8 : NULL;     \
            const uint16_t *pd = d0 + 2 * ng;                                                             \
            __m256 acc0 = _mm256_setzero_ps(), acc1 = _mm256_setzero_ps();                                \
            __m256 bac0 = _mm256_setzero_ps(), bac1 = _mm256_setzero_ps();                                \
            int g = 0;                                                                                    \
            for (; g < ng8; g += 8) {                                                                     \
                if (pf) {                                                                                 \
                    for (int o = 0; o < 8 * GB; o += 64) {                                                \
                        _mm_prefetch((const char *)(pq + (size_t)g * GB + o), _MM_HINT_T0);               \
                        _mm_prefetch((const char *)(pq + (size_t)(ng + g) * GB + o), _MM_HINT_T0);        \
                    }                                                                                     \
                    if (pfn) {                                                                            \
                        _mm_prefetch((const char *)(pfn + (size_t)g * 8), _MM_HINT_T0);                   \
                        _mm_prefetch((const char *)(pfn + (size_t)(ng + g) * 8), _MM_HINT_T0);            \
                    }                                                                                     \
                    if (!(g & 31)) {                                                                      \
                        _mm_prefetch((const char *)(pd + g), _MM_HINT_T0);                                \
                        _mm_prefetch((const char *)(pd + ng + g), _MM_HINT_T0);                           \
                    }                                                                                     \
                }                                                                                         \
                const __m256 sv = _mm256_loadu_ps(a->s + g), bv = _mm256_loadu_ps(a->bsum + g);           \
                const __m256 dv0 = _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(d0 + g)));          \
                const __m256 dv1 = _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(d1 + g)));          \
                const __m256 ds0 = _mm256_mul_ps(dv0, sv), ds1 = _mm256_mul_ps(dv1, sv);                  \
                bac0 = _mm256_fmadd_ps(dv0, bv, bac0);                                                    \
                bac1 = _mm256_fmadd_ps(dv1, bv, bac1);                                                    \
                for (int k = 0; k < 8; k++) {                                                             \
                    const int gg = g + k;                                                                 \
                    const __m256i x0 = _mm256_load_si256((const __m256i *)(a->q + gg * 64));              \
                    const __m256i x1 = _mm256_load_si256((const __m256i *)(a->q + gg * 64 + 32));         \
                    __m256i u0, u1, v0, v1;                                                               \
                    DECODE(q0 + (size_t)gg * GB, f0 + (size_t)gg * 8, lut, &u0, &u1);                                          \
                    DECODE(q1 + (size_t)gg * GB, f1 + (size_t)gg * 8, lut, &v0, &v1);                                          \
                    __m256i i0 = dot_u8s8(dot_u8s8(_mm256_setzero_si256(), u0, x0), u1, x1);              \
                    __m256i i1 = dot_u8s8(dot_u8s8(_mm256_setzero_si256(), v0, x0), v1, x1);              \
                    acc0 = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i0), _mm256_permutevar8x32_ps(ds0, perm[k]), acc0); \
                    acc1 = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i1), _mm256_permutevar8x32_ps(ds1, perm[k]), acc1); \
                }                                                                                         \
            }                                                                                             \
            float b0 = hsum8(bac0), b1 = hsum8(bac1);                                                     \
            for (; g < ng; g++) {                                                                         \
                if (pf) {                                                                                 \
                    _mm_prefetch((const char *)(pq + (size_t)g * GB), _MM_HINT_T0);                       \
                    _mm_prefetch((const char *)(pq + (size_t)(ng + g) * GB), _MM_HINT_T0);                \
                    if (pfn) {                                                                            \
                        _mm_prefetch((const char *)(pfn + (size_t)g * 8), _MM_HINT_T0);                   \
                        _mm_prefetch((const char *)(pfn + (size_t)(ng + g) * 8), _MM_HINT_T0);            \
                    }                                                                                     \
                    if (!(g & 31)) {                                                                      \
                        _mm_prefetch((const char *)(pd + g), _MM_HINT_T0);                                \
                        _mm_prefetch((const char *)(pd + ng + g), _MM_HINT_T0);                           \
                    }                                                                                     \
                }                                                                                         \
                const __m256i x0 = _mm256_load_si256((const __m256i *)(a->q + g * 64));                   \
                const __m256i x1 = _mm256_load_si256((const __m256i *)(a->q + g * 64 + 32));              \
                __m256i u0, u1, v0, v1;                                                                   \
                DECODE(q0 + (size_t)g * GB, f0 + (size_t)g * 8, lut, &u0, &u1);                                               \
                DECODE(q1 + (size_t)g * GB, f1 + (size_t)g * 8, lut, &v0, &v1);                                               \
                __m256i i0 = dot_u8s8(dot_u8s8(_mm256_setzero_si256(), u0, x0), u1, x1);                  \
                __m256i i1 = dot_u8s8(dot_u8s8(_mm256_setzero_si256(), v0, x0), v1, x1);                  \
                const float s = a->s[g];                                                                  \
                const float dd0 = _cvtsh_ss(d0[g]), dd1 = _cvtsh_ss(d1[g]);                               \
                acc0 = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i0), _mm256_set1_ps(dd0 * s), acc0);            \
                acc1 = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i1), _mm256_set1_ps(dd1 * s), acc1);            \
                b0 = fmaf(dd0, a->bsum[g], b0);                                                           \
                b1 = fmaf(dd1, a->bsum[g], b1);                                                           \
            }                                                                                             \
            y[r] = hsum8(acc0) - bias * b0;                                                               \
            y[r + 1] = hsum8(acc1) - bias * b1;                                                           \
        }                                                                                                 \
        for (; r < r1; r++) {                                                                             \
            const uint8_t *q0 = m->q + (size_t)r * ng * GB;                                               \
            const uint8_t *f0 = m->f ? m->f + (size_t)r * ng * 8 : NULL; (void)f0;                     \
            const uint16_t *d0 = m->d + (size_t)r * ng;                                                   \
            __m256 acc0 = _mm256_setzero_ps();                                                            \
            float bl[8] = {0};                                                                            \
            for (int g = 0; g < ng; g++) {                                                                \
                const __m256i x0 = _mm256_load_si256((const __m256i *)(a->q + g * 64));                   \
                const __m256i x1 = _mm256_load_si256((const __m256i *)(a->q + g * 64 + 32));              \
                __m256i u0, u1;                                                                           \
                DECODE(q0 + (size_t)g * GB, f0 + (size_t)g * 8, lut, &u0, &u1);                                               \
                __m256i i0 = dot_u8s8(dot_u8s8(_mm256_setzero_si256(), u0, x0), u1, x1);                  \
                const float dd0 = _cvtsh_ss(d0[g]);                                                       \
                acc0 = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i0), _mm256_set1_ps(dd0 * a->s[g]), acc0);      \
                if (g < ng8) bl[g & 7] = fmaf(dd0, a->bsum[g], bl[g & 7]);                                \
            }                                                                                             \
            float b0 = hsum8(_mm256_loadu_ps(bl));                                                        \
            for (int g = ng8; g < ng; g++) b0 = fmaf(_cvtsh_ss(d0[g]), a->bsum[g], b0);                   \
            y[r] = hsum8(acc0) - bias * b0;                                                               \
        }                                                                                                 \
    }

DEFINE_MV_LUT(mv_q4l, DEC_Q4, 32, 0)
DEFINE_MV_LUT(mv_q2l, DEC_Q2, 16, 0)
DEFINE_MV_LUT(mv_q3l, DEC_Q3, 24, 0)
DEFINE_MV_LUT(mv_q3p, DEC_Q3P, 16, 0)
DEFINE_MV_LUT(mv_q3p_coarse, DEC_Q2, 16, 8)

static void mv_q8g(const asterism_qmat *m, const asterism_act *a, float *y, int r0, int r1) {
    const int ng = m->ngroups;
    for (int r = r0; r < r1; r++) {
        const uint8_t *q0 = m->q + (size_t)r * ng * 64;
        const uint16_t *d0 = m->d + (size_t)r * ng;
        const bool pf = r + 1 < r1;  // the next row, ahead of the hardware prefetcher
        __m256 acc = _mm256_setzero_ps();
        float b0 = 0;
        for (int g = 0; g < ng; g++) {
            if (pf) {
                _mm_prefetch((const char *)(q0 + (size_t)ng * 64 + g * 64), _MM_HINT_T0);
                if (!(g & 31)) _mm_prefetch((const char *)(d0 + ng + g), _MM_HINT_T0);
            }
            const __m256i x0 = _mm256_load_si256((const __m256i *)(a->q + g * 64));
            const __m256i x1 = _mm256_load_si256((const __m256i *)(a->q + g * 64 + 32));
            const __m256i u0 = _mm256_loadu_si256((const __m256i *)(q0 + g * 64));
            const __m256i u1 = _mm256_loadu_si256((const __m256i *)(q0 + g * 64 + 32));
#if HAVE_VNNI
            __m256i i0 = dot_u8s8(dot_u8s8(_mm256_setzero_si256(), u0, x0), u1, x1);
#else
            // u up to 255: undo the +128 bias first and use signed 16-bit products
            const __m256i o = _mm256_set1_epi8((char)0x80);
            __m256i s0 = _mm256_xor_si256(u0, o), s1 = _mm256_xor_si256(u1, o);
            __m256i p0 = _mm256_maddubs_epi16(_mm256_abs_epi8(s0), _mm256_sign_epi8(x0, s0));
            __m256i p1 = _mm256_maddubs_epi16(_mm256_abs_epi8(s1), _mm256_sign_epi8(x1, s1));
            const __m256i ones = _mm256_set1_epi16(1);
            __m256i i0 = _mm256_add_epi32(_mm256_madd_epi16(p0, ones), _mm256_madd_epi16(p1, ones));
#endif
            const float dd = _cvtsh_ss(d0[g]);
            acc = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i0), _mm256_set1_ps(dd * a->s[g]), acc);
#if HAVE_VNNI
            b0 = fmaf(dd, a->bsum[g], b0);
#endif
        }
        y[r] = hsum8(acc) - 128.0f * b0;
    }
}

#if HAVE_VNNI
// multi-token Q8G: each 64-weight group is loaded once for up to 8 activations. Per token the arithmetic is the
// same, in the same order, as mv_q8g, so a token gets bit-identical results alone or in a batch.
static inline __attribute__((always_inline)) void mm_q8g(const asterism_qmat *m, const asterism_act *acts, int nt, float *Y, int ldy, int r0, int r1) {
    const int ng = m->ngroups;
    for (int t0 = 0; t0 < nt; t0 += 8) {
        const int tn = nt - t0 < 8 ? nt - t0 : 8;
        for (int r = r0; r < r1; r++) {
            const uint8_t *q0 = m->q + (size_t)r * ng * 64;
            const uint16_t *d0 = m->d + (size_t)r * ng;
            const bool pf = r + 1 < r1;  // the next row, as in mv_q8g
            __m256 acc[8];
            float b[8] = {0};
            for (int t = 0; t < 8; t++) acc[t] = _mm256_setzero_ps();
            for (int g = 0; g < ng; g++) {
                if (pf) {
                    _mm_prefetch((const char *)(q0 + (size_t)ng * 64 + g * 64), _MM_HINT_T0);
                    if (!(g & 31)) _mm_prefetch((const char *)(d0 + ng + g), _MM_HINT_T0);
                }
                const __m256i u0 = _mm256_loadu_si256((const __m256i *)(q0 + g * 64));
                const __m256i u1 = _mm256_loadu_si256((const __m256i *)(q0 + g * 64 + 32));
                const float dd = _cvtsh_ss(d0[g]);
                for (int t = 0; t < tn; t++) {
                    const asterism_act *a = &acts[t0 + t];
                    const __m256i x0 = _mm256_load_si256((const __m256i *)(a->q + g * 64));
                    const __m256i x1 = _mm256_load_si256((const __m256i *)(a->q + g * 64 + 32));
                    const __m256i i0 = dot_u8s8(dot_u8s8(_mm256_setzero_si256(), u0, x0), u1, x1);
                    acc[t] = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i0), _mm256_set1_ps(dd * a->s[g]), acc[t]);
                    b[t] = fmaf(dd, a->bsum[g], b[t]);
                }
            }
            for (int t = 0; t < tn; t++) Y[(size_t)(t0 + t) * ldy + r] = hsum8(acc[t]) - 128.0f * b[t];
        }
    }
}
#endif
