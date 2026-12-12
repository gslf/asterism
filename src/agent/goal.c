// Long goals. A goal is kept in <data>/sessions/<id>/goal.json: its text, its state (running, paused, done), the
// step it is at and the notes of what was done. Each step is a turn that starts with a clean context: a message
// marked as a compaction (prompt.c) that holds the goal and the notes, so the model reads that and nothing older.
// The model records what it finished with the goal tool, and says when the goal is reached. After each step the
// next one starts, unless the goal was paused or reached, the turn was stopped or failed, STUCK steps in a row
// recorded nothing, or it took MAX_STEPS steps. The user is told when a goal is reached or pauses by itself.
#define _GNU_SOURCE
#include "goal.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "events.h"
#include "os.h"
#include "run.h"
#include "store.h"
#include "telegram.h"
#include "tools/tools.h"

#define MAX_STEPS 100
#define STUCK 3          // steps in a row without a note
#define MAX_NOTES 60     // notes kept (the oldest go)

typedef struct {
    char *text;
    char state[16];
    int step, quiet;     // quiet: steps in a row that recorded nothing
    bool noted;          // the step running recorded something
    char *notes[MAX_NOTES];
    int nnotes;
    char why[200];       // why it paused
} goal;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // taken before the turns' lock (run.c), never after

static char *file_of(const char *sid) { return tool_printf("%s/sessions/%s/goal.json", store_root(), sid); }

static void goal_free(goal *g) {
    free(g->text);
    for (int i = 0; i < g->nnotes; i++) free(g->notes[i]);
    memset(g, 0, sizeof(*g));
}

static bool load(const char *sid, goal *g) {
    memset(g, 0, sizeof(*g));
    char *path = file_of(sid);
    size_t n;
    char *text = os_read_file(path, &n);
    free(path);
    jval *v = text ? json_parse(text, n, NULL, 0) : NULL;
    free(text);
    if (!v || v->type != JOBJ) { json_free(v); return false; }
    g->text = strdup(json_str(json_get(v, "text"), ""));
    snprintf(g->state, sizeof(g->state), "%s", json_str(json_get(v, "state"), "paused"));
    g->step = (int)json_int(json_get(v, "step"), 0);
    g->quiet = (int)json_int(json_get(v, "quiet"), 0);
    g->noted = json_bool(json_get(v, "noted"), false);
    snprintf(g->why, sizeof(g->why), "%s", json_str(json_get(v, "why"), ""));
    for (const jval *x = json_get(v, "notes") ? json_get(v, "notes")->child : NULL; x && g->nnotes < MAX_NOTES; x = x->next)
        g->notes[g->nnotes++] = strdup(json_str(x, ""));
    json_free(v);
    return true;
}

static void put_json(jw *w, const goal *g, bool all) {
    jw_obj(w);
    jw_kstr(w, "text", g->text);
    jw_kstr(w, "state", g->state);
    jw_kint(w, "step", g->step);
    jw_kstr(w, "why", g->why);
    if (all) {
        jw_kint(w, "quiet", g->quiet);
        jw_kbool(w, "noted", g->noted);
    }
    jw_key(w, "notes");
    jw_arr(w);
    for (int i = 0; i < g->nnotes; i++) jw_str(w, g->notes[i]);
    jw_arr_end(w);
    jw_obj_end(w);
}

static void save(const char *sid, const goal *g) {
    jw w;
    jw_init(&w);
    put_json(&w, g, true);
    char *path = file_of(sid);
    os_write_file(path, w.buf, strlen(w.buf));
    free(path);
    jw_free(&w);
}

static void emit_goal(const char *sid) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "goal");
    jw_kstr(&w, "session", sid);
    jw_key(&w, "goal");
    goal_json(&w, sid);
    jw_obj_end(&w);
    ev_emit(sid, w.buf);
    jw_free(&w);
}

// to every screen and the phone, like the notify tool
static void tell(const char *sid, const char *text) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "notify");
    jw_kstr(&w, "session", sid);
    jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    ev_emit(NULL, w.buf);
    jw_free(&w);
    tg_notify(text);
}

static void pause_goal(const char *sid, goal *g, const char *why, bool told) {
    snprintf(g->state, sizeof(g->state), "paused");
    snprintf(g->why, sizeof(g->why), "%s", why);
    save(sid, g);
    if (told) {
        char *t = tool_printf("Goal paused (%s): %s", why, g->text);
        tell(sid, t);
        free(t);
    }
}

// The message that starts a step, at index `at`: the goal and what was done, as the whole context (a compaction
// that keeps nothing older).
static char *step_message(const char *sid, int at, void *ud) {
    (void)sid;
    const goal *g = ud;
    size_t len = 0, cap = 256;
    char *done = calloc(1, cap);
    for (int i = 0; i < g->nnotes; i++) {
        const size_t n = strlen(g->notes[i]) + 4;
        while (len + n + 1 > cap) done = realloc(done, cap *= 2);
        len += (size_t)sprintf(done + len, "- %s\n", g->notes[i]);
    }
    char *text = tool_printf("[Goal, step %d: %s]\n\n%s%s\nWork on the next part of the goal. Your earlier steps are "
                             "not in view: the notes above and the files are what is left of them. Record each part "
                             "you finish with the goal tool (action progress, a short note). When the whole goal is "
                             "reached and checked, call it with action done.",
                             g->step, g->text, g->nnotes ? "Done so far:\n" : "Nothing is done yet.\n", done);
    free(done);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    jw_kstr(&w, "content", text);
    jw_kbool(&w, "compact", true);
    jw_kbool(&w, "goal", true);
    jw_kint(&w, "step", g->step);
    jw_kint(&w, "kept", at + 1);
    jw_kint(&w, "t", (int64_t)os_time());
    jw_obj_end(&w);
    free(text);
    return w.buf;
}

