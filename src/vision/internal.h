#ifndef ASTERISM_INTERNAL_VIT_H
#define ASTERISM_INTERNAL_VIT_H

#include "../simd.h"
#include <math.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <turbojpeg.h>

#include "../engine_internal.h"
#include "../util.h"
#include "../vmath.h"

#define V_MIN_PIXELS (256 * 256)
#define V_MAX_PIXELS (1024 * 640)    // ~640 tokens: on the reference laptop about 8 s of encoder and 17 s of prefill
#define V_MAX_DECODED (64 << 20)     // larger pictures are refused before they are decoded
#define V_EPS 1e-6f
#define V_ROPE_THETA 10000.0
#define V_QB 4                       // queries per attention tile
#define V_KB 16                      // keys per attention tile

// pixels.c
uint8_t *vit_decode_png(const uint8_t *d, size_t n, int *w, int *h, char *err, size_t errlen);
uint8_t *vit_decode_jpeg(const uint8_t *d, size_t n, int *w, int *h, char *err, size_t errlen);
void vit_grid_of(int w, int h, int *rows, int *cols);
void vit_resize(const uint8_t *src, int w, int h, uint8_t *dst, int ow, int oh);
float *vit_patches(const uint8_t *rgb, int rows, int cols);

// encoder.c
float *vit_encode(asterism_engine *e, const uint8_t *rgb, int rows, int cols);

#endif
