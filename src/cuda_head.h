// Optional CUDA module ABI. All buffers are caller-owned except the opaque device context.
#ifndef ASTERISM_CUDA_HEAD_H
#define ASTERISM_CUDA_HEAD_H
#include <stdint.h>
#include "quant.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef void *asterism_gpu_create(int type, int rows, int cols, const void *weights,
                             const uint16_t *scales, const uint8_t *lut, int vnni, char *message, int cap);
enum { ASTERISM_GPU_BATCH = 4 };
typedef struct { const void *x; const float *scales, *bsum; } asterism_gpu_input;
typedef int asterism_gpu_submit(void *ctx, const asterism_gpu_input *inputs, int n);
typedef int asterism_gpu_finish(void *ctx, float *y, int stride, int n);
typedef int asterism_gpu_gather(void *ctx, const float *x, const int32_t *ids, int count, float *out);
enum { ASTERISM_MOE_TOKENS = 512, ASTERISM_MOE_ROUTES = 10 * ASTERISM_MOE_TOKENS };
typedef struct asterism_gpu_route { int slot, token, output; float weight; } asterism_gpu_route;
typedef void *asterism_moe_workspace(size_t blob, size_t down, int vnni);
typedef int asterism_moe_reserve(void *ctx, int max_slots);
typedef int asterism_mix_load(void *ctx, int id, const void *down, const void *up);
typedef int asterism_mix_submit(void *ctx, int id, const float *xn, int n);
typedef int asterism_moe_shared(void *ctx, int layer, const void *gu, const void *down);
typedef int asterism_moe_upload(void *ctx, int slot, const void *blob);
typedef int asterism_moe_submit(void *ctx, const asterism_gpu_route *routes, int count, const float *x, int tokens);
typedef const float *asterism_moe_finish(void *ctx);
typedef void *asterism_gemm_create(int max_tokens, int max_rows, int max_cols);
typedef int asterism_gemm_compute(void *context, void *matrix, const int8_t *q, const float *scales,
                             int n, float *out);
typedef void asterism_gpu_destroy(void *ctx);
#ifdef __cplusplus
}
#endif
#endif
