// Allocate and reset the scratch space shared by forward operators.
#define _GNU_SOURCE
#include "internal.h"

void q_scratch_alloc(asterism_engine *e) {
    const size_t T = Q_MAX_T;
    e->X = asterism_aligned(64, sizeof(float) * T * Q_HCW);
    e->X2 = asterism_aligned(64, sizeof(float) * T * Q_HCW);
    e->Xn = asterism_aligned(64, sizeof(float) * T * Q_QPROJ); // 4H normed residual; attention q | gate (2 x 6144)
    e->xin = asterism_aligned(64, sizeof(float) * T * Q_H);
    e->y = asterism_aligned(64, sizeof(float) * T * Q_H);
    e->inj = asterism_aligned(64, sizeof(float) * T * Q_HC);
    e->tmp = asterism_aligned(64, sizeof(float) * T * Q_DN_VAL);
    e->tmp2 = asterism_aligned(64, sizeof(float) * T * Q_DN_VAL);
    e->big = asterism_aligned(64, sizeof(float) * T * Q_QPROJ);
    e->dn_ab = asterism_aligned(64, sizeof(float) * T * 2 * Q_DN_NV);
    e->dn_g = asterism_aligned(64, sizeof(float) * T * Q_DN_NV);
    e->dn_beta = asterism_aligned(64, sizeof(float) * T * Q_DN_NV);
    e->ex_x = asterism_aligned(64, sizeof(float) * T * Q_H);
    e->moe_out = asterism_aligned(64, sizeof(float) * T * Q_TOPK * Q_H);
    e->eb_items = asterism_calloc(EB_MAX, sizeof(ebatch_item));
    e->eb_gu = asterism_aligned(64, sizeof(float) * EB_MAX * 2 * Q_FF);
    e->eb_d = asterism_aligned(64, sizeof(float) * EB_MAX * Q_H);
    e->eb_acts = asterism_calloc(EB_MAX, sizeof(asterism_act));
    for (int i = 0; i < EB_MAX; i++) asterism_act_alloc(&e->eb_acts[i], Q_FF);
    e->eb_xa = asterism_calloc(8, sizeof(asterism_act));
    for (int i = 0; i < 8; i++) asterism_act_alloc(&e->eb_xa[i], Q_H);
    e->ex_gu = asterism_aligned(64, sizeof(float) * T * 2 * Q_FF);
    e->ex_d = asterism_aligned(64, sizeof(float) * T * Q_H);
    e->units = asterism_calloc(Q_N_EXPERT, sizeof(unit));
    e->acts = asterism_calloc(T, sizeof(asterism_act));
    for (size_t i = 0; i < T; i++) asterism_act_alloc(&e->acts[i], Q_HCW);
    const int nthr = tp_size(e->tp);
    e->att_scr = asterism_calloc((size_t)nthr, sizeof(float *));
    const size_t scr = 2 * ((size_t)e->ctx / Q_IDX_BLOCK + 2) + Q_SEL_MAX + 64;
    for (int i = 0; i < nthr; i++) e->att_scr[i] = asterism_aligned(64, sizeof(float) * scr);
    e->att_sel = asterism_aligned(64, sizeof(int32_t) * T * Q_SEL_MAX);
    e->att_nsel = asterism_calloc(T, sizeof(int));
    e->rpos = asterism_malloc(sizeof(int32_t[3]) * (T + Q_IDX_BLOCK));
    e->gemm_tb = asterism_calloc((size_t)nthr, sizeof(uint8_t *));
    e->gemm_tmp = asterism_calloc((size_t)nthr, sizeof(float *));
    for (int i = 0; i < nthr; i++) {
        e->gemm_tb[i] = asterism_aligned(64, asterism_gemm_tilebuf_bytes(Q_HCW));
        e->gemm_tmp[i] = asterism_aligned(64, sizeof(float) * Q_HCW + 64);
    }
    asterism_xq_alloc(&e->gemm_x, Q_MAX_T, Q_HCW);
    for (int i = 0; i < 256; i++) e->e4m3[i] = asterism_e4m3_to_f32((uint8_t)i);
}

void q_scratch_free(asterism_engine *e) {
    asterism_aligned_free(e->X); asterism_aligned_free(e->X2); asterism_aligned_free(e->Xn); asterism_aligned_free(e->xin); asterism_aligned_free(e->y); asterism_aligned_free(e->inj); asterism_aligned_free(e->tmp); asterism_aligned_free(e->tmp2); asterism_aligned_free(e->big);
    asterism_aligned_free(e->ex_x); asterism_aligned_free(e->ex_gu); asterism_aligned_free(e->ex_d); free(e->units); asterism_aligned_free(e->moe_out);
    for (int i = 0; i < EB_MAX; i++) asterism_act_free(&e->eb_acts[i]);
    for (int i = 0; i < 8; i++) asterism_act_free(&e->eb_xa[i]);
    free(e->eb_items); asterism_aligned_free(e->eb_gu); asterism_aligned_free(e->eb_d); free(e->eb_acts); free(e->eb_xa);
    asterism_aligned_free(e->dn_ab); asterism_aligned_free(e->dn_g); asterism_aligned_free(e->dn_beta);
    for (int i = 0; i < Q_MAX_T; i++) asterism_act_free(&e->acts[i]);
    free(e->acts);
    const int nthr = tp_size(e->tp);
    for (int i = 0; i < nthr; i++) { asterism_aligned_free(e->att_scr[i]); asterism_aligned_free(e->gemm_tb[i]); asterism_aligned_free(e->gemm_tmp[i]); }
    free(e->att_scr); free(e->gemm_tb); free(e->gemm_tmp);
    asterism_aligned_free(e->att_sel); free(e->att_nsel); free(e->rpos);
    asterism_xq_free(&e->gemm_x);
}

void q_state_reset(asterism_engine *e) {
    memset(e->st.S, 0, sizeof(float) * (size_t)Q_N_DN * Q_DN_NV * Q_DN_DK * Q_DN_DV);
    memset(e->st.conv, 0, sizeof(float) * (size_t)Q_N_DN * (Q_DN_KS - 1) * Q_DN_CONV);
    memset(e->st.ple_conv, 0, sizeof(float) * 9 * Q_HCW);
    e->n_past = 0;
    e->mtp_valid = 0;
}
