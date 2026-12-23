// ⁂ asterism vision: pictures into the embeddings of the model's image tokens.
//
// A picture (PNG or JPEG) is decoded, resized so both sides are multiples of 32 pixels within a pixel budget, cut into
// 16 x 16 patches (each seen as two equal frames: the encoder reads video too) and read by the model's vision encoder:
// a ViT of 27 blocks, 1152 wide, 16 heads, with 2D rotary positions and learned positions resampled to the grid.
// Its merger turns every 2 x 2 block of patches into one 2560-wide embedding, the input of one image token. The math
// follows the official code (transformers qwen4_exp); tests/ref_vision.py checks it.
//
// The weights live in a file of their own (asterism convert --vision), mapped and read only when a picture comes.
#define _GNU_SOURCE
#include "simd.h"
#include <math.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <turbojpeg.h>

#include "engine_internal.h"
#include "util.h"
#include "vmath.h"

#define V_MIN_PIXELS (256 * 256)
#define V_MAX_PIXELS (1024 * 640)    // ~640 tokens: on the reference laptop about 8 s of encoder and 17 s of prefill
#define V_MAX_DECODED (64 << 20)     // larger pictures are refused before they are decoded
#define V_EPS 1e-6f
#define V_ROPE_THETA 10000.0
#define V_QB 4                       // queries per attention tile
#define V_KB 16                      // keys per attention tile

/* ------------------------------------------------------------------ */
/* Weights                                                             */
/* ------------------------------------------------------------------ */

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

/* ------------------------------------------------------------------ */
/* Decoding and resizing                                               */
/* ------------------------------------------------------------------ */

static uint8_t *decode_png(const uint8_t *d, size_t n, int *w, int *h, char *err, size_t errlen) {
    png_image im;
    memset(&im, 0, sizeof(im));
    im.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&im, d, n)) { snprintf(err, errlen, "unreadable PNG: %s", im.message); return NULL; }
    if ((uint64_t)im.width * im.height > V_MAX_DECODED) {
        snprintf(err, errlen, "picture too large (%ux%u)", im.width, im.height);
        png_image_free(&im);
        return NULL;
    }
    bool alpha = (im.format & PNG_FORMAT_FLAG_ALPHA) != 0;
    im.format = alpha ? PNG_FORMAT_RGBA : PNG_FORMAT_RGB;
    uint8_t *rgb = asterism_malloc(PNG_IMAGE_SIZE(im));
    if (!png_image_finish_read(&im, NULL, rgb, 0, NULL)) {
        snprintf(err, errlen, "unreadable PNG: %s", im.message);
        png_image_free(&im);
        free(rgb);
        return NULL;
    }
    // The reference processor composites 8-bit channels over white before
    // resizing. libpng's background conversion blends in linear light.
    if (alpha) {
        for (size_t i = 0; i < (size_t)im.width * im.height; i++) {
            unsigned a = rgb[4 * i + 3];
            for (int c = 0; c < 3; c++)
                rgb[3 * i + c] = (rgb[4 * i + c] * a + 255 * (255 - a) + 127) / 255;
        }
    }
    *w = (int)im.width;
    *h = (int)im.height;
    return rgb;
}

static uint8_t *decode_jpeg(const uint8_t *d, size_t n, int *w, int *h, char *err, size_t errlen) {
    tjhandle t = tj3Init(TJINIT_DECOMPRESS);
    if (!t) { snprintf(err, errlen, "JPEG decoder unavailable"); return NULL; }
    tj3Set(t, TJPARAM_SCANLIMIT, 500);
    uint8_t *rgb = NULL;
    if (tj3DecompressHeader(t, d, n) == 0) {
        const int jw = tj3Get(t, TJPARAM_JPEGWIDTH), jh = tj3Get(t, TJPARAM_JPEGHEIGHT);
        if (jw > 0 && jh > 0 && (uint64_t)jw * jh <= V_MAX_DECODED) {
            rgb = asterism_malloc((size_t)jw * jh * 3);
            if (tj3Decompress8(t, d, n, rgb, 0, TJPF_RGB) == 0) { *w = jw; *h = jh; }
            else { free(rgb); rgb = NULL; }
        } else if (jw > 0 && jh > 0) {
            snprintf(err, errlen, "picture too large (%dx%d)", jw, jh);
            tj3Destroy(t);
            return NULL;
        }
    }
    if (!rgb) snprintf(err, errlen, "unreadable JPEG: %s", tj3GetErrorStr(t));
    tj3Destroy(t);
    return rgb;
}

