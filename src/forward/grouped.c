// Schedule projections that can reuse the same quantized input.
#define _GNU_SOURCE
#include "internal.h"

// Several matrices on the same input in one dispatch, for a few tokens: one wake-up of the pool instead of one per
// matrix, and the small matrices stream at the big one's bandwidth. The input is quantized by the same dispatch:
// its first tasks quantize slices of it in parallel (when the previous kernels' threads hold its cache lines, a
// single thread would fetch them one by one), the others wait for them and then run rows.
#define MMG_MAX 4
#define MMG_SLICE 256
typedef struct {
    mm_job j[MMG_MAX];
    int start[MMG_MAX + 1], rows[MMG_MAX];   // first row block and rows per block of each matrix (after the slices)
    int nq, sl, spt;                         // quantization slices: count, elements per slice, slices per token
    asterism_act *a;
    const float *x;
    int ldx;
    atomic_int qleft;
} mmg_job;

// elements per quantization slice of a K-wide input: a power of 2 that divides K, at most MMG_SLICE (0: none fits
// the rotation)
int fwd_mmg_slice(int K, int rot_block) {
    int sl = K & -K;
    if (sl > MMG_SLICE) sl = MMG_SLICE;
    return sl >= ASTERISM_GROUP && rot_block <= sl ? sl : 0;
}

// slice k of the inputs of n tokens: token k / spt, elements [(k % spt) sl, + sl)
void fwd_mmg_quantize(asterism_act *a, const float *x, int ldx, int sl, int spt, int k) {
    const int t = k / spt, i0 = k % spt * sl;
    asterism_act_quantize_part(&a[t], x + (size_t)t * ldx, i0, i0 + sl);
}

static void mmg_task(void *ctx, int64_t b, int64_t e_, int tid) {
    mmg_job *g = ctx;
    for (int64_t k = b; k < e_; k++) {
        if (k < g->nq) {
            fwd_mmg_quantize(g->a, g->x, g->ldx, g->sl, g->spt, (int)k);
            atomic_fetch_sub_explicit(&g->qleft, 1, memory_order_release);
            continue;
        }
        // slices are handed out first, so every one still pending is held by a running thread
        while (atomic_load_explicit(&g->qleft, memory_order_acquire) > 0) _mm_pause();
        const int64_t kb = k - g->nq;
        int w = 0;
        while (kb >= g->start[w + 1]) w++;
        const int r0 = (int)(kb - g->start[w]) * g->rows[w], rows = g->j[w].W->rows;
        fwd_mm_task(&g->j[w], r0, r0 + g->rows[w] < rows ? r0 + g->rows[w] : rows, tid);
    }
}

// whether the group can run as one dispatch: no importance matrix, same input width, one rotation for the quantized
static bool mm_groupable(const lin *const *W, int nw, int n, const asterism_qmat **qm) {
    *qm = NULL;
    if (n >= GEMM_MIN_T || nw > MMG_MAX) return false;
    for (int i = 0; i < nw; i++) {
        if (W[i]->imx || W[i]->cols != W[0]->cols) return false;
        if (float_act(W[i]->type)) continue;
        if (!*qm) *qm = &W[i]->q;
        else if (W[i]->q.rot_block != (*qm)->rot_block || W[i]->q.rot_seed != (*qm)->rot_seed) return false;
    }
    return true;
}

// quantize: whether the input still has to be quantized (false when the previous matrix left it in e->acts)
void fwd_mm_group_run(asterism_engine *e, const lin *const *W, float *const *Y, const int *ldy, int nw, const float *X, int ldx,
                         int n, const asterism_qmat *qm, bool quantize) {
    mmg_job g;
    g.nq = g.sl = g.spt = 0;
    if (qm && quantize) {
        const int K = W[0]->cols;
        g.sl = fwd_mmg_slice(K, qm->rot_block);
        if (g.sl) {
            for (int t = 0; t < n; t++) asterism_act_begin(&e->acts[t], K, qm->rot_block, qm->rot_seed);
            g.spt = K / g.sl;
            g.nq = n * g.spt;
        } else {
            aq_job aj = {e->acts, X, ldx, K, qm->rot_block, qm->rot_seed};
            tp_for(e->tp, n, 1, fwd_aq_task, &aj);
        }
    }
    g.a = e->acts;
    g.x = X;
    g.ldx = ldx;
    atomic_init(&g.qleft, g.nq);
    g.start[0] = 0;
    for (int i = 0; i < nw; i++) {
        g.j[i] = (mm_job){W[i], X, ldx, n, Y[i], ldy[i], e->acts};
        g.rows[i] = fwd_mm_grain(W[i], n);
        g.start[i + 1] = g.start[i] + (W[i]->rows + g.rows[i] - 1) / g.rows[i];
    }
    tp_for(e->tp, g.nq + g.start[nw], 1, mmg_task, &g);
}

void fwd_lin_mm_group(asterism_engine *e, const lin *const *W, float *const *Y, const int *ldy, int nw, const float *X, int ldx,
                         int n) {
    const asterism_qmat *qm;
    if (!mm_groupable(W, nw, n, &qm)) {
        for (int i = 0; i < nw; i++) fwd_lin_mm_after(e, W[i], i ? W[i - 1] : NULL, X, ldx, n, Y[i], ldy[i]);
        return;
    }
    fwd_mm_group_run(e, W, Y, ldy, nw, X, ldx, n, qm, true);
}
