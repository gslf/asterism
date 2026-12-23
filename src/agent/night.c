// The night work (night.h). It runs when no turn has run for IDLE_SECS and the last run is EVERY_SECS old, and stops
// even during a model call when a foreground turn starts.
#define _GNU_SOURCE
#include "night.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../json.h"
#include "hclient.h"
#include "memory.h"
#include "model.h"
#include "os.h"
#include "prompt.h"
#include "run.h"
#include "store.h"
#include "tools/tools.h"

#define IDLE_SECS (30 * 60)
#define EVERY_SECS (20 * 3600)
#define RECENT_SECS (7 * 86400)    // projects whose opening is prepared: used in the last week
#define MAX_SESSIONS 12            // sessions read in one night, newest first
#define FACTS_TOKENS 600

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static pthread_t g_thread;
static bool g_started, g_auto, g_stop, g_asked, g_running;
static volatile int g_cancel;   // the server stops: a request in progress ends

static char *state_path(void) { return tool_printf("%s/night.json", store_root()); }

static double last_run(void) {
    char *p = state_path(), err[64];
    size_t n;
    char *text = os_read_file(p, &n);
    jval *v = text ? json_parse(text, n, err, sizeof(err)) : NULL;
    const double t = json_num(json_get(v, "last"), 0);
    json_free(v);
    free(text);
    free(p);
    return t;
}

static void set_last_run(double t) {
    char *p = state_path(), *text = tool_printf("{\"last\":%.0f}\n", t);
    os_write_file(p, text, strlen(text));
    free(text);
    free(p);
}

static bool stopping(void) {
    pthread_mutex_lock(&g_mu);
    const bool s = g_stop;
    pthread_mutex_unlock(&g_mu);
    return s || g_cancel || run_any();   // the user came back: the rest waits for the next night
}

static void no_text(void *ud, const char *r, size_t nr, const char *c, size_t nc) {}
static void no_call(void *ud, int i, const char *id, const char *name, const char *args) {}

static const char *ASK =
    "[Night work, not a message of the user: the session is over for today.] List what a later session in this "
    "project should know from this session and cannot find in the project's files: the user's preferences and "
    "decisions, and facts learned about the project. Write at most 3 lines, each starting with \"- \", plain and "
    "short; write only \"none\" when there is nothing.";

// what a later session should know from session s, saved as memories of its project; the number saved
static int session_facts(const session_info *s) {
    project p;
    if (!store_project_get(s->project, &p)) return 0;
    jval *msgs = store_messages(s->id);
    bool replied = false;
    for (const jval *m = msgs->child; m && !replied; m = m->next)
        replied = !strcmp(json_str(json_get(m, "role"), ""), "assistant");
    int saved = 0;
    if (replied) {
        char *wd = store_workdir(s), *fd = store_files_dir(s->id);
        char *workdir = os_abspath(wd, NULL), *files = os_abspath(fd, NULL);
        char *tools = tools_json(g_auto), *system = prompt_system(g_auto ? tools : NULL);
        char *context = run_context(s, &p, workdir, files, msgs);
        // as the session's own requests start, so the engine resumes from them
        char *req = prompt_request(system, context, msgs, s->effort, g_auto ? "[]" : tools, ASK, FACTS_TOKENS, run_vision());
        if (g_auto) {   // local model only
            char *bg = tool_printf("{\"asterism_background\":true,%s", req + 1);
            free(req);
            req = bg;
        }
        const model_cb cb = {.on_text = no_text, .on_call = no_call, .cancel = &g_cancel};
        model_reply rep;
        model_chat(run_model_url(), run_model_key(), req, &cb, &rep);
        char *known = memory_list(p.id, NULL);
        for (char *line = rep.err[0] ? NULL : rep.content; line && *line;) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = 0;
            if (!strncmp(line, "- ", 2) && strlen(line) > 6 && saved < 3 && (!known || !strstr(known, line + 2))) {
                char id[16];
                if (memory_save(p.id, line + 2, false, NULL, 0, id)) saved++;
            }
            line = nl ? nl + 1 : NULL;
        }
        free(known);
        model_reply_free(&rep);
        free(req);
        free(system);
        free(context);
        free(tools);
        free(workdir);
        free(files);
        free(wd);
        free(fd);
    }
    json_free(msgs);
    return saved;
}

static bool any_body(void *ud, const char *data, size_t n) { return true; }