// the official smart resize (factor 32, pixels within [V_MIN_PIXELS, V_MAX_PIXELS]), in tokens per side
static void grid_of(int w, int h, int *rows, int *cols) {
    const double f = 32;
    double hb = nearbyint(h / f) * f, wb = nearbyint(w / f) * f;   // Python's round: half to even
    if (hb * wb > V_MAX_PIXELS) {
        const double beta = sqrt((double)h * w / V_MAX_PIXELS);
        hb = fmax(f, floor(h / beta / f) * f);
        wb = fmax(f, floor(w / beta / f) * f);
    } else if (hb * wb < V_MIN_PIXELS) {
        const double beta = sqrt(V_MIN_PIXELS / ((double)h * w));
        hb = ceil(h * beta / f) * f;
        wb = ceil(w * beta / f) * f;
    }
    *rows = (int)(hb / f);
    *cols = (int)(wb / f);
    if (*rows < 1) *rows = 1;
    if (*cols < 1) *cols = 1;
    if (*rows > V_GRID_MAX) *rows = V_GRID_MAX;
    if (*cols > V_GRID_MAX) *cols = V_GRID_MAX;
}

static double cubic(double x) {   // Keys kernel, a = -0.5 (PIL and torch's antialiased bicubic)
    const double a = -0.5;
    x = fabs(x);
    if (x < 1) return ((a + 2) * x - (a + 3)) * x * x + 1;
    if (x < 2) return (((x - 5) * x + 8) * x - 4) * a;
    return 0;
}

// antialiased bicubic taps of one axis, as PIL computes them: output i reads inputs [lo[i], lo[i] + cnt[i])
typedef struct { int *lo, *cnt, k; float *w; } taps;

static taps taps_of(int in, int out) {
    const double scale = (double)in / out, fs = scale > 1 ? scale : 1, support = 2.0 * fs;
    taps t = {asterism_malloc(sizeof(int) * out), asterism_malloc(sizeof(int) * out), (int)ceil(support) * 2 + 1, NULL};
    if (t.k > 256) return t;   // see resize
    t.w = asterism_calloc((size_t)out * t.k, sizeof(float));
    for (int i = 0; i < out; i++) {
        const double c = (i + 0.5) * scale;
        int x0 = (int)(c - support + 0.5), x1 = (int)(c + support + 0.5);
        if (x0 < 0) x0 = 0;
        if (x1 > in) x1 = in;
        if (x1 - x0 > t.k) x1 = x0 + t.k;
        double sum = 0, w[256];
        for (int x = x0; x < x1; x++) sum += w[x - x0] = cubic((x - c + 0.5) / fs);
        t.lo[i] = x0;
        t.cnt[i] = x1 - x0;
        for (int x = 0; x < t.cnt[i]; x++) t.w[(size_t)i * t.k + x] = (float)(sum ? w[x] / sum : 0);
    }
    return t;
}

static void taps_free(taps *t) { free(t->lo); free(t->cnt); free(t->w); }

