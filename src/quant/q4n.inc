// Scale NVFP4 groups and evaluate one or several tokens at a time.
static inline __m256 q4n_scale4(const uint8_t *s) {  // 4 e4m3 scales (one group) -> f32 lanes 0..3
    int32_t w;
    memcpy(&w, s, 4);
    const __m128i v = _mm_cvtepu8_epi16(_mm_cvtsi32_si128(w));
    return _mm256_cvtph_ps(_mm_add_epi16(_mm_slli_epi16(v, 7), _mm_set1_epi16(0x2000)));
}

static inline __m256 q4n_scale8(const uint8_t *s) {  // 8 e4m3 scales (two groups) -> f32
    const __m128i v = _mm_cvtepu8_epi16(_mm_loadl_epi64((const __m128i *)s));
    return _mm256_cvtph_ps(_mm_add_epi16(_mm_slli_epi16(v, 7), _mm_set1_epi16(0x2000)));
}

static void mv_q4n(const asterism_qmat *m, const asterism_act *a, float *y, int r0, int r1) {
    const __m256i lut = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)m->lut));
    const int ng = m->ngroups;
    const __m256i p01 = _mm256_setr_epi32(0, 0, 0, 0, 1, 1, 1, 1), p23 = _mm256_setr_epi32(2, 2, 2, 2, 3, 3, 3, 3);
    const __m256i p45 = _mm256_setr_epi32(4, 4, 4, 4, 5, 5, 5, 5), p67 = _mm256_setr_epi32(6, 6, 6, 6, 7, 7, 7, 7);
    int r = r0;
    for (; r + 2 <= r1; r += 2) {
        const uint8_t *q0 = m->q + (size_t)r * ng * 32, *q1 = q0 + (size_t)ng * 32;
        const uint8_t *s0 = m->s8 + (size_t)r * ng * 4, *s1 = s0 + (size_t)ng * 4;
        // the next row pair starts a new pair of streams the hardware prefetcher has not seen yet: fetch it alongside
        const bool pf = r + 4 <= r1;
        const uint8_t *pq = q0 + (size_t)2 * ng * 32, *ps = s0 + (size_t)2 * ng * 4;
        __m256 acc0 = _mm256_setzero_ps(), acc1 = _mm256_setzero_ps();
        for (int g = 0; g + 2 <= ng; g += 2) {
            if (pf) {
                _mm_prefetch((const char *)(pq + g * 32), _MM_HINT_T0);
                _mm_prefetch((const char *)(pq + (size_t)ng * 32 + g * 32), _MM_HINT_T0);
                if (!(g & 15)) {
                    _mm_prefetch((const char *)(ps + g * 4), _MM_HINT_T0);
                    _mm_prefetch((const char *)(ps + (size_t)ng * 4 + g * 4), _MM_HINT_T0);
                }
            }
            const __m256 sc0 = q4n_scale8(s0 + g * 4), sc1 = q4n_scale8(s1 + g * 4);
            for (int h = 0; h < 2; h++) {
                const int gg = g + h;
                const __m256i x0 = _mm256_load_si256((const __m256i *)(a->q + gg * 64));
                const __m256i x1 = _mm256_load_si256((const __m256i *)(a->q + gg * 64 + 32));
                const __m256i n0 = _mm256_load_si256((const __m256i *)(a->nb4 + gg * 16));
                const __m256i n1 = _mm256_load_si256((const __m256i *)(a->nb4 + gg * 16 + 8));
                const __m256 xs = _mm256_set1_ps(a->s[gg]);
                const __m256i pa = h ? p45 : p01, pb = h ? p67 : p23;
                __m256i u0, u1, v0, v1;
                decode_q4(q0 + (size_t)gg * 32, lut, &u0, &u1);
                decode_q4(q1 + (size_t)gg * 32, lut, &v0, &v1);
                const __m256i i0 = dot_u8s8(n0, u0, x0), i1 = dot_u8s8(n1, u1, x1);
                const __m256i j0 = dot_u8s8(n0, v0, x0), j1 = dot_u8s8(n1, v1, x1);
                acc0 = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i0), _mm256_mul_ps(_mm256_permutevar8x32_ps(sc0, pa), xs), acc0);
                acc0 = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i1), _mm256_mul_ps(_mm256_permutevar8x32_ps(sc0, pb), xs), acc0);
                acc1 = _mm256_fmadd_ps(_mm256_cvtepi32_ps(j0), _mm256_mul_ps(_mm256_permutevar8x32_ps(sc1, pa), xs), acc1);
                acc1 = _mm256_fmadd_ps(_mm256_cvtepi32_ps(j1), _mm256_mul_ps(_mm256_permutevar8x32_ps(sc1, pb), xs), acc1);
            }
        }
        float t0 = hsum8(acc0), t1 = hsum8(acc1);
        if (ng & 1) {  // last group alone (scalar scales)
            const int g = ng - 1;
            uint8_t idx[64];
            for (int rr = 0; rr < 2; rr++) {
                unpack_group(ASTERISM_T_Q4L, (rr ? q1 : q0) + (size_t)g * 32, idx);
                const uint8_t *ss = (rr ? s1 : s0) + g * 4;
                float acc = 0;
                for (int j = 0; j < 64; j++)
                    acc += (float)((int)m->lut[idx[j]] - ASTERISM_LUT_BIAS) * asterism_e4m3_to_f32(ss[j / 16]) * (float)a->q[g * 64 + j];
                if (rr) t1 += acc * a->s[g]; else t0 += acc * a->s[g];
            }
        }
        y[r] = t0 * m->gscale;
        y[r + 1] = t1 * m->gscale;
    }
    for (; r < r1; r++) {  // odd last row: scalar reference path
        float row[16384];
        asterism_dequantize_row(m, r, row);
        float acc = 0;
        for (int g = 0; g < ng; g++) {
            float sg = 0;
            for (int j = 0; j < 64; j++) sg += row[g * 64 + j] * (float)a->q[g * 64 + j];
            acc += sg * a->s[g];
        }
        y[r] = acc;
    }
}

