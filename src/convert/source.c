// Read source tensors and decode low-precision scales.
#define _GNU_SOURCE
#include "internal.h"

static void wait_available(st_model *m, const st_tensor *t) {
    int waited = 0;
    while (!st_available(m, t)) {
        if (waited % 60 == 0) fprintf(stderr, "asterism convert: waiting for %s to download...\n", t->name);
        sleep(5);
        waited += 5;
        st_refresh(m);
    }
}

const st_tensor *cvt_need(st_model *m, const char *fmt, ...) {
    char name[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(name, sizeof(name), fmt, ap);
    va_end(ap);
    const st_tensor *t = st_find(m, name);
    if (!t) asterism_die("convert: missing source tensor %s", name);
    wait_available(m, t);
    return t;
}

uint8_t *cvt_read_all(st_model *m, const st_tensor *t) {
    uint8_t *b = asterism_malloc(t->nbytes ? t->nbytes : 1);
    if (!st_read(m, t, b)) asterism_die("convert: read failed for %s", t->name);
    return b;
}

static float e4m3_lut[256];

// Any float-like source tensor as f32. FP8 E4M3 weights are multiplied by their BF16 weight_scale_inv,
// one per 128x128 block.
float *cvt_load(st_model *m, const char *name, int64_t *rows_out, int64_t *cols_out) {
    const st_tensor *t = cvt_need(m, "%s", name);
    const int64_t n = st_numel(t);
    const int64_t rows = t->ndim >= 2 ? t->shape[0] : 1, cols = t->ndim >= 2 ? n / t->shape[0] : n;
    uint8_t *b = cvt_read_all(m, t);
    float *f = asterism_malloc(sizeof(float) * (size_t)n);
    switch (t->dtype) {
    case ST_F32: memcpy(f, b, sizeof(float) * (size_t)n); break;
    case ST_BF16: for (int64_t i = 0; i < n; i++) f[i] = asterism_bf16_to_f32(((uint16_t *)b)[i]); break;
    case ST_F16: for (int64_t i = 0; i < n; i++) f[i] = asterism_f16_to_f32(((uint16_t *)b)[i]); break;
    case ST_F8_E4M3: {
        char sname[600];
        snprintf(sname, sizeof(sname), "%s_scale_inv", name);
        const st_tensor *st = st_find(m, sname);
        float *sc = NULL;
        int64_t sr = 1, scn = 1;
        if (st) sc = cvt_load(m, sname, &sr, &scn);
        const int64_t br = st ? (rows + sr - 1) / sr : rows, bc = st ? (cols + scn - 1) / scn : cols;
        for (int64_t r = 0; r < rows; r++)
            for (int64_t c = 0; c < cols; c++) {
                float v = e4m3_lut[b[r * cols + c]];
                if (sc) v *= sc[(r / br) * scn + c / bc];
                f[r * cols + c] = v;
            }
        free(sc);
        break;
    }
    default: asterism_die("convert: %s has unexpected dtype %s", name, st_dtype_name(t->dtype));
    }
    free(b);
    if (rows_out) *rows_out = rows;
    if (cols_out) *cols_out = cols;
    return f;
}

void cvt_init_scales(void) {
    for (int i = 0; i < 256; i++) e4m3_lut[i] = asterism_e4m3_to_f32((uint8_t)i);
}