// The opening of a new session of project p, read and kept by the engine.
static bool project_opening(const project *p) {
    char *tools = tools_json(g_auto), *system = prompt_system(g_auto ? tools : NULL), *head = prompt_context_project(p);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "model", run_model_id());
    jw_kbool(&w, "save", true);
    settings st;
    settings_get(&st);
    jw_kstr(&w, "reasoning_effort", st.effort);
    jw_key(&w, "tools");
    jw_raw(&w, g_auto ? "[]" : tools);
    jw_key(&w, "messages");
    jw_arr(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "system");
    jw_kstr(&w, "content", system);
    jw_obj_end(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    jw_kstr(&w, "content", head);
    jw_obj_end(&w);
    jw_arr_end(&w);
    jw_obj_end(&w);
    char url[1100], auth[300] = "";
    snprintf(url, sizeof(url), "%s/read_ahead", run_model_url());
    if (*run_model_key()) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", run_model_key());
    hc_result res;
    hc_request("POST", url, auth, w.buf, strlen(w.buf), any_body, NULL, &g_cancel, &res);
    jw_free(&w);
    free(system);
    free(head);
    free(tools);
    return res.status == 200;
}

static void night_work(void) {
    const double since = last_run(), now = os_time();
    fprintf(stderr, "asterism: night work started\n");
    session_info *all;
    const int n = store_sessions(NULL, &all);   // newest first
    int read = 0, facts = 0, openings = 0;
    for (int i = 0; i < n && read < MAX_SESSIONS && !stopping(); i++) {
        if (all[i].updated <= since || all[i].aster[0] || !strcmp(all[i].project, CHAT_PROJECT)) continue;
        facts += session_facts(&all[i]);
        read++;
    }
    project *ps;
    const int np = store_projects(&ps);
    for (int i = 0; i < np && !stopping(); i++) {
        bool recent = false;
        for (int j = 0; j < n && !recent; j++) recent = !strcmp(all[j].project, ps[i].id) && now - all[j].updated < RECENT_SECS;
        if (recent && ps[i].folder[0]) openings += project_opening(&ps[i]);
    }
    free(ps);
    free(all);
    if (!stopping()) set_last_run(now);
    fprintf(stderr, "asterism: night work: %d sessions read, %d facts kept, %d openings prepared%s\n", read, facts,
            openings, stopping() ? " (stopped: the agent is in use)" : "");
}

static void *loop(void *arg) {
    pthread_mutex_lock(&g_mu);
    while (!g_stop) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 60;
        if (!g_asked) pthread_cond_timedwait(&g_cv, &g_mu, &ts);
        if (g_stop) break;
        const double now = os_time();
        const bool due = g_asked || (g_auto && !run_any() && now - run_last_activity() >= IDLE_SECS &&
                                     now - last_run() >= EVERY_SECS);
        if (!due) continue;
        g_asked = false;
        g_cancel = 0;
        g_running = true;
        pthread_mutex_unlock(&g_mu);
        night_work();
        pthread_mutex_lock(&g_mu);
        g_running = false;
    }
    pthread_mutex_unlock(&g_mu);
    return NULL;
}

void night_start(bool automatic) {
    pthread_mutex_lock(&g_mu);
    g_auto = automatic;
    g_stop = false;
    g_cancel = 0;
    if (!g_started) g_started = pthread_create(&g_thread, NULL, loop, NULL) == 0;
    pthread_mutex_unlock(&g_mu);
}

void night_interrupt(void) {
    pthread_mutex_lock(&g_mu);
    if (g_running) g_cancel = 1;
    pthread_mutex_unlock(&g_mu);
}

void night_stop(void) {
    pthread_mutex_lock(&g_mu);
    const bool started = g_started;
    g_stop = true;
    g_cancel = 1;
    g_started = false;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    if (started) pthread_join(g_thread, NULL);
}

bool night_now(void) {
    pthread_mutex_lock(&g_mu);
    const bool ok = g_started && !g_running && !g_asked;
    if (ok) {
        g_asked = true;
        pthread_cond_broadcast(&g_cv);
    }
    pthread_mutex_unlock(&g_mu);
    return ok;
}

bool night_running(void) {
    pthread_mutex_lock(&g_mu);
    const bool r = g_running || g_asked;
    pthread_mutex_unlock(&g_mu);
    return r;
}
