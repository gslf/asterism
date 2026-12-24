// Map the vision tower and bind its weights.
#define _GNU_SOURCE
#include "internal.h"

static const float *vvec(gguf_file *g, const char *name, uint64_t n, char *err, size_t errlen) {
    const gguf_tensor *t = gguf_find_tensor(g, name);
    uint64_t ne = 1;
    for (uint32_t i = 0; t && i < t->n_dims; i++) ne *= t->ne[i];
    if (!t || t->type != ASTERISM_T_F32 || ne != n) { snprintf(err, errlen, "vision: %s missing or unexpected", name); return NULL; }
    return (const float *)t->data;
}

static bool vlin(gguf_file *g, lin *m, const char *name, int rows, int cols, char *err, size_t errlen) {
    const gguf_tensor *t = gguf_find_tensor(g, name);
    if (!t || t->ne[0] != (uint64_t)cols || t->ne[1] != (uint64_t)rows || !q_bind_lin(m, (int)t->type, rows, cols, t->data)) {
        snprintf(err, errlen, "vision: %s is not a %dx%d matrix", name, rows, cols);
        return false;
    }
    return true;
}

bool q_vision_open(asterism_engine *e, const char *path, char *err, size_t errlen) {
    gguf_file *g = gguf_open(path, err, errlen);
    if (!g) return false;
    q_vision *v = asterism_calloc(1, sizeof(*v));
    v->g = g;
    bool ok = !strcmp(gguf_get_str(g, "general.architecture", ""), Q_ARCH ".vision");
    if (!ok) snprintf(err, errlen, "%s is not the vision encoder of %s", path, Q_ARCH);
    char n[64];
#define VV(dst, size, ...) (ok = ok && (snprintf(n, sizeof(n), __VA_ARGS__), (dst = vvec(g, n, size, err, errlen)) != NULL))
#define VL(dst, r, c, ...) (ok = ok && (snprintf(n, sizeof(n), __VA_ARGS__), vlin(g, &dst, n, r, c, err, errlen)))
    VL(v->patch, V_H, V_PIN, "v.patch");
    VV(v->patch_b, V_H, "v.patch.b");
    VV(v->pos, V_POS_SIDE * V_POS_SIDE * V_H, "v.pos");
    for (int l = 0; l < V_DEPTH; l++) {
        v_block *B = &v->B[l];
        VV(B->ln1_w, V_H, "v.%d.ln1.w", l);
        VV(B->ln1_b, V_H, "v.%d.ln1.b", l);
        VL(B->qkv, 3 * V_H, V_H, "v.%d.qkv", l);
        VV(B->qkv_b, 3 * V_H, "v.%d.qkv.b", l);
        VL(B->o, V_H, V_H, "v.%d.o", l);
        VV(B->o_b, V_H, "v.%d.o.b", l);
        VV(B->ln2_w, V_H, "v.%d.ln2.w", l);
        VV(B->ln2_b, V_H, "v.%d.ln2.b", l);
        VL(B->up, V_FF, V_H, "v.%d.up", l);
        VV(B->up_b, V_FF, "v.%d.up.b", l);
        VL(B->down, V_H, V_FF, "v.%d.down", l);
        VV(B->down_b, V_H, "v.%d.down.b", l);
    }
    VV(v->mln_w, V_H, "v.merge.ln.w");
    VV(v->mln_b, V_H, "v.merge.ln.b");
    VL(v->mup, V_MH, V_MH, "v.merge.up");
    VV(v->mup_b, V_MH, "v.merge.up.b");
    VL(v->mdown, Q_H, V_MH, "v.merge.down");
    VV(v->mdown_b, Q_H, "v.merge.down.b");
#undef VV
#undef VL
    if (!ok) { gguf_close(g); free(v); return false; }
    e->vision = v;
    return true;
}

void q_vision_close(asterism_engine *e) {
    for (int i = 0; i < Q_IMG_MAX; i++) { free(e->img[i].rgb); free(e->img[i].emb); }
    memset(e->img, 0, sizeof(e->img));
    if (!e->vision) return;
    gguf_close(e->vision->g);
    free(e->vision);
    e->vision = NULL;
}

bool engine_has_vision(asterism_engine *e) { return e->vision != NULL; }
