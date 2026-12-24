// Decode each 16-row tile once. The 16 x 6 microkernel keeps twelve
// accumulators in registers while stepping through the packed groups.
// Decode rows [r, r+16) into packed u8 [K/4][16][4] (+128 offset) with scales [nkb][16].
// 16x16 transpose of 32-bit elements: src rows of 64 bytes (16 dwords) -> dst[j] = column j (64 bytes)
static inline void tr8x8_epi32(__m256i r[8]) {
    __m256i t[8], u[8];
    for (int k = 0; k < 4; k++) {
        t[2 * k] = _mm256_unpacklo_epi32(r[2 * k], r[2 * k + 1]);
        t[2 * k + 1] = _mm256_unpackhi_epi32(r[2 * k], r[2 * k + 1]);
    }
    for (int k = 0; k < 2; k++) {
        u[4 * k + 0] = _mm256_unpacklo_epi64(t[4 * k + 0], t[4 * k + 2]);
        u[4 * k + 1] = _mm256_unpackhi_epi64(t[4 * k + 0], t[4 * k + 2]);
        u[4 * k + 2] = _mm256_unpacklo_epi64(t[4 * k + 1], t[4 * k + 3]);
        u[4 * k + 3] = _mm256_unpackhi_epi64(t[4 * k + 1], t[4 * k + 3]);
    }
    for (int k = 0; k < 4; k++) {
        r[k] = _mm256_permute2x128_si256(u[k], u[k + 4], 0x20);
        r[k + 4] = _mm256_permute2x128_si256(u[k], u[k + 4], 0x31);
    }
}

static void tr16x16_epi32(const uint8_t *src, uint8_t *dst) {
    for (int bi = 0; bi < 2; bi++)          // source row block (rows 8*bi..)
        for (int bj = 0; bj < 2; bj++) {    // source dword block (dwords 8*bj..)
            __m256i r[8];
            for (int k = 0; k < 8; k++) r[k] = _mm256_load_si256((const __m256i *)(src + (8 * bi + k) * 64 + 32 * bj));
            tr8x8_epi32(r);
            for (int k = 0; k < 8; k++) _mm256_store_si256((__m256i *)(dst + (8 * bj + k) * 64 + 32 * bi), r[k]);
        }
}

