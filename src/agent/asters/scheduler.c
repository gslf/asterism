// Sleep until the next deadline or until a task changes.
#define _GNU_SOURCE
#include "internal.h"

static pthread_t g_thread;
static volatile int g_stop;
static bool g_started;

static void *scheduler(void *arg) {
    (void)arg;
    while (!g_stop) {
        aster *all;
        int n = asters_list(&all);
        const double now = os_time();
        double wake = now + 30;
        for (int i = 0; i < n; i++) {
            aster *a = &all[i];
            schedule s;
            char err[256];
            if (!a->enabled || !sched_parse(a->schedule, &s, err, sizeof(err))) continue;
            if (a->next_run <= now) {
                // the next run counts from now: a laptop that slept through runs does not make up for them
                a->next_run = sched_next(&s, now);
                schedule_update(a->id, schedule_set_next, a);
                schedule_start_fire(a->id);
            }
            if (a->next_run < wake) wake = a->next_run;
        }
        asters_free(all, n);
        pthread_mutex_lock(&asters_mu);
        struct timespec dl = {(time_t)wake + 1, 0};
        if (!g_stop) pthread_cond_timedwait(&asters_changed, &asters_mu, &dl);
        pthread_mutex_unlock(&asters_mu);
    }
    return NULL;
}

void asters_start(void) {
    g_stop = 0;
    g_started = pthread_create(&g_thread, NULL, scheduler, NULL) == 0;
}

void asters_stop(void) {
    if (!g_started) return;
    pthread_mutex_lock(&asters_mu);
    g_stop = 1;
    pthread_cond_broadcast(&asters_changed);
    pthread_mutex_unlock(&asters_mu);
    pthread_join(g_thread, NULL);
    g_started = false;
}