// src w x h RGB -> dst ow x oh RGB
static void resize(const uint8_t *src, int w, int h, uint8_t *dst, int ow, int oh) {
    taps tx = taps_of(w, ow), ty = taps_of(h, oh);
    if (tx.k > 256 || ty.k > 256) {   // shrinking more than 64 times: nearest pixels
        taps_free(&tx);
        taps_free(&ty);
        for (int y = 0; y < oh; y++)
            for (int x = 0; x < ow; x++)
                for (int c = 0; c < 3; c++) {
                    const int sy = (int)((y + 0.5) * h / oh), sx = (int)((x + 0.5) * w / ow);
                    dst[((size_t)y * ow + x) * 3 + c] = src[((size_t)sy * w + sx) * 3 + c];
                }
        return;
    }
    float *mid = asterism_malloc(sizeof(float) * (size_t)h * ow * 3);   // horizontal pass first
    for (int y = 0; y < h; y++)
        for (int x = 0; x < ow; x++) {
            float acc[3] = {0, 0, 0};
            const float *wt = tx.w + (size_t)x * tx.k;
            const uint8_t *s = src + ((size_t)y * w + tx.lo[x]) * 3;
            for (int k = 0; k < tx.cnt[x]; k++)
                for (int c = 0; c < 3; c++) acc[c] += wt[k] * s[k * 3 + c];
            for (int c = 0; c < 3; c++) mid[((size_t)y * ow + x) * 3 + c] = acc[c];
        }
    for (int y = 0; y < oh; y++)
        for (int x = 0; x < ow; x++) {
            float acc[3] = {0, 0, 0};
            const float *wt = ty.w + (size_t)y * ty.k;
            for (int k = 0; k < ty.cnt[y]; k++) {
                const float *m = mid + ((size_t)(ty.lo[y] + k) * ow + x) * 3;
                for (int c = 0; c < 3; c++) acc[c] += wt[k] * m[c];
            }
            for (int c = 0; c < 3; c++) {
                const float v = nearbyintf(acc[c]);
                dst[((size_t)y * ow + x) * 3 + c] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
        }
    free(mid);
    taps_free(&tx);
    taps_free(&ty);
}

// patches in the merger's order (2 x 2 blocks, row by row), each channel x 2 frames x 16 x 16, scaled to [-1, 1]
static float *patches(const uint8_t *rgb, int rows, int cols) {
    const int W = cols * 32, gh = rows * 2, gw = cols * 2;
    float *P = asterism_malloc(sizeof(float) * (size_t)gh * gw * V_PIN);
    int k = 0;
    for (int bh = 0; bh < rows; bh++)
        for (int bw = 0; bw < cols; bw++)
            for (int mh = 0; mh < 2; mh++)
                for (int mw = 0; mw < 2; mw++, k++) {
                    const int py = (bh * 2 + mh) * V_PATCH, px = (bw * 2 + mw) * V_PATCH;
                    float *p = P + (size_t)k * V_PIN;
                    for (int c = 0; c < 3; c++)
                        for (int t = 0; t < 2; t++)
                            for (int y = 0; y < V_PATCH; y++)
                                for (int x = 0; x < V_PATCH; x++)
                                    *p++ = rgb[((size_t)(py + y) * W + px + x) * 3 + c] * (1.0f / 255.0f) / 0.5f - 1.0f;
                }
    return P;
}

/* ------------------------------------------------------------------ */
/* The encoder                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    int P, Pp, gw;              // patches, padded to the key tile, patch grid width
    float *X, *Xn, *QKV, *U;    // [P][1152], [P][1152], [P][3456], [P][4352]
    float *Q, *Kt, *V;          // per head: Q [P][72], K transposed [72][Pp], V [Pp][72]
    float *A;                   // attention output [P][1152]
    const float *w, *b;         // layer norm weights
    float **scr;                // per thread: scores [V_QB][Pp]
} venc;

static void layer_norm(float *y, const float *x, const float *w, const float *b) {
    double s = 0, ss = 0;
    for (int i = 0; i < V_H; i++) s += x[i];
    const double mean = s / V_H;
    for (int i = 0; i < V_H; i++) ss += (x[i] - mean) * (x[i] - mean);
    const float r = (float)(1.0 / sqrt(ss / V_H + V_EPS));
    for (int i = 0; i < V_H; i++) y[i] = (float)(x[i] - mean) * r * w[i] + b[i];
}

static void ln_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    venc *v = ctx;
    for (int64_t t = b; t < e_; t++) layer_norm(v->Xn + (size_t)t * V_H, v->X + (size_t)t * V_H, v->w, v->b);
}

// patch (r, c) of the grid, from its index in the merger's order
static void patch_rc(int k, int gw, int *r, int *c) {
    const int blk = k / 4, in = k % 4, bw = gw / 2;
    *r = blk / bw * 2 + in / 2;
    *c = blk % bw * 2 + in % 2;
}

// q and k: bias, 2D rotary (dims [0, 18) turn with the row, [18, 36) with the column, each paired with the dim 36
// further), then q per head and k transposed per head; v per head
static float g_vinv[V_HD / 4];

static void qkv_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    venc *v = ctx;
    for (int64_t t = b; t < e_; t++) {
        int r, c;
        patch_rc((int)t, v->gw, &r, &c);
        float cs[V_HD / 2], sn[V_HD / 2];
        for (int i = 0; i < V_HD / 2; i++) {
            const float a = (float)(i < V_HD / 4 ? r : c) * g_vinv[i % (V_HD / 4)];
            cs[i] = cosf(a);
            sn[i] = sinf(a);
        }
        const float *row = v->QKV + (size_t)t * 3 * V_H;
        for (int h = 0; h < V_NH; h++) {
            const float *q = row + h * V_HD, *k = row + V_H + h * V_HD, *vv = row + 2 * V_H + h * V_HD;
            float *qo = v->Q + ((size_t)h * v->P + t) * V_HD;
            float *kt = v->Kt + (size_t)h * V_HD * v->Pp;
            float *vo = v->V + ((size_t)h * v->Pp + t) * V_HD;
            for (int i = 0; i < V_HD / 2; i++) {
                const int j = i + V_HD / 2;
                qo[i] = q[i] * cs[i] - q[j] * sn[i];
                qo[j] = q[j] * cs[i] + q[i] * sn[i];
                kt[(size_t)i * v->Pp + t] = k[i] * cs[i] - k[j] * sn[i];
                kt[(size_t)j * v->Pp + t] = k[j] * cs[i] + k[i] * sn[i];
            }
            memcpy(vo, vv, sizeof(float) * V_HD);
        }
    }
}

// one head, V_QB queries: scores against every key (4 x 16 tiles over K transposed), softmax, weighted values
static void att_task(void *ctx, int64_t b, int64_t e_, int tid) {
    venc *v = ctx;
    const int nqb = (v->P + V_QB - 1) / V_QB, Pp = v->Pp;
    const float scale = 1.0f / sqrtf((float)V_HD);
    float *S = v->scr[tid];
    for (int64_t task = b; task < e_; task++) {
        const int h = (int)(task / nqb), q0 = (int)(task % nqb) * V_QB;
        const int nq = v->P - q0 < V_QB ? v->P - q0 : V_QB;
        const float *Q = v->Q + ((size_t)h * v->P + q0) * V_HD, *Kt = v->Kt + (size_t)h * V_HD * Pp;
        const float *Vh = v->V + (size_t)h * Pp * V_HD;
        float q[V_QB][V_HD];
        for (int i = 0; i < V_QB; i++)
            for (int d = 0; d < V_HD; d++) q[i][d] = i < nq ? Q[(size_t)i * V_HD + d] * scale : 0;
        for (int k0 = 0; k0 < Pp; k0 += V_KB) {
            __m256 acc[V_QB][2];
            for (int i = 0; i < V_QB; i++) acc[i][0] = acc[i][1] = _mm256_setzero_ps();
            for (int d = 0; d < V_HD; d++) {
                const __m256 k0v = _mm256_loadu_ps(Kt + (size_t)d * Pp + k0), k1v = _mm256_loadu_ps(Kt + (size_t)d * Pp + k0 + 8);
                for (int i = 0; i < V_QB; i++) {
                    const __m256 qv = _mm256_set1_ps(q[i][d]);
                    acc[i][0] = _mm256_fmadd_ps(qv, k0v, acc[i][0]);
                    acc[i][1] = _mm256_fmadd_ps(qv, k1v, acc[i][1]);
                }
            }
            for (int i = 0; i < V_QB; i++) {
                _mm256_storeu_ps(S + (size_t)i * Pp + k0, acc[i][0]);
                _mm256_storeu_ps(S + (size_t)i * Pp + k0 + 8, acc[i][1]);
            }
        }
        for (int i = 0; i < nq; i++) {
            float *s = S + (size_t)i * Pp;
            softmax_inplace(s, v->P);   // the padded keys are left out
            __m256 o[V_HD / 8];
            for (int d = 0; d < V_HD / 8; d++) o[d] = _mm256_setzero_ps();
            for (int k = 0; k < v->P; k++) {
                const __m256 w = _mm256_set1_ps(s[k]);
                const float *vr = Vh + (size_t)k * V_HD;
                for (int d = 0; d < V_HD / 8; d++) o[d] = _mm256_fmadd_ps(w, _mm256_loadu_ps(vr + d * 8), o[d]);
            }
            float *out = v->A + (size_t)(q0 + i) * V_H + h * V_HD;
            for (int d = 0; d < V_HD / 8; d++) _mm256_storeu_ps(out + d * 8, o[d]);
        }
    }
}

typedef struct { float *Y; int ld, n; const float *bias; int act; } bias_job;   // act: 0 none, 1 gelu tanh, 2 gelu erf

static void bias_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    bias_job *j = ctx;
    for (int64_t t = b; t < e_; t++) {
        float *y = j->Y + (size_t)t * j->ld;
        for (int i = 0; i < j->n; i++) {
            const float x = y[i] + j->bias[i];
            if (j->act == 1) y[i] = 0.5f * x * (1.0f + tanhf(0.7978845608028654f * (x + 0.044715f * x * x * x)));
            else if (j->act == 2) y[i] = 0.5f * x * (1.0f + erff(x * 0.7071067811865476f));
            else y[i] = x;
        }
    }
}

// Y = X W^T (+ bias, activation) for n rows, in chunks the matrix kernels take
static void vmm(asterism_engine *e, const lin *W, const float *X, int ldx, int n, float *Y, int ldy, const float *bias, int act) {
    for (int r = 0; r < n; r += Q_MAX_T)
        q_lin_mm(e, W, X + (size_t)r * ldx, ldx, n - r < Q_MAX_T ? n - r : Q_MAX_T, Y + (size_t)r * ldy, ldy);
    bias_job j = {Y, ldy, W->rows, bias, act};
    tp_for(e->tp, n, 8, bias_task, &j);
}

typedef struct { float *X; const float *D; int n; } add_job;
static void add_task(void *ctx, int64_t b, int64_t e_, int tid) {
    (void)tid;
    add_job *j = ctx;
    for (int64_t i = b; i < e_; i++) j->X[i] += j->D[i];
}

// embeddings [rows * cols][Q_H] of a picture resized to rows x cols blocks of 32 pixels
static float *encode(asterism_engine *e, const uint8_t *rgb, int rows, int cols) {
    const q_vision *w = e->vision;
    if (!g_vinv[0])
        for (int i = 0; i < V_HD / 4; i++) g_vinv[i] = (float)(1.0 / pow(V_ROPE_THETA, (double)(2 * i) / (V_HD / 2)));
    venc v = {0};
    v.P = rows * cols * 4;
    v.Pp = (v.P + V_KB - 1) / V_KB * V_KB;
    v.gw = cols * 2;
    const int P = v.P, gh = rows * 2;
    float *pix = patches(rgb, rows, cols);
    v.X = asterism_malloc(sizeof(float) * (size_t)P * V_H);
    v.Xn = asterism_malloc(sizeof(float) * (size_t)P * V_H);
    v.A = asterism_malloc(sizeof(float) * (size_t)P * V_H);
    v.QKV = asterism_malloc(sizeof(float) * (size_t)P * 3 * V_H);
    v.U = asterism_malloc(sizeof(float) * (size_t)P * V_FF);
    v.Q = asterism_malloc(sizeof(float) * (size_t)V_NH * P * V_HD);
    v.Kt = asterism_calloc((size_t)V_NH * V_HD * v.Pp, sizeof(float));
    v.V = asterism_calloc((size_t)V_NH * v.Pp * V_HD, sizeof(float));
    const int nthr = tp_size(e->tp);
    v.scr = asterism_calloc((size_t)nthr, sizeof(float *));
    for (int i = 0; i < nthr; i++) v.scr[i] = asterism_aligned(64, sizeof(float) * V_QB * v.Pp);

    // patches, then the learned positions resampled to the grid (bilinear, corners aligned)
    vmm(e, &w->patch, pix, V_PIN, P, v.X, V_H, w->patch_b, 0);
    free(pix);
    for (int k = 0; k < P; k++) {
        int r, c;
        patch_rc(k, v.gw, &r, &c);
        const float sr = gh > 1 ? (float)r * (V_POS_SIDE - 1) / (gh - 1) : 0, sc = v.gw > 1 ? (float)c * (V_POS_SIDE - 1) / (v.gw - 1) : 0;
        const int r0 = (int)floorf(sr), c0 = (int)floorf(sc);
        const float fr = sr - r0, fc = sc - c0;
        const int r1 = r0 + 1 < V_POS_SIDE ? r0 + 1 : V_POS_SIDE - 1, c1 = c0 + 1 < V_POS_SIDE ? c0 + 1 : V_POS_SIDE - 1;
        const float *p00 = w->pos + ((size_t)r0 * V_POS_SIDE + c0) * V_H, *p01 = w->pos + ((size_t)r0 * V_POS_SIDE + c1) * V_H;
        const float *p10 = w->pos + ((size_t)r1 * V_POS_SIDE + c0) * V_H, *p11 = w->pos + ((size_t)r1 * V_POS_SIDE + c1) * V_H;
        const float w00 = (1 - fr) * (1 - fc), w01 = (1 - fr) * fc, w10 = fr * (1 - fc), w11 = fr * fc;
        float *x = v.X + (size_t)k * V_H;
        for (int i = 0; i < V_H; i++) x[i] += w00 * p00[i] + w01 * p01[i] + w10 * p10[i] + w11 * p11[i];
    }
    const int nqb = (P + V_QB - 1) / V_QB;
    for (int l = 0; l < V_DEPTH; l++) {
        const v_block *B = &w->B[l];
        v.w = B->ln1_w;
        v.b = B->ln1_b;
        tp_for(e->tp, P, 8, ln_task, &v);
        vmm(e, &B->qkv, v.Xn, V_H, P, v.QKV, 3 * V_H, B->qkv_b, 0);
        tp_for(e->tp, P, 8, qkv_task, &v);
        tp_for(e->tp, (int64_t)V_NH * nqb, 2, att_task, &v);
        vmm(e, &B->o, v.A, V_H, P, v.Xn, V_H, B->o_b, 0);
        add_job aj = {v.X, v.Xn, 0};
        tp_for(e->tp, (int64_t)P * V_H, 4096, add_task, &aj);
        v.w = B->ln2_w;
        v.b = B->ln2_b;
        tp_for(e->tp, P, 8, ln_task, &v);
        vmm(e, &B->up, v.Xn, V_H, P, v.U, V_FF, B->up_b, 1);
        vmm(e, &B->down, v.U, V_FF, P, v.Xn, V_H, B->down_b, 0);
        tp_for(e->tp, (int64_t)P * V_H, 4096, add_task, &aj);
    }
    // merger: every patch normalized, each 2 x 2 block as one row of 4608
    v.w = w->mln_w;
    v.b = w->mln_b;
    tp_for(e->tp, P, 8, ln_task, &v);
    const int T = P / 4;
    vmm(e, &w->mup, v.Xn, V_MH, T, v.U, V_MH, w->mup_b, 2);
    float *out = asterism_malloc(sizeof(float) * (size_t)T * Q_H);
    vmm(e, &w->mdown, v.U, V_MH, T, out, Q_H, w->mdown_b, 0);

    for (int i = 0; i < nthr; i++) asterism_aligned_free(v.scr[i]);
    free(v.scr);
    free(v.X); free(v.Xn); free(v.A); free(v.QKV); free(v.U); free(v.Q); free(v.Kt); free(v.V);
    return out;
}

/* ------------------------------------------------------------------ */
/* Pictures of the prompts                                             */
/* ------------------------------------------------------------------ */

static uint64_t bytes_hash(const uint8_t *d, size_t n) {
    uint64_t h = q_splitmix64(n);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t x;
        memcpy(&x, d + i, 8);
        h = q_splitmix64(h ^ x);
    }
    uint64_t x = 0;
    memcpy(&x, d + i, n - i);
    return q_splitmix64(h ^ x) | 1;   // never 0 (a free slot)
}

