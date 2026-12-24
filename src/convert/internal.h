#ifndef ASTERISM_INTERNAL_CVT_H
#define ASTERISM_INTERNAL_CVT_H

#include "../convert.h"

#include <math.h>
#include <omp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../gguf.h"
#include "../model.h"
#include "../quant.h"
#include "../safetensors.h"
#include "../tokenizer.h"
#include "../util.h"

#define SRC "model.language_model."
typedef struct {
    gguf_writer *w;
    st_model *m;
    const convert_opts *o;
    double t0;
} cvt;

void cvt_init_scales(void);

// source.c
const st_tensor *cvt_need(st_model *m, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
uint8_t *cvt_read_all(st_model *m, const st_tensor *t);
float *cvt_load(st_model *m, const char *name, int64_t *rows_out, int64_t *cols_out);

// importance.c
void cvt_imx_load(const char *path);
const float *cvt_imx_get(const char *name, int cols);

// writer.c
uint64_t cvt_mat_bytes(int type, int rows, int cols);
void cvt_declare_mat(cvt *c, const char *name, int type, int rows, int cols);
void cvt_declare_f32(cvt *c, const char *name, int n);
void cvt_put(cvt *c, const void *data, uint64_t n);
void cvt_encode(const float *W, int rows, int cols, int type, bool rot8, int threads, const float *imp, void *out);
void cvt_write_mat(cvt *c, const char *src, const char *dst, int type, int rows, int cols, bool rot8);
void cvt_write_fused(cvt *c, const char *sa, const char *sb, const char *dst, int type, int rows_each, int cols, bool rot8);
void cvt_write_vec(cvt *c, const char *src, int n, bool zero_centered);
void cvt_progress(cvt *c, const char *what);

// layer.c
void cvt_declare_hc(cvt *c, const char *k, bool inject);
void cvt_declare_block(cvt *c, const char *dst, bool attn, bool ple);
void cvt_write_hc(cvt *c, const char *src, const char *dst, bool inject);
void cvt_write_block(cvt *c, const char *src, const char *dst, bool attn, bool ple);

#endif
