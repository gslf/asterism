#ifndef ASTERISM_INTERNAL_LAB_H
#define ASTERISM_INTERNAL_LAB_H

#include "../explore.h"
#include "../catalog.h"
#include "../chat.h"
#include "../model.h"
#include "../agent/hclient.h"
#include "../agent/run.h"
#include "../runtime.h"
#include "../util.h"
#include <math.h>
#include <pthread.h>

enum { PAGE = 64, OLLAMA_LIMIT = 20, PREVIEW = 6, MAX_STEPS = 256, MAX_PROMPT = 8192 };

typedef struct {
    tokenizer *tok;
    tok_stream pending;
    int n;
    char text[8192];
} output;

// One sorted distribution per process. The worker holds its engine mutex.
// The agent serializes vLLM cache access separately. Cache keys deliberately
// exclude sampling controls, the draw seed and the page offset.
typedef struct {
    char *key;
    int count, context;
    float *scores;
    int *rank, *ids;
    char **pieces;
    double norm, entropy, top5, gap;
    int capacity, cached;
    struct q_routing routes;
} distribution;

// distribution.c
void lab_safe_text(char *s);
void lab_candidate(jw *w, int id, const char *text, double logprob, double adjusted, double filtered, bool pick, bool stop);
char *lab_cache_key(const jval *b, const char *url);
void lab_replace(distribution *d, char *key, int n, int context, float *scores, int *ids);
int lab_passing(const distribution *d, const settings *st, double *sum);
void lab_page(distribution *d, const jval *b, const settings *st, jw *w,
              const output *prefix, const int32_t *stop, char *error);

// local.c
bool lab_emit_piece(void *ud, int id);

// remote.c
jval *lab_post(const char *path, jw *body, char *error);
bool lab_stop_piece(const char *s);
char *lab_decode_vllm(int id, char *error);
void lab_vllm_step(const jval *b, const settings *st, jw *result, char *error);
void lab_ollama_step(const jval *b, const settings *st, jw *result, char *error);

// explore.c
bool lab_valid(const jval *b);

#endif
