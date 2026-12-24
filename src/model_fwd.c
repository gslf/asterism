// Run one decode or prefill chunk and commit the recurrent state.
#define _GNU_SOURCE
#include "forward/internal.h"

// All heads finished. S buffers hold [after token, after draft 1, ...].
// Put the last one in st and align the others with the convolution checkpoints.
void fwd_finish_snapshots(asterism_engine *e) {
    float *p = e->st.S;
    for (int i = 0; i < e->snap_n; i++) {
        float *next = e->snap[i].S;
        e->snap[i].S = p;
        p = next;
    }
    e->st.S = p;
}

void q_forward(asterism_engine *e, const int32_t *tokens, int n, const int *logits_rows, int n_logits, float *out_logits) {
    if (e->snap_n && (e->snap_n != n - 1 || e->snap_n > Q_SPEC_MAX)) asterism_die("invalid verify batch");
    if (n > Q_MAX_T) asterism_die("q_forward: %d tokens > %d", n, Q_MAX_T);
    if (e->n_past + n > e->ctx) asterism_die("q_forward: context full (%d + %d > %d)", e->n_past, n, e->ctx);
    const int p0 = e->n_past;
    memcpy(e->hist + p0, tokens, sizeof(int32_t) * n);
    fwd_fill_positions(e, p0, n);
    uint64_t t0 = diag_tsc();
    for (int t = 0; t < n; t++) {
        float x[Q_H];
        fwd_embed_at(e, p0 + t, tokens[t], x);
        for (int s = 0; s < Q_HC; s++) memcpy(e->X + (size_t)t * Q_HCW + s * Q_H, x, sizeof(x));
    }
    diag_add(DG_EMBED, -1, t0, (uint64_t)n * Q_H, 0);
    static FILE *dump;  // validation: ASTERISM_DUMP_HIDDEN=file appends the 4H residual after every layer
    static int dump_init;
    if (!dump_init) {
        dump_init = 1;
        const char *pth = getenv("ASTERISM_DUMP_HIDDEN");
        if (pth && *pth) dump = fopen(pth, "wb");
    }
    for (int l = 0; l < e->n_layer; l++) {
        q_layer *L = &e->L[l];
        if (l == Q_PLE_LAYER && e->ple.present) {
            t0 = diag_tsc();
            fwd_ple_forward(e, n, p0, e->X);
            diag_add(DG_OTHER, l, t0, q_lin_bytes(&e->ple.key) + q_lin_bytes(&e->ple.value), 0);
        }
        t0 = diag_tsc();
        fwd_hc_in(e, &L->ahc, n, e->X, e->xin, e->inj);
        diag_add(DG_ATTN_NORM, l, t0, q_lin_bytes(&L->ahc.down) + q_lin_bytes(&L->ahc.up), 0);
        t0 = diag_tsc();
        if (q_is_attn(l)) {
            fwd_qsa_block(e, L, q_attn_index(l), n, p0, e->xin, e->y);
            diag_add(DG_ATTN_CORE, l, t0, q_lin_bytes(&L->at_q) + q_lin_bytes(&L->at_kv) + q_lin_bytes(&L->at_idx) + q_lin_bytes(&L->at_o), 0);
        } else {
            fwd_dn_block(e, l, n, e->xin, e->y);
            diag_add(DG_ATTN_CORE, l, t0, q_lin_bytes(&L->dn_qkv) + q_lin_bytes(&L->dn_z) + q_lin_bytes(&L->dn_out), 0);
        }
        fwd_hc_out(n, e->X, e->inj, e->y);
        t0 = diag_tsc();
        fwd_hc_in(e, &L->mhc, n, e->X, e->xin, e->inj);
        diag_add(DG_FFN_NORM, l, t0, q_lin_bytes(&L->mhc.down) + q_lin_bytes(&L->mhc.up), 0);
        fwd_moe_block(e, L, l, n, e->xin, e->y);
        fwd_hc_out(n, e->X, e->inj, e->y);
        if (dump) { fwrite(e->X, sizeof(float), (size_t)n * Q_HCW, dump); fflush(dump); }
    }
    if (e->snap_n) fwd_finish_snapshots(e);
    e->n_past += n;
    memcpy(e->x_last, e->X + (size_t)(n - 1) * Q_HCW, sizeof(float) * Q_HCW);
    if (e->ec) ec_tick(e->ec, n);
    if (n_logits <= 0) return;
    q_head(e, &e->mixer, e->X, n, logits_rows, n_logits, out_logits);
}
