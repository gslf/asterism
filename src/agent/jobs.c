// Background commands. Each runs in a thread of its own with its output in <data>/sessions/<id>/jobs/<n>.log. At the
// end the session gets a message from the harness with the exit code and the last lines (run_tell): it goes in at
// the next step of a turn that runs, or starts a turn. A job the model or the server stopped tells nothing.
#define _GNU_SOURCE
#include "jobs.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "os.h"
#include "run.h"
#include "store.h"
#include "tools/tools.h"

#define TAIL_BYTES 3000   // the end of the output in the message

typedef struct job {
    int id;
    char sid[32], *cmd, log[4300], workdir[4096];
    char **argv;
    double timeout, started, ended;
    volatile int cancel;   // stopped: by the model (jobs tool) or because the server ends
    bool done;
    int status;
    bool timed_out;
    struct job *next;
} job;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_finished = PTHREAD_COND_INITIALIZER;
static job *g_jobs;
static int g_next = 1;

static void free_job(job *j) {
    for (int i = 0; j->argv[i]; i++) free(j->argv[i]);
    free(j->argv);
    free(j->cmd);
    free(j);
}

static void secs_text(char *out, size_t n, double s) {
    const int t = (int)(s + 0.5);
    if (t < 60) snprintf(out, n, "%d s", t);
    else if (t < 3600) snprintf(out, n, "%d min %d s", t / 60, t % 60);
    else snprintf(out, n, "%d h %d min", t / 3600, t / 60 % 60);
}

static char *tail_of(const char *path) {
    size_t n;
    char *all = os_read_file(path, &n);
    if (!all) return strdup("");
    if (n <= TAIL_BYTES) return all;
    const char *from = all + n - TAIL_BYTES;
    while (*from && *from != '\n') from++;   // from a whole line
    char *out = strdup(*from ? from + 1 : from);
    free(all);
    return out;
}

static void *job_main(void *arg) {
    job *j = arg;
    int status;
    bool timed_out;
    const int rc = os_run_logged(j->argv, j->workdir, j->log, j->timeout, &j->cancel, &status, &timed_out);
    pthread_mutex_lock(&g_mu);
    j->status = rc == 0 ? status : -1;
    j->timed_out = timed_out;
    j->ended = os_time();
    const bool tell = !j->cancel;
    pthread_mutex_unlock(&g_mu);
    if (tell) {
        char took[48], how[96], title[160];
        secs_text(took, sizeof(took), j->ended - j->started);
        if (rc != 0) snprintf(how, sizeof(how), "it could not start");
        else if (timed_out) snprintf(how, sizeof(how), "stopped after its timeout");
        else snprintf(how, sizeof(how), "exit code %d", status);
        snprintf(title, sizeof(title), "Background command %d ended: %s", j->id, how);
        char *tail = tail_of(j->log);
        char *text = tool_printf("[Background command %d ended after %s: %s. It was: %s\nThe end of its output:\n%s%s"
                                 "All of its output: %s]",
                                 j->id, took, how, j->cmd, *tail ? tail : "(none)\n",
                                 *tail && tail[strlen(tail) - 1] != '\n' ? "\n" : "", j->log);
        run_tell(j->sid, title, text);
        free(text);
        free(tail);
    }
    pthread_mutex_lock(&g_mu);
    j->done = true;   // the command and its callback have both finished using j
    pthread_cond_broadcast(&g_finished);
    pthread_mutex_unlock(&g_mu);
    return NULL;
}

