// Decode, resize and normalize image patches.
#define _GNU_SOURCE
#include "internal.h"

uint8_t *vit_decode_png(const uint8_t *d, size_t n, int *w, int *h, char *err, size_t errlen) {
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

uint8_t *vit_decode_jpeg(const uint8_t *d, size_t n, int *w, int *h, char *err, size_t errlen) {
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
void vit_grid_of(int w, int h, int *rows, int *cols) {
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
void vit_resize(const uint8_t *src, int w, int h, uint8_t *dst, int ow, int oh) {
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
float *vit_patches(const uint8_t *rgb, int rows, int cols) {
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
