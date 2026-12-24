// Manage expert residency, admission and routed jobs on the device.
#include "internal.h"

struct gpu_expert_cache {
    module lib;
    void *ctx;
    asterism_mix_load *mix_load;
    asterism_mix_submit *mix_submit;
    asterism_moe_shared *shared;
    asterism_moe_upload *upload;
    asterism_moe_submit *submit;
    asterism_moe_finish *finish;
    asterism_gpu_destroy *destroy;
    int capacity, used;
    int *slots, *keys;
    uint32_t *visits, rng;
    size_t down;
    bool failed;
};

gpu_expert_cache *gpu_experts_open(asterism_engine *e, int keys, uint64_t host_cache_bytes) {
#ifdef ASTERISM_CPU_ONLY
    return NULL;
#endif
    const char *mode = getenv("ASTERISM_CUDA");
    if ((mode && !strcmp(mode,"0")) || e->imx_path || e->expert_type != ASTERISM_T_Q4L) return NULL;
    module lib = gpu_load_module();
    if (!lib) return NULL;
    gpu_expert_cache *g = asterism_calloc(1, sizeof(*g));
    g->lib = lib;
    asterism_moe_workspace *workspace = (asterism_moe_workspace *)symbol(lib,"asterism_cuda_moe_workspace");
    asterism_moe_reserve *reserve = (asterism_moe_reserve *)symbol(lib,"asterism_cuda_moe_reserve");
    g->destroy = (asterism_gpu_destroy *)symbol(lib,"asterism_cuda_moe_destroy");
    g->mix_load = (asterism_mix_load *)symbol(lib,"asterism_cuda_mix_load");
    g->mix_submit = (asterism_mix_submit *)symbol(lib,"asterism_cuda_mix_submit");
    g->shared = (asterism_moe_shared *)symbol(lib,"asterism_cuda_moe_shared");
    g->upload = (asterism_moe_upload *)symbol(lib,"asterism_cuda_moe_upload");
    g->submit = (asterism_moe_submit *)symbol(lib,"asterism_cuda_moe_submit");
    g->finish = (asterism_moe_finish *)symbol(lib,"asterism_cuda_moe_finish");
    if (workspace && reserve && g->shared && g->destroy && g->upload && g->submit && g->finish)
        g->ctx = workspace(e->blob_bytes, e->gu_bytes, strstr(asterism_kernel_isa(),"VNNI") != NULL);
    if (!g->ctx) { gpu_experts_close(g); return NULL; }
    int nl = e->n_layer + (int)e->mtp.present;
    for (int l = 0; l < nl; l++) {
        q_layer *L = l == e->n_layer ? &e->mtp.L : &e->L[l];
        gpu_mixer_load(g,&L->ahc,2*l);
        gpu_mixer_load(g,&L->mhc,2*l+1);
        L->gpu_shared = gpu_expert_shared(g,l,&L->sh_gu,&L->sh_down);
    }
    int slots = keys;
#if defined(_WIN32) && defined(__aarch64__)
    // CUDA allocations can consume Windows commit on unified-memory systems.
    // The host cache is allocated next. Leave room for it and the vision encoder.
    MEMORYSTATUSEX mem = {.dwLength = sizeof(mem)};
    if (GlobalMemoryStatusEx(&mem)) {
        const uint64_t keep = host_cache_bytes + (2ull << 30);
        const uint64_t available = ASTERISM_MIN(mem.ullAvailPageFile, mem.ullAvailPhys);
        const uint64_t room = available > keep ? available - keep : 0;
        slots = (int)ASTERISM_MIN((uint64_t)keys, room / e->blob_bytes);
    }
#endif
    g->capacity = slots ? reserve(g->ctx, slots) : 0;
    if (!g->capacity) { gpu_experts_close(g); return NULL; }
    g->down = e->gu_bytes;
    g->slots = asterism_calloc(keys, sizeof(int));
    g->keys = asterism_malloc(sizeof(int)*g->capacity);
    g->visits = asterism_calloc(keys, sizeof(*g->visits));
    LOGI("CUDA routed experts: %d slots, %.2f GiB VRAM", g->capacity, g->capacity * e->blob_bytes / 1073741824.0);
    return g;
}

void gpu_experts_close(gpu_expert_cache *g) {
    if (!g) return;
    if (g->ctx) g->destroy(g->ctx);
    unload(g->lib);
    free(g->slots); free(g->keys); free(g->visits); free(g);
}