// Start the next step, if the goal runs and the session has no turn (then the step starts when it ends). g_mu held.
static void next_step(const char *sid, goal *g) {
    if (strcmp(g->state, "running") || run_busy(sid)) return;
    if (g->step >= MAX_STEPS) { pause_goal(sid, g, "it took too many steps", true); return; }
    g->step++;
    g->noted = false;
    char err[200];
    if (!run_start(sid, step_message, g, err, sizeof(err))) {
        g->step--;
        if (!run_busy(sid)) pause_goal(sid, g, err, true);
        return;
    }
    save(sid, g);
}

bool goal_command(const char *sid, const char *args, char *err, size_t errlen) {
    while (*args == ' ' || *args == '\n') args++;
    pthread_mutex_lock(&g_mu);
    goal g;
    const bool has = load(sid, &g);
    bool ok = true;
    if (!strcmp(args, "pause") || !strcmp(args, "resume") || !strcmp(args, "drop")) {
        if (!has) { snprintf(err, errlen, "there is no goal in this session"); ok = false; }
        else if (!strcmp(args, "drop")) {
            char *path = file_of(sid);
            remove(path);
            free(path);
        } else if (!strcmp(args, "pause")) pause_goal(sid, &g, "paused by the user", false);
        else if (!strcmp(g.state, "done")) { snprintf(err, errlen, "the goal is reached"); ok = false; }
        else {
            snprintf(g.state, sizeof(g.state), "running");
            g.why[0] = 0;
            g.quiet = 0;
            save(sid, &g);
            next_step(sid, &g);
        }
    } else if (!*args) {
        snprintf(err, errlen, "write the goal after /goal");
        ok = false;
    } else {   // a new goal: it starts now, or when the turn running ends
        goal_free(&g);
        g.text = strdup(args);
        snprintf(g.state, sizeof(g.state), "running");
        save(sid, &g);
        next_step(sid, &g);
    }
    goal_free(&g);
    pthread_mutex_unlock(&g_mu);
    if (ok) emit_goal(sid);
    return ok;
}

void goal_turn_ended(const char *sid, int from, bool stopped) {
    pthread_mutex_lock(&g_mu);
    goal g;
    if (!load(sid, &g) || strcmp(g.state, "running")) {
        goal_free(&g);
        pthread_mutex_unlock(&g_mu);
        return;
    }
    jval *msgs = store_messages(sid);
    const bool step = json_bool(json_get(json_at(msgs, (size_t)from), "goal"), false);
    json_free(msgs);
    if (step) {
        g.quiet = g.noted ? 0 : g.quiet + 1;
        g.noted = false;
        save(sid, &g);
    }
    if (stopped) pause_goal(sid, &g, "the turn was stopped or failed", true);
    else if (g.quiet >= STUCK) pause_goal(sid, &g, "the last steps recorded no progress", true);
    else next_step(sid, &g);
    goal_free(&g);
    pthread_mutex_unlock(&g_mu);
    emit_goal(sid);
}

static void *resume_all(void *arg) {
    (void)arg;
    os_sleep_ms(3000);   // the server listens by then: the steps reach the model
    session_info *ss;
    const int n = store_sessions(NULL, &ss);
    for (int i = 0; i < n; i++) {
        pthread_mutex_lock(&g_mu);
        goal g;
        if (load(ss[i].id, &g)) next_step(ss[i].id, &g);
        goal_free(&g);
        pthread_mutex_unlock(&g_mu);
    }
    free(ss);
    return NULL;
}

void goal_resume_all(void) {
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &at, resume_all, NULL);
    pthread_attr_destroy(&at);
}

bool goal_note(const char *sid, bool done, const char *note, char *err, size_t errlen) {
    pthread_mutex_lock(&g_mu);
    goal g;
    const bool ok = load(sid, &g);
    if (!ok) snprintf(err, errlen, "there is no goal in this session");
    else {
        if (g.nnotes == MAX_NOTES) {
            free(g.notes[0]);
            memmove(g.notes, g.notes + 1, sizeof(g.notes[0]) * (MAX_NOTES - 1));
            g.nnotes--;
        }
        g.notes[g.nnotes++] = strdup(note);
        g.noted = true;
        if (done) {
            snprintf(g.state, sizeof(g.state), "done");
            g.why[0] = 0;
        }
        save(sid, &g);
        if (done) {
            char *t = tool_printf("Goal reached: %s", g.text);
            tell(sid, t);
            free(t);
        }
    }
    goal_free(&g);
    pthread_mutex_unlock(&g_mu);
    if (ok) emit_goal(sid);
    return ok;
}

void goal_json(jw *w, const char *sid) {
    pthread_mutex_lock(&g_mu);
    goal g;
    const bool has = load(sid, &g);
    pthread_mutex_unlock(&g_mu);
    if (has) put_json(w, &g, false);
    else jw_null(w);
    goal_free(&g);
}
