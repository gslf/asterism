// Event ring: a fixed array of the last EV_RING events, a counter and a condition variable for the waiters.
#define _GNU_SOURCE
#include "events.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    uint64_t seq;
    char session[32];
    char *json;
} event;

static event g_ring[EV_RING];
static uint64_t g_seq;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;

uint64_t ev_emit(const char *session, const char *json) {
    size_t n = strlen(json);
    char *full = malloc(n + 48);
    pthread_mutex_lock(&g_mu);
    uint64_t seq = ++g_seq;
    // {"seq":N, ...rest of the object}
    int k = snprintf(full, 48, "{\"seq\":%llu%s", (unsigned long long)seq, n > 2 ? "," : "");
    memcpy(full + k, json + 1, n);   // json starts with '{'; copy the rest including '}' and NUL
    event *e = &g_ring[seq % EV_RING];
    free(e->json);
    e->json = full;
    e->seq = seq;
    snprintf(e->session, sizeof(e->session), "%s", session ? session : "");
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return seq;
}

void ev_forget(const char *session) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < EV_RING; i++) {
        event *e = &g_ring[i];
        if (!strcmp(e->session, session)) {
            free(e->json);
            *e = (event){0};
        }
    }
    pthread_mutex_unlock(&g_mu);
}

void ev_changed(const char *what) {
    char j[128];
    snprintf(j, sizeof(j), "{\"type\":\"changed\",\"what\":\"%s\"}", what);
    ev_emit(NULL, j);
}

uint64_t ev_last(void) {
    pthread_mutex_lock(&g_mu);
    uint64_t s = g_seq;
    pthread_mutex_unlock(&g_mu);
    return s;
}

// An event is for a reader of `session` when it names that session or names none (list changes, notices).
static char *match(uint64_t from, const char *session, uint64_t *seq) {
    for (uint64_t s = from; s <= g_seq; s++) {
        event *e = &g_ring[s % EV_RING];
        if (e->seq != s) continue;
        if (session && *session && e->session[0] && strcmp(e->session, session)) continue;
        *seq = s;
        return strdup(e->json);
    }
    return NULL;
}

char *ev_next(uint64_t after, const char *session, int timeout_ms, uint64_t *seq) {
    struct timespec dl;
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += timeout_ms / 1000;
    dl.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&g_mu);
    char *out = NULL;
    for (;;) {
        if (g_seq > EV_RING && after + EV_RING < g_seq) {   // fell behind: what it missed is gone
            *seq = g_seq;
            out = strdup("{\"type\":\"reset\"}");
            break;
        }
        if (g_seq > after && (out = match(after + 1, session, seq))) break;
        if (g_seq > after) after = g_seq;   // nothing for this reader among the new events
        if (pthread_cond_timedwait(&g_cv, &g_mu, &dl) == ETIMEDOUT) {
            *seq = after;
            break;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return out;
}
