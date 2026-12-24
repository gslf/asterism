// Declare, encode and write GGUF tensors.
#define _GNU_SOURCE
#include "internal.h"

void convert_opts_default(convert_opts *o) {
    memset(o, 0, sizeof(*o));
    o->t_dense = ASTERISM_T_F16;
    o->t_hc = ASTERISM_T_F16;
    o->t_shared = ASTERISM_T_F16;
    o->t_router = ASTERISM_T_F16;
    o->t_ple = ASTERISM_T_F16;
    o->t_experts = ASTERISM_T_Q8G;
    o->t_head = ASTERISM_T_Q8G;
    o->t_head_screen = 0;     // none: the exact head is read whole (--screen Q4L for the two-stage head)
    o->t_embed = ASTERISM_T_Q8G;
    o->max_layers = Q_N_LAYER;
    o->rot8 = true;
}

uint64_t cvt_mat_bytes(int type, int rows, int cols) { return asterism_mat_bytes(type, rows, cols); }

void cvt_declare_mat(cvt *c, const char *name, int type, int rows, int cols) {
    uint64_t ne[2] = {(uint64_t)cols, (uint64_t)rows};
    gguf_w_tensor(c->w, name, (uint32_t)type, 2, ne, cvt_mat_bytes(type, rows, cols));
}

void cvt_declare_f32(cvt *c, const char *name, int n) {
    uint64_t ne[1] = {(uint64_t)n};
    gguf_w_tensor(c->w, name, ASTERISM_T_F32, 1, ne, (uint64_t)n * 4);
}

uint64_t convert_expert_blob_bytes(int type) {
    uint64_t b = cvt_mat_bytes(type, 2 * Q_FF, Q_H) + cvt_mat_bytes(type, Q_H, Q_FF);
    return ASTERISM_ALIGN_UP(b, 4096);
}

void cvt_put(cvt *c, const void *data, uint64_t n) {
    if (!gguf_w_data(c->w, data, n) || !gguf_w_tensor_done(c->w)) asterism_die("convert: write failed");
}

// Encode W (rows x cols, f32) as `type` into out (mat_bytes bytes). rot8: Hadamard-rotate Q8G as well.
// imp: optional per-column importance (mean squared input), which weights the quantization error.
void cvt_encode(const float *W, int rows, int cols, int type, bool rot8, int threads, const float *imp, void *out) {
    if (type == ASTERISM_T_F16) {
        uint16_t *h = out;
        for (size_t i = 0; i < (size_t)rows * cols; i++) h[i] = asterism_f32_to_f16(W[i]);
        return;
    }
    if (type == ASTERISM_T_F32) { memcpy(out, W, sizeof(float) * (size_t)rows * cols); return; }
    asterism_quant_params p = {.type = type, .rot_block = type == ASTERISM_T_Q8G ? (rot8 ? asterism_auto_rot_block(cols) : -1) : 0,
                          .threads = threads, .imatrix = imp};
    asterism_quantize(W, rows, cols, &p, out);
}

// dst: the GGUF name (for the importance matrix)
void cvt_write_mat(cvt *c, const char *src, const char *dst, int type, int rows, int cols, bool rot8) {
    int64_t r, cc;
    float *W = cvt_load(c->m, src, &r, &cc);
    if (r * cc != (int64_t)rows * cols) asterism_die("convert: %s has %lldx%lld, expected %dx%d", src, (long long)r, (long long)cc, rows, cols);
    const uint64_t nb = cvt_mat_bytes(type, rows, cols);
    void *buf = asterism_aligned(64, nb);
    cvt_encode(W, rows, cols, type, rot8, c->o->threads, cvt_imx_get(dst, cols), buf);
    cvt_put(c, buf, nb);
    asterism_aligned_free(buf);
    free(W);
}

// fuse two sources with the same input into one matrix (rows of a, then rows of b)
void cvt_write_fused(cvt *c, const char *sa, const char *sb, const char *dst, int type, int rows_each, int cols, bool rot8) {
    int64_t r, cc;
    float *A = cvt_load(c->m, sa, &r, &cc);
    float *B = cvt_load(c->m, sb, &r, &cc);
    float *AB = asterism_malloc(sizeof(float) * 2 * (size_t)rows_each * cols);
    memcpy(AB, A, sizeof(float) * (size_t)rows_each * cols);
    memcpy(AB + (size_t)rows_each * cols, B, sizeof(float) * (size_t)rows_each * cols);
    const uint64_t nb = cvt_mat_bytes(type, 2 * rows_each, cols);
    void *buf = asterism_aligned(64, nb);
    cvt_encode(AB, 2 * rows_each, cols, type, rot8, c->o->threads, cvt_imx_get(dst, cols), buf);
    cvt_put(c, buf, nb);
    asterism_aligned_free(buf); free(A); free(B); free(AB);
}

// small f32 tensor; zero_centered: the model multiplies by (1 + w), which is folded in here
void cvt_write_vec(cvt *c, const char *src, int n, bool zero_centered) {
    int64_t r, cc;
    float *f = cvt_load(c->m, src, &r, &cc);
    if (r * cc != n) asterism_die("convert: %s has %lld elements, expected %d", src, (long long)(r * cc), n);
    if (zero_centered) for (int i = 0; i < n; i++) f[i] += 1.0f;
    cvt_put(c, f, (uint64_t)n * 4);
    free(f);
}

void cvt_progress(cvt *c, const char *what) {
    fprintf(stderr, "asterism convert: [%7.1fs] %s\n", asterism_now() - c->t0, what);
}
