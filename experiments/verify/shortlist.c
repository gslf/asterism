#include "lab.h"
#include "util.h"
#include <math.h>
#include <string.h>
enum { CAP = 4096 };
int flags, first_rows = 32768;
counts stats;
unsigned char mask[48][10];
static int ring[CAP], index_count, unique[CAP], num;
static unsigned char present[Q_VOCAB];
void clear_history(void) {
  index_count = num = 0;
  memset(present, 0, sizeof(present));
}
void remember(const int *ids, int n) {
  for (int i = 0; i < n; i++)
    if (ids[i] >= first_rows)
      ring[index_count++ % CAP] = ids[i];
}
typedef struct {
  asterism_engine *e;
  float *s;
} work;
static void scatter(void *ctx, int64_t b, int64_t end, int tid) {
  work *j = ctx;
  for (int i = b; i < end; i++) {
    int row = unique[i];
    asterism_matvec_rows(&j->e->head_screen.q, j->e->acts, j->s, row, row + 1);
  }
}
void screen(asterism_engine *e, const float *x, float *scores) {
  lin part = e->head_screen;
  part.rows = part.q.rows = first_rows;
  q_lin_mm(e, &part, x, Q_H, 1, scores, Q_VOCAB);
  for (int i = first_rows; i < Q_VOCAB; i++)
    scores[i] = -1e20f;
  num = 0;
  for (int i = 0; i < index_count && i < CAP; i++) {
    int id = ring[i];
    if (!present[id]) {
      unique[num++] = id;
      present[id] = 1;
    }
  }
  work job = {e, scores};
  if (num)
    tp_for(e->tp, num, 16, scatter, &job);
  for (int i = 0; i < num; i++)
    present[unique[i]] = 0;
  stats.small_steps++;
  stats.rows += first_rows + num;
}
bool confident(float *s, int id) {
  float save = s[id];
  s[id] = -INFINITY;
  float runner = s[argmax_f32(s, Q_VOCAB)];
  s[id] = save;
  return save - runner >= 1.8f;
}
