// Repack native NVFP4 or fit the same representation to float weights.
#include "internal.h"

/* ---- Q4N: NVFP4 repacked exactly ----
 * A 64-weight group holds 32 bytes of e2m1 codes (byte j: weight j in the low nibble, weight 32+j in the high one,
 * as Q4L) and 4 e4m3 scales, one per 16 weights. The LUT maps a code to 64 + 2*e2m1 (an integer in [52, 76]), so
 * weight = (lut - 64) * scale * gscale with gscale = 1 / (2 * global). Each 32-bit lane of VPDPBUSD covers 4 weights
 * of one 16-weight block: the accumulator starts from the activation's -64 * sum4 (the LUT bias), and the lanes of
 * a block are scaled by its e4m3 scale, decoded as an fp16 bit pattern (v << 7) + 0x2000 (positive normal e4m3). */
static const float k_e2m1[8] = {0.0f, 0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f};

static void q4n_header(asterism_qhdr *h, int rows, int cols, float gscale) {
    memset(h, 0, sizeof(*h));
    h->magic = QMAGIC;
    h->type = ASTERISM_T_Q4N;
    h->rot_block = 0;
    h->rows = (uint32_t)rows;
    h->cols = (uint32_t)cols;
    h->bits = 4;
    for (int c = 0; c < 16; c++) {
        const int v = (int)(2.0f * k_e2m1[c & 7]);
        h->lut[c] = (uint8_t)(ASTERISM_LUT_BIAS + ((c & 8) ? -v : v));
    }
    memcpy(h->pad2, &gscale, sizeof(float));
}

static bool e4m3_normal_positive(uint8_t v) { return !(v & 0x80) && ((v >> 3) & 15) != 0 && v != 0x7F; }

bool asterism_pack_q4n(const uint8_t *packed, const uint8_t *scales, float global_scale, int rows, int cols, void *out) {
    if (cols % ASTERISM_GROUP) asterism_die("q4n: cols %d not a multiple of 64", cols);
    const int ng = cols / ASTERISM_GROUP;
    memset(out, 0, asterism_qmat_bytes(ASTERISM_T_Q4N, rows, cols));
    q4n_header(out, rows, cols, 0.5f / global_scale);
    uint8_t *q = (uint8_t *)out + sizeof(asterism_qhdr), *s8 = q + (size_t)rows * ng * 32;
    bool ok = true;
    for (int r = 0; r < rows; r++) {
        const uint8_t *pr = packed + (size_t)r * (cols / 2), *sr = scales + (size_t)r * (cols / 16);
        for (int g = 0; g < ng; g++) {
            uint8_t *dst = q + ((size_t)r * ng + g) * 32;
            for (int j = 0; j < 32; j++) {
                const int w0 = g * 64 + j, w1 = w0 + 32;
                const uint8_t c0 = (pr[w0 / 2] >> ((w0 & 1) * 4)) & 15, c1 = (pr[w1 / 2] >> ((w1 & 1) * 4)) & 15;
                dst[j] = (uint8_t)(c0 | (c1 << 4));
            }
            for (int b = 0; b < 4; b++) {
                const uint8_t v = sr[g * 4 + b];
                ok &= e4m3_normal_positive(v);
                s8[((size_t)r * ng + g) * 4 + b] = v;
            }
        }
    }
    return ok;
}

static uint8_t e4m3_encode_pos(float x) {  // nearest positive normal e4m3 (clamped to [2^-6, 448])
    if (!(x > 0)) x = 0x1p-6f;
    int e;
    float f = frexpf(x, &e);  // x = f * 2^e, f in [0.5, 1)
    e -= 1;
    int m = (int)lrintf((f * 2.0f - 1.0f) * 8.0f);
    if (m == 8) { m = 0; e++; }
    if (e < -6) { e = -6; m = 0; }
    if (e > 8 || (e == 8 && m > 6)) { e = 8; m = 6; }
    return (uint8_t)(((e + 7) << 3) | m);
}

// NVFP4 quantization of a float matrix (for tests and non-checkpoint tensors): per-tensor global scale chosen
// so the largest block scale lands near the top of the e4m3 range, nearest e2m1 code per weight.
double quantize_q4n(const float *W, int rows, int cols, void *out) {
    float amax = 0;
    for (size_t i = 0; i < (size_t)rows * cols; i++) amax = fmaxf(amax, fabsf(W[i]));
    const float global = amax > 0 ? 448.0f * 6.0f / amax : 1.0f;
    uint8_t *packed = asterism_calloc((size_t)rows * cols / 2, 1), *sc = asterism_malloc((size_t)rows * cols / 16);
    double err = 0, en = 0;
    for (int r = 0; r < rows; r++)
        for (int b = 0; b < cols / 16; b++) {
            const float *w = W + (size_t)r * cols + b * 16;
            float bm = 0;
            for (int k = 0; k < 16; k++) bm = fmaxf(bm, fabsf(w[k]));
            const uint8_t s = e4m3_encode_pos(bm * global / 6.0f);
            sc[(size_t)r * (cols / 16) + b] = s;
            const float step = asterism_e4m3_to_f32(s) / global;
            for (int k = 0; k < 16; k++) {
                const float t = w[k] / step;
                int best = 0;
                for (int c = 1; c < 8; c++) if (fabsf(fabsf(t) - k_e2m1[c]) < fabsf(fabsf(t) - k_e2m1[best])) best = c;
                const uint8_t code = (uint8_t)(best | (t < 0 && best ? 8 : 0));
                const size_t wi = (size_t)r * cols + b * 16 + k;
                packed[wi / 2] |= (uint8_t)(code << ((wi & 1) * 4));
                const float d = (t < 0 ? -k_e2m1[best] : k_e2m1[best]) * step - w[k];
                err += (double)d * d;
                en += (double)w[k] * w[k];
            }
        }
    asterism_pack_q4n(packed, sc, global, rows, cols, out);
    free(packed);
    free(sc);
    return en > 0 ? err / en : 0;
}
