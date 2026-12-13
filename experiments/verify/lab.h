#ifndef VERIFY_LAB_H
#define VERIFY_LAB_H
#include "engine_internal.h"
enum { SMALL = 1, ROTATE = 2, EXTEND = 4, FILTER = 8 };
typedef struct {
  int rotates, rewind, checks, mismatch, extra, extra_ok, small_steps, filtered;
  long long rows;
  double worst;
} counts;
extern counts stats;
extern int flags, first_rows;
extern unsigned char mask[48][10];
void remember(const int *ids, int n);
void screen(asterism_engine *e, const float *x, float *scores);
void audit(int pos, const float *s);
void clear_history(void);
bool confident(float *scores, int id);
#endif
