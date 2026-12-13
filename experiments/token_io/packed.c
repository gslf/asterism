// B. Independent frames per CPU row task. Keep scales unmodified and unpack
// into the worker's own buffer just before the original integer kernel.
#include "lab.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <zstd.h>

typedef struct {
    ZSTD_DCtx *ctx;
    uint8_t *scratch;
} worker;
static worker workers[256];
struct frames {
    int grain;
    size_t *offset;
    uint8_t *data;
};
static size_t plain, packed;
enum { BUFFER = 128 * 1024 };

static void prepare(lin *w, ZSTD_CCtx *ctx) {
    if (!w->rows || w->type != ASTERISM_T_Q8G)
        return;
    if (!ctx) {
        free(w->frames->data);
        free(w->frames->offset);
        free(w->frames);
        w->frames = NULL;
        return;
    }
    struct frames *f = w->frames = asterism_malloc(sizeof(*f));
    f->grain = w->cols >= 6144 ? 16 : 32;
    int count = (w->rows + f->grain - 1) / f->grain;
    size_t block = (size_t)w->cols * f->grain;
    if (block > BUFFER || w->rows % f->grain)
        asterism_die("unexpected matrix shape");
    f->data = asterism_malloc(count * ZSTD_compressBound(block));
    f->offset = asterism_malloc((count + 1) * sizeof(size_t));
    f->offset[0] = 0;
    for (int i = 0; i < count; i++) {
        const uint8_t *raw = w->q.q + i * block;
        uint8_t *dst = f->data + f->offset[i];
        size_t len = ZSTD_compressCCtx(ctx, dst, ZSTD_compressBound(block), raw, block, 1);
        if (ZSTD_isError(len))
            asterism_die("zstd: %s", ZSTD_getErrorName(len));
        f->offset[i + 1] = f->offset[i] + len;
        worker *a = &workers[0];
        if (ZSTD_decompressDCtx(a->ctx, a->scratch, block, dst, len) != block || memcmp(raw, a->scratch, block))
            asterism_die("lossless check failed");
    }
    size_t scales = (size_t)w->rows * w->q.ngroups * 2;
    plain += count * block + scales;
    packed += f->offset[count] + scales + (count + 1) * sizeof(size_t);
}

static void visit(asterism_engine *e, ZSTD_CCtx *ctx) {
    for (int i = 0; i < Q_N_LAYER; i++) {
        q_layer *l = &e->L[i];
        if (q_is_attn(i)) {
            prepare(&l->at_q, ctx);
            prepare(&l->at_kv, ctx);
            prepare(&l->at_o, ctx);
            prepare(&l->at_idx, ctx);
        } else {
            prepare(&l->dn_qkv, ctx);
            prepare(&l->dn_z, ctx);
            prepare(&l->dn_out, ctx);
        }
    }
}

void pack_weights(asterism_engine *e) {
    double start = asterism_now();
    ZSTD_CCtx *ctx = ZSTD_createCCtx();
    if (!ctx)
        asterism_die("cannot create encoder");
    for (int i = 0; i < tp_size(e->tp); i++) {
        workers[i].scratch = asterism_malloc(BUFFER);
        workers[i].ctx = ZSTD_createDCtx();
        if (!workers[i].ctx)
            asterism_die("cannot create decoder");
    }
    visit(e, ctx);
    ZSTD_freeCCtx(ctx);
    if (!plain)
        asterism_die("no compatible attention matrices");
    fprintf(stderr, "B: %zu -> %zu bytes (%.3f%% saved), compression and round-trip %.2f s\n", plain, packed,
            100.0 * ((double)plain - packed) / plain, asterism_now() - start);
}

void unpack_rows(const lin *w, int start, int end, int tid, asterism_qmat *out) {
    struct frames *f = w->frames;
    worker *a = &workers[tid];
    if (start % f->grain || end - start != f->grain)
        asterism_die("unexpected row range");
    int i = start / f->grain;
    size_t n = ZSTD_decompressDCtx(a->ctx, a->scratch, BUFFER, f->data + f->offset[i], f->offset[i + 1] - f->offset[i]);
    if (n != (size_t)(end - start) * w->cols)
        asterism_die("zstd decode failed");
    *out = w->q;
    out->rows = end - start;
    out->q = a->scratch;
    out->d += (size_t)start * out->ngroups;
}

void free_weights(asterism_engine *e) {
    visit(e, NULL);
    for (int i = 0; i < tp_size(e->tp); i++) {
        ZSTD_freeDCtx(workers[i].ctx);
        free(workers[i].scratch);
    }
}
