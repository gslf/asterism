#include "common.h"
static double gram[48][4][4];
void capture(int l, int n, const float *x) {
  for (int t = 0; t < n; t++, x += Q_HCW)
    for (int i = 0; i < 4; i++)
      for (int j = 0; j < 4; j++) {
        double dot = 0;
        for (int k = 0; k < Q_H; k++)
          dot += (double)x[i * Q_H + k] * x[j * Q_H + k];
        gram[l][i][j] += dot;
      }
}
int main(void) {
  asterism_engine *e = open_cpu();
  for (int a = 0; a < 6; a++) {
    int l = targets[a];
    const lin *w = &e->L[l - 1].dn_z;
    fprintf(stderr, "layer %d type %d\n", l, w->type);
    if (w->type != ASTERISM_T_Q8G || w->rows != 6144 || w->cols != 2560)
      asterism_die("unexpected matrix");
    char path[128];
    snprintf(path, sizeof(path), ROOT "w%d.bin", l);
    FILE *f = file(path, "wb");
    for (int i = 0; i < w->rows; i++) {
      float row[Q_H];
      asterism_dequantize_row_orig(&w->q, i, row);
      fwrite(row, sizeof(float), Q_H, f);
    }
    fclose(f);
  }
  FILE *f = file("data/train.csv", "r");
  char line[512], name[128];
  int pos, id, ids[512], n = 0;
  if (!fgets(line, sizeof(line), f))
    return 1;
  while (fgets(line, sizeof(line), f)) {
    if (sscanf(line, "%127[^,],%d,%d", name, &pos, &id) != 3)
      return 1;
    if (pos == 1 && n) {
      q_state_reset(e);
      q_forward(e, ids, n, NULL, 0, NULL);
      n = 0;
    }
    ids[n++] = id;
  }
  q_state_reset(e);
  q_forward(e, ids, n, NULL, 0, NULL);
  fclose(f);
  f = file(ROOT "gram.bin", "wb");
  fwrite(gram, 1, sizeof(gram), f);
  fclose(f);
  engine_close(e);
}
