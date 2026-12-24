// Prepare packed projections and manage GPU resources and fallbacks.
#define _GNU_SOURCE
#include "internal.h"

// The attention input projections share a quantized activation. Stitch their
// rows in VRAM at load time so decode needs a single launch and transfer.
static bool attention_gemm(asterism_engine *e, gpu_head *g, const lin *w, const float *x, int n, float *out) {
    asterism_xq_begin(&e->gemm_x, n, w->cols, w->q.rot_block, w->q.rot_seed);
    xq_job q = {&e->gemm_x, x, w->cols, e->gemm_tmp};
    tp_for(e->tp, n, 4, fwd_xq_task, &q);
    return gpu_prefill_run(e->gpu_prefill, g, &e->gemm_x, out);
}

bool fwd_attention_input(asterism_engine *e, gpu_head **device, const lin *const *w, float *const *y,
                            int count, const lin *ab, float *ab_out, const float *x, int n) {
    bool gemm = n >= GEMM_MIN_T && e->gpu_prefill;
    if (!*device || e->cpu_decode_step || (!gemm && n > ASTERISM_GPU_BATCH)) return false;
    int rows = 0;
    for (int i = 0; i < count; i++) rows += w[i]->rows;
    if (gemm || gpu_submit(*device, w[0], e->acts, x, Q_H, n)) {
        if (ab) fwd_lin_mm(e, ab, x, Q_H, n, ab_out, ab->rows);
        if (gemm ? attention_gemm(e,*device,w[0],x,n,e->gpu_att_rows) : gpu_finish(*device, e->gpu_att_rows, rows, n)) {
            for (int t = 0; t < n; t++) {
                const float *src = e->gpu_att_rows + t * rows;
                for (int i = 0; i < count; i++) {
                    memcpy(y[i] + t*w[i]->rows, src, sizeof(float)*w[i]->rows);
                    src += w[i]->rows;
                }
            }
            e->gpu_att_calls++;
            return true;
        }
    }
    gpu_close(*device); *device = NULL;
    return false;
}

void fwd_attention_output(asterism_engine *e, gpu_head **device, const lin *w, const float *x, int n, float *y) {
    if (*device && !e->cpu_decode_step && e->gpu_prefill && n >= GEMM_MIN_T) {
        if (attention_gemm(e, *device, w, x, n, y)) {
            e->gpu_att_calls++;
            return;
        }
        gpu_close(*device);
        *device = NULL;
    }
    if (*device && !e->cpu_decode_step && n <= ASTERISM_GPU_BATCH) {
        if (gpu_submit(*device, w, e->acts, x, w->cols, n) && gpu_finish(*device, y, w->rows, n)) {
            e->gpu_att_calls++;
            return;
        }
        gpu_close(*device); *device = NULL;
    }
    fwd_lin_mm(e, w, x, w->cols, n, y, w->rows);
}

// Pack projections with identical input transforms so each token is transferred once.
static gpu_head *attention_group(const lin *const *parts, int count) {
    const lin *first = parts[0];
    int rows = 0;
    for (int i = 0; i < count; i++) {
        const lin *m = parts[i];
        if (m->type != ASTERISM_T_Q8G || m->imx || m->cols != Q_H ||
            m->q.rot_block != first->q.rot_block || m->q.rot_seed != first->q.rot_seed)
            return NULL;
        rows += m->rows;
    }
    lin joined = *first;
    joined.rows = joined.q.rows = rows;
    uint8_t *weights = asterism_malloc((size_t)rows * Q_H);
    uint16_t *scales = asterism_malloc((size_t)rows * (Q_H / 64) * sizeof(*scales));
    size_t offset = 0;
    for (int i = 0; i < count; i++) {
        size_t size = (size_t)parts[i]->rows * Q_H;
        memcpy(weights + offset, parts[i]->q.q, size);
        memcpy(scales + offset / 64, parts[i]->q.d, size / 64 * sizeof(*scales));
        offset += size;
    }
    joined.q.q = weights;
    joined.q.d = scales;
    gpu_head *group = gpu_open(&joined, false);
    free(weights);
    free(scales);
    return group;
}

static void attention_init(asterism_engine *e) {
    for (int l = 0; l < e->n_layer + (int)e->mtp.present; l++) {
        q_layer *L = l == e->n_layer ? &e->mtp.L : &e->L[l];
        bool qsa = q_is_attn(l) || l == e->n_layer;
        const lin *parts[] = {qsa ? &L->at_q : &L->dn_qkv, qsa ? &L->at_kv : &L->dn_z, &L->at_idx};
        L->gpu_att_in = attention_group(parts, qsa ? 3 : 2);
        const lin *out = qsa ? &L->at_o : &L->dn_out;
        if (out->type == ASTERISM_T_Q8G && !out->imx) L->gpu_att_out = gpu_open(out, false);
    }
    e->gpu_prefill = gpu_prefill_open(e->gpu_head, Q_MAX_T, Q_DN_CONV+Q_DN_VAL, Q_DN_VAL);
    e->gpu_att_rows = asterism_malloc((e->gpu_prefill ? Q_MAX_T : ASTERISM_GPU_BATCH)*(Q_DN_CONV+Q_DN_VAL)*sizeof(float));
}

