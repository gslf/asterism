// Convert the vision tower into its own mapped file.
#define _GNU_SOURCE
#include "internal.h"

#define VSRC "model.visual."

typedef struct { const char *src, *dst; int rows, cols; bool mat; } vtensor;

static int vision_list(vtensor *v) {
    int n = 0;
    static char names[V_DEPTH * 12][2][64];
    int k = 0;
#define VT(s, d, r, c, m) (v[n++] = (vtensor){s, d, r, c, m})
    VT(VSRC "patch_embed.proj.weight", "v.patch", V_H, V_PIN, true);
    VT(VSRC "patch_embed.proj.bias", "v.patch.b", 1, V_H, false);
    VT(VSRC "pos_embed.weight", "v.pos", V_POS_SIDE * V_POS_SIDE, V_H, false);
    static const struct { const char *s, *d; int r, c; bool m; } blk[] = {
        {"norm1.weight", "ln1.w", 1, V_H, false}, {"norm1.bias", "ln1.b", 1, V_H, false},
        {"attn.qkv.weight", "qkv", 3 * V_H, V_H, true}, {"attn.qkv.bias", "qkv.b", 1, 3 * V_H, false},
        {"attn.proj.weight", "o", V_H, V_H, true}, {"attn.proj.bias", "o.b", 1, V_H, false},
        {"norm2.weight", "ln2.w", 1, V_H, false}, {"norm2.bias", "ln2.b", 1, V_H, false},
        {"mlp.linear_fc1.weight", "up", V_FF, V_H, true}, {"mlp.linear_fc1.bias", "up.b", 1, V_FF, false},
        {"mlp.linear_fc2.weight", "down", V_H, V_FF, true}, {"mlp.linear_fc2.bias", "down.b", 1, V_H, false},
    };
    for (int l = 0; l < V_DEPTH; l++)
        for (size_t i = 0; i < sizeof(blk) / sizeof(blk[0]); i++, k++) {
            snprintf(names[k][0], 64, VSRC "blocks.%d.%s", l, blk[i].s);
            snprintf(names[k][1], 64, "v.%d.%s", l, blk[i].d);
            VT(names[k][0], names[k][1], blk[i].r, blk[i].c, blk[i].m);
        }
    VT(VSRC "merger.norm.weight", "v.merge.ln.w", 1, V_H, false);
    VT(VSRC "merger.norm.bias", "v.merge.ln.b", 1, V_H, false);
    VT(VSRC "merger.linear_fc1.weight", "v.merge.up", V_MH, V_MH, true);
    VT(VSRC "merger.linear_fc1.bias", "v.merge.up.b", 1, V_MH, false);
    VT(VSRC "merger.linear_fc2.weight", "v.merge.down", Q_H, V_MH, true);
    VT(VSRC "merger.linear_fc2.bias", "v.merge.down.b", 1, Q_H, false);
#undef VT
    return n;
}

int convert_vision(const char *src_dir, const char *out_path) {
    char err[512];
    st_model *m = st_open(src_dir, err, sizeof(err));
    if (!m) { fprintf(stderr, "asterism convert: %s\n", err); return 1; }
    cvt c = {.m = m, .t0 = asterism_now()};
    c.w = gguf_writer_new(out_path, 4096);
    if (!c.w) { fprintf(stderr, "asterism convert: cannot create %s\n", out_path); return 1; }
    gguf_w_str(c.w, "general.architecture", Q_ARCH ".vision");
    gguf_w_str(c.w, "asterism.version", ASTERISM_VERSION);
    vtensor v[V_DEPTH * 12 + 16];
    const int n = vision_list(v);
    for (int i = 0; i < n; i++) {
        if (v[i].mat) cvt_declare_mat(&c, v[i].dst, ASTERISM_T_F16, v[i].rows, v[i].cols);
        else if (v[i].rows == 1) cvt_declare_f32(&c, v[i].dst, v[i].cols);
        else {
            uint64_t ne[2] = {(uint64_t)v[i].cols, (uint64_t)v[i].rows};
            gguf_w_tensor(c.w, v[i].dst, ASTERISM_T_F32, 2, ne, (uint64_t)v[i].rows * v[i].cols * 4);
        }
    }
    if (!gguf_w_header(c.w)) asterism_die("convert: header write failed");
    for (int i = 0; i < n; i++) {
        int64_t r, cc;
        float *f = cvt_load(m, v[i].src, &r, &cc);
        if (r * cc != (int64_t)v[i].rows * v[i].cols) asterism_die("convert: %s has %lld elements, expected %d x %d", v[i].src, (long long)(r * cc), v[i].rows, v[i].cols);
        if (v[i].mat) {
            const uint64_t nb = cvt_mat_bytes(ASTERISM_T_F16, v[i].rows, v[i].cols);
            void *buf = asterism_aligned(64, nb);
            cvt_encode(f, v[i].rows, v[i].cols, ASTERISM_T_F16, false, 1, NULL, buf);
            cvt_put(&c, buf, nb);
            asterism_aligned_free(buf);
        } else cvt_put(&c, f, (uint64_t)v[i].rows * v[i].cols * 4);
        free(f);
    }
    if (!gguf_writer_close(c.w)) asterism_die("convert: finalize failed");
    cvt_progress(&c, "vision encoder done");
    st_close(m);
    return 0;
}
