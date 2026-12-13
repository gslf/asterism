#include "quant.h"
#include "util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int flags;
enum { ROWS = 129, STRIDE = 144 };
static float gen(void) { return ((rand() % 20001) - 10000) * .0001f; }
int main(void) {
  const int widths[] = {64, 128, 320, 512, 640, 1024, 2560, 6144, 10240};
  srand(7733);
  int checks = 0;
  for (int q = 0; q < 2; q++)
    for (int i = 0; i < 9; i++) {
      int n = widths[i], type = q ? ASTERISM_T_Q4L : ASTERISM_T_Q8G;
      float *w = malloc((size_t)n * ROWS * sizeof(float));
      for (int j = 0; j < n * ROWS; j++)
        w[j] = gen();
      asterism_quant_params par = {.type = type, .threads = 1, .rot_seed = 23};
      void *buf = asterism_aligned(64, asterism_qmat_bytes(type, ROWS, n));
      asterism_quantize(w, ROWS, n, &par, buf);
      asterism_qmat m;
      if (!asterism_qmat_view(&m, buf))
        return 2;
      asterism_act a[3];
      for (int k = 0; k < 3; k++) {
        asterism_act_alloc(a + k, n);
        for (int j = 0; j < n; j++)
          w[j] = gen();
        asterism_act_quantize(a + k, w, n, m.rot_block, m.rot_seed);
      }
      for (int count = 2; count <= 3; count++) {
        float x[STRIDE * 3] = {0}, y[STRIDE * 3] = {0};
        flags = 0;
        asterism_matmul_rows(&m, a, count, x, STRIDE, 1, ROWS);
        flags = 16;
        asterism_matmul_rows(&m, a, count, y, STRIDE, 1, ROWS);
        if (memcmp(x, y, sizeof(x))) {
          fprintf(stderr, "mismatch width=%d type=%d count=%d\n", n, type,
                  count);
          return 1;
        }
        checks += (ROWS - 1) * count;
      }
      for (int k = 0; k < 3; k++)
        asterism_act_free(a + k);
      free(buf);
      free(w);
    }
  printf("bit-identical matrix outputs: %d\n", checks);
}
