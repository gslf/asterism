#include <assert.h>
#include "../src/forward/internal.h"

static void test_index_keys(asterism_engine *e) {
    const int first = (Q_IDX_TOPK + 1) * Q_IDX_BLOCK;
    assert(!fwd_need_index_queries(first - 1) && fwd_need_index_queries(first));
    enum { C = 256, R = Q_IDX_PROJ, N = 17, T = ASTERISM_T_Q8G };
    static float w[R*C], x[N*C], full[N*R], part[N*R];
    for (int i = 0; i < R*C; ++i) w[i] = sinf(i * 0.01f);
    for (int i = 0; i < N*C; ++i) x[i] = cosf(i * 0.03f);
    void *data = asterism_aligned(64, asterism_qmat_bytes(T, R, C));
    asterism_quant_params params = {.type = T, .rot_block = 64, .rot_seed = 42, .threads = 1};
    asterism_quantize(w, R, C, &params, data);
    lin m;
    assert(q_bind_lin(&m, T, R, C, data));
    lin keys = fwd_index_keys(m);
    const int counts[] = {1, 3, N};
    for (int i = 0; i < 3; ++i) {
        const int n = counts[i], offset = R - Q_IDX_HD;
        const lin *W[] = {&m, &keys};
        float *Y[] = {full, part + offset};
        const int strides[] = {R, R};
        fwd_lin_mm_group(e, W, Y, strides, 2, x, C, n);
        for (int t = 0; t < n; ++t)
            assert(!memcmp(full + t*R + offset, part + t*R + offset, Q_IDX_HD * sizeof(float)));
    }
    asterism_aligned_free(data);
}

// The projection must match the full head on every retained row, even when
// the prompt contains image markers and the recent-ID ring wraps.
static void test_draft_screen(asterism_engine *e) {
    enum { C = 64, T = ASTERISM_T_Q4L };
    const int32_t ids[] = {-1, 0, Q_DRAFT_BASE - 1, Q_DRAFT_BASE, Q_VOCAB - 1,
                           Q_VOCAB, Q_VOCAB + 10, Q_DRAFT_BASE};
    float *weights = malloc(sizeof(float) * Q_VOCAB * C), x[C];
    for (int i = 0; i < Q_VOCAB * C; i++) weights[i] = (i % 71 - 35) * 0.001f;
    for (int i = 0; i < C; i++) x[i] = cosf(i);
    void *data = asterism_aligned(64, asterism_qmat_bytes(T, Q_VOCAB, C));
    asterism_quant_params params = {.type = T, .rot_block = C, .rot_seed = 42, .threads = 1};
    asterism_quantize(weights, Q_VOCAB, C, &params, data);
    free(weights);
    assert(q_bind_lin(&e->head_screen, T, Q_VOCAB, C, data));
    float *full = malloc(sizeof(float) * Q_VOCAB), *small = malloc(sizeof(float) * Q_VOCAB);
    fwd_lin_mm(e, &e->head_screen, x, C, 1, full, Q_VOCAB);
    q_draft_vocab *v = e->draft_vocab = calloc(1, sizeof(*v));
    assert(fwd_draft_screen(e, x, small) == Q_DRAFT_BASE);
    q_draft_remember(v, ids, sizeof(ids) / sizeof(*ids));
    assert(v->count == 3);
    for (int pass = 0; pass < 2; pass++) {
        assert(fwd_draft_screen(e, x, small) == Q_DRAFT_BASE + 2);
        for (int i = 0; i < Q_VOCAB; i++)
            assert(small[i] == (i <= Q_DRAFT_BASE || i == Q_VOCAB - 1 ? full[i] : -INFINITY));
    }
    const int32_t id = Q_DRAFT_BASE + 123;
    for (int i = 0; i < Q_DRAFT_RECENT; i++) q_draft_remember(v, &id, 1);
    assert(fwd_draft_screen(e, x, small) == Q_DRAFT_BASE + 1);
    assert(small[id] == full[id] && small[Q_VOCAB - 1] == -INFINITY);
    free(full); free(small); free(v);
    e->draft_vocab = NULL;
    asterism_aligned_free(data);
    e->head_screen = (lin){0};
}

