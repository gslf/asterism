#ifndef ASTERISM_INTERNAL_FWD_H
#define ASTERISM_INTERNAL_FWD_H

#include "../simd.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../file_io.h"

#include "../diag.h"
#include "../gpu.h"
#include "../engine_internal.h"
#include "../util.h"
#include "../vmath.h"

#include "vector.h"

typedef struct { const lin *W; const float *X; int ldx, n; float *Y; int ldy; const asterism_act *acts; } mm_job;
#define GEMM_MIN_T 12
typedef struct { asterism_xq *x; const float *X; int ldx; float **tmp; } xq_job;
typedef struct { asterism_act *acts; const float *X; int ldx, n; int rot; uint32_t seed; } aq_job;
typedef struct {
    asterism_engine *e;
    const q_layer *L;
    int li, n;
    const float *qkv;    // [n][10240] projections (conv input)
    float *cv;           // [n][10240] conv + silu, q/k normalized
    const float *ab;     // [n][96] a | b projections
    float *g, *beta;     // [n][48]
    float *o;            // [n][6144] recurrence output, then gated-normalized in place
    const float *z;      // [n][6144]
} dn_job;
#define Q_SEL_MAX (Q_IDX_TOPK * Q_IDX_BLOCK + Q_IDX_BLOCK)  // selected blocks + the incomplete tail
// tokens routed to one expert; slot = t * Q_TOPK + rank, where the expert's weighted output for that token goes
typedef struct { int expert, ntok; int tok[Q_MAX_T]; int slot[Q_MAX_T]; float w[Q_MAX_T]; } unit;
#define EB_MAX 80                                // experts x tokens of one batch (10 experts x 8 tokens)
typedef struct {
    const unit *u;
    lin gu, dn;
    asterism_act ga[8], da[8];                        // per token: the quantized input of gate|up, of down
    float *GU;                                   // [ntok][2 FF]
    float *D;                                    // [ntok][H]
} ebatch_item;
#define HEAD_MIN_CAND 32
#define HEAD_MAX_CAND 2048

typedef struct { asterism_engine *e; const int32_t *cand; uint8_t *qbuf; uint16_t *dbuf; const float *x; float *ex; } head_job;

// positions.c
void fwd_rope3(float *x, const int32_t p[3]);
void fwd_fill_positions(asterism_engine *e, int p0, int n);

// projection.c
void fwd_mm_task(void *ctx, int64_t b, int64_t e_, int tid);
void fwd_xq_task(void *ctx, int64_t b, int64_t e_, int tid);
void fwd_aq_task(void *ctx, int64_t b, int64_t e_, int tid);
int fwd_mm_grain(const lin *W, int n);
void fwd_lin_mm_after(asterism_engine *e, const lin *W, const lin *prev, const float *X, int ldx, int n, float *Y, int ldy);
void fwd_lin_mm(asterism_engine *e, const lin *W, const float *X, int ldx, int n, float *Y, int ldy);

// importance.c
void fwd_imx_add(double *acc, const float *X, int ldx, int n, int cols);

// grouped.c
int fwd_mmg_slice(int K, int rot_block);
void fwd_mmg_quantize(asterism_act *a, const float *x, int ldx, int sl, int spt, int k);
void fwd_mm_group_run(asterism_engine *e, const lin *const *W, float *const *Y, const int *ldy, int nw, const float *X, int ldx,
                      int n, const asterism_qmat *qm, bool quantize);
void fwd_lin_mm_group(asterism_engine *e, const lin *const *W, float *const *Y, const int *ldy, int nw, const float *X, int ldx,
                      int n);

// embedding.c
void fwd_embed_at(asterism_engine *e, int p, int tok, float *out);
void fwd_ple_forward(asterism_engine *e, int n, int p0, float *X);

// residual.c
void fwd_hc_in(asterism_engine *e, const hcw *w, int n, const float *X, float *xin, float *inj);
void fwd_hc_out(int n, float *X, const float *inj, const float *y);

// delta.c
void fwd_dn_scan_task(void *ctx, int64_t b, int64_t e_, int tid);
void fwd_dn_block(asterism_engine *e, int l, int n, const float *xin, float *y);

// attention.c
static inline bool fwd_need_index_queries(int end) {
    return end / Q_IDX_BLOCK > Q_IDX_TOPK;
}

static inline lin fwd_index_keys(lin keys) {
    const size_t groups = (size_t)Q_IDX_NH * Q_IDX_HD * keys.q.ngroups;
    keys.rows = keys.q.rows = Q_IDX_HD;
    keys.q.q += groups * keys.q.qbytes;
    keys.q.d += groups;
    return keys;
}

void fwd_qsa_block(asterism_engine *e, q_layer *L, int ai, int n, int p0, const float *xin, float *y);

// experts.c
void fwd_expert_compute(asterism_engine *e, const uint8_t *blob, const unit *u, const float *xin, float *out);
void fwd_experts_batch(asterism_engine *e, const unit *const *us, const uint8_t *const *blobs, int nb, int n, const float *xin);

// routing.c
void fwd_moe_block(asterism_engine *e, const q_layer *L, int l, int n, const float *xin, float *y);

// model_fwd.c
void fwd_finish_snapshots(asterism_engine *e);

// device.c
bool fwd_attention_input(asterism_engine *e, gpu_head **device, const lin *const *w, float *const *y,
                         int count, const lin *ab, float *ab_out, const float *x, int n);
void fwd_attention_output(asterism_engine *e, gpu_head **device, const lin *w, const float *x, int n, float *y);

// head.c
void fwd_head_rows_task(void *ctx, int64_t b, int64_t e_, int tid);
void fwd_head_rescore(asterism_engine *e, const float *x, float *lg, q_draft_vocab *remember);
int fwd_draft_screen(asterism_engine *e, const float *x, float *scores);

#endif