static bool device_rotation(int rot, int cols) {
    return rot == 0 || (rot > 0 && rot <= 256 && !(rot & (rot-1)) && cols % rot == 0);
}

void gpu_mixer_load(gpu_expert_cache *g, hcw *w, int id) {
    if (g && g->mix_load && g->mix_submit && w->down.type==ASTERISM_T_Q8G && w->up.type==ASTERISM_T_Q8G &&
        device_rotation(w->down.q.rot_block,w->down.cols) && device_rotation(w->up.q.rot_block,w->up.cols) &&
        g->mix_load(g->ctx,id,w->down.q.q-sizeof(asterism_qhdr),w->up.q.q-sizeof(asterism_qhdr))) w->gpu_id=id+1;
}
bool gpu_mixer_submit(gpu_expert_cache *g,int id,const float *x,int n) {
    return !g->failed && g->mix_submit(g->ctx,id-1,x,n);
}

bool gpu_expert_shared(gpu_expert_cache *g, int l, const lin *gu, const lin *dn) {
    if (!g || gu->type != ASTERISM_T_Q8G || dn->type != ASTERISM_T_Q8G || !device_rotation(gu->q.rot_block,gu->cols) || !device_rotation(dn->q.rot_block,dn->cols))
        return false;
    return g->shared(g->ctx,l,gu->q.q-sizeof(asterism_qhdr),dn->q.q-sizeof(asterism_qhdr));
}

// Give each layer a share of the untrained device cache during the first prompt.
int gpu_expert_prefill_budget(const gpu_expert_cache *g) {
    if (!g || g->failed) return 0;
    // Leave most slots free for the actual continuation. Populating the whole
    // cache from a single prompt delays the first token and admits rare routes.
    int limit = (g->capacity / (Q_N_LAYER + 1) + 2) / 3;
    int free_slots = g->capacity - g->used;
    return free_slots < limit ? free_slots : limit;
}

int gpu_expert_resident(const gpu_expert_cache *g) { return g && !g->failed ? g->used : 0; }

bool gpu_expert_cached(const gpu_expert_cache *g, int key) {
    return g && !g->failed && g->slots[key] != 0;
}

int gpu_expert_slot(gpu_expert_cache *g, int key) {
    if (!g || g->failed) return -1;
    if (g->visits[key] < UINT32_MAX) g->visits[key]++;
    return g->slots[key] - 1;
}

void gpu_expert_admit(gpu_expert_cache *g, int key, const void *blob, bool warm) {
    if (!g || g->failed || g->slots[key] || (!warm && g->visits[key] < 2)) return;
    int slot = g->used;
    if (slot == g->capacity) {
        if (warm) return;
        // Sample victims. Repeated routes can displace cold startup entries.
        for (int i = 0; i < 8; i++) {
            g->rng = 1664525u * g->rng + 1013904223u;
            int j = g->rng % g->capacity;
            if (slot == g->capacity || g->visits[g->keys[j]] < g->visits[g->keys[slot]]) slot = j;
        }
        if (g->visits[g->keys[slot]] + (uint64_t)2 >= g->visits[key]) return;
    }
    const asterism_qhdr *gu = blob, *dn = (const asterism_qhdr *)((const char *)blob + g->down);
    if (gu->type != ASTERISM_T_Q4L || dn->type != ASTERISM_T_Q4L || gu->rows != 2*Q_FF || gu->cols != Q_H ||
        dn->rows != Q_H || dn->cols != Q_FF) return;
    const int rg = gu->rot_block, rd = dn->rot_block;
    if (!device_rotation(rg, Q_H) || !device_rotation(rd, Q_FF)) return;
    if (!g->upload(g->ctx, slot, blob)) {
        LOGI("CUDA expert upload failed, continuing on CPU");
        g->failed = true; return;
    }
    if (slot < g->used) g->slots[g->keys[slot]] = 0;
    else g->used++;
    g->slots[key] = slot + 1;
    g->keys[slot] = key;
}

int gpu_experts_submit(gpu_expert_cache *g, const asterism_gpu_route *jobs, int count, const float *x, int n) {
    return g->submit(g->ctx, jobs, count, x, n);
}
const float *gpu_experts_finish(gpu_expert_cache *g) { return g->finish(g->ctx); }
