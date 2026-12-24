// Bind linear weights and dispatch float, quantized and tiled products.
#define _GNU_SOURCE
#include "internal.h"

bool q_bind_lin(lin *m, int type, int rows, int cols, const uint8_t *data) {
    memset(m, 0, sizeof(*m));
    m->type = type;
    m->rows = rows;
    m->cols = cols;
    if (type == ASTERISM_T_F16) { m->h = (const uint16_t *)data; return true; }
    if (type == ASTERISM_T_F32) { m->f = (const float *)data; return true; }
    if (!asterism_qmat_view(&m->q, data)) return false;
    return m->q.rows == rows && m->q.cols == cols;
}

uint64_t q_lin_bytes(const lin *W) { return asterism_mat_bytes(W->type, W->rows, W->cols); }

void fwd_mm_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    mm_job *j = ctx;
    const lin *W = j->W;
    const int r0 = (int)b, r1 = (int)e_;
    if (W->type == ASTERISM_T_F16 && j->n > 1) {
        asterism_matmul_f16_rows(W->h, W->cols, j->X, j->ldx, j->n, j->Y, j->ldy, r0, r1);
        return;
    }
    if (W->type == ASTERISM_T_F32 || W->type == ASTERISM_T_F16) {
        for (int t = 0; t < j->n; t++) {
            const float *x = j->X + (size_t)t * j->ldx;
            float *y = j->Y + (size_t)t * j->ldy;
            if (W->type == ASTERISM_T_F32) asterism_matvec_f32_rows(W->f, W->cols, x, y, r0, r1);
            else asterism_matvec_f16_rows(W->h, W->cols, x, y, r0, r1);
        }
        return;
    }
    if (j->n == 1) asterism_matvec_rows(&W->q, j->acts, j->Y, r0, r1);
    else asterism_matmul_rows(&W->q, j->acts, j->n, j->Y, j->ldy, r0, r1);
}

void fwd_xq_task(void *ctx, int64_t b, int64_t e_, int tid) {
    xq_job *j = ctx;
    asterism_xq_rows(j->x, j->X, j->ldx, (int)b, (int)e_, j->tmp[tid]);
}

typedef struct { const asterism_qmat *m; const asterism_xq *x; float *Y; int ldy; uint8_t **tb; } gemm_job;
static void gemm_task(void *ctx, int64_t b, int64_t e_, int tid) {
    gemm_job *j = ctx;
    int r1 = (int)e_ * 16;
    if (r1 > j->m->rows) r1 = j->m->rows;
    asterism_gemm_rows(j->m, j->x, j->Y, j->ldy, (int)b * 16, r1, j->tb[tid]);
}

void fwd_aq_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    aq_job *j = ctx;
    for (int64_t t = b; t < e_; t++) asterism_act_quantize(&j->acts[t], j->X + (size_t)t * j->ldx, j->n, j->rot, j->seed);
}

// rows per task of a matvec / small matmul
int fwd_mm_grain(const lin *W, int n) {
    return W->type == ASTERISM_T_F16 && n > 1 ? (W->cols >= 6144 ? 12 : 24) : W->cols >= 6144 ? 16 : 32;
}

// Y[t*ldy + r] = W[r] . X[t*ldx]  for t < n, r < W->rows. `prev`: the matrix run just before on the same input,
// whose quantized activation can be reused.
void fwd_lin_mm_after(asterism_engine *e, const lin *W, const lin *prev, const float *X, int ldx, int n, float *Y, int ldy) {
    if (W->imx) {
        imx_entry *x = &e->imx[W->imx - 1];
        fwd_imx_add(x->acc, X, ldx, n, W->cols);
        x->n += (uint64_t)n;
    }
    if (n < GEMM_MIN_T && !W->imx) {
        const asterism_qmat *qm = float_act(W->type) ? NULL : &W->q;
        const bool reuse = qm && prev && !float_act(prev->type) && prev->cols == W->cols && prev->q.rot_block == qm->rot_block &&
                           prev->q.rot_seed == qm->rot_seed;
        fwd_mm_group_run(e, &W, &Y, &ldy, 1, X, ldx, n, qm, !reuse);
        return;
    }
    if (!float_act(W->type)) {
        const asterism_qmat *m = &W->q;
        const bool reuse = prev && !float_act(prev->type) && prev->cols == W->cols && prev->q.rot_block == m->rot_block &&
                           prev->q.rot_seed == m->rot_seed;
        if (n >= GEMM_MIN_T) {
            if (!reuse) {
                asterism_xq_begin(&e->gemm_x, n, m->cols, m->rot_block, m->rot_seed);
                xq_job xj = {&e->gemm_x, X, ldx, e->gemm_tmp};
                tp_for(e->tp, n, 4, fwd_xq_task, &xj);
            }
            gemm_job gj = {m, &e->gemm_x, Y, ldy, e->gemm_tb};
            tp_for(e->tp, (m->rows + 15) / 16, 1, gemm_task, &gj);
            return;
        }
        if (!reuse) {
            aq_job aj = {e->acts, X, ldx, W->cols, m->rot_block, m->rot_seed};
            tp_for(e->tp, n, 1, fwd_aq_task, &aj);
        }
    }
    mm_job j = {W, X, ldx, n, Y, ldy, e->acts};
    tp_for(e->tp, W->rows, fwd_mm_grain(W, n), fwd_mm_task, &j);
}

void fwd_lin_mm(asterism_engine *e, const lin *W, const float *X, int ldx, int n, float *Y, int ldy) {
    fwd_lin_mm_after(e, W, NULL, X, ldx, n, Y, ldy);
}

void q_lin_mm(asterism_engine *e, const lin *W, const float *X, int ldx, int n, float *Y, int ldy) { fwd_lin_mm(e, W, X, ldx, n, Y, ldy); }
