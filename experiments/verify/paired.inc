// Specialize verify for two/three rows, leaving the order of every FP
// accumulation intact.
#if !HAVE_VNNI
#error "This CPU experiment needs AVX-VNNI"
#endif
extern int flags;
static inline __attribute__((always_inline)) void
short_batch(const asterism_qmat *m, const asterism_act *a, int nt, float *y,
            int stride, int lo, int hi, bool lut4) {
  const int ng = m->ngroups;
  const __m256i lut = lut4 ? _mm256_broadcastsi128_si256(
                                 _mm_loadu_si128((const __m128i *)m->lut))
                           : _mm256_setzero_si256();
  for (int r = lo; r < hi; r++) {
    const uint8_t *q = m->q + (size_t)r * ng * (lut4 ? 32 : 64);
    const uint16_t *d = m->d + (size_t)r * ng;
    __m256 acc[3], lanes[3];
    float corr[3] = {0};
    for (int t = 0; t < nt; t++)
      acc[t] = lanes[t] = _mm256_setzero_ps();
    for (int g = 0; g < ng; g++) {
      if (r + 1 < hi) {
        if (!lut4 || !(g & 1))
          _mm_prefetch((const char *)(q + (ng + g) * (lut4 ? 32 : 64)),
                       _MM_HINT_T0);
        if (!(g & 31))
          _mm_prefetch((const char *)(d + ng + g), _MM_HINT_T0);
      }
      __m256i w0, w1;
      if (lut4) {
        if (!(g & 7) && g + 8 <= ng) {
          // Exactly the same eight group lanes as bl[t][g & 7] in mm_q4l.
          __m256 scale =
              _mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)(d + g)));
          for (int t = 0; t < nt; t++)
            lanes[t] = _mm256_fmadd_ps(scale, _mm256_loadu_ps(a[t].bsum + g),
                                       lanes[t]);
        }
        decode_q4(q + g * 32, lut, &w0, &w1);
      } else {
        w0 = _mm256_loadu_si256((const __m256i *)(q + g * 64));
        w1 = _mm256_loadu_si256((const __m256i *)(q + g * 64 + 32));
      }
      float dd = _cvtsh_ss(d[g]);
      for (int t = 0; t < nt; t++) {
        const __m256i *xx = (const __m256i *)(a[t].q + g * 64);
        __m256i pair = dot_u8s8(
            dot_u8s8(_mm256_setzero_si256(), w0, _mm256_load_si256(xx)), w1,
            _mm256_load_si256(xx + 1));
        acc[t] = _mm256_fmadd_ps(_mm256_cvtepi32_ps(pair),
                                 _mm256_set1_ps(dd * a[t].s[g]), acc[t]);
        if (!lut4)
          corr[t] = fmaf(dd, a[t].bsum[g], corr[t]);
      }
    }
    for (int t = 0; t < nt; t++) {
      float b = corr[t];
      if (lut4) {
        b = hsum8(lanes[t]);
        for (int g = ng & ~7; g < ng; g++)
          b = fmaf(_cvtsh_ss(d[g]), a[t].bsum[g], b);
      }
      y[t * stride + r] =
          hsum8(acc[t]) - (lut4 ? (float)ASTERISM_LUT_BIAS : 128.f) * b;
    }
  }
}
static __attribute__((noinline)) void
pairs_dispatch(const asterism_qmat *m, const asterism_act *a, int nt, float *y,
               int stride, int lo, int hi) {
  if (m->type == ASTERISM_T_Q4L) {
    if (nt == 2)
      short_batch(m, a, 2, y, stride, lo, hi, true);
    else
      short_batch(m, a, 3, y, stride, lo, hi, true);
  } else {
    if (nt == 2)
      short_batch(m, a, 2, y, stride, lo, hi, false);
    else
      short_batch(m, a, 3, y, stride, lo, hi, false);
  }
}
