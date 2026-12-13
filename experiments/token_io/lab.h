#pragma once
#include "engine_internal.h"
enum variant { BASE, ADAPTIVE, PACKED, CACHE };
enum source { MTP, COPY, TEMPLATE };
typedef struct {
    int proposed[3], accepted[3], longest, full_hits, hits, probes, checked, changed;
    double max_delta, initial_ms;
} counters;
extern enum variant mode;
extern counters metrics;
int propose(asterism_engine *e, int pos, int prompt, int tok, int32_t *out, enum source *src);
void check_scores(int pos, const float *scores);
void pack_weights(asterism_engine *e);
void free_weights(asterism_engine *e);
void unpack_rows(const lin *w, int start, int end, int tid, asterism_qmat *out);
void cache_reset(void);
