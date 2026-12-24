// Evaluate resident experts in batches with a deterministic reduction order.
#define _GNU_SOURCE
#include "internal.h"

// out[slot] = w * down(silu(gate x) * up x) for the tokens routed to one expert. The slots are summed in rank order
// afterwards, so the result does not depend on which experts were resident or in which order reads completed.
void fwd_expert_compute(asterism_engine *e, const uint8_t *blob, const unit *u, const float *xin, float *out) {
    lin gu, dn;
    if (!q_bind_lin(&gu, e->expert_type, 2 * Q_FF, Q_H, blob) || !q_bind_lin(&dn, e->expert_type, Q_H, Q_FF, blob + e->gu_bytes))
        asterism_die("expert blob is corrupt (expert %d)", u->expert);
    float *X = e->ex_x, *GU = e->ex_gu, *D = e->ex_d;
    for (int i = 0; i < u->ntok; i++) memcpy(X + (size_t)i * Q_H, xin + (size_t)u->tok[i] * Q_H, sizeof(float) * Q_H);
    fwd_lin_mm(e, &gu, X, Q_H, u->ntok, GU, 2 * Q_FF);
    for (int i = 0; i < u->ntok; i++) {
        float *r = GU + (size_t)i * 2 * Q_FF;
        for (int c = 0; c < Q_FF; c++) r[c] = siluf(r[c]) * r[Q_FF + c];
    }
    if (e->imx_exp) {                           // importance matrix: this expert's gate|up and down inputs
        const size_t k = (size_t)e->imx_layer * Q_N_EXPERT + (size_t)u->expert;
        double *acc = e->imx_exp + k * (Q_H + Q_FF);
        fwd_imx_add(acc, X, Q_H, u->ntok, Q_H);
        fwd_imx_add(acc + Q_H, GU, 2 * Q_FF, u->ntok, Q_FF);
        e->imx_exp_n[k] += (uint64_t)u->ntok;
    }
    fwd_lin_mm(e, &dn, GU, 2 * Q_FF, u->ntok, D, Q_H);
    for (int i = 0; i < u->ntok; i++) {
        float *o = out + (size_t)u->slot[i] * Q_H;
        const float w = u->w[i], *dt = D + (size_t)i * Q_H;
        for (int c = 0; c < Q_H; c++) o[c] = w * dt[c];
    }
}

/* Decode / verify (n <= 8 tokens): the resident experts of a layer are computed together, in three dispatches over
 * (expert, 64-row chunk) items, instead of two small dispatches per expert. Per row the arithmetic is the same as
 * expert_compute's, so the results are identical. */
typedef struct {
    asterism_engine *e;
    ebatch_item *it;
    int ni;
    const float *xin;
    int nq, sl;                                  // slices of the tokens' inputs quantized by the gate|up dispatch
    atomic_int qleft;
} ebatch_job;

#define EB_CHUNK 64  // rows per call: the kernels prefetch the next rows within a call
static void eb_gu_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    ebatch_job *j = ctx;
    const int per = 2 * Q_FF / EB_CHUNK;
    for (int64_t k = b; k < e_; k++) {
        if (k < j->nq) {                         // the tokens' inputs first, in slices, as in mmg_task
            fwd_mmg_quantize(j->e->eb_xa, j->xin, Q_H, j->sl, Q_H / j->sl, (int)k);
            atomic_fetch_sub_explicit(&j->qleft, 1, memory_order_release);
            continue;
        }
        while (atomic_load_explicit(&j->qleft, memory_order_acquire) > 0) _mm_pause();
        ebatch_item *it = &j->it[(k - j->nq) / per];
        const int r0 = (int)((k - j->nq) % per) * EB_CHUNK, r1 = r0 + EB_CHUNK;
        if (it->u->ntok == 1) asterism_matvec_rows(&it->gu.q, it->ga, it->GU, r0, r1);
        else asterism_matmul_rows(&it->gu.q, it->ga, it->u->ntok, it->GU, 2 * Q_FF, r0, r1);
    }
}

