// ISA-specific dot products and unpacking primitives for quantized rows.
#ifndef ASTERISM_QUANT_DOT_H
#define ASTERISM_QUANT_DOT_H

#if defined(__AVXVNNI__) || defined(__AVX512VNNI__) || defined(QUANT_VNNI)
#define HAVE_VNNI 1
static inline __m256i dot_u8s8(__m256i acc, __m256i u, __m256i s) {
#if defined(__AVX512VNNI__) && defined(__AVX512VL__)
    return _mm256_dpbusd_epi32(acc, u, s);
#else
    return _mm256_dpbusd_avx_epi32(acc, u, s);
#endif
}
#else
#define HAVE_VNNI 0
static inline __m256i dot_u8s8(__m256i acc, __m256i u, __m256i s) {
    // u <= 127 for LUT types so maddubs pairs never saturate; Q8G (u up to 255) uses the split path
    __m256i p = _mm256_maddubs_epi16(u, s);
    return _mm256_add_epi32(acc, _mm256_madd_epi16(p, _mm256_set1_epi16(1)));
}
#endif

// decode one 64-weight group into two vectors of biased u8 values (weights 0..31, 32..63)
static inline void decode_q4(const uint8_t *q, __m256i lut, __m256i *w0, __m256i *w1) {
    const __m256i m4 = _mm256_set1_epi8(0x0F);
    __m256i v = _mm256_loadu_si256((const __m256i *)q);
    *w0 = _mm256_shuffle_epi8(lut, _mm256_and_si256(v, m4));
    *w1 = _mm256_shuffle_epi8(lut, _mm256_and_si256(_mm256_srli_epi16(v, 4), m4));
}

static inline void decode_q2(const uint8_t *q, __m256i lut, __m256i *w0, __m256i *w1) {
    const __m256i m2 = _mm256_set1_epi8(0x03);
    __m256i v = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)q));
    __m256i a = _mm256_srlv_epi64(v, _mm256_set_epi64x(2, 2, 0, 0));
    __m256i b = _mm256_srlv_epi64(v, _mm256_set_epi64x(6, 6, 4, 4));
    *w0 = _mm256_shuffle_epi8(lut, _mm256_and_si256(a, m2));
    *w1 = _mm256_shuffle_epi8(lut, _mm256_and_si256(b, m2));
}

static inline void decode_q3(const uint8_t *q, __m256i lut, __m256i *w0, __m256i *w1) {
    const __m256i m2 = _mm256_set1_epi8(0x03), m1 = _mm256_set1_epi8(0x01);
    __m256i v = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)q));
    __m256i a = _mm256_and_si256(_mm256_srlv_epi64(v, _mm256_set_epi64x(2, 2, 0, 0)), m2);
    __m256i b = _mm256_and_si256(_mm256_srlv_epi64(v, _mm256_set_epi64x(6, 6, 4, 4)), m2);
    long long hb;
    memcpy(&hb, q + 16, 8);
    __m256i h = _mm256_set1_epi64x(hb);
    __m256i ha = _mm256_slli_epi16(_mm256_and_si256(_mm256_srlv_epi64(h, _mm256_set_epi64x(3, 2, 1, 0)), m1), 2);
    __m256i hc = _mm256_slli_epi16(_mm256_and_si256(_mm256_srlv_epi64(h, _mm256_set_epi64x(7, 6, 5, 4)), m1), 2);
    *w0 = _mm256_shuffle_epi8(lut, _mm256_or_si256(a, ha));
    *w1 = _mm256_shuffle_epi8(lut, _mm256_or_si256(b, hc));
}

// Matvec for LUT types, two rows at a time. Scales are handled 8 groups at a time in vector
// registers (fp16->fp32 conversion, activation scale and bias correction amortized), so the
// per-group work is only: decode, 2x VPDPBUSD, convert, permute-broadcast scale, FMA.
static inline void decode_q3p(const uint8_t *q, const uint8_t *f, __m256i lut, __m256i *w0, __m256i *w1) {
    const __m256i m2 = _mm256_set1_epi8(0x03), m1 = _mm256_set1_epi8(0x01);
    __m256i v = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)q));
    __m256i a = _mm256_and_si256(_mm256_srlv_epi64(v, _mm256_set_epi64x(2, 2, 0, 0)), m2);
    __m256i b = _mm256_and_si256(_mm256_srlv_epi64(v, _mm256_set_epi64x(6, 6, 4, 4)), m2);
    long long hb;
    memcpy(&hb, f, 8);
    __m256i h = _mm256_set1_epi64x(hb);
    __m256i fa = _mm256_and_si256(_mm256_srlv_epi64(h, _mm256_set_epi64x(3, 2, 1, 0)), m1);
    __m256i fb = _mm256_and_si256(_mm256_srlv_epi64(h, _mm256_set_epi64x(7, 6, 5, 4)), m1);
    *w0 = _mm256_shuffle_epi8(lut, _mm256_or_si256(_mm256_add_epi8(a, a), fa));
    *w1 = _mm256_shuffle_epi8(lut, _mm256_or_si256(_mm256_add_epi8(b, b), fb));
}

// uniform decoder signature: (indices, fine plane, lut, out0, out1)
#define DEC_Q4(q, f, lut, a, b) decode_q4(q, lut, a, b)
#define DEC_Q2(q, f, lut, a, b) decode_q2(q, lut, a, b)
#define DEC_Q3(q, f, lut, a, b) decode_q3(q, lut, a, b)
#define DEC_Q3P(q, f, lut, a, b) decode_q3p(q, f, lut, a, b)

#endif
