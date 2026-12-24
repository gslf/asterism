// Text and image positions for rotary attention.
#define _GNU_SOURCE
#include "internal.h"

// RoPE on the first Q_ROT dims of a head: NeoX halves, pairs (i, i + 32), inv_freq_i = theta^(-2i/64).
// cos/sin are evaluated in f32 like the reference (positions * inv_freq in f32).
static float rope_inv[Q_ROT / 2];
static void rope(float *x, int pos) {
    const int half = Q_ROT / 2;
    if (!rope_inv[0])
        for (int i = 0; i < half; i++) rope_inv[i] = (float)(1.0 / pow(Q_ROPE_THETA, (double)(2 * i) / Q_ROT));
    for (int i = 0; i < half; i++) {
        const float a = (float)pos * rope_inv[i];
        const float c = cosf(a), s = sinf(a);
        const float x1 = x[i], x2 = x[i + half];
        x[i] = x1 * c - x2 * s;
        x[i + half] = x2 * c + x1 * s;
    }
}

// The model's 3D positions (mrope, interleaved sections 11 / 11 / 10): rotary pair i turns with the height position
// when i % 3 == 1, with the width position when i % 3 == 2 (i < 30), else with the temporal one. Text has all three
// equal, which is plain RoPE.
void fwd_rope3(float *x, const int32_t p[3]) {
    if (p[0] == p[1] && p[1] == p[2]) { rope(x, p[0]); return; }
    const int half = Q_ROT / 2;
    if (!rope_inv[0])
        for (int i = 0; i < half; i++) rope_inv[i] = (float)(1.0 / pow(Q_ROPE_THETA, (double)(2 * i) / Q_ROT));
    for (int i = 0; i < half; i++) {
        const int axis = i % 3 == 1 ? 1 : i % 3 == 2 && i < 30 ? 2 : 0;
        const float a = (float)p[axis] * rope_inv[i];
        const float c = cosf(a), s = sinf(a);
        const float x1 = x[i], x2 = x[i + half];
        x[i] = x1 * c - x2 * s;
        x[i + half] = x2 * c + x1 * s;
    }
}

void q_positions(const int32_t *hist, int from, int to, int32_t (*pos)[3]) {
    int cur = 0, i = 0;
    while (i < to) {
        if (!q_is_image(hist[i])) {
            if (i >= from) pos[i - from][0] = pos[i - from][1] = pos[i - from][2] = cur;
            cur++;
            i++;
            continue;
        }
        // a picture: its tokens on its grid, row by row, from the position it starts at; text resumes after its longer side
        const int rows = q_img_rows(hist[i]), cols = q_img_cols(hist[i]), s = i;
        for (; i < to && i - s < rows * cols && q_is_image(hist[i]); i++)
            if (i >= from) {
                const int k = i - s;
                pos[i - from][0] = cur;
                pos[i - from][1] = cur + k / cols;
                pos[i - from][2] = cur + k % cols;
            }
        cur += rows > cols ? rows : cols;
    }
}

// positions of slots [p0 - 3, p0 + n) into e->rpos (a block of the index starts up to 3 slots before p0)
void fwd_fill_positions(asterism_engine *e, int p0, int n) {
    e->rpos_base = p0 >= Q_IDX_BLOCK - 1 ? p0 - (Q_IDX_BLOCK - 1) : 0;
    q_positions(e->hist, e->rpos_base, p0 + n, e->rpos);
}