static void eb_act_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    ebatch_job *j = ctx;
    for (int64_t k = b; k < e_; k++) {
        ebatch_item *it = &j->it[k];
        for (int i = 0; i < it->u->ntok; i++) {
            float *r = it->GU + (size_t)i * 2 * Q_FF;
            for (int c = 0; c < Q_FF; c++) r[c] = siluf(r[c]) * r[Q_FF + c];
            asterism_act_quantize(&it->da[i], r, Q_FF, it->dn.q.rot_block, it->dn.q.rot_seed);
        }
    }
}

static void eb_down_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    ebatch_job *j = ctx;
    const int per = Q_H / EB_CHUNK;
    for (int64_t k = b; k < e_; k++) {
        ebatch_item *it = &j->it[k / per];
        const int r0 = (int)(k % per) * EB_CHUNK, r1 = r0 + EB_CHUNK;
        const unit *u = it->u;
        if (u->ntok == 1) asterism_matvec_rows(&it->dn.q, it->da, it->D, r0, r1);
        else asterism_matmul_rows(&it->dn.q, it->da, u->ntok, it->D, Q_H, r0, r1);
        for (int i = 0; i < u->ntok; i++) {
            float *o = j->e->moe_out + (size_t)u->slot[i] * Q_H;
            const float w = u->w[i], *dt = it->D + (size_t)i * Q_H;
            for (int r = r0; r < r1; r++) o[r] = w * dt[r];
        }
    }
}

// compute the given units (blobs pinned) as one batch; quantized expert types only. The tokens' MoE inputs are
// quantized once for the gate|up rotation, which all experts of a layer share, by the gate|up dispatch; an expert
// with another rotation (not produced by the converter) is computed on its own.
void fwd_experts_batch(asterism_engine *e, const unit *const *us, const uint8_t *const *blobs, int nb, int n, const float *xin) {
    ebatch_item *it = e->eb_items;
    int ni = 0, rows = 0, qrot = -1, sl = 0;
    uint32_t qseed = 0;
    for (int i = 0; i < nb; i++) {
        ebatch_item *x = &it[ni];
        if (!q_bind_lin(&x->gu, e->expert_type, 2 * Q_FF, Q_H, blobs[i]) ||
            !q_bind_lin(&x->dn, e->expert_type, Q_H, Q_FF, blobs[i] + e->gu_bytes))
            asterism_die("expert blob is corrupt (expert %d)", us[i]->expert);
        if (qrot < 0) {
            qrot = x->gu.q.rot_block;
            qseed = x->gu.q.rot_seed;
            sl = fwd_mmg_slice(Q_H, qrot);
            for (int t = 0; t < n; t++) {
                if (sl) asterism_act_begin(&e->eb_xa[t], Q_H, qrot, qseed);
                else asterism_act_quantize(&e->eb_xa[t], xin + (size_t)t * Q_H, Q_H, qrot, qseed);
            }
        } else if (x->gu.q.rot_block != qrot || x->gu.q.rot_seed != qseed) {
            fwd_expert_compute(e, blobs[i], us[i], xin, e->moe_out);
            continue;
        }
        x->u = us[i];
        x->GU = e->eb_gu + (size_t)rows * 2 * Q_FF;
        x->D = e->eb_d + (size_t)rows * Q_H;
        for (int t = 0; t < us[i]->ntok; t++) {
            x->ga[t] = e->eb_xa[us[i]->tok[t]];
            x->da[t] = e->eb_acts[rows + t];
        }
        rows += us[i]->ntok;
        ni++;
    }
    if (!ni) return;
    ebatch_job j = {.e = e, .it = it, .ni = ni, .xin = xin, .nq = sl ? n * (Q_H / sl) : 0, .sl = sl};
    atomic_init(&j.qleft, j.nq);
    tp_for(e->tp, j.nq + (int64_t)ni * (2 * Q_FF / EB_CHUNK), 1, eb_gu_task, &j);
    tp_for(e->tp, ni, 1, eb_act_task, &j);
    tp_for(e->tp, (int64_t)ni * (Q_H / EB_CHUNK), 2, eb_down_task, &j);
}
