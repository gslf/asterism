// Capture a bounded token trace for the diagnostics endpoint.
#define _GNU_SOURCE
#include "../diag.h"

#include "../simd.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../util.h"

typedef struct {
    const char *name;
    uint64_t t0, t1;
    int16_t tid, layer;
} tev;

#define TRACE_CAP (1 << 20)
static tev *g_trace;
static atomic_int g_trace_n;
static int g_trace_tokens_left;
static bool g_trace_on;
static uint64_t g_trace_t0;
static pthread_mutex_t g_trace_mu = PTHREAD_MUTEX_INITIALIZER;
static char *g_trace_last;
static size_t g_trace_last_len;
static atomic_int g_trace_pending;

void trace_arm(int n_tokens) {
    atomic_store(&g_trace_pending, n_tokens > 0 ? n_tokens : 8);
}

bool trace_active(void) { return g_trace_on; }

void trace_event(const char *name, int tid, uint64_t t0, uint64_t t1, int layer) {
    if (!g_trace_on) return;
    int i = atomic_fetch_add(&g_trace_n, 1);
    if (i >= TRACE_CAP) return;
    g_trace[i] = (tev){name, t0, t1, (int16_t)tid, (int16_t)layer};
}

static void trace_finish(void) {
    int n = atomic_load(&g_trace_n);
    if (n > TRACE_CAP) n = TRACE_CAP;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "traceEvents");
    jw_arr(&w);
    const double us = 1e6 / (g_diag.tsc_hz > 0 ? g_diag.tsc_hz : 1e9);
    for (int i = 0; i < n; i++) {
        tev *e = &g_trace[i];
        jw_obj(&w);
        jw_kstr(&w, "name", e->name);
        jw_kstr(&w, "ph", "X");
        jw_kint(&w, "pid", 1);
        jw_kint(&w, "tid", e->tid);
        jw_knum(&w, "ts", (double)(e->t0 - g_trace_t0) * us);
        jw_knum(&w, "dur", (double)(e->t1 - e->t0) * us);
        if (e->layer >= 0) {
            jw_key(&w, "args");
            jw_obj(&w);
            jw_kint(&w, "layer", e->layer);
            jw_obj_end(&w);
        }
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_kstr(&w, "displayTimeUnit", "ms");
    jw_obj_end(&w);
    pthread_mutex_lock(&g_trace_mu);
    free(g_trace_last);
    g_trace_last = w.buf;
    g_trace_last_len = w.len;
    pthread_mutex_unlock(&g_trace_mu);
}

void trace_token_boundary(void) {
    int pending = atomic_exchange(&g_trace_pending, 0);
    if (pending) {
        if (!g_trace) g_trace = asterism_malloc(sizeof(tev) * TRACE_CAP);
        atomic_store(&g_trace_n, 0);
        g_trace_tokens_left = pending;
        g_trace_t0 = diag_tsc();
        g_trace_on = true;
        return;
    }
    if (!g_trace_on) return;
    if (--g_trace_tokens_left <= 0) {
        g_trace_on = false;
        trace_finish();
    }
}

char *trace_json(size_t *len) {
    pthread_mutex_lock(&g_trace_mu);
    char *r = NULL;
    if (g_trace_last) {
        r = asterism_malloc(g_trace_last_len + 1);
        memcpy(r, g_trace_last, g_trace_last_len + 1);
        *len = g_trace_last_len;
    }
    pthread_mutex_unlock(&g_trace_mu);
    return r;
}
