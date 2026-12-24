// Map each transformer block to its output tensors.
#define _GNU_SOURCE
#include "internal.h"

void cvt_declare_hc(cvt *c, const char *k, bool inject) {
    char n[96];
    snprintf(n, sizeof(n), "%s.norm", k); cvt_declare_f32(c, n, Q_HCW);
    snprintf(n, sizeof(n), "%s.down", k); cvt_declare_mat(c, n, c->o->t_hc, Q_HC_RANK, Q_HCW);
    snprintf(n, sizeof(n), "%s.up", k); cvt_declare_mat(c, n, c->o->t_hc, Q_HCW, Q_HC_RANK);
    if (inject) { snprintf(n, sizeof(n), "%s.inject", k); cvt_declare_mat(c, n, ASTERISM_T_F32, Q_HC, Q_HCW); }
}

// dst: "blk.N" or "mtp.blk"
void cvt_declare_block(cvt *c, const char *dst, bool attn, bool ple) {
    const convert_opts *o = c->o;
    char n[96];
#define D(suffix) (snprintf(n, sizeof(n), "%s." suffix, dst), n)
    cvt_declare_hc(c, D("ahc"), true);
    cvt_declare_hc(c, D("mhc"), true);
    if (attn) {
        cvt_declare_mat(c, D("at.q"), o->t_dense, Q_QPROJ, Q_H);
        cvt_declare_mat(c, D("at.kv"), o->t_dense, 2 * Q_KV, Q_H);
        cvt_declare_mat(c, D("at.idx"), o->t_dense, Q_IDX_PROJ, Q_H);
        cvt_declare_mat(c, D("at.o"), o->t_dense, Q_H, Q_NH * Q_HD);
        cvt_declare_f32(c, D("at.q_norm"), Q_HD);
        cvt_declare_f32(c, D("at.k_norm"), Q_HD);
        cvt_declare_f32(c, D("at.iq_norm"), Q_IDX_HD);
        cvt_declare_f32(c, D("at.ik_norm"), Q_IDX_HD);
    } else {
        cvt_declare_mat(c, D("dn.qkv"), o->t_dense, Q_DN_CONV, Q_H);
        cvt_declare_mat(c, D("dn.z"), o->t_dense, Q_DN_VAL, Q_H);
        cvt_declare_mat(c, D("dn.ab"), ASTERISM_T_F32, 2 * Q_DN_NV, Q_H);
        cvt_declare_mat(c, D("dn.conv"), ASTERISM_T_F32, Q_DN_CONV, Q_DN_KS);
        cvt_declare_f32(c, D("dn.A_log"), Q_DN_NV);
        cvt_declare_f32(c, D("dn.dt_bias"), Q_DN_NV);
        cvt_declare_f32(c, D("dn.norm"), Q_DN_DV);
        cvt_declare_mat(c, D("dn.out"), o->t_dense, Q_H, Q_DN_VAL);
    }
    cvt_declare_mat(c, D("router"), o->t_router, Q_N_EXPERT, Q_H);
    cvt_declare_mat(c, D("sh.gate_up"), o->t_shared, 2 * Q_SHARED_FF, Q_H);
    cvt_declare_mat(c, D("sh.down"), o->t_shared, Q_H, Q_SHARED_FF);
    cvt_declare_f32(c, D("sh.gate"), Q_H);
#undef D
    if (ple) {
        cvt_declare_mat(c, "ple.key", o->t_ple, Q_HCW, Q_H);
        cvt_declare_mat(c, "ple.value", o->t_ple, Q_H, Q_H);
        cvt_declare_f32(c, "ple.norm_key", Q_HCW);
        cvt_declare_f32(c, "ple.norm_query", Q_HCW);
        cvt_declare_f32(c, "ple.norm_conv", Q_HCW);
        cvt_declare_mat(c, "ple.conv", ASTERISM_T_F32, Q_HCW, Q_PLE_CONV_K);
    }
}

// src: the checkpoint prefix of the module ("model.language_model.layers.N." or "mtp.layers.0.")
// dst: the GGUF prefix ("blk.N.ahc", "mixer", ...)
void cvt_write_hc(cvt *c, const char *src, const char *dst, bool inject) {
    const convert_opts *o = c->o;
    char n[256], d[96];
    snprintf(n, sizeof(n), "%shc_norm.weight", src); cvt_write_vec(c, n, Q_HCW, true);
    snprintf(n, sizeof(n), "%sinput_mix_weight_down.weight", src); snprintf(d, sizeof(d), "%s.down", dst);
    cvt_write_mat(c, n, d, o->t_hc, Q_HC_RANK, Q_HCW, o->rot8);
    snprintf(n, sizeof(n), "%sinput_mix_weight_up.weight", src); snprintf(d, sizeof(d), "%s.up", dst);
    cvt_write_mat(c, n, d, o->t_hc, Q_HCW, Q_HC_RANK, o->rot8);
    if (inject) { snprintf(n, sizeof(n), "%sblock_inject_weight.weight", src); cvt_write_mat(c, n, NULL, ASTERISM_T_F32, Q_HC, Q_HCW, false); }
}

