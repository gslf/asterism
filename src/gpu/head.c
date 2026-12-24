// Project vocabulary rows and prefill tiles on a shared device context.
#include "internal.h"

struct gpu_head {
    module lib;
    void *ctx;
    asterism_gpu_submit *submit;
    asterism_gpu_finish *finish;
    asterism_gpu_gather *gather;
    asterism_gpu_destroy *destroy;
};

gpu_head *gpu_open(const lin *w, bool verbose) {
#ifdef ASTERISM_CPU_ONLY
    return NULL;
#endif
    if (w->type != ASTERISM_T_F16 && w->type != ASTERISM_T_F32 && w->type != ASTERISM_T_Q4L && w->type != ASTERISM_T_Q8G) return NULL;
    module lib = gpu_load_module();
    if (!lib) { LOGV("CUDA module unavailable"); return NULL; }
    asterism_gpu_create *create = (asterism_gpu_create *)symbol(lib, "asterism_cuda_create");
    asterism_gpu_submit *submit = (asterism_gpu_submit *)symbol(lib, "asterism_cuda_submit");
    asterism_gpu_finish *finish = (asterism_gpu_finish *)symbol(lib, "asterism_cuda_finish");
    asterism_gpu_gather *gather = (asterism_gpu_gather *)symbol(lib, "asterism_cuda_gather");
    asterism_gpu_destroy *destroy = (asterism_gpu_destroy *)symbol(lib, "asterism_cuda_destroy");
    if (!create || !submit || !finish || !gather || !destroy) { unload(lib); return NULL; }
    const void *weights = w->type == ASTERISM_T_F16 ? (const void *)w->h :
                          w->type == ASTERISM_T_F32 ? (const void *)w->f : (const void *)w->q.q;
    char msg[256] = "out of memory";
    void *ctx = create(w->type, w->rows, w->cols, weights, w->q.d, w->q.lut, strstr(asterism_kernel_isa(), "VNNI") != NULL, msg, sizeof(msg));
    if (!ctx) { LOGI("CUDA projection unavailable (%s), using CPU", msg); unload(lib); return NULL; }
    gpu_head *g = asterism_malloc(sizeof(*g));
    *g = (gpu_head){lib, ctx, submit, finish, gather, destroy};
    if (verbose) LOGI("CUDA device: %s", msg);
    return g;
}

bool gpu_submit(gpu_head *g, const lin *w, asterism_act *acts, const float *x, int stride, int n) {
    if (n < 1 || n > ASTERISM_GPU_BATCH) return false;
    asterism_gpu_input inputs[ASTERISM_GPU_BATCH];
    for (int i = 0; i < n; i++) {
        const float *row = x + (size_t)i * stride;
        if (w->type == ASTERISM_T_F16 || w->type == ASTERISM_T_F32) inputs[i] = (asterism_gpu_input){row, NULL, NULL};
        else {
            asterism_act *a = &acts[i];
            asterism_act_quantize(a, row, w->cols, w->q.rot_block, w->q.rot_seed);
            inputs[i] = (asterism_gpu_input){a->q, a->s, a->bsum};
        }
    }
    return g->submit(g->ctx, inputs, n);
}

bool gpu_finish(gpu_head *g, float *out, int stride, int n) { return g->finish(g->ctx, out, stride, n); }

bool gpu_gather(gpu_head *g, const float *x, const int32_t *ids, int count, float *out) {
    return g->gather(g->ctx, x, ids, count, out);
}

void gpu_close(gpu_head *g) {
    if (!g) return;
    g->destroy(g->ctx);
    unload(g->lib);
    free(g);
}

struct gpu_prefill {
    void *ctx;
    asterism_gemm_compute *run;
    asterism_gpu_destroy *destroy;
};

gpu_prefill *gpu_prefill_open(gpu_head *g, int tokens, int rows, int cols) {
    asterism_gemm_create *create = (asterism_gemm_create *)symbol(g->lib,"asterism_cuda_gemm_create");
    asterism_gemm_compute *run = (asterism_gemm_compute *)symbol(g->lib,"asterism_cuda_gemm_compute");
    asterism_gpu_destroy *destroy = (asterism_gpu_destroy *)symbol(g->lib,"asterism_cuda_gemm_destroy");
    if (!create || !run || !destroy) return NULL;
    void *ctx = create(tokens, rows, cols);
    if (!ctx) return NULL;
    gpu_prefill *p = asterism_malloc(sizeof(*p));
    *p = (gpu_prefill){ctx,run,destroy};
    return p;
}
bool gpu_prefill_run(gpu_prefill *p, gpu_head *g, const asterism_xq *x, float *out) {
    return p->run(p->ctx,g->ctx,x->q,x->s,x->n,out);
}
void gpu_prefill_close(gpu_prefill *p) {
    if (p) { p->destroy(p->ctx); free(p); }
}
