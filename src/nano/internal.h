// Fixed shapes of the NemoChonk Nano text worker. GGUF dimensions are checked at load.
#ifndef ASTERISM_NANO_INTERNAL_H
#define ASTERISM_NANO_INTERNAL_H
#include "../engine.h"
#include "../gguf.h"
#include "../threadpool.h"
#include "../util.h"
#include "../vmath.h"
#include "../model.h"
#include <string.h>
#include <stdlib.h>

enum { H = 3072, VOC = 262144, B = 8, LAYERS = 40, GROUPS = 24, CHANNELS = 16896,
       LAT = 768, EXP = 512, SEL = 10, FF = 4096, KV = 256, IDX = 128, KEEP = 2048,
       F32 = 0, F16 = 1, Q8 = 8, MX = 39 };
typedef struct {
    const uint8_t *p;
    int rows, cols, type, stride;
} matrix;
typedef struct { const float *read, *norm, *mix, *write; } residual;
typedef struct {
    float state[GROUPS][64][128], conv[3][CHANNELS];
} recurrent;
typedef struct {
    residual attn, ffn;
    matrix q, k, v, out, gate, alpha, beta;
    const float *a, *dt, *conv, *norm;
    recurrent *bank[4];
    matrix iq, ik, ip;
    const float *iqn, *iqb, *ikn, *ikb;
    uint16_t *keys, *values, *index;
    matrix up, down, router, compress, expand, experts[2];
    const float *shortcut, *pre, *bias, *post;
} block;
typedef struct {
    int8_t q[12288];
    float scale[12288/32];
} activation;
typedef struct {
    float streams[B][3][H], x[B][H], route[B][H], y[B][H], work[B][12288];
    float qkv[B][CHANNELS], control[B][96], gate[B][1536], att[B][4096];
    float latent[B][LAT], out[B][LAT], probs[B][EXP], weights[B][SEL];
    int32_t ids[B][SEL];
    float middle[B][SEL][FF], expert[B][SEL][LAT];
    activation acts[B*SEL];
    float ix[B][IDX], query[B][IDX*4], proj[B][4];
    int indices[B][KEEP];
} scratch;
struct asterism_engine {
    asterism_opts opt;
    gguf_file *file;
    tokenizer *tok;
    tp_pool *pool;
    block layers[LAYERS+1];
    matrix embed, head, eh;
    const float *read, *norm, *enorm, *hnorm, *dnorm;
    scratch *s;
    int ctx, past;
    int draft_past;
    float previous[4][H];
    int32_t *history;
    float *scores, *logits;
    const char *state;
    struct q_routing *routing;
    double elapsed[6];
    uint64_t seq;
    uint64_t linear_bytes, routed_bytes, routed_saved;
    uint64_t verify_width[4];
    gen_result last;
};
void nano_load(asterism_engine *e);
void nano_free(asterism_engine *e);
void nano_mm(asterism_engine *e, matrix w, const float *x, int dx, int n, float *y, int dy);
void nano_project(asterism_engine *e, block *l, int n);
void nano_shared(asterism_engine *e, block *l, int n);
int nano_propose(asterism_engine *e, const float *hidden, float *margin);
void nano_experts(asterism_engine *e, block *l, int n);
void nano_attention(asterism_engine *e, block *l, int pos, int n);
void nano_forward(asterism_engine *e, int pos, const int32_t *ids, int n, float *hidden);
void nano_draft(asterism_engine *e, int pos, const int32_t *ids, int n, const float *hidden, float *out);
tokenizer *nano_tokenizer(gguf_file *g);
#endif