static void mm_q4n(const asterism_qmat *m, const asterism_act *acts, int nt, float *Y, int ldy, int r0, int r1) {
    const __m256i lut = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)m->lut));
    const int ng = m->ngroups;
    const __m256i p01 = _mm256_setr_epi32(0, 0, 0, 0, 1, 1, 1, 1), p23 = _mm256_setr_epi32(2, 2, 2, 2, 3, 3, 3, 3);
    for (int t0 = 0; t0 < nt; t0 += 8) {
        const int tn = nt - t0 < 8 ? nt - t0 : 8;
        for (int r = r0; r < r1; r++) {
            const uint8_t *q0 = m->q + (size_t)r * ng * 32, *s0 = m->s8 + (size_t)r * ng * 4;
            __m256 acc[8];
            for (int t = 0; t < 8; t++) acc[t] = _mm256_setzero_ps();
            for (int g = 0; g < ng; g++) {
                __m256i u0, u1;
                decode_q4(q0 + (size_t)g * 32, lut, &u0, &u1);
                const __m256 scg = q4n_scale4(s0 + (size_t)g * 4);
                const __m256 S0 = _mm256_permutevar8x32_ps(scg, p01), S1 = _mm256_permutevar8x32_ps(scg, p23);
                for (int t = 0; t < tn; t++) {
                    const asterism_act *a = &acts[t0 + t];
                    const __m256i x0 = _mm256_load_si256((const __m256i *)(a->q + g * 64));
                    const __m256i x1 = _mm256_load_si256((const __m256i *)(a->q + g * 64 + 32));
                    const __m256i i0 = dot_u8s8(_mm256_load_si256((const __m256i *)(a->nb4 + g * 16)), u0, x0);
                    const __m256i i1 = dot_u8s8(_mm256_load_si256((const __m256i *)(a->nb4 + g * 16 + 8)), u1, x1);
                    const __m256 part = _mm256_fmadd_ps(_mm256_cvtepi32_ps(i1), S1, _mm256_mul_ps(_mm256_cvtepi32_ps(i0), S0));
                    acc[t] = _mm256_fmadd_ps(part, _mm256_set1_ps(a->s[g]), acc[t]);
                }
            }
            for (int t = 0; t < tn; t++) Y[(size_t)(t0 + t) * ldy + r] = hsum8(acc[t]) * m->gscale;
        }
    }
}