static int32_t token_id(uint64_t hash, int rows, int cols, int k) {
    return Q_VOCAB + (int32_t)((uint32_t)(rows - 1) << 24 | (uint32_t)(cols - 1) << 18 | (uint32_t)(q_splitmix64(hash + (uint64_t)k) >> 46));
}

static int write_ids(const q_image *im, int32_t *ids, int cap, char *err, size_t errlen) {
    const int n = im->rows * im->cols;
    if (n > cap) { snprintf(err, errlen, "no room for the picture's %d tokens", n); return -1; }
    for (int k = 0; k < n; k++) ids[k] = token_id(im->hash, im->rows, im->cols, k);
    return n;
}

int engine_image(asterism_engine *e, const uint8_t *data, size_t n, int32_t *ids, int cap, char *err, size_t errlen) {
    if (!e->vision) { snprintf(err, errlen, "this model reads no pictures: its vision encoder is missing (asterism convert --vision)"); return -1; }
    const uint64_t hash = bytes_hash(data, n);
    pthread_mutex_lock(&e->img_mu);
    for (int i = 0; i < Q_IMG_MAX; i++)
        if (e->img[i].hash == hash) {
            q_image *im = &e->img[i];
            const int r = write_ids(im, ids, cap, err, errlen);
            if (r > 0) { im->pins++; im->used = asterism_now(); }
            pthread_mutex_unlock(&e->img_mu);
            return r;
        }
    pthread_mutex_unlock(&e->img_mu);

    int w = 0, h = 0;
    uint8_t *src = n >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8) ? decode_png(data, n, &w, &h, err, errlen)
                 : n >= 3 && !memcmp(data, "\xff\xd8\xff", 3) ? decode_jpeg(data, n, &w, &h, err, errlen)
                 : NULL;
    if (!src) {
        if (!(n >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8)) && !(n >= 3 && !memcmp(data, "\xff\xd8\xff", 3)))
            snprintf(err, errlen, "pictures must be PNG or JPEG");
        return -1;
    }
    q_image im = {.hash = hash};
    grid_of(w, h, &im.rows, &im.cols);
    im.rgb = asterism_malloc((size_t)im.rows * 32 * im.cols * 32 * 3);
    resize(src, w, h, im.rgb, im.cols * 32, im.rows * 32);
    free(src);
    im.first = token_id(hash, im.rows, im.cols, 0);
    im.pins = 1;
    im.used = asterism_now();

    pthread_mutex_lock(&e->img_mu);
    int slot = -1;
    for (int i = 0; i < Q_IMG_MAX; i++)   // the same first id twice would mix two pictures up: the new one wins
        if (e->img[i].hash && e->img[i].first == im.first) slot = i;
    for (int i = 0; i < Q_IMG_MAX && slot < 0; i++)
        if (!e->img[i].hash) slot = i;
    for (int i = 0; i < Q_IMG_MAX && slot < 0; i++)   // else the least recently used one no request holds
        if (!e->img[i].pins && (slot < 0 || e->img[i].used < e->img[slot].used)) slot = i;
    int r = -1;
    if (slot < 0 || e->img[slot].pins) snprintf(err, errlen, "too many pictures at once (at most %d)", Q_IMG_MAX);
    else {
        free(e->img[slot].rgb);
        free(e->img[slot].emb);
        e->img[slot] = im;
        im.rgb = NULL;
        r = write_ids(&e->img[slot], ids, cap, err, errlen);
        if (r < 0) e->img[slot].pins = 0;
    }
    pthread_mutex_unlock(&e->img_mu);
    free(im.rgb);
    return r;
}