// Compare every rollback position against the same recurrence run in place.
// One head is enough to check both the buffer order and the computed values.
static void test_snapshots(asterism_engine *e) {
    enum { N = Q_SPEC_MAX + 1, H = Q_DN_DK * Q_DN_DV };
    static float s[N][H], expected[N][H], cv[N * Q_DN_CONV], g[N * Q_DN_NV], beta[N * Q_DN_NV];
    static float out[N * Q_DN_VAL], ref[N * Q_DN_VAL], conv[N], ple[N];
    uint16_t key;
    for (int i = 0; i < N * Q_DN_CONV; i++) cv[i] = sinf(i * 0.007f) * 0.1f;
    for (int i = 0; i < N * Q_DN_NV; i++) { g[i] = -0.07f; beta[i] = 0.9f; }
    dn_job job = {.e=e, .cv=cv, .g=g, .beta=beta};
    for (int n = 1; n <= N; n++) {
        e->st.S = expected[n - 1];
        job.n = n; job.o = ref;
        fwd_dn_scan_task(&job, 0, 1, 0);
    }
    for (int k = 1; k < N; k++) for (int keep = 0; keep <= k; keep++) {
        memset(s[0], 0, sizeof(s[0]));
        e->st = (q_state){.S=s[0], .conv=&conv[k], .ple_conv=&ple[k], .k=&key};
        for (int i = 0; i < k; i++)
            e->snap[i] = (q_state){.S=s[i+1], .conv=&conv[i], .ple_conv=&ple[i]};
        e->snap_n = k;
        job.n = k + 1; job.o = out;
        fwd_dn_scan_task(&job, 0, 1, 0);
        fwd_finish_snapshots(e);
        assert(!memcmp(out, ref, sizeof(float) * job.n * Q_DN_VAL));
        if (keep < k) q_rewind_rec(&e->st, &e->snap[keep]);
        assert(!memcmp(e->st.S, expected[keep], sizeof(s[0])));
        assert(e->st.k == &key && e->st.conv == &conv[keep] && e->st.ple_conv == &ple[keep]);
        for (int i = 0; i < k; i++) {
            assert(e->snap[i].S != e->st.S);
            for (int j = 0; j < i; j++) assert(e->snap[i].S != e->snap[j].S);
        }
    }
    e->st = (q_state){0};
    memset(e->snap, 0, sizeof(e->snap));
    e->snap_n = 0;
}

