// Draft the next token using the auxiliary prediction layer.
#define _GNU_SOURCE
#include "internal.h"

typedef struct { const float *X; int ldx; float *Xn; const float *w; } mtp_norm_job;
static void mtp_norm_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    mtp_norm_job *j = ctx;
    for (int64_t r = b; r < e_; r++) {          // row r = token r / 4, stream r % 4
        const int t = (int)(r / Q_HC), s = (int)(r % Q_HC);
        rmsnorm(j->Xn + (size_t)r * Q_H, j->X + (size_t)t * j->ldx + s * Q_H, j->w + s * Q_H, Q_H);
    }
}

// Slots p0 .. p0+n-1 of the MTP layer: the main residual X[t] (after layer 47, before the mixer) of position p0+t
// with the token at position p0+t+1. Writes the MTP residual to e->X2 (input of a chained draft step) and logits
// for the requested rows.
void q_mtp_forward(asterism_engine *e, const float *X, int ldx, const int32_t *next, int n, int p0, const int *logits_rows,
                   int n_logits, float *out_logits) {
    if (n > Q_MAX_T) asterism_die("q_mtp_forward: %d tokens > %d", n, Q_MAX_T);
    const diag_phase phase = g_diag.phase;
    diag_set_phase(PH_DRAFT);
    g_diag.phase_tokens[PH_DRAFT] += (uint64_t)n;
    q_mtp *M = &e->mtp;
    uint64_t t0 = diag_tsc();
    // X0 = [fc_hidden . (rmsnorm(X_s) * norm_hid_s)]_s : 4n rows of H through one H x H matrix
    mtp_norm_job nj = {X, ldx, e->Xn, M->norm_hid};
    tp_for(e->tp, (int64_t)n * Q_HC, 4, mtp_norm_task, &nj);
    for (int r = 0; r < n * Q_HC; r += Q_MAX_T)  // activation scratch holds Q_MAX_T rows
        fwd_lin_mm(e, &M->fc_hid, e->Xn + (size_t)r * Q_H, Q_H, n * Q_HC - r < Q_MAX_T ? n * Q_HC - r : Q_MAX_T,
               e->X2 + (size_t)r * Q_H, Q_H);
    // + fc_embedding . (rmsnorm(embed(next)) * norm_emb) on every stream (unit-weight combine)
    float *em = e->tmp2, *ef = e->y;
    for (int t = 0; t < n; t++) {
        float x[Q_H];
        fwd_embed_at(e, p0 + t + 1, next[t], x);
        rmsnorm(em + (size_t)t * Q_H, x, M->norm_emb, Q_H);
    }
    fwd_fill_positions(e, p0, n);
    fwd_lin_mm(e, &M->fc_emb, em, Q_H, n, ef, Q_H);
    for (int t = 0; t < n; t++)
        for (int s = 0; s < Q_HC; s++) {
            float *xs = e->X2 + (size_t)t * Q_HCW + s * Q_H;
            for (int i = 0; i < Q_H; i++) xs[i] += ef[(size_t)t * Q_H + i];
        }
    diag_add(DG_DRAFT, -1, t0, q_lin_bytes(&M->fc_hid) + q_lin_bytes(&M->fc_emb), 0);
    q_layer *L = &M->L;
    const int l = e->n_layer;                   // the MTP layer's index in the expert cache and in diagnostics
    t0 = diag_tsc();
    fwd_hc_in(e, &L->ahc, n, e->X2, e->xin, e->inj);
    diag_add(DG_ATTN_NORM, l, t0, q_lin_bytes(&L->ahc.down) + q_lin_bytes(&L->ahc.up), 0);
    t0 = diag_tsc();
    fwd_qsa_block(e, L, Q_N_ATTN, n, p0, e->xin, e->y);
    diag_add(DG_ATTN_CORE, l, t0, q_lin_bytes(&L->at_q) + q_lin_bytes(&L->at_kv) + q_lin_bytes(&L->at_idx) + q_lin_bytes(&L->at_o), 0);
    fwd_hc_out(n, e->X2, e->inj, e->y);
    t0 = diag_tsc();
    fwd_hc_in(e, &L->mhc, n, e->X2, e->xin, e->inj);
    diag_add(DG_FFN_NORM, l, t0, q_lin_bytes(&L->mhc.down) + q_lin_bytes(&L->mhc.up), 0);
    fwd_moe_block(e, L, l, n, e->xin, e->y);
    fwd_hc_out(n, e->X2, e->inj, e->y);
    if (n_logits > 0) q_head(e, &M->mixer, e->X2, n, logits_rows, n_logits, out_logits);
    diag_set_phase(phase);
}
