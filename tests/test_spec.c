// Optional CPU integration test with real weights. From the project root:
// make build/test_spec && build/test_spec models/qwen3.8-flash-next-q4q8.asterism.gguf
#include "../src/engine_internal.h"
#include "../src/diag.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { LIMIT = 32 };
typedef struct { int32_t ids[LIMIT]; int count, stop; } output;

static bool emit(void *ctx, int id) {
    output *out = ctx;
    assert(out->count < LIMIT);
    out->ids[out->count++] = id;
    return out->count != out->stop;
}

static output generate(asterism_engine *e, const int32_t *ids, int n, int depth, float temp,
                       int limit, int interrupt, bool reuse) {
    if (!reuse) {
        q_state_reset(e);
        e->ck_pos = e->cm_pos = -1;
    }
    diag_reset();
    e->opt.spec_k = depth > 0 ? depth : 0;
    gen_opts g = {.max_tokens=limit, .spec=depth >= 0};
    sampler_default(&g.sp);
    g.sp.seed = 123;
    g.sp.temperature = temp;
    output out = {.stop=interrupt};
    gen_result res;
    int err = engine_generate(e, ids, n, &g, emit, &out, &res);
    assert(!err && res.gen_tokens == out.count && out.count == (interrupt ? interrupt : limit));
    assert(!e->draft_vocab && !e->snap_n);
    assert((res.cached_tokens > 0) == reuse);
    const int steps = (int)g_diag.verify_steps;
    const uint64_t flops = g_diag.stage[PH_DRAFT][DG_LM_HEAD].flops;
    const uint64_t full = (uint64_t)res.drafted * Q_VOCAB * Q_H * 2;
    if (depth < 0 || limit == 1) assert(res.drafted == 0 && !flops);
    else if (!depth && !temp) {
        assert(steps > 0 && res.drafted >= steps && flops && flops < full);
        if (limit == LIMIT && !interrupt) assert(res.drafted > steps);
    } else {
        assert(flops == full);
        if (depth <= 1) assert(res.drafted == steps);
    }
    printf("k=%d temp=%.1f cached=%d emitted=%d drafted=%d accepted=%d steps=%d\n",
           depth, temp, res.cached_tokens, out.count, res.drafted, res.accepted, steps);
    return out;
}

static void same(output a, output b) {
    assert(a.count == b.count && !memcmp(a.ids, b.ids, sizeof(int32_t) * a.count));
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    setenv("ASTERISM_CUDA", "0", 1);
    asterism_opts opts;
    asterism_opts_default(&opts);
    assert(!opts.spec_k && opts.spec);
    opts.model_path = argv[1];
    opts.ctx = 2048;
    opts.cache_bytes = 32ull << 30;
    opts.hotlist = argc > 2 ? argv[2] : "off";
    opts.state_dir = "off";
    opts.prefix_cache = 0;
    char err[512];
    asterism_engine *e = engine_open(&opts, err, sizeof(err));
    if (!e) { fprintf(stderr, "%s\n", err); return 1; }
    assert(q_cpu_screen(e) && e->mtp.present);
    const char *text = "Scrivi una funzione Python che restituisca il massimo di una lista.\n\ndef massimo(valori):\n";
    int32_t ids[512];
    int n = tok_encode(e->tok, text, strlen(text), true, ids, 256);
    assert(n >= 8 && n <= 256);

    float *step = engine_eval_logits_ex(e, ids, n, 8, true);
    float *snap = engine_eval_snapshots(e, ids, n, 8);
    assert(!memcmp(step, snap, sizeof(float) * 8 * Q_VOCAB));
    free(step); free(snap);

    output ref = generate(e, ids, n, -1, 0, LIMIT, 0, false);
    for (int k = 1; k <= Q_SPEC_MAX; k++) same(ref, generate(e, ids, n, k, 0, LIMIT, 0, false));
    output sampled = generate(e, ids, n, 1, 0.7f, 16, 0, false);
    same(sampled, generate(e, ids, n, 0, 0.7f, 16, 0, false));
    output first = generate(e, ids, n, 0, 0, 1, 0, false);
    assert(first.ids[0] == ref.ids[0]);
    same(ref, generate(e, ids, n, 0, 0, LIMIT, 0, false));
    output part = generate(e, ids, n, 0, 0, LIMIT, 7, false);
    assert(!memcmp(ref.ids, part.ids, sizeof(int32_t) * part.count));
    memcpy(ids + n, part.ids, sizeof(int32_t) * part.count);
    n += part.count;
    // Append a token so even an interrupt on an accepted draft extends the prefix.
    ids[n++] = ref.ids[part.count];
    output cont = generate(e, ids, n, 0, 0, 12, 0, true);
    same(cont, generate(e, ids, n, -1, 0, 12, 0, false));
    engine_close(e);
    puts("Speculative generation, rewind and prefix reuse passed");
}