int main(void) {
    enum { R = 64, C = 256, N = 17 };
    asterism_engine *e = calloc(1, sizeof(*e));
    e->tp = tp_create(2, NULL);
    q_scratch_alloc(e);
    test_index_keys(e);
    test_draft_screen(e);
    test_snapshots(e);
    float W[R * C], X[N * C], a[N * R], b[N * R];
    for (int i = 0; i < R * C; i++) W[i] = sinf(i * 0.17f) * 0.03f;
    for (int i = 0; i < N * C; i++) X[i] = cosf(i * 0.13f);
    int types[] = {ASTERISM_T_Q4L, ASTERISM_T_Q8G};
    int counts[] = {1, 2, 3, 4, 7, 8, 9, 12, N};
    for (int rotation = 0; rotation < 2; rotation++) {
        void *data[2]; lin m[2];
        for (int t = 0; t < 2; t++) {
            data[t] = asterism_aligned(64, asterism_qmat_bytes(types[t], R, C));
            asterism_quant_params p = {.type = types[t], .rot_block = rotation ? 128 : -1, .rot_seed = 42, .threads = 1};
            asterism_quantize(W, R, C, &p, data[t]);
            assert(q_bind_lin(&m[t], types[t], R, C, data[t]));
        }
        for (int t = 0; t < 2; t++) for (size_t k = 0; k < sizeof(counts) / sizeof(*counts); k++) {
            int n = counts[k];
            fwd_lin_mm(e, &m[t], X, C, n, a, R);
            fwd_lin_mm_after(e, &m[1 - t], &m[t], X, C, n, b, R);
            fwd_lin_mm(e, &m[1 - t], X, C, n, a, R);
            assert(!memcmp(a, b, sizeof(float) * n * R));
            m[t].q.rot_seed++;
            fwd_lin_mm(e, &m[t], X, C, n, b, R);
            fwd_lin_mm_after(e, &m[1 - t], &m[t], X, C, n, b, R);
            assert(!memcmp(a, b, sizeof(float) * n * R));
            m[t].q.rot_seed--;
        }
        asterism_aligned_free(data[0]); asterism_aligned_free(data[1]);
    }
    // matrices sharing an input in one dispatch, the input quantized by it in slices == each kernel on its own
    // input quantized whole (K = 320: slices of 64)
    static float W2[R * 320], X2[N * 320], Yg[3][N * R], Ys[N * R];
    for (int i = 0; i < R * 320; i++) W2[i] = sinf(i * 0.11f) * 0.03f;
    for (int i = 0; i < N * 320; i++) X2[i] = cosf(i * 0.07f) * (i % 97 == 0 ? 9.0f : 1.0f);
    asterism_act acts[N];
    for (int t = 0; t < N; t++) asterism_act_alloc(&acts[t], 320);
    for (int rotation = 0; rotation < 2; rotation++)
        for (int K = 256; K <= 320; K += 64) {
            const int rows[3] = {R, 40, 6};
            void *data[2]; lin m[3];
            for (int t = 0; t < 2; t++) {
                data[t] = asterism_aligned(64, asterism_qmat_bytes(types[t], rows[t], K));
                asterism_quant_params p = {.type = types[t], .rot_block = rotation ? 64 : -1, .rot_seed = 7, .threads = 1};
                asterism_quantize(W2, rows[t], K, &p, data[t]);
                assert(q_bind_lin(&m[t], types[t], rows[t], K, data[t]));
            }
            assert(q_bind_lin(&m[2], ASTERISM_T_F32, 6, K, (const uint8_t *)W2));
            for (size_t k = 0; k < sizeof(counts) / sizeof(*counts); k++) {
                const int n = counts[k];
                if (n >= GEMM_MIN_T) continue;
                const lin *Wg[3] = {&m[0], &m[1], &m[2]};
                float *Y[3] = {Yg[0], Yg[1], Yg[2]};
                fwd_lin_mm_group(e, Wg, Y, rows, 3, X2, 320, n);
                for (int i = 0; i < 3; i++) {
                    if (i == 2)
                        for (int t = 0; t < n; t++) asterism_matvec_f32_rows(W2, K, X2 + t * 320, Ys + t * rows[i], 0, rows[i]);
                    else {
                        for (int t = 0; t < n; t++) asterism_act_quantize(&acts[t], X2 + t * 320, K, m[i].q.rot_block, m[i].q.rot_seed);
                        if (n == 1) asterism_matvec_rows(&m[i].q, acts, Ys, 0, rows[i]);
                        else asterism_matmul_rows(&m[i].q, acts, n, Ys, rows[i], 0, rows[i]);
                    }
                    assert(!memcmp(Yg[i], Ys, sizeof(float) * n * rows[i]));
                }
            }
            asterism_aligned_free(data[0]); asterism_aligned_free(data[1]);
        }
    for (int t = 0; t < N; t++) asterism_act_free(&acts[t]);
    q_scratch_free(e);
    tp_destroy(e->tp);
    free(e);
    puts("Draft screening, snapshots, projection reuse and grouped dispatch: identical outputs, including rotation changes");
}