void q_gpu_close(asterism_engine *e) {
    for (int l = 0; l < e->n_layer + (int)e->mtp.present; l++) {
        q_layer *L = l == e->n_layer ? &e->mtp.L : &e->L[l];
        gpu_close(L->gpu_att_in); gpu_close(L->gpu_att_out);
        L->gpu_att_in = L->gpu_att_out = NULL;
    }
    gpu_prefill_close(e->gpu_prefill); e->gpu_prefill = NULL;
    free(e->gpu_att_rows); e->gpu_att_rows = NULL;
    gpu_close(e->gpu_head);
    gpu_close(e->gpu_candidates);
    e->gpu_head = e->gpu_candidates = NULL;
}

// The exact candidate rows normally come from the file. Keep a second,
// optional copy in VRAM when sparse gathers agree, subject to optional benchmarking.
static void init_gpu_candidates(asterism_engine *e, const float *x) {
    if (!e->two_stage || e->head.type != ASTERISM_T_F16) return;
    lin exact;
    const gguf_tensor *t = gguf_find_tensor(e->g, "output.weight");
    if (!t || t->nbytes < (size_t)Q_VOCAB * Q_H * sizeof(uint16_t) ||
        !q_bind_lin(&exact, ASTERISM_T_F16, Q_VOCAB, Q_H, t->data)) return;
    gpu_head *g = gpu_open(&exact, false);
    if (!g) return;
    enum { N = 128 };
    int32_t ids[N];
    float cpu[N], gpu[N];
    for (int i = 0; i < N; i++) ids[i] = (int)((int64_t)i * (Q_VOCAB - 1) / (N - 1));
    head_job job = {e, ids, NULL, NULL, x, cpu};
    double tc = HUGE_VAL, tg = HUGE_VAL;
    for (int i = 0; i < 4; i++) {
        double start = asterism_now();
        tp_for(e->tp, N, 8, fwd_head_rows_task, &job);
        double middle = asterism_now();
        if (!gpu_gather(g, x, ids, N, gpu) || memcmp(cpu, gpu, sizeof(cpu))) {
            LOGI("CUDA candidate check failed, using file-backed exact rows");
            gpu_close(g);
            return;
        }
        double end = asterism_now();
        if (i) { tc = fmin(tc, middle - start); tg = fmin(tg, end - middle); }
    }
    if (!e->benchmark_cuda || tg < tc) e->gpu_candidates = g;
    else gpu_close(g);
    LOGI("exact candidate rows: CPU %.2f ms, CUDA %.2f ms, selected %s", tc*1e3, tg*1e3,
         e->gpu_candidates ? "CUDA" : "CPU");
}

// Measure transfers and activation preparation along with the projection.
void q_gpu_init(asterism_engine *e) {
    const char *mode = getenv("ASTERISM_CUDA");
    if ((mode && !strcmp(mode, "0")) || e->imx_path) return;
    const lin *w = e->two_stage ? &e->head_screen : &e->head;
    gpu_head *gpu_matrix = gpu_open(w, true);
    if (!gpu_matrix) return;
    float *x = asterism_malloc(sizeof(float) * w->cols);
    float *cpu = asterism_malloc(sizeof(float) * w->rows);
    float *gpu = asterism_malloc(sizeof(float) * w->rows);
    uint32_t rng = 12345;
    for (int i = 0; i < w->cols; i++) {
        rng = 1664525u * rng + 1013904223u;
        x[i] = (float)(rng >> 8) / 8388608.0f - 1.0f;
    }
    double tc = HUGE_VAL, tg = HUGE_VAL;
    bool ok = true;
    for (int rep = 0; rep < 4 && ok; rep++) {
        double start = asterism_now();
        fwd_lin_mm(e, w, x, w->cols, 1, cpu, w->rows);
        double middle = asterism_now();
        ok = gpu_submit(gpu_matrix, w, e->acts, x, w->cols, 1) && gpu_finish(gpu_matrix, gpu, w->rows, 1);
        double end = asterism_now();
        if (rep) { tc = fmin(tc, middle - start); tg = fmin(tg, end - middle); }
    }
    for (int i = 0; ok && i < w->rows; i++) {
        if (!isfinite(cpu[i]) || cpu[i] != gpu[i]) ok = false;
    }
    free(cpu); free(gpu);
    if (ok && (!e->benchmark_cuda || tg < tc)) e->gpu_head = gpu_matrix;
    else gpu_close(gpu_matrix);
    if (ok) LOGI("LM head: CPU %.2f ms, CUDA %.2f ms, selected %s", tc*1e3, tg*1e3,
                 e->gpu_head ? "CUDA" : "CPU");
    else LOGI("CUDA projection or parity check failed, using CPU");
    if (e->gpu_head) {
        init_gpu_candidates(e, x);
        attention_init(e);
    }
    free(x);
}
