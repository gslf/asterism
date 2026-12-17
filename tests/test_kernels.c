#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/quant.h"
#include "../src/util.h"

// Decode uses 64-element groups, prefill uses 256. Check packed lane order,
// sums and rounding independently of the kernels that consume them.
static void test_activations(void) {
    enum { K = 576 };
    float x[K];
    for (int i = 0; i < K; i++) x[i] = i < 256 ? 0 : (float)((i * 73) % 509 - 254) * .5f;
    asterism_act a;
    asterism_act_alloc(&a, K);
    asterism_act_quantize(&a, x, K, 0, 0);
    asterism_xq q;
    asterism_xq_alloc(&q, 1, K);
    asterism_xq_quantize(&q, x, K, 1, K, 0, 0);
    for (int mode = 0; mode < 2; mode++) {
        const int block = mode ? ASTERISM_KB : ASTERISM_GROUP;
        for (int i = 0; i < K; i += block) {
            const int end = i + block < K ? i + block : K;
            float peak = 0;
            for (int k = i; k < end; k++) peak = fmaxf(peak, fabsf(x[k]));
            float scale = peak / 127.0f, inv = scale ? 1.0f / scale : 0;
            assert((mode ? q.s : a.s)[i / block] == scale);
            int sum = 0, four = 0;
            for (int k = i; k < end; k++) {
                int v = (int)lrintf(x[k] * inv);
                assert((mode ? q.q : a.q)[k] == v);
                sum += v;
                four += v;
                if (k % 4 == 3) {
                    if (!mode) assert(a.nb4[k / 4] == -ASTERISM_LUT_BIAS * four);
                    four = 0;
                }
            }
            if (mode) assert(q.sum[i / block] == sum);
            else assert(a.bsum[i / block] == scale * sum);
        }
    }
    asterism_act_free(&a);
    asterism_xq_free(&q);
}

int main(void) {
    test_activations();
    enum { R = 9, C = 1088, N = 17 };  // two full groups of eight scales plus a tail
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
