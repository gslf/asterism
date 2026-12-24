#ifndef ASTERISM_INTERNAL_EXPLORER_H
#define ASTERISM_INTERNAL_EXPLORER_H

// Each retained frame owns the alternatives for one position. Rewind discards
// only its descendants, so the exact choice that was overridden stays visible.
#include "../views/views.h"
#include "../js.h"
#include "../net.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { LIMIT = 256 };
typedef struct {
    double temperature, min_p;
} tuning;
enum { RAW, DIRECT, THINK, MODES };
// Each mode keeps its own branch. Only the original prompt is shared.
typedef struct {
    jval *frames[LIMIT + 1];
    const jval *chosen[LIMIT];
    int depth, preview;
    bool pending, playing, ended;
    tuning params[LIMIT + 1], live, sent;
    bool refresh, queued;
    char **branches;
    int nbranches;
} explorer_path;

extern explorer_path *lab;
extern char *explorer_prefix;
extern int explorer_layer;

// history.c
bool explorer_supports_reasoning(void);
int explorer_mode(void);
const jval *explorer_frame(void);
const jval *explorer_options(void);
const char *explorer_piece(const jval *t);
bool explorer_stop(const jval *t);
bool explorer_sampled(const jval *t);
const jval *explorer_next_token(void);

// candidates.c
void explorer_label(buf *b, const jval *t);
void explorer_controls(buf *b);
void explorer_alternatives(buf *b);

// signals.c
void explorer_metrics(buf *b);
void explorer_perplexity(buf *b);

#endif
