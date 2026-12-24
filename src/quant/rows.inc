// Choose row kernels by format and batch size.
void asterism_matvec_rows(const asterism_qmat *m, const asterism_act *a, float *y, int r0, int r1) {
    switch (m->type) {
    case ASTERISM_T_Q4N: mv_q4n(m, a, y, r0, r1); break;
    case ASTERISM_T_Q4L: mv_q4l(m, a, y, r0, r1); break;
    case ASTERISM_T_Q2L: mv_q2l(m, a, y, r0, r1); break;
    case ASTERISM_T_Q3L: mv_q3l(m, a, y, r0, r1); break;
    case ASTERISM_T_Q3P: if (m->coarse) mv_q3p_coarse(m, a, y, r0, r1); else mv_q3p(m, a, y, r0, r1); break;
    case ASTERISM_T_Q8G: mv_q8g(m, a, y, r0, r1); break;
    default: asterism_die("matvec: unsupported type %d", m->type);
    }
}

/* multi-token: decode a group once, reuse for up to 8 activations at a time */
#define DEFINE_MM_LUT(NAME, DECODE, GB, LUTOFF)                                                                   \
    static void NAME(const asterism_qmat *m, const asterism_act *acts, int nt, float *Y, int ldy, int r0, int r1) { \
        const __m256i lut = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)(m->lut + LUTOFF)));         \
        const int ng = m->ngroups;                                                                        \
        for (int t0 = 0; t0 < nt; t0 += 8) {                                                              \
            const int tn = nt - t0 < 8 ? nt - t0 : 8;                                                     \
            for (int r = r0; r < r1; r++) {                                                               \
                const uint8_t *q0 = m->q + (size_t)r * ng * GB;                                           \
                const uint8_t *f0 = m->f ? m->f + (size_t)r * ng * 8 : NULL; (void)f0;                 \
                const uint16_t *d0 = m->d + (size_t)r * ng;                                               \
                const bool pf = r + 1 < r1; /* the next row, ahead of the hardware prefetcher */          \
                __m256 acc[8];                                                                            \
                const int ng8 = ng & ~7;                                                                  \
                for (int t = 0; t < 8; t++) acc[t] = _mm256_setzero_ps();                                 \
                for (int g = 0; g < ng; g++) {                                                            \
                    if (pf) { /* each line of the next row once, by the group that starts in its first GB bytes */ \
                        if (((g * GB) & 63) < GB) _mm_prefetch((const char *)(q0 + (size_t)(ng + g) * GB), _MM_HINT_T0); \
                        if (f0 && !(g & 7)) _mm_prefetch((const char *)(f0 + (size_t)(ng + g) * 8), _MM_HINT_T0); \
                        if (!(g & 31)) _mm_prefetch((const char *)(d0 + ng + g), _MM_HINT_T0);            \
                    }                                                                                     \
                    __m256i u0, u1;                                                                       \
                    DECODE(q0 + (size_t)g * GB, f0 + (size_t)g * 8, lut, &u0, &u1);                                           \
                    const float dd = _cvtsh_ss(d0[g]);                                                    \
                    for (int t = 0; t < tn; t++) {                                                        \
                        const asterism_act *a = &acts[t0 + t];                                                 \
                        const __m256i x0 = _mm256_load_si256((const __m256i *)(a->q + g * 64));           \
                        const __m256i x1 = _mm256_load_si256((const __m256i *)(a->q + g * 64 + 32));      \
                        __m256i i0 = dot_u8s8(dot_u8s8(_mm256_setzero_si256(), u0, x0), u1, x1);          \
                        acc[t] = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i0), _mm256_set1_ps(dd * a->s[g]), acc[t]); \
                    }                                                                                     \
                }                                                                                         \
                /* Match the eight bias lanes of the single-token kernel, in the same FMA order. */       \
                for (int t = 0; t < tn; t++) {                                                            \
                    const float *bs = acts[t0 + t].bsum;                                                  \
                    __m256 bias = _mm256_setzero_ps();                                                    \
                    for (int g = 0; g < ng8; g += 8) {                                                    \
                        __m256 dd = _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(d0 + g)));         \
                        bias = _mm256_fmadd_ps(dd, _mm256_loadu_ps(bs + g), bias);                        \
                    }                                                                                     \
                    float b = hsum8(bias);                                                                \
                    for (int g = ng8; g < ng; g++) b = fmaf(_cvtsh_ss(d0[g]), bs[g], b);                  \
                    Y[(size_t)(t0 + t) * ldy + r] = hsum8(acc[t]) - (float)ASTERISM_LUT_BIAS * b;              \
                }                                                                                         \
            }                                                                                             \
        }                                                                                                 \
    }

DEFINE_MM_LUT(mm_q4l, DEC_Q4, 32, 0)
DEFINE_MM_LUT(mm_q2l, DEC_Q2, 16, 0)
DEFINE_MM_LUT(mm_q3l, DEC_Q3, 24, 0)
DEFINE_MM_LUT(mm_q3p, DEC_Q3P, 16, 0)
DEFINE_MM_LUT(mm_q3p_coarse, DEC_Q2, 16, 8)

void asterism_matmul_rows(const asterism_qmat *m, const asterism_act *acts, int nt, float *Y, int ldy, int r0, int r1) {
    switch (m->type) {
    case ASTERISM_T_Q4L: mm_q4l(m, acts, nt, Y, ldy, r0, r1); return;
    case ASTERISM_T_Q2L: mm_q2l(m, acts, nt, Y, ldy, r0, r1); return;
    case ASTERISM_T_Q3L: mm_q3l(m, acts, nt, Y, ldy, r0, r1); return;
    case ASTERISM_T_Q3P: if (m->coarse) mm_q3p_coarse(m, acts, nt, Y, ldy, r0, r1); else mm_q3p(m, acts, nt, Y, ldy, r0, r1); return;
    case ASTERISM_T_Q4N: mm_q4n(m, acts, nt, Y, ldy, r0, r1); return;
#if HAVE_VNNI
    case ASTERISM_T_Q8G:
        // Keep the accumulators in registers for common verification batches.
        if (nt == 2) mm_q8g(m, acts, 2, Y, ldy, r0, r1);
        else if (nt == 3) mm_q8g(m, acts, 3, Y, ldy, r0, r1);
        else if (nt == 4) mm_q8g(m, acts, 4, Y, ldy, r0, r1);
        else mm_q8g(m, acts, nt, Y, ldy, r0, r1);
        return;
#endif
    default:
        for (int t = 0; t < nt; t++) {
            float *yt = Y + (size_t)t * ldy;
            asterism_matvec_rows(m, &acts[t], yt, r0, r1);
        }
    }
}
