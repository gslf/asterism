#include "activity.h"
#include "../util.h"
#include <pthread.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static activity *calls, recent;

void activity_begin(activity *a, bool api) {
    pthread_mutex_lock(&mu);
    *a = (activity){.start = asterism_now(), .api = api, .next = calls};
    calls = a;
    pthread_mutex_unlock(&mu);
}

void activity_update(activity *a, const jval *event) {
    if (!a || !event) return;
    const jval *u = json_get(event, "usage");
    const jval *ch = json_at(json_get(event, "choices"), 0), *d = json_get(ch, "delta");
    bool piece = *json_str(json_get(ch,"text"), "") || *json_str(json_get(d,"content"), "") ||
                 *json_str(json_get(d,"reasoning"), "") || *json_str(json_get(d,"reasoning_content"), "") ||
                 json_at(json_get(d,"tool_calls"), 0);
    if (!piece && !u) return;
    double now = asterism_now();
    pthread_mutex_lock(&mu);
    a->input = json_int(json_get(u, "prompt_tokens"), a->input);
    int count = json_int(json_get(u, "completion_tokens"), a->output);
    if (piece) {
        a->chunks++;
        if (!a->first) { a->first = now; a->first_count = count; }
    }
    if (count > a->output || piece) a->last = now;
    a->output = count;
    pthread_mutex_unlock(&mu);
}

void activity_end(activity *a) {
    pthread_mutex_lock(&mu);
    activity **p = &calls;
    while (*p && *p != a) p = &(*p)->next;
    if (*p) *p = a->next;
    a->elapsed = asterism_now() - a->start;
    a->next = NULL;
    if (a->chunks || a->output) recent = *a;
    pthread_mutex_unlock(&mu);
}

void activity_reset(void) {
    pthread_mutex_lock(&mu);
    recent = (activity){0};
    pthread_mutex_unlock(&mu);
}

activity activity_snapshot(int *active) {
    pthread_mutex_lock(&mu);
    activity a = recent;
    *active = 0;
    for (activity *p = calls; p; p = p->next) {
        if (!*active || p->last > a.last) a = *p;
        (*active)++;
    }
    a.next = NULL;
    if (*active) a.elapsed = asterism_now() - a.start;
    pthread_mutex_unlock(&mu);
    return a;
}