// Decode rows [r, r+16) into packed u8 [K/4][16][4] (+128 offset) with scales [nkb][16].
//
// The requantization from (learned level, fp16 group scale) to (int8, per-256-block scale) is folded into a
// per-group 16-entry table: lut_g[i] = round((lut[i] - bias) * d_g / s_block) + 128, built with one PMULHRSW on
// the int16 levels. The PSHUFB decode then yields final u8 values directly; 16 rows x 64 columns are staged and
// transposed (16x16 dwords) into the VNNI layout. The block scale assumes the table's largest |level| is reached
// by the block's largest group scale (true for Lloyd-Max tables, whose outer levels every group uses).
// Q4N tile: every 16-weight block has its own e4m3 scale, so a group needs four folded tables. Two of them fill
// the two 128-bit lanes of one PSHUFB table: the low nibbles of a group are weights 0..31 (blocks 0, 1) and the
// high nibbles weights 32..63 (blocks 2, 3).
static void gemm_decode_tile_q4n(const asterism_qmat *m, int r, int nrows, uint8_t *pk, float *ws, float *rowbuf) {
    const int K = m->cols, ng = m->ngroups, nkb = (K + ASTERISM_KB - 1) / ASTERISM_KB, spb = ASTERISM_KB / 16;
    uint8_t *stage = (uint8_t *)(((uintptr_t)rowbuf + 63) & ~(uintptr_t)63);
    int16_t *F = (int16_t *)(stage + GT_ROWS * 64);  // [16][ng*4]
    int16_t lv[16];
    int maxlev = 1;
    for (int c = 0; c < 16; c++) {
        lv[c] = (int16_t)(((int)m->lut[c] - ASTERISM_LUT_BIAS) * 64);
        if (abs((int)m->lut[c] - ASTERISM_LUT_BIAS) > maxlev) maxlev = abs((int)m->lut[c] - ASTERISM_LUT_BIAS);
    }
    const __m256i lev16 = _mm256_loadu_si256((const __m256i *)lv);
    const int nsb = ng * 4;
    for (int i = 0; i < GT_ROWS; i++) {
        if (i >= nrows) {
            for (int b = 0; b < nkb; b++) ws[b * GT_ROWS + i] = 0;
            for (int k = 0; k < nsb; k++) F[i * nsb + k] = 0;
            continue;
        }
        const uint8_t *s = m->s8 + (size_t)(r + i) * nsb;
        for (int b = 0; b < nkb; b++) {
            const int k0 = b * spb, k1 = k0 + spb < nsb ? k0 + spb : nsb;
            float smax = 0;
            for (int k = k0; k < k1; k++) smax = fmaxf(smax, asterism_e4m3_to_f32(s[k]));
            const float sc = smax * (float)maxlev / 127.0f;
            ws[b * GT_ROWS + i] = sc * m->gscale;
            const float inv = sc > 0 ? 512.0f / sc : 0;
            for (int k = k0; k < k1; k++) F[i * nsb + k] = (int16_t)lrintf(asterism_e4m3_to_f32(s[k]) * inv);
        }
    }
    const __m256i c128 = _mm256_set1_epi16(128), m4 = _mm256_set1_epi8(0x0F);
    for (int g = 0; g < ng; g++) {
        for (int i = 0; i < GT_ROWS; i++) {
            __m256i u0, u1;
            if (i >= nrows) u0 = u1 = _mm256_set1_epi8((char)0x80);
            else {
                const int16_t *f = F + i * nsb + g * 4;
                const __m256i t0 = _mm256_add_epi16(_mm256_mulhrs_epi16(lev16, _mm256_set1_epi16(f[0])), c128);
                const __m256i t1 = _mm256_add_epi16(_mm256_mulhrs_epi16(lev16, _mm256_set1_epi16(f[1])), c128);
                const __m256i t2 = _mm256_add_epi16(_mm256_mulhrs_epi16(lev16, _mm256_set1_epi16(f[2])), c128);
                const __m256i t3 = _mm256_add_epi16(_mm256_mulhrs_epi16(lev16, _mm256_set1_epi16(f[3])), c128);
                const __m256i l01 = _mm256_permute4x64_epi64(_mm256_packus_epi16(t0, t1), 0xD8);
                const __m256i l23 = _mm256_permute4x64_epi64(_mm256_packus_epi16(t2, t3), 0xD8);
                const __m256i v = _mm256_loadu_si256((const __m256i *)(m->q + ((size_t)(r + i) * ng + g) * 32));
                u0 = _mm256_shuffle_epi8(l01, _mm256_and_si256(v, m4));
                u1 = _mm256_shuffle_epi8(l23, _mm256_and_si256(_mm256_srli_epi16(v, 4), m4));
            }
            _mm256_store_si256((__m256i *)(stage + i * 64), u0);
            _mm256_store_si256((__m256i *)(stage + i * 64 + 32), u1);
        }
        tr16x16_epi32(stage, pk + (size_t)g * 16 * GT_ROWS * 4);
    }
}

