// Reconstruct a single weight row, optionally undoing the rotation.
#include "internal.h"

static int type_bias(int type) { return type == ASTERISM_T_Q8G ? 128 : ASTERISM_LUT_BIAS; }
static void unpack_group_q3p(const uint8_t *q, const uint8_t *f, uint8_t *idx) {
    for (int i = 0; i < 16; i++) {
        idx[i] = (uint8_t)((q[i] & 3) << 1); idx[i + 16] = (uint8_t)(((q[i] >> 2) & 3) << 1);
        idx[i + 32] = (uint8_t)(((q[i] >> 4) & 3) << 1); idx[i + 48] = (uint8_t)(((q[i] >> 6) & 3) << 1);
    }
    if (f) for (int i = 0; i < 64; i++) idx[i] |= (uint8_t)((f[i % 8] >> (i / 8)) & 1);
}

void asterism_dequantize_row(const asterism_qmat *m, int row, float *out) {
    uint8_t idx[ASTERISM_GROUP];
    const int bias = type_bias(m->type);
    for (int g = 0; g < m->ngroups; g++) {
        const size_t gi = (size_t)row * m->ngroups + g;
        if (m->type == ASTERISM_T_Q4N) {
            unpack_group(ASTERISM_T_Q4L, m->q + gi * 32, idx);
            for (int j = 0; j < ASTERISM_GROUP; j++)
                out[g * ASTERISM_GROUP + j] = (float)((int)m->lut[idx[j]] - ASTERISM_LUT_BIAS) * asterism_e4m3_to_f32(m->s8[gi * 4 + j / 16]) * m->gscale;
            continue;
        }
        if (m->type == ASTERISM_T_Q3P) {
            unpack_group_q3p(m->q + gi * 16, m->coarse ? NULL : m->f + gi * 8, idx);
            const float d = asterism_f16_to_f32(m->d[gi]);
            for (int j = 0; j < ASTERISM_GROUP; j++)
                out[g * ASTERISM_GROUP + j] = d * (float)((m->coarse ? m->lut[8 + (idx[j] >> 1)] : m->lut[idx[j]]) - bias);
            continue;
        }
        unpack_group(m->type, m->q + gi * m->qbytes, idx);
        float d = asterism_f16_to_f32(m->d[gi]);
        for (int j = 0; j < ASTERISM_GROUP; j++) {
            int v = m->type == ASTERISM_T_Q8G ? idx[j] : m->lut[idx[j]];
            out[g * ASTERISM_GROUP + j] = d * (float)(v - bias);
        }
    }
}

void asterism_dequantize_row_orig(const asterism_qmat *m, int row, float *out) {
    asterism_dequantize_row(m, row, out);
    if (m->rot_block) asterism_unrotate(out, m->cols, m->rot_block, m->rot_seed);
}