int jobs_start(const char *sid, const char *cmd, char *const argv[], const char *workdir, double timeout, char *log,
               size_t loglen, char *err, size_t errlen) {
    job *j = calloc(1, sizeof(job));
    snprintf(j->sid, sizeof(j->sid), "%s", sid);
    snprintf(j->workdir, sizeof(j->workdir), "%s", workdir);
    j->cmd = strdup(cmd);
    j->timeout = timeout;
    j->started = os_time();
    int n = 0;
    while (argv[n]) n++;
    j->argv = calloc((size_t)n + 1, sizeof(char *));
    for (int i = 0; i < n; i++) j->argv[i] = strdup(argv[i]);
    pthread_mutex_lock(&g_mu);
    for (job **p = &g_jobs; *p;) {   // forget the ones that ended a day ago
        job *o = *p;
        if (!o->done || j->started - o->ended < 86400) { p = &o->next; continue; }
        *p = o->next;
        free_job(o);
    }
    const int id = j->id = g_next++;
    char dir[4096];
    snprintf(dir, sizeof(dir), "%s/sessions/%s/jobs", store_root(), sid);
    snprintf(j->log, sizeof(j->log), "%s/%d.log", dir, j->id);
    j->next = g_jobs;
    g_jobs = j;
    pthread_mutex_unlock(&g_mu);
    snprintf(log, loglen, "%s", j->log);
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    const bool started = os_mkdirs(dir) && pthread_create(&t, &at, job_main, j) == 0;
    pthread_attr_destroy(&at);
    if (!started) {
        pthread_mutex_lock(&g_mu);
        j->done = true;
        j->status = -1;
        pthread_cond_broadcast(&g_finished);
        pthread_mutex_unlock(&g_mu);
        snprintf(err, errlen, "cannot start a background command");
        return -1;
    }
    return id;
}

char *jobs_text(const char *sid) {
    char *out = strdup("");
    pthread_mutex_lock(&g_mu);
    const double now = os_time();
    for (job *j = g_jobs; j; j = j->next) {
        if (strcmp(j->sid, sid)) continue;
        char took[48], state[96];
        secs_text(took, sizeof(took), (j->done ? j->ended : now) - j->started);
        if (!j->done) snprintf(state, sizeof(state), "running for %s", took);
        else if (j->cancel) snprintf(state, sizeof(state), "stopped after %s", took);
        else if (j->timed_out) snprintf(state, sizeof(state), "stopped after its timeout (%s)", took);
        else snprintf(state, sizeof(state), "ended after %s: exit code %d", took, j->status);
        char *line = tool_printf("%s%d. %s — %s; output: %s\n", out, j->id, j->cmd, state, j->log);
        free(out);
        out = line;
    }
    pthread_mutex_unlock(&g_mu);
    if (!*out) {
        free(out);
        out = strdup("There are no background commands in this session.");
    }
    return out;
}

bool jobs_stop(const char *sid, int id) {
    pthread_mutex_lock(&g_mu);
    bool ok = false;
    for (job *j = g_jobs; j; j = j->next)
        if (j->id == id && !strcmp(j->sid, sid) && !j->done) { j->cancel = 1; ok = true; }
    pthread_mutex_unlock(&g_mu);
    return ok;
}

// Do not hold the turn lock here. A command that just exited can still be
// delivering run_tell. Only detach records once the thread has finished.
bool jobs_forget(const char *sid) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 4;
    pthread_mutex_lock(&g_mu);
    for (;;) {
        bool running = false;
        for (job **p = &g_jobs; *p;) {
            job *j = *p;
            if (strcmp(j->sid, sid)) { p = &j->next; continue; }
            if (!j->done) {
                j->cancel = 1;
                running = true;
                p = &j->next;
            } else {
                *p = j->next;
                free_job(j);
            }
        }
        if (!running) break;
        if (pthread_cond_timedwait(&g_finished, &g_mu, &until) != 0) {
            pthread_mutex_unlock(&g_mu);
            return false;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return true;
}

void jobs_shutdown(void) {
    pthread_mutex_lock(&g_mu);
    for (job *j = g_jobs; j; j = j->next) j->cancel = 1;
    pthread_mutex_unlock(&g_mu);
    for (int i = 0; i < 30; i++) {   // up to 3 s for them to be killed (os_run_logged waits 2 s before SIGKILL)
        bool running = false;
        pthread_mutex_lock(&g_mu);
        for (job *j = g_jobs; j; j = j->next) running |= !j->done;
        pthread_mutex_unlock(&g_mu);
        if (!running) break;
        os_sleep_ms(100);
    }
}