void cvt_write_block(cvt *c, const char *src, const char *dst, bool attn, bool ple) {
    const convert_opts *o = c->o;
    char n[256], n2[256], d[96];
#define S(suffix) (snprintf(n, sizeof(n), "%s" suffix, src), n)
#define S2(suffix) (snprintf(n2, sizeof(n2), "%s" suffix, src), n2)
#define D(suffix) (snprintf(d, sizeof(d), "%s." suffix, dst), d)
    cvt_write_hc(c, S("attn_hyper_connection."), D("ahc"), true);
    cvt_write_hc(c, S("mlp_hyper_connection."), D("mhc"), true);
    if (attn) {
        cvt_write_mat(c, S("self_attn.q_proj.weight"), D("at.q"), o->t_dense, Q_QPROJ, Q_H, o->rot8);
        cvt_write_fused(c, S("self_attn.k_proj.weight"), S2("self_attn.v_proj.weight"), D("at.kv"), o->t_dense, Q_KV, Q_H, o->rot8);
        cvt_write_mat(c, S("self_attn.indexer.index_qk_proj.weight"), D("at.idx"), o->t_dense, Q_IDX_PROJ, Q_H, o->rot8);
        cvt_write_mat(c, S("self_attn.o_proj.weight"), D("at.o"), o->t_dense, Q_H, Q_NH * Q_HD, o->rot8);
        cvt_write_vec(c, S("self_attn.q_norm.weight"), Q_HD, true);
        cvt_write_vec(c, S("self_attn.k_norm.weight"), Q_HD, true);
        cvt_write_vec(c, S("self_attn.indexer.q_layernorm.weight"), Q_IDX_HD, true);
        cvt_write_vec(c, S("self_attn.indexer.k_layernorm.weight"), Q_IDX_HD, true);
    } else {
        cvt_write_mat(c, S("linear_attn.in_proj_qkv.weight"), D("dn.qkv"), o->t_dense, Q_DN_CONV, Q_H, o->rot8);
        cvt_write_mat(c, S("linear_attn.in_proj_z.weight"), D("dn.z"), o->t_dense, Q_DN_VAL, Q_H, o->rot8);
        // a | b fused and kept f32: they set every head's decay and update strength
        cvt_write_fused(c, S("linear_attn.in_proj_a.weight"), S2("linear_attn.in_proj_b.weight"), NULL, ASTERISM_T_F32, Q_DN_NV, Q_H, false);
        cvt_write_mat(c, S("linear_attn.conv1d.weight"), NULL, ASTERISM_T_F32, Q_DN_CONV, Q_DN_KS, false);
        cvt_write_vec(c, S("linear_attn.A_log"), Q_DN_NV, false);
        cvt_write_vec(c, S("linear_attn.dt_bias"), Q_DN_NV, false);
        cvt_write_vec(c, S("linear_attn.norm.weight"), Q_DN_DV, false);
        cvt_write_mat(c, S("linear_attn.out_proj.weight"), D("dn.out"), o->t_dense, Q_H, Q_DN_VAL, o->rot8);
    }
    cvt_write_mat(c, S("mlp.gate.weight"), D("router"), o->t_router, Q_N_EXPERT, Q_H, o->rot8);
    cvt_write_fused(c, S("mlp.shared_expert.gate_proj.weight"), S2("mlp.shared_expert.up_proj.weight"), D("sh.gate_up"), o->t_shared,
                Q_SHARED_FF, Q_H, o->rot8);
    cvt_write_mat(c, S("mlp.shared_expert.down_proj.weight"), D("sh.down"), o->t_shared, Q_H, Q_SHARED_FF, o->rot8);
    cvt_write_vec(c, S("mlp.shared_expert_gate.weight"), Q_H, false);
    if (ple) {
        cvt_write_mat(c, S("ple.key_proj.weight"), "ple.key", o->t_ple, Q_HCW, Q_H, o->rot8);
        cvt_write_mat(c, S("ple.value_proj.weight"), "ple.value", o->t_ple, Q_H, Q_H, o->rot8);
        cvt_write_vec(c, S("ple.norm_key.weight"), Q_HCW, true);
        cvt_write_vec(c, S("ple.norm_query.weight"), Q_HCW, true);
        cvt_write_vec(c, S("ple.norm_conv.weight"), Q_HCW, true);
        cvt_write_mat(c, S("ple.conv1d.weight"), NULL, ASTERISM_T_F32, Q_HCW, Q_PLE_CONV_K, false);
    }
#undef S
#undef S2
#undef D
}