static void gemm_decode_tile(const asterism_qmat *m, int r, int nrows, uint8_t *pk, float *ws, float *rowbuf) {
    if (m->type == ASTERISM_T_Q4N) { gemm_decode_tile_q4n(m, r, nrows, pk, ws, rowbuf); return; }
    const int K = m->cols, ng = m->ngroups, nkb = (K + ASTERISM_KB - 1) / ASTERISM_KB, gpb = ASTERISM_KB / ASTERISM_GROUP;
    const bool q8 = m->type == ASTERISM_T_Q8G;
    const int bias = q8 ? 128 : ASTERISM_LUT_BIAS;
    const int lutoff = m->type == ASTERISM_T_Q3P && m->coarse ? 8 : 0;
    const int nlev = q8 ? 0 : m->type == ASTERISM_T_Q4L ? 16 : (m->type == ASTERISM_T_Q2L || lutoff) ? 4 : 8;
    // scratch: staging tile (16 x 64 B) + per-(row, group) int16 factors
    uint8_t *stage = (uint8_t *)(((uintptr_t)rowbuf + 63) & ~(uintptr_t)63);
    int16_t *F = (int16_t *)(stage + GT_ROWS * 64);
    int maxlev = 127;
    __m256i lo16 = _mm256_setzero_si256(), hi16 = lo16;
    if (!q8) {
        int16_t lv[16] = {0};
        maxlev = 1;
        for (int i = 0; i < nlev; i++) {
            lv[i] = (int16_t)((int)m->lut[lutoff + i] - bias);
            if (abs(lv[i]) > maxlev) maxlev = abs(lv[i]);
        }
        int16_t a[16], b[16];
        for (int i = 0; i < 8; i++) { a[i] = a[i + 8] = (int16_t)(lv[i] * 64); b[i] = b[i + 8] = (int16_t)(lv[8 + i] * 64); }
        lo16 = _mm256_loadu_si256((const __m256i *)a);
        hi16 = _mm256_loadu_si256((const __m256i *)b);
    }
    // block scales and per-group factors F = round(512 * d_g / s_block)
    for (int i = 0; i < GT_ROWS; i++) {
        if (i >= nrows) {
            for (int b = 0; b < nkb; b++) ws[b * GT_ROWS + i] = 0;
            for (int g = 0; g < ng; g++) F[i * ng + g] = 0;
            continue;
        }
        const uint16_t *d = m->d + (size_t)(r + i) * ng;
        for (int b = 0; b < nkb; b++) {
            const int g0 = b * gpb, g1 = g0 + gpb < ng ? g0 + gpb : ng;
            // Convert each half once for a full block. Keep the scalar tail
            // for widths that end partway through a block.
            if (g1 - g0 == 4) {
                __m128 v = _mm_cvtph_ps(_mm_loadl_epi64((const __m128i *)(d + g0)));
                float sc = absmax4(v) * (float)maxlev / 127.0f;
                ws[b * GT_ROWS + i] = sc;
                __m128i factors = _mm_cvtps_epi32(_mm_mul_ps(v, _mm_set1_ps(sc > 0 ? 512.0f / sc : 0)));
                _mm_storel_epi64((__m128i *)(F + i * ng + g0), _mm_packs_epi32(factors, factors));
                continue;
            }
            float dmax = 0;
            for (int g = g0; g < g1; g++) dmax = fmaxf(dmax, fabsf(asterism_f16_to_f32(d[g])));
            const float sc = dmax * (float)maxlev / 127.0f;
            ws[b * GT_ROWS + i] = sc;
            const float inv = sc > 0 ? 512.0f / sc : 0;
            for (int g = g0; g < g1; g++) F[i * ng + g] = (int16_t)lrintf(asterism_f16_to_f32(d[g]) * inv);
        }
    }
    const __m256i c128 = _mm256_set1_epi16(128);
    for (int g = 0; g < ng; g++) {
        for (int i = 0; i < GT_ROWS; i++) {
            __m256i u0, u1;
            if (i >= nrows) {
                u0 = u1 = _mm256_set1_epi8((char)0x80);
            } else if (q8) {
                const uint8_t *q = m->q + ((size_t)(r + i) * ng + g) * 64;
                const __m256i f = _mm256_set1_epi16(F[i * ng + g]);
                __m256i v[4];
                for (int h = 0; h < 4; h++) {
                    __m256i w = _mm256_cvtepu8_epi16(_mm_loadu_si128((const __m128i *)(q + 16 * h)));
                    w = _mm256_slli_epi16(_mm256_sub_epi16(w, c128), 6);
                    v[h] = _mm256_add_epi16(_mm256_mulhrs_epi16(w, f), c128);
                }
                u0 = _mm256_permute4x64_epi64(_mm256_packus_epi16(v[0], v[1]), 0xD8);
                u1 = _mm256_permute4x64_epi64(_mm256_packus_epi16(v[2], v[3]), 0xD8);
            } else {
                const size_t gi = (size_t)(r + i) * ng + g;
                const __m256i f = _mm256_set1_epi16(F[i * ng + g]);
                const __m256i l = _mm256_add_epi16(_mm256_mulhrs_epi16(lo16, f), c128);
                const __m256i h = nlev > 8 ? _mm256_add_epi16(_mm256_mulhrs_epi16(hi16, f), c128) : l;
                const __m256i lut = _mm256_packus_epi16(l, h);  // per lane: entries 0..7 | 8..15
                const uint8_t *q = m->q + gi * m->qbytes;
                switch (m->type) {
                case ASTERISM_T_Q4L: decode_q4(q, lut, &u0, &u1); break;
                case ASTERISM_T_Q3L: decode_q3(q, lut, &u0, &u1); break;
                case ASTERISM_T_Q2L: decode_q2(q, lut, &u0, &u1); break;
                default:
                    if (m->coarse) decode_q2(q, lut, &u0, &u1);
                    else decode_q3p(q, m->f + gi * 8, lut, &u0, &u1);
                    break;
                }
            }
            _mm256_store_si256((__m256i *)(stage + i * 64), u0);
            _mm256_store_si256((__m256i *)(stage + i * 64 + 32), u1);
        }
        tr16x16_epi32(stage, pk + (size_t)g * 16 * GT_ROWS * 4);
    }
}

