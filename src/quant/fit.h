// Fit codebook levels and pack the indices for one weight group.
#ifndef ASTERISM_QUANT_FIT_H
#define ASTERISM_QUANT_FIT_H

// Lloyd-Max optimal levels for a unit Gaussian (normalized so max = 1)
static void gaussian_levels(int bits, float *L) {
    static const float g2[] = {-1.5104f, -0.4528f, 0.4528f, 1.5104f};
    static const float g3[] = {-2.1520f, -1.3439f, -0.7560f, -0.2451f, 0.2451f, 0.7560f, 1.3439f, 2.1520f};
    static const float g4[] = {-2.7326f, -2.0690f, -1.6181f, -1.2562f, -0.9423f, -0.6568f, -0.3880f, -0.1284f,
                               0.1284f,  0.3880f,  0.6568f,  0.9423f,  1.2562f,  1.6181f,  2.0690f,  2.7326f};
    const float *src = bits == 2 ? g2 : bits == 3 ? g3 : g4;
    int n = 1 << bits;
    for (int i = 0; i < n; i++) L[i] = src[i] / src[n - 1];
}

// Vectorized nearest-level assignment for <=16 sorted levels: index = number of midpoints below v.
typedef struct {
    int nl;
    float lmax;
    __m256 T[15];          // midpoints
    __m256 lo, hi;         // levels 0..7 and 8..15 for permutevar gathers
} lvlset;

static void lvlset_init(lvlset *ls, const float *L, int nl) {
    ls->nl = nl;
    ls->lmax = 0;
    float lo[8] = {0}, hi[8] = {0};
    for (int k = 0; k < nl; k++) {
        ls->lmax = fmaxf(ls->lmax, fabsf(L[k]));
        if (k < 8) lo[k] = L[k]; else hi[k - 8] = L[k];
    }
    for (int k = 0; k + 1 < nl; k++) ls->T[k] = _mm256_set1_ps(0.5f * (L[k] + L[k + 1]));
    ls->lo = _mm256_loadu_ps(lo);
    ls->hi = _mm256_loadu_ps(hi);
}

static inline __m256i lvl_assign(const lvlset *ls, __m256 v) {
    __m256i c = _mm256_setzero_si256();
    for (int k = 0; k + 1 < ls->nl; k++) c = _mm256_sub_epi32(c, _mm256_castps_si256(_mm256_cmp_ps(v, ls->T[k], _CMP_GT_OQ)));
    return c;
}

static inline __m256 lvl_value(const lvlset *ls, __m256i idx) {
    __m256 a = _mm256_permutevar8x32_ps(ls->lo, idx);
    if (ls->nl <= 8) return a;
    __m256 b = _mm256_permutevar8x32_ps(ls->hi, _mm256_sub_epi32(idx, _mm256_set1_epi32(8)));
    __m256 sel = _mm256_castsi256_ps(_mm256_cmpgt_epi32(idx, _mm256_set1_epi32(7)));
    return _mm256_blendv_ps(a, b, sel);
}

static inline float hsum8f(__m256 v) {
    __m128 lo = _mm256_castps256_ps128(v), hi = _mm256_extractf128_ps(v, 1);
    lo = _mm_add_ps(lo, hi);
    lo = _mm_add_ps(lo, _mm_movehl_ps(lo, lo));
    lo = _mm_add_ss(lo, _mm_movehdup_ps(lo));
    return _mm_cvtss_f32(lo);
}

