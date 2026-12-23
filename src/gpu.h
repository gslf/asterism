#ifndef ASTERISM_GPU_H
#define ASTERISM_GPU_H
#include "engine_internal.h"
#include "cuda_head.h"
bool gpu_module_present(void);
bool gpu_capacity(uint64_t *available, int *capability);
void gpu_measure(double *compute, double *bandwidth);
typedef struct gpu_head gpu_head;
gpu_head *gpu_open(const lin *w, bool verbose);
bool gpu_submit(gpu_head *g, const lin *w, asterism_act *acts, const float *x, int stride, int n);
bool gpu_finish(gpu_head *g, float *out, int stride, int n);
bool gpu_gather(gpu_head *g, const float *x, const int32_t *ids, int count, float *out);
typedef struct gpu_expert_cache gpu_expert_cache;
gpu_expert_cache *gpu_experts_open(asterism_engine *e, int keys, uint64_t host_cache_bytes);
void gpu_experts_close(gpu_expert_cache *g);
void gpu_mixer_load(gpu_expert_cache *g,hcw *w,int id);
bool gpu_mixer_submit(gpu_expert_cache *g,int id,const float *x,int n);
bool gpu_expert_shared(gpu_expert_cache *g, int layer, const lin *gu, const lin *dn);
int gpu_expert_prefill_budget(const gpu_expert_cache *g);
int gpu_expert_resident(const gpu_expert_cache *g);
bool gpu_expert_cached(const gpu_expert_cache *g, int key);
int gpu_expert_slot(gpu_expert_cache *g, int key);
void gpu_expert_admit(gpu_expert_cache *g, int key, const void *blob, bool warm);
int gpu_experts_submit(gpu_expert_cache *g, const asterism_gpu_route *jobs, int count, const float *x, int n);
const float *gpu_experts_finish(gpu_expert_cache *g);
typedef struct gpu_prefill gpu_prefill;
gpu_prefill *gpu_prefill_open(gpu_head *g, int tokens, int rows, int cols);
bool gpu_prefill_run(gpu_prefill *p, gpu_head *g, const asterism_xq *x, float *out);
void gpu_prefill_close(gpu_prefill *p);
void gpu_close(gpu_head *g);
#endif