void engine_images_done(asterism_engine *e, const int32_t *ids, int n) {
    pthread_mutex_lock(&e->img_mu);
    for (int p = 0; p < n; p++) {
        if (!q_is_image(ids[p]) || (p > 0 && q_is_image(ids[p - 1]))) continue;
        for (int i = 0; i < Q_IMG_MAX; i++)
            if (e->img[i].hash && e->img[i].first == ids[p] && e->img[i].pins > 0) { e->img[i].pins--; break; }
    }
    pthread_mutex_unlock(&e->img_mu);
}

// the embedding of the image token at hist[p]; the picture is encoded the first time one of its tokens is read
void q_image_embedding(asterism_engine *e, int p, float *out) {
    const int32_t *hist = e->hist;
    const int n = q_img_rows(hist[p]) * q_img_cols(hist[p]);
    int s = p;
    while (s > 0 && q_is_image(hist[s - 1])) s--;
    const int k = (p - s) % n;
    const int32_t first = hist[p - k];
    pthread_mutex_lock(&e->img_mu);
    q_image *im = NULL;
    for (int i = 0; i < Q_IMG_MAX; i++)
        if (e->img[i].hash && e->img[i].first == first) im = &e->img[i];
    if (im && !im->emb && im->rgb) {
        uint8_t *rgb = im->rgb;
        const int rows = im->rows, cols = im->cols;
        im->pins++;
        pthread_mutex_unlock(&e->img_mu);
        const double t0 = asterism_now();
        float *emb = encode(e, rgb, rows, cols);
        const double dt = asterism_now() - t0;
        LOGI("picture %dx%d read in %.2f s (%d tokens)", cols * 32, rows * 32, dt, rows * cols);
        pthread_mutex_lock(&e->img_mu);
        im->emb = emb;
        free(im->rgb);
        im->rgb = NULL;
        im->pins--;
        e->img_encoded++;
        e->img_seconds += dt;
    }
    if (im && im->emb && k < im->rows * im->cols) memcpy(out, im->emb + (size_t)k * Q_H, sizeof(float) * Q_H);
    else {
        memset(out, 0, sizeof(float) * Q_H);
        LOGI("picture of token %d at %d is gone: read as zeros", first, p);
    }
    pthread_mutex_unlock(&e->img_mu);
}
