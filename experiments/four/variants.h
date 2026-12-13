#ifndef VARIANTS_H
#define VARIANTS_H
#include "engine_internal.h"
#define RANK 1344
enum { BASE, SVD, PCA, IO, MOE };
extern int mode;
extern lin first[48], second[48];
extern float reduced[Q_MAX_T * RANK], basis[48][3][4], sensitivity[48];
extern unsigned char mask[48][10];
extern long long skipped, decisions, filtered;
void compress_boundary(int l, int n, float *x);
void load_variants(asterism_engine *e);
#endif
