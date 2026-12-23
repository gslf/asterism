#ifndef ASTERISM_ACTIVITY_H
#define ASTERISM_ACTIVITY_H
#include "../json.h"

// One stack-owned record per model call. No prompts or generated text.
typedef struct activity {
    struct activity *next;
    double start, first, last, elapsed;
    int input, output, first_count, chunks;
    bool api;
} activity;

void activity_begin(activity *a, bool api);
void activity_update(activity *a, const jval *event);
void activity_end(activity *a);
void activity_reset(void);
activity activity_snapshot(int *active);
#endif
