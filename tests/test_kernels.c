#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/quant.h"
#include "../src/util.h"

int main(void) {
    enum { R = 9, C = 320, N = 17 };
    float W[R * C], x[C], ref[N * R], out[N * R];
    int types[] = {ASTERISM_T_Q4L, ASTERISM_T_Q8G};
    int counts[] = {1, 2, 3, 4, 7, 8, 9, N};
    for (int rotation = 0; rotation < 2; rotation++) for (int t = 0; t < 2; t++) {
        for (int i = 0; i < R * C; i++) W[i] = sinf(i * .17f) * .03f;
        size_t bytes = asterism_qmat_bytes(types[t], R, C);
        void *data = asterism_aligned(64, bytes);
        asterism_quant_params p = {.type = types[t], .rot_block = rotation ? 64 : -1, .rot_seed = 42, .threads = 1};
        asterism_quantize(W, R, C, &p, data);
        asterism_qmat m; assert(asterism_qmat_view(&m, data));
        asterism_act acts[N];
        for (int n = 0; n < N; n++) {
            for (int j = 0; j < C; j++) x[j] = cosf(j * .13f + n * .23f);
            asterism_act_alloc(&acts[n], C);
            asterism_act_quantize(&acts[n], x, C, m.rot_block, m.rot_seed);
            asterism_matvec_rows(&m, &acts[n], ref + n * R, 0, R);
        }
        for (size_t k = 0; k < sizeof(counts) / sizeof(*counts); k++) {
            int n = counts[k];
            for (int i = 0; i < N * R; i++) out[i] = 12345;
            asterism_matmul_rows(&m, acts, n, out, R, 1, R - 1);
            for (int i = 0; i < N; i++) for (int r = 0; r < R; r++)
                assert(out[i * R + r] == (i < n && r > 0 && r < R - 1 ? ref[i * R + r] : 12345));
        }
        for (int n = 0; n < N; n++) asterism_act_free(&acts[n]);
        asterism_aligned_free(data);
    }
    uint16_t half[R * C];
    float inputs[N * (C + 1)];
    for (int i = 0; i < R * C; i++) half[i] = asterism_f32_to_f16(W[i]);
    for (int i = 0; i < N * (C + 1); i++) inputs[i] = cosf(i * .13f);
    for (int n = 2; n <= 3; n++) for (int cols = C - 1; cols <= C; cols++) {
        for (int t = 0; t < n; t++) asterism_matvec_f16_rows(half, cols, inputs + t * (C + 1), ref + t * R, 0, R);
        asterism_matmul_f16_rows(half, cols, inputs, C + 1, n, out, R, 0, R);
        assert(!memcmp(ref, out, sizeof(float) * n * R));
    }
    // Four large int8 products must be added in 32 bits, including on AVX2.
    for (int i = 0; i < R * C; i++) W[i] = i / C % 2 ? -1 : 1;
    for (int j = 0; j < C; j++) x[j] = 1;
    void *data = asterism_aligned(64, asterism_qmat_bytes(ASTERISM_T_Q8G, R, C));
    asterism_quant_params p = {.type = ASTERISM_T_Q8G, .rot_block = -1, .threads = 1};
    asterism_quantize(W, R, C, &p, data);
    asterism_qmat m; assert(asterism_qmat_view(&m, data));
    asterism_act a; asterism_act_alloc(&a, C); asterism_act_quantize(&a, x, C, 0, 0);
    asterism_matvec_rows(&m, &a, out, 0, R);
    for (int r = 0; r < R; r++) assert(fabsf(out[r] - (r % 2 ? -C : C)) < .1f);
    asterism_act_free(&a); asterism_aligned_free(data);
    printf("%s: distinct batch inputs match, Q8 accumulation does not overflow\n", asterism_kernel_isa());
}
