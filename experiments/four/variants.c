#include "variants.h"
#include "common.h"
int mode;
lin first[48], second[48];
float reduced[Q_MAX_T * RANK], basis[48][3][4], sensitivity[48];
unsigned char mask[48][10];
long long skipped, decisions, filtered;
static void load(const char *path, void *data, size_t bytes) {
  FILE *f = file(path, "rb");
  if (fread(data, 1, bytes, f) != bytes || fgetc(f) != EOF)
    asterism_die("invalid %s", path);
  fclose(f);
}
static void factor(lin *m, FILE *f, int nr, int nc, const asterism_qmat *ref) {
  float *w = asterism_malloc((size_t)nr * nc * sizeof(float));
  if (fread(w, sizeof(float), nr * nc, f) != (size_t)nr * nc)
    asterism_die("factor read");
  asterism_quant_params p = {.type = ASTERISM_T_Q8G,
                             .threads = 4,
                             .rot_block = ref ? ref->rot_block : -1,
                             .rot_seed = ref ? ref->rot_seed : 0};
  void *buf = asterism_aligned(64, asterism_qmat_bytes(p.type, nr, nc));
  double err = asterism_quantize(w, nr, nc, &p, buf);
  if (!isfinite(err) || !q_bind_lin(m, p.type, nr, nc, buf))
    asterism_die("factor quantization");
  free(w);
}
void load_variants(asterism_engine *e) {
  load(ROOT "pca.bin", basis, sizeof(basis));
  load(ROOT "mask.bin", mask, sizeof(mask));
  load(ROOT "sensitivity.bin", sensitivity, sizeof(sensitivity));
  for (int i = 0; i < 6; i++) {
    int l = targets[i] - 1;
    char path[128];
    snprintf(path, sizeof(path), ROOT "f%d.bin", l + 1);
    FILE *f = file(path, "rb");
    factor(first + l, f, RANK, Q_H, &e->L[l].dn_z.q);
    factor(second + l, f, Q_DN_VAL, RANK, NULL);
    fclose(f);
  }
}
// Encode to three coordinates in each channel, then restore for the existing
// 4-stream kernels.
void compress_boundary(int l, int n, float *x) {
  const float (*b)[4] = basis[l];
  for (int t = 0; t < n; t++, x += Q_HCW) {
    float z[3][Q_H];
    for (int i = 0; i < 3; i++)
      for (int k = 0; k < Q_H; k++)
        z[i][k] = b[i][0] * x[k] + b[i][1] * x[Q_H + k] +
                  b[i][2] * x[2 * Q_H + k] + b[i][3] * x[3 * Q_H + k];
    for (int i = 0; i < 4; i++)
      for (int k = 0; k < Q_H; k++)
        x[i * Q_H + k] =
            b[0][i] * z[0][k] + b[1][i] * z[1][k] + b[2][i] * z[2][k];
  }
}
