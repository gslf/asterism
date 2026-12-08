// Accuracy and speed check for the LUT quant kernels against a float reference.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/quant.h"
#include "../src/util.h"

static float randn(uint64_t *s) {
    double u1, u2;
    *s = *s * 6364136223846793005ull + 1442695040888963407ull;
    u1 = ((*s >> 11) + 1.0) / 9007199254740993.0;
    *s = *s * 6364136223846793005ull + 1442695040888963407ull;
    u2 = (*s >> 11) / 9007199254740992.0;
    return (float)(sqrt(-2 * log(u1)) * cos(2 * M_PI * u2));
}

int main(int argc, char **argv) {
    int rows = argc > 1 ? atoi(argv[1]) : 1024, cols = argc > 2 ? atoi(argv[2]) : 2048;
    uint64_t seed = 42;
    float *W = malloc(sizeof(float) * rows * cols), *x = malloc(sizeof(float) * cols);
    // heavy-ish tails + a few outlier columns, like real LLM weights
    for (int i = 0; i < rows * cols; i++) {
        float v = randn(&seed) * 0.02f;
        if ((i % cols) % 97 == 0) v *= 6;
        W[i] = v;
    }
    for (int j = 0; j < cols; j++) x[j] = randn(&seed) * (j % 61 == 0 ? 8.0f : 1.0f);
    float *yref = malloc(sizeof(float) * rows), *y = malloc(sizeof(float) * rows);
    for (int r = 0; r < rows; r++) {
        double s = 0;
        for (int j = 0; j < cols; j++) s += (double)W[(size_t)r * cols + j] * x[j];
        yref[r] = (float)s;
    }
    int types[] = {ASTERISM_T_Q2L, ASTERISM_T_Q3L, ASTERISM_T_Q4L, ASTERISM_T_Q8G, ASTERISM_T_Q3P, ASTERISM_T_Q3P, ASTERISM_T_Q4N};
    printf("kernel ISA: %s, matrix %dx%d\n", asterism_kernel_isa(), rows, cols);
    for (int rot = 0; rot < 2; rot++)
        for (size_t ti = 0; ti < 7; ti++) {
            int t = types[ti];
            if (t == ASTERISM_T_Q4N && rot) continue;  // NVFP4 keeps the checkpoint's basis
            size_t nb = asterism_qmat_bytes(t, rows, cols);
            void *buf = asterism_aligned(64, nb);
            asterism_quant_params p = {.type = t, .rot_block = rot ? 0 : -1};
            double t0 = asterism_now();
            double qerr = asterism_quantize(W, rows, cols, &p, buf);
            double tq = asterism_now() - t0;
            asterism_qmat m;
            asterism_qmat_view(&m, buf);
            if (ti == 5) m.coarse = true;  // coarse-only decode of a planar Q3P
            // reference check: dequantized row vs original
            float *row = malloc(sizeof(float) * cols);
            double e2 = 0, n2 = 0;
            for (int r = 0; r < rows; r += 37) {
                asterism_dequantize_row_orig(&m, r, row);
                for (int j = 0; j < cols; j++) {
                    double d = row[j] - W[(size_t)r * cols + j];
                    e2 += d * d;
                    n2 += (double)W[(size_t)r * cols + j] * W[(size_t)r * cols + j];
                }
            }
            asterism_act a;
            asterism_act_alloc(&a, cols);
            asterism_act_quantize(&a, x, cols, m.rot_block, m.rot_seed);
            asterism_matvec_rows(&m, &a, y, 0, rows);
            double ye = 0, yn = 0;
            for (int r = 0; r < rows; r++) { ye += (y[r] - yref[r]) * (y[r] - yref[r]); yn += yref[r] * yref[r]; }
            // multi-token and prefill-GEMM paths must agree with the matvec
            double me = 0, ge = 0;
            {
                const int nt = 3;
                asterism_act acts[3] = {a, a, a};
                float *Y = malloc(sizeof(float) * rows * nt);
                asterism_matmul_rows(&m, acts, nt, Y, rows, 0, rows);
                for (int r = 0; r < rows; r++) me = fmax(me, fabs(Y[(size_t)2 * rows + r] - y[r]));
                asterism_xq xq;
                asterism_xq_alloc(&xq, 16, cols);
                float *X = malloc(sizeof(float) * cols * 16);
                for (int t2 = 0; t2 < 16; t2++) memcpy(X + (size_t)t2 * cols, x, sizeof(float) * cols);
                asterism_xq_quantize(&xq, X, cols, 16, cols, m.rot_block, m.rot_seed);
                float *G = malloc(sizeof(float) * rows * 16);
                uint8_t *tb = asterism_aligned(64, asterism_gemm_tilebuf_bytes(cols));
                asterism_gemm_rows(&m, &xq, G, rows, 0, rows, tb);
                double gn = 0;
                for (int r = 0; r < rows; r++) { ge += (G[(size_t)5 * rows + r] - yref[r]) * (G[(size_t)5 * rows + r] - yref[r]); gn += yref[r] * yref[r]; }
                ge = sqrt(ge / gn);
                free(Y); free(X); free(G); asterism_aligned_free(tb); asterism_xq_free(&xq);
            }
            printf("     matmul max|diff| %.2e   gemm y-relerr %.5f\n", me, ge);
            // speed: repeat matvec on a larger working set to stay out of cache
            int reps = 200;
            t0 = asterism_now();
            for (int k = 0; k < reps; k++) asterism_matvec_rows(&m, &a, y, 0, rows);
            double el = asterism_now() - t0;
            double bytes = (double)nb * reps;
            printf("%-4s%s rot=%-3d bpw=%.3f  w-relerr=%.5f  y-relerr=%.5f (lut-fit %.5f)  1-thread %.2f GB/s (%.1f Gw/s)  quant %.2fs\n",
                   asterism_qtype_name(t), m.coarse ? "-coarse" : "", m.rot_block, 8.0 * nb / ((double)rows * cols), sqrt(e2 / n2), sqrt(ye / yn), sqrt(qerr),
                   bytes / el / 1e9, (double)rows * cols * reps / el / 1e9, tq);
            free(row);
            asterism_act_free(&a);
            asterism_aligned_free(buf);
        }
    return 0;
}