// Fit scale and indices of one 64-weight group against levels (weighted MSE). Returns weighted error.
static float fit_group(const float *x, const float *w, const lvlset *ls, float *d_out, uint8_t *idx) {
    const __m256 absmask = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
    __m256 X[8], Wt[8];
    __m256 mx = _mm256_setzero_ps();
    for (int j = 0; j < 8; j++) {
        X[j] = _mm256_loadu_ps(x + 8 * j);
        Wt[j] = _mm256_loadu_ps(w + 8 * j);
        mx = _mm256_max_ps(mx, _mm256_and_ps(X[j], absmask));
    }
    float m8[8];
    _mm256_storeu_ps(m8, mx);
    float amax = 0;
    for (int k = 0; k < 8; k++) amax = fmaxf(amax, m8[k]);
    if (amax == 0 || ls->lmax == 0) {
        *d_out = 0;
        __m256i z = lvl_assign(ls, _mm256_setzero_ps());
        int32_t t[8];
        _mm256_storeu_si256((__m256i *)t, z);
        memset(idx, t[0], ASTERISM_GROUP);
        return 0;
    }
    static const float cand[] = {0.82f, 0.88f, 0.94f, 1.0f, 1.06f};
    float best_err = FLT_MAX, best_d = amax / ls->lmax;
    __m256i best_i[8];
    for (size_t c = 0; c < sizeof(cand) / sizeof(cand[0]); c++) {
        float d = amax / ls->lmax * cand[c];
        __m256 inv = _mm256_set1_ps(1.0f / d);
        __m256 num = _mm256_setzero_ps(), den = _mm256_setzero_ps();
        for (int j = 0; j < 8; j++) {
            __m256 lv = lvl_value(ls, lvl_assign(ls, _mm256_mul_ps(X[j], inv)));
            __m256 wl = _mm256_mul_ps(Wt[j], lv);
            num = _mm256_fmadd_ps(wl, X[j], num);
            den = _mm256_fmadd_ps(wl, lv, den);
        }
        float dn = hsum8f(den);
        if (dn > 0) d = hsum8f(num) / dn;
        if (!(d > 0)) continue;
        inv = _mm256_set1_ps(1.0f / d);
        __m256 vd = _mm256_set1_ps(d), err = _mm256_setzero_ps();
        __m256i I[8];
        for (int j = 0; j < 8; j++) {
            I[j] = lvl_assign(ls, _mm256_mul_ps(X[j], inv));
            __m256 e = _mm256_fnmadd_ps(vd, lvl_value(ls, I[j]), X[j]);
            err = _mm256_fmadd_ps(_mm256_mul_ps(e, e), Wt[j], err);
        }
        float er = hsum8f(err);
        if (er < best_err) {
            best_err = er;
            best_d = d;
            for (int j = 0; j < 8; j++) best_i[j] = I[j];
        }
    }
    if (best_err == FLT_MAX) {  // degenerate group: fall back to the amax scale
        __m256 inv = _mm256_set1_ps(1.0f / best_d);
        best_err = 0;
        for (int j = 0; j < 8; j++) best_i[j] = lvl_assign(ls, _mm256_mul_ps(X[j], inv));
    }
    for (int j = 0; j < 8; j++) {
        int32_t t[8];
        _mm256_storeu_si256((__m256i *)t, best_i[j]);
        for (int k = 0; k < 8; k++) idx[8 * j + k] = (uint8_t)t[k];
    }
    *d_out = best_d;
    return best_err;
}

static void pack_group(int type, const uint8_t *idx, uint8_t *dst) {
    switch (type) {
    case ASTERISM_T_Q4L:
        for (int i = 0; i < 32; i++) dst[i] = (uint8_t)(idx[i] | (idx[i + 32] << 4));
        break;
    case ASTERISM_T_Q2L:
        for (int i = 0; i < 16; i++)
            dst[i] = (uint8_t)(idx[i] | (idx[i + 16] << 2) | (idx[i + 32] << 4) | (idx[i + 48] << 6));
        break;
    case ASTERISM_T_Q3L: {
        for (int i = 0; i < 16; i++)
            dst[i] = (uint8_t)((idx[i] & 3) | ((idx[i + 16] & 3) << 2) | ((idx[i + 32] & 3) << 4) | ((idx[i + 48] & 3) << 6));
        // high bit plane: byte (i % 8), bit (i / 8) -> decodes with one SRLV per 32 weights
        uint8_t hb[8] = {0};
        for (int i = 0; i < 64; i++) hb[i % 8] |= (uint8_t)(((idx[i] >> 2) & 1) << (i / 8));
        memcpy(dst + 16, hb, 8);
        break;
    }
    case ASTERISM_T_Q8G:
        for (int i = 0; i < 64; i++) dst[i] = idx[i];
        break;
    case ASTERISM_T_Q3P: {
        // coarse plane = idx >> 1 in the Q2 layout; fine bit = idx & 1 in the high-bit layout (written by caller)
        for (int i = 0; i < 16; i++)
            dst[i] = (uint8_t)((idx[i] >> 1) | ((idx[i + 16] >> 1) << 2) | ((idx[i + 32] >> 1) << 4) | ((idx[i + 48] >> 1) << 6));
        break;
    }
    }
}

static void pack_fine(const uint8_t *idx, uint8_t *dst) {
    uint8_t hb[8] = {0};
    for (int i = 0; i < 64; i++) hb[i % 8] |= (uint8_t)((idx[i] & 1) << (i / 8));
    memcpy(dst, hb, 8);
}

#endif