void asterism_gemm_rows(const asterism_qmat *m, const asterism_xq *x, float *Y, int ldy, int r0, int r1, uint8_t *tilebuf) {
    const int K = m->cols, nkb = x->nkb;
    uint8_t *pk = tilebuf;
    float *ws = (float *)(tilebuf + (size_t)GT_ROWS * K);
    float *rowbuf = (float *)(((uintptr_t)(ws + (size_t)GT_ROWS * nkb) + 63) & ~(uintptr_t)63);
    const __m256 c128 = _mm256_set1_ps(128.0f);
    for (int r = r0; r < r1; r += GT_ROWS) {
        const int nrows = r1 - r < GT_ROWS ? r1 - r : GT_ROWS;
        gemm_decode_tile(m, r, nrows, pk, ws, rowbuf);
        for (int t0 = 0; t0 < x->n; t0 += GT_TOK) {
            const int nt = x->n - t0 < GT_TOK ? x->n - t0 : GT_TOK;
            __m256 f[GT_TOK][2];
            for (int t = 0; t < GT_TOK; t++) f[t][0] = f[t][1] = _mm256_setzero_ps();
            for (int b = 0; b < nkb; b++) {
                const int k0 = b * ASTERISM_KB, k1 = k0 + ASTERISM_KB < K ? k0 + ASTERISM_KB : K;
                __m256i a00 = _mm256_setzero_si256(), a01 = a00, a10 = a00, a11 = a00, a20 = a00, a21 = a00;
                __m256i a30 = a00, a31 = a00, a40 = a00, a41 = a00, a50 = a00, a51 = a00;
                const int8_t *xq0 = x->q + (size_t)t0 * K;
                const int8_t *xq1 = xq0 + (nt > 1 ? K : 0), *xq2 = xq0 + (size_t)(nt > 2 ? 2 : 0) * K;
                const int8_t *xq3 = xq0 + (size_t)(nt > 3 ? 3 : 0) * K, *xq4 = xq0 + (size_t)(nt > 4 ? 4 : 0) * K;
                const int8_t *xq5 = xq0 + (size_t)(nt > 5 ? 5 : 0) * K;
                for (int k = k0; k < k1; k += 4) {
                    const uint8_t *wp = pk + (size_t)(k >> 2) * GT_ROWS * 4;
                    const __m256i w0 = _mm256_load_si256((const __m256i *)wp);
                    const __m256i w1 = _mm256_load_si256((const __m256i *)(wp + 32));
                    __m256i bx;
#define GSTEP(acc0, acc1, xp)                                                  \
                    bx = _mm256_set1_epi32(*(const int32_t *)((xp) + k));      \
                    acc0 = dot_u8s8(acc0, w0, bx);                             \
                    acc1 = dot_u8s8(acc1, w1, bx);
                    GSTEP(a00, a01, xq0) GSTEP(a10, a11, xq1) GSTEP(a20, a21, xq2)
                    GSTEP(a30, a31, xq3) GSTEP(a40, a41, xq4) GSTEP(a50, a51, xq5)
#undef GSTEP
                }
                const __m256 s0 = _mm256_load_ps(ws + b * GT_ROWS), s1 = _mm256_load_ps(ws + b * GT_ROWS + 8);
                __m256i acc[GT_TOK][2] = {{a00, a01}, {a10, a11}, {a20, a21}, {a30, a31}, {a40, a41}, {a50, a51}};
                for (int t = 0; t < nt; t++) {
                    const float xs = x->s[(size_t)(t0 + t) * nkb + b];
                    const __m256 corr = _mm256_mul_ps(c128, _mm256_set1_ps((float)x->sum[(size_t)(t0 + t) * nkb + b]));
                    const __m256 vx = _mm256_set1_ps(xs);
                    f[t][0] = _mm256_fmadd_ps(_mm256_sub_ps(_mm256_cvtepi32_ps(acc[t][0]), corr), _mm256_mul_ps(s0, vx), f[t][0]);
                    f[t][1] = _mm256_fmadd_ps(_mm256_sub_ps(_mm256_cvtepi32_ps(acc[t][1]), corr), _mm256_mul_ps(s1, vx), f[t][1]);
                }
            }
            for (int t = 0; t < nt; t++) {
                float out[16];
                _mm256_storeu_ps(out, f[t][0]);
                _mm256_storeu_ps(out + 8, f[t][1]);
                float *y = Y + (size_t)(t0 + t) * ldy + r;
                for (int i = 0; i < nrows; i++) y[i] = out[i];
            }
        }
    }
}
