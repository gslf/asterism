// The agent loop. A turn: build the request (system text, the session's messages, the tools), stream the model's
// reply as events, save it, run its tool calls (asking first when the permission mode wants it), save their
// results, and call the model again until it answers without a tool call.
// - The user can write while a turn runs: the message waits, the model's reply in progress is cut (it is saved,
//   marked interrupted), calls not started yet are not run, and the message goes in at the next step.
// - When the model made a plan (tools/plan.c) and stops with steps left, the harness tells it so and the turn goes
//   on; after MAX_NOTES such notes with no progress the turn ends with an error.
// - A call that gives the same result as the same call before is a sign of going in circles: the third time the
//   model is told so, the LOOP_STOP-th time the turn ends with an error.
// The request itself is built in prompt.c.
// The live state of a turn and the event that reports each change are updated together under g_mu, and so are the
// saved messages: run_snapshot then gives a state that matches the event stream exactly up to its number.
#define _GNU_SOURCE
#include "run.h"
#include "activity.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../json.h"
#include "../util.h"
#include "allow.h"
#include "changes.h"
#include "diary.h"
#include "events.h"
#include "goal.h"
#include "hclient.h"
#include "model.h"
#include "night.h"
#include "os.h"
#include "prompt.h"
#include "sandbox.h"
#include "store.h"
#include "tools/tools.h"
#include "undo.h"

#define MAX_STEPS 64           // model calls in one turn
#define MAX_CALLS 16           // tool calls shown live per model call
#define MAX_QUEUED 8           // messages waiting for the next step
#define MAX_NOTES 3            // notes in a row about an unfinished plan that did not move
#define LOOP_WARN 3            // the same call with the same result: the model is told
#define LOOP_STOP 5            // ... and the turn ends
#define MAX_SEEN 128           // calls remembered in a turn

typedef struct { char *p; size_t n, cap; } buf;

static void put(buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        while (b->n + n + 1 > b->cap) b->cap = b->cap ? b->cap * 2 : 1024;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

typedef struct {
    char id[64], name[64];
    buf args;
    const char *state;   // writing, waiting (for the user's OK), running, done
} live_call;

enum { CHECK_CONSOLE = 1, CHECK_WEB = 2, CHECK_GUI = 4, CHECK_TUI = 8, CHECK_UI = CHECK_WEB | CHECK_GUI | CHECK_TUI };

typedef struct run {
    char sid[32];
    volatile int cancel;             // the user stopped the turn
    volatile int interrupt;          // the model call must end now: stopped, or the user wrote
    char *queued[MAX_QUEUED];        // the user's messages waiting for the next step (JSON objects)
    int nqueued;
    char *events[MAX_QUEUED];        // the harness's messages about what happened meanwhile (run_tell), the same way
    int nevents;
    int from;                        // the message that started the turn
    bool ended;                      // a new message starts a new turn now
    uint64_t seen[MAX_SEEN];         // the calls of this turn with their results (hashes), and how often each came
    int seen_n[MAX_SEEN], nseen;
    bool looped, tmp_warned;
    const char *stall;
    int failures, reversals, edits, inspections;
    uint64_t last_path, last_read, edit[16];
    unsigned next_edit;
    bool check_failed, changed_since_failure, reminded;
    unsigned pending_checks, passed_checks;  // a check of one interface cannot clear a failure on another
    int remaining, token_limit, warning_level;
    int writes, commands, command_errors, pending_steps, since_plan, unchecked;
    double deadline;
    pthread_t timer;
    bool timer_started, timed_out;
    buf reasoning, content;          // the model call in progress
    live_call calls[MAX_CALLS];
    int ncalls;
    bool saved;                      // the model call's reply is saved: its text is in the messages now
    char approval[16];               // pending approval id, "" when none
    char *approval_summary;
    char approval_tool[64];
    const char *approval_risk;
    int approval_call;
    int answer;                      // -1 waiting, 0 denied, 1 allowed, 2 allowed always (in this project)
    bool denied;                     // the user denied a call in this turn: what writes asks from now on
    char question[16];               // pending question id (ask_user), "" when none
    char *question_text, *question_options;   // its text, and its options as a JSON array
    int question_call;
    char *reply;                     // the user's answer to it, NULL while waiting
    bool compacting;                 // the model is writing the summary of the session
    int read_done, read_total;       // the reading of the prompt of the model call in progress (0 of 0: none told)
    double read_secs;
    double started;
    struct run *next;
} run;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static run *g_runs;
static double g_activity;   // when a turn last started or ended, or the user last typed (g_mu)
static bool g_switching;
static bool g_down;   // the server is stopping: no turn starts
static char g_url[1024], g_key[256];
static bool g_local;
static run_usage usage;

run_usage run_last_usage(void) {
    pthread_mutex_lock(&g_mu);
    run_usage copy = usage;
    pthread_mutex_unlock(&g_mu);
    return copy;
}
static const char *g_engine = "external", *g_model = "asterism";

const char *run_engine(void) { return g_engine; }
const char *run_model_id(void) { return g_model; }
static volatile int g_cancel_draft;   // foreground work takes over the current prefix

static int limit_env(const char *name, int fallback) {
    const char *s = getenv(name);
    if (!s || !*s) return fallback;
    char *end;
    long n = strtol(s, &end, 10);
    return !*end && n > 0 && n <= 1000000 ? (int)n : fallback;
}

static atomic_int g_vision = -1;

void run_init(const char *model_url, const char *api_key, bool local, const char *engine, const char *model) {
    pthread_mutex_lock(&g_mu);
    g_vision = -1;
    g_local = local;
    usage = (run_usage){0};
    activity_reset();
    g_engine = engine;
    g_model = model;
    snprintf(g_url, sizeof(g_url), "%s", model_url);
    while (*g_url && g_url[strlen(g_url) - 1] == '/') g_url[strlen(g_url) - 1] = 0;
    snprintf(g_key, sizeof(g_key), "%s", api_key ? api_key : "");
    g_activity = os_time();   // idle time counts from the start
    pthread_mutex_unlock(&g_mu);
}

const char *run_model_url(void) { return g_url; }
const char *run_model_key(void) { return g_key; }

bool run_ready(void) {
    pthread_mutex_lock(&g_mu);
    bool ready = *g_url && !g_switching;
    pthread_mutex_unlock(&g_mu);
    return ready;
}

bool run_vision(void) {
    if (!strcmp(g_engine, "vllm") || !strcmp(g_engine, "ollama")) return false;
    if (g_vision >= 0) return g_vision;
    char url[1100], auth[300] = "";
    snprintf(url, sizeof(url), "%s/models", g_url);
    if (*g_key) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", g_key);
    hc_result res;
    char *body = hc_fetch("GET", url, *auth ? auth : NULL, NULL, &res);
    char err[64];
    jval *v = body && res.status == 200 ? json_parse(body, strlen(body), err, sizeof(err)) : NULL;
    if (v) g_vision = json_bool(json_get(json_at(json_get(v, "data"), 0), "vision"), false);
    json_free(v);
    free(body);
    return g_vision > 0;
}

static run *find(const char *sid) {
    for (run *r = g_runs; r; r = r->next) if (!strcmp(r->sid, sid)) return r;
    return NULL;
}

static void emit(const char *sid, jw *w) {   // w holds an event object; it is freed
    ev_emit(sid, w->buf);
    jw_free(w);
}

static void emit_busy(const char *sid, bool busy) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "busy");
    jw_kstr(&w, "session", sid);
    jw_kbool(&w, "busy", busy);
    jw_obj_end(&w);
    emit(sid, &w);
}

// the latest turn the user can undo (-1: none)
static void emit_undo(const char *sid) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "undo");
    jw_kstr(&w, "session", sid);
    jw_kint(&w, "turn", undo_latest(sid));
    jw_obj_end(&w);
    emit(sid, &w);
}

// the files a turn changed, as they are now (changes.h); computed before g_mu is taken, emitted under it
static char *changes_event(const char *sid, int turn) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "changes");
    jw_kstr(&w, "session", sid);
    jw_kint(&w, "turn", turn);
    jw_key(&w, "files");
    changes_turn_json(&w, sid, turn);
    jw_obj_end(&w);
    return w.buf;
}

static void emit_error(const char *sid, const char *text) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "error");
    jw_kstr(&w, "session", sid);
    jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    emit(sid, &w);
}

// Save a message (a JSON object) and tell the readers; "n" is its index in the session, so a reader that loaded the
// session meanwhile can tell whether it already has it. Returns the index.
// reply_of: the run whose model reply this message is (it is marked saved), or NULL.
static int save_locked(const char *sid, const char *msg, run *reply_of) {   // g_mu held
    size_t n = strlen(msg);
    char *ev = malloc(n + 128);
    int index = store_append(sid, msg);
    snprintf(ev, n + 128, "{\"type\":\"message\",\"session\":\"%s\",\"n\":%d,\"message\":%s}", sid, index, msg);
    ev_emit(sid, ev);
    if (reply_of) reply_of->saved = true;
    free(ev);
    return index;
}

static int save_message(const char *sid, const char *msg, run *reply_of) {
    pthread_mutex_lock(&g_mu);
    int index = save_locked(sid, msg, reply_of);
    pthread_mutex_unlock(&g_mu);
    return index;
}

static void queued_json(jw *w, const run *r) {   // g_mu held
    jw_arr(w);
    for (int i = 0; i < r->nqueued; i++) jw_raw(w, r->queued[i]);
    jw_arr_end(w);
}

static void emit_queued(run *r) {   // g_mu held: the messages waiting, all of them
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "queued");
    jw_kstr(&w, "session", r->sid);
    jw_key(&w, "messages");
    queued_json(&w, r);
    jw_obj_end(&w);
    emit(r->sid, &w);
}

static void emit_compacting(run *r, bool on) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "compacting");
    jw_kstr(&w, "session", r->sid);
    jw_kbool(&w, "on", on);
    jw_obj_end(&w);
    pthread_mutex_lock(&g_mu);
    r->compacting = on;
    emit(r->sid, &w);
    pthread_mutex_unlock(&g_mu);
}

// The messages the user wrote meanwhile go in now, after the results of the calls before them (and what the harness
// was told meanwhile, before them). True when any did.
static bool take_queued(run *r) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < r->nevents; i++) {
        save_locked(r->sid, r->events[i], NULL);
        free(r->events[i]);
    }
    r->nevents = 0;
    const bool any = r->nqueued > 0;
    for (int i = 0; i < r->nqueued; i++) {
        save_locked(r->sid, r->queued[i], NULL);
        free(r->queued[i]);
    }
    r->nqueued = 0;
    if (any) emit_queued(r);
    r->interrupt = r->cancel;
    pthread_mutex_unlock(&g_mu);
    return any;
}

static bool waiting(run *r) {   // a message of the user waits for the next step
    pthread_mutex_lock(&g_mu);
    const bool w = r->nqueued > 0;
    pthread_mutex_unlock(&g_mu);
    return w;
}

static bool told(run *r) {   // a message of the harness (run_tell) waits for the next step
    pthread_mutex_lock(&g_mu);
    const bool w = r->nevents > 0;
    pthread_mutex_unlock(&g_mu);
    return w;
}

/* ---------------- live state and model callbacks ---------------- */

static void on_text(void *ud, const char *r, size_t nr, const char *c, size_t nc) {
    run *x = ud;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "delta");
    jw_kstr(&w, "session", x->sid);
    if (nr) { jw_key(&w, "r"); jw_strn(&w, r, nr); }
    if (nc) { jw_key(&w, "c"); jw_strn(&w, c, nc); }
    jw_obj_end(&w);
    pthread_mutex_lock(&g_mu);
    if (nr) put(&x->reasoning, r, nr);
    if (nc) put(&x->content, c, nc);
    emit(x->sid, &w);
    pthread_mutex_unlock(&g_mu);
}

static void on_progress(void *ud, int done, int total, double secs) {
    run *x = ud;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "progress");
    jw_kstr(&w, "session", x->sid);
    jw_kint(&w, "done", done);
    jw_kint(&w, "total", total);
    jw_knum(&w, "secs", secs);
    jw_obj_end(&w);
    pthread_mutex_lock(&g_mu);
    x->read_done = done;
    x->read_total = total;
    x->read_secs = secs;
    emit(x->sid, &w);
    pthread_mutex_unlock(&g_mu);
}

static void on_call(void *ud, int i, const char *id, const char *name, const char *args) {
    run *x = ud;
    if (i >= MAX_CALLS) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "call");
    jw_kstr(&w, "session", x->sid);
    jw_kint(&w, "i", i);
    jw_kstr(&w, "id", id);
    jw_kstr(&w, "name", name);
    jw_kstr(&w, "a", args);
    jw_obj_end(&w);
    pthread_mutex_lock(&g_mu);
    if (i >= x->ncalls) x->ncalls = i + 1;
    live_call *c = &x->calls[i];
    if (!c->state) c->state = "writing";
    if (*id && !c->id[0]) snprintf(c->id, sizeof(c->id), "%s", id);
    if (*name && !c->name[0]) snprintf(c->name, sizeof(c->name), "%s", name);
    put(&c->args, args, strlen(args));
    emit(x->sid, &w);
    pthread_mutex_unlock(&g_mu);
}

// a new model call starts: the live state of the previous one goes (no event: readers clear it on the first delta)
static void reset_live(run *r) {
    pthread_mutex_lock(&g_mu);
    r->reasoning.n = r->content.n = 0;
    if (r->reasoning.p) r->reasoning.p[0] = 0;
    if (r->content.p) r->content.p[0] = 0;
    for (int i = 0; i < r->ncalls; i++) {
        free(r->calls[i].args.p);
        memset(&r->calls[i], 0, sizeof(live_call));
    }
    r->ncalls = 0;
    r->saved = false;
    r->read_done = r->read_total = 0;
    pthread_mutex_unlock(&g_mu);
}

static void set_state(run *r, int i, const char *state) {   // g_mu held
    if (i >= MAX_CALLS) return;
    r->calls[i].state = state;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "tool");
    jw_kstr(&w, "session", r->sid);
    jw_kint(&w, "i", i);
    jw_kstr(&w, "state", state);
    jw_obj_end(&w);
    emit(r->sid, &w);
}

static void call_state(run *r, int i, const char *state) {
    pthread_mutex_lock(&g_mu);
    set_state(r, i, state);
    pthread_mutex_unlock(&g_mu);
}

/* ---------------- tool calls ---------------- */

// Ask the user about a call and wait for the answer. 1 allowed, 2 allowed always, 0 denied, -1 stopped or the user
// wrote instead.
static int ask(run *r, int i, const char *name, const jval *args, tool_risk risk) {
    char *summary = tool_summary(name, args), id[16];
    const char *risk_name = risk == RISK_EXEC ? "exec" : risk == RISK_WRITE ? "write" : "read";
    snprintf(id, sizeof(id), "k%llx", (unsigned long long)(os_time() * 1000) & 0xffffffffull);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "approval");
    jw_kstr(&w, "session", r->sid);
    jw_kstr(&w, "id", id);
    jw_kint(&w, "i", i);
    jw_kstr(&w, "tool", name);
    jw_kstr(&w, "summary", summary);
    jw_kstr(&w, "risk", risk_name);
    jw_kbool(&w, "pending", true);
    jw_obj_end(&w);
    pthread_mutex_lock(&g_mu);
    snprintf(r->approval, sizeof(r->approval), "%s", id);
    free(r->approval_summary);
    r->approval_summary = summary;
    snprintf(r->approval_tool, sizeof(r->approval_tool), "%s", name);
    r->approval_risk = risk_name;
    r->approval_call = i;
    r->answer = -1;
    set_state(r, i, "waiting");
    emit(r->sid, &w);
    while (r->answer < 0 && !r->cancel && !r->nqueued) {
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 1;
        pthread_cond_timedwait(&g_cv, &g_mu, &dl);
    }
    const int answer = r->cancel ? -1 : r->answer;
    const bool allowed = answer >= 1;
    r->approval[0] = 0;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "approval");
    jw_kstr(&w, "session", r->sid);
    jw_kstr(&w, "id", id);
    jw_kbool(&w, "pending", false);
    jw_kbool(&w, "allowed", allowed);
    jw_obj_end(&w);
    emit(r->sid, &w);
    pthread_mutex_unlock(&g_mu);
    return answer;
}

#define MAX_OPTIONS 6

// ask_user: show the question and wait for the answer, which is the call's result. A message the user writes
// instead answers it too: it goes in at the next step.
static char *question(run *r, int i, const jval *a) {
    const char *text = json_str(json_get(a, "question"), "");
    if (!*text) return tool_printf("error: the question is empty");
    jw o;
    jw_init(&o);
    jw_arr(&o);
    int n = 0;
    const jval *opts = json_get(a, "options");
    for (const jval *x = opts && opts->type == JARR ? opts->child : NULL; x && n < MAX_OPTIONS; x = x->next)
        if (x->type == JSTR && x->len) { jw_strn(&o, x->str, x->len < 200 ? x->len : 200); n++; }
    jw_arr_end(&o);
    char id[16];
    snprintf(id, sizeof(id), "q%llx", (unsigned long long)(os_time() * 1000) & 0xffffffffull);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "question");
    jw_kstr(&w, "session", r->sid);
    jw_kstr(&w, "id", id);
    jw_kint(&w, "i", i);
    jw_kstr(&w, "text", text);
    jw_key(&w, "options");
    jw_raw(&w, o.buf);
    jw_kbool(&w, "pending", true);
    jw_obj_end(&w);
    pthread_mutex_lock(&g_mu);
    snprintf(r->question, sizeof(r->question), "%s", id);
    r->question_text = strdup(text);
    r->question_options = o.buf;
    r->question_call = i;
    r->reply = NULL;
    set_state(r, i, "waiting");
    emit(r->sid, &w);
    while (!r->reply && !r->cancel && !r->nqueued) pthread_cond_wait(&g_cv, &g_mu);
    char *reply = r->reply;
    r->reply = NULL;
    r->question[0] = 0;
    free(r->question_text);
    free(r->question_options);
    r->question_text = r->question_options = NULL;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "question");
    jw_kstr(&w, "session", r->sid);
    jw_kstr(&w, "id", id);
    jw_kbool(&w, "pending", false);
    if (reply) jw_kstr(&w, "answer", reply);
    jw_obj_end(&w);
    emit(r->sid, &w);
    pthread_mutex_unlock(&g_mu);
    char *out = r->cancel ? tool_printf("error: stopped by the user")
              : reply     ? tool_printf("The user answered: %s", reply)
                          : tool_printf("The user answered with a message: it follows.");
    free(reply);
    return out;
}

// plan: the plan a plan call saved, or NULL
static void tool_message(const char *sid, const char *call_id, const char *name, const char *result, bool ok,
                         const char *plan, const char *picture) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "tool");
    jw_kstr(&w, "tool_call_id", call_id);
    jw_kstr(&w, "name", name);
    jw_kstr(&w, "content", result);
    jw_kbool(&w, "ok", ok);
    if (plan) { jw_key(&w, "plan"); jw_raw(&w, plan); }
    if (picture) { jw_key(&w, "pictures"); jw_arr(&w); jw_str(&w, picture); jw_arr_end(&w); }
    jw_kint(&w, "t", (int64_t)(os_time()));
    jw_obj_end(&w);
    save_message(sid, w.buf, NULL);
    jw_free(&w);
}

static uint64_t fnv(uint64_t h, const char *s) {
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    return (h ^ 0xff) * 1099511628211ULL;
}

// How many times this call has given this result in the turn, this one included.
static int repeats(run *r, const char *name, const char *args, const char *result) {
    const uint64_t h = fnv(fnv(fnv(14695981039346656037ULL, name), args), result);
    for (int i = 0; i < r->nseen; i++)
        if (r->seen[i] == h) return ++r->seen_n[i];
    if (r->nseen == MAX_SEEN) return 1;
    r->seen[r->nseen] = h;
    r->seen_n[r->nseen++] = 1;
    return 1;
}

// Catch changing arguments that an exact repeat counter misses. A single undo is normal;
// repeated oscillation on the same edits, even with reads in between, is not.
static const char *observe(run *r, const tool_ctx *ctx, const char *name, const jval *a, bool ok, bool inspected) {
    const bool ui = !strcmp(name, "test_ui");
    const char *kind = arg_str(a, "kind", "web");
    unsigned check = !strcmp(name, "test_terminal") ? CHECK_CONSOLE : !ui || inspected ? 0 :
                     !strcmp(kind, "web") ? CHECK_WEB : !strcmp(kind, "gui") ? CHECK_GUI :
                     !strcmp(kind, "tui") ? CHECK_TUI : 0;
    const bool command = check || (!strcmp(name, "run_command") && !arg_bool(a, "background", false));
    const bool after_write = r->unchecked > 0;
    const bool inspection = command && !check && judge_reads_only(ctx, arg_str(a, "command", ""));
    const bool write = !strcmp(name, "edit_file") || !strcmp(name, "write_file");
    if (command) {
        r->commands++;
        if (!inspection) r->unchecked = 0;
        if (check) {
            if (ok) { r->passed_checks |= check; r->pending_checks &= ~check; }
            else r->pending_checks |= check;
        }
        if (!ok) { r->check_failed = true; r->command_errors++; }
        else if (!inspection) r->check_failed = r->changed_since_failure = false;
        r->edits = 0;
    }
    if (!ok) {
        if (++r->failures >= 6) r->stall = "stopped after six consecutive failed calls";
        if (r->failures == 3) return "Several calls failed. Check the actual error, change approach or report the blocker.";
        if (ui) return "Use the failing step and last screen. Fix the issue or incorrect assertion, then rerun test_ui.";
        if (command && (r->pending_checks & CHECK_WEB)) return "Use test_ui on the HTML file directly, without a browser script.";
        if (command) return "If this was a check, address its failure and rerun it before unrelated changes.";
        return NULL;
    }
    r->failures = 0;
    if (inspected) return "Inspection only. Test the requested behavior with inputs and assertions next.";
    if (check && r->pending_checks) return "Other checks remain failed or stale. Verify them before concluding.";
    if (ui) return "Only the listed checks passed. If they cover the request, conclude now.";
    if (check) return "The terminal assertions passed. If they cover the request, mark finished plan steps now "
                         "and give the user the run commands and results. Do not add optional features.";
    if (command && !inspection) {
        if (r->pending_checks & CHECK_UI)
            return "Verify the current build with test_ui and actual controls.";
        if (r->pending_checks & CHECK_CONSOLE)
            return "Rerun test_terminal on the current build to verify the change.";
        if (!after_write || !os_exists("/usr/bin/python3")) return NULL;
        return "Build or command succeeded. Check behavior with test_ui for web/GUI/TUI or test_terminal for "
               "console peers when available, then conclude.";
    }
    if (!write && strcmp(name, "read_file")) return NULL;
    char *path = tool_path(ctx, arg_str(a, "path", ""));
    uint64_t file = fnv(14695981039346656037ULL, path);
    free(path);
    if (!write) {
        if (file != r->last_read) r->inspections = 0;
        r->last_read = file;
        if (++r->inspections == 4) return "You have inspected this file several times. Use a focused check or act on what you found.";
        return NULL;
    }
    r->inspections = 0;
    r->writes++;
    r->pending_checks |= r->passed_checks;
    r->passed_checks = 0;
    r->unchecked++;
    bool recheck = r->check_failed && !r->changed_since_failure;
    if (recheck) r->changed_since_failure = true;
    if (file != r->last_path) r->edits = 0;
    r->last_path = file;
    r->edits++;
    if (!strcmp(name, "edit_file")) {
        const char *old = arg_str(a, "old_text", ""), *new_text = arg_str(a, "new_text", "");
        const uint64_t undo = fnv(fnv(file, new_text), old);
        bool reversed = false;
        for (int j = 0; j < 16; j++) if (r->edit[j] == undo) reversed = true;
        r->edit[r->next_edit++ % 16] = fnv(fnv(file, old), new_text);
        if (reversed) {
            if (++r->reversals >= 3) r->stall = "stopped: repeated edits reversed earlier changes";
            return "This undoes an earlier edit. Run a focused verification now. Avoid another speculative change.";
        }
    }
    const char *ext = strrchr(arg_str(a, "path", ""), '.');
    if (ext && (!strcasecmp(ext, ".html") || !strcasecmp(ext, ".htm")) && test_ui_available("web"))
        r->pending_checks |= CHECK_WEB;
    if (r->pending_checks & CHECK_UI)
        return "Run test_ui directly when ready. Use real inputs and check the resulting state. No scratch scripts.";
    if (r->commands && r->unchecked == 1 && os_exists("/usr/bin/python3"))
        return "Rebuild compiled programs before retesting. Use test_ui for web/GUI/TUI or test_terminal for "
               "console peers if available. Rerun failed checks.";
    if (r->edits == 5 || r->unchecked == 4 || recheck) {
        return "Verify the requested behavior now. Rerun any failing check before further refinements.";
    }
    return NULL;
}

// the paths a file tool is about to change, as they are, so the turn can be undone
static void save_for_undo(run *r, const tool_ctx *ctx, const char *name, const jval *a) {
    if (strcmp(name, "write_file") && strcmp(name, "edit_file") && strcmp(name, "move_path") && strcmp(name, "delete_path"))
        return;
    const char *const keys[] = {"path", "from", "to"};
    for (int k = 0; k < 3; k++) {
        const char *p = json_str(json_get(a, keys[k]), NULL);
        if (!p || !*p) continue;
        char *abs = tool_path(ctx, p);
        if (!tool_secret(abs)) undo_save(r->sid, r->from, abs);
        free(abs);
    }
}

static void do_call(run *r, const tool_ctx *ctx, const jval *call, int i) {
    const char *id = json_str(json_get(call, "id"), ""), *name = json_str(json_path(call, "function.name"), "");
    const char *args = json_str(json_path(call, "function.arguments"), "{}");
    char err[96];
    jval *a = json_parse(args, strlen(args), err, sizeof(err));
    const tool *t = tool_find(name);
    char *result = NULL, *plan = NULL, *picture = NULL;
    bool ok = false, inspected = false;
    if (!t) result = tool_printf("error: there is no tool called %s", name);
    else if (!a || a->type != JOBJ) result = tool_printf("error: the arguments are not a JSON object (%s)", err);
    else if (!strcmp(name, "ask_user")) {
        result = question(r, i, a);
        ok = !r->cancel;
    } else {
        session_info s;
        if (!store_session_get(r->sid, &s)) snprintf(s.mode, sizeof(s.mode), "manual");   // the mode may change mid-turn
        const tool_risk risk = tool_risk_of(t, ctx, a);
        // after a denial, nothing that writes runs unasked in this turn: the model must not reach the same end another way
        const bool needs = (tool_needs_ok(s.mode, risk) || (r->denied && risk >= RISK_WRITE && strcmp(s.mode, "full"))) &&
                           !allow_has(s.project, name, a, risk);
        // File tools see the host, while sandboxed commands see a private /tmp.
        // Warn once before prompting for an external write. A deliberate retry
        // still needs the ordinary approval and never gains access implicitly.
        const bool tmp = needs && risk == RISK_EXEC && !r->denied && !r->tmp_warned && !strcmp(s.mode, "auto") &&
                         !strcmp(name, "write_file") && !strncmp(arg_str(a, "path", ""), "/tmp/", 5) && sandbox_ready();
        const int answer = needs && !tmp ? ask(r, i, name, a, risk) : 1;
        if (answer == 2 && allow_add(s.project, name, a, risk)) ev_changed("projects");
        if (!answer) r->denied = true;
        if (r->cancel) result = tool_printf("error: stopped by the user");
        else if (tmp) {
            r->tmp_warned = true;
            result = tool_printf("Not written: the host /tmp is invisible to sandboxed commands. "
                                 "Use test_ui for web/GUI/TUI or test_terminal for console checks, or keep scratch files in the work folder. "
                                 "If a host file is actually required, repeat the call to request permission.");
        } else if (answer < 0) result = tool_printf("error: not run: the user wrote a message instead of answering");
        else if (!answer) result = tool_printf("error: the user did not allow this call");
        else {
            call_state(r, i, "running");
            save_for_undo(r, ctx, name, a);
            tool_ctx c = *ctx;
            c.picture = &picture;
            c.inspection = &inspected;
            result = tool_run(name, args, &c, &ok);
            if (ok && !strcmp(name, "plan")) plan = plan_json(a, err, sizeof(err));
        }
    }
    if (result) {
        const char *hint = observe(r, ctx, name, a, ok, inspected);
        if (plan) {
            jval *steps = json_parse(plan, strlen(plan), NULL, 0);
            r->pending_steps = plan_left(steps, NULL);
            r->since_plan = 0;
            if (!r->pending_steps && r->passed_checks && !r->pending_checks && !r->check_failed)
                hint = "Plan complete and interactive check passed. Give your final answer now.";
            json_free(steps);
        } else if (r->pending_steps && ++r->since_plan >= 5 && !hint) {
            r->since_plan = 0;
            hint = "Reconcile the plan with the files and results now. Mark completed work, then test the core behavior.";
        }
        const int n = repeats(r, name, args, result);
        if (n == LOOP_WARN) {
            char *more = tool_printf("%s\n[Note from the harness: this call gave this same result %d times in this turn. "
                                     "Do not repeat it: try another way, or stop and tell the user what blocks you.]",
                                     result, n);
            free(result);
            result = more;
        } else if (n >= LOOP_STOP) r->looped = true;
        else if (hint) {
            char *more = tool_printf("%s\n[Note from the harness: %s]", result, hint);
            free(result);
            result = more;
        }
    }
    // Put budget pressure at the growing end of the prompt. Updating the system text
    // on every step would evict the entire cached prefix.
    double seconds = r->deadline ? r->deadline - os_time() : 0;
    double fraction = (double)r->remaining / r->token_limit;
    if (r->deadline && seconds / (r->deadline - r->started) < fraction)
        fraction = seconds / (r->deadline - r->started);
    int level = fraction <= 0.2 ? 2 : fraction <= 0.5 ? 1 : 0;
    if (result && level > r->warning_level && r->remaining && (!r->deadline || seconds > 0)) {
        char time_left[64] = "";
        if (r->deadline) snprintf(time_left, sizeof(time_left), " and %.0f seconds", seconds);
        char *more = tool_printf("%s\n[Note from the harness: at most %d more generated tokens%s. "
                                 "%s]", result, r->remaining, time_left, level == 1 ?
                                 "Finish the core deliverable and verify it before any extras." :
                                 "Conclude with the verified result and any remaining blockers. Avoid new scope.");
        free(result);
        result = more;
        r->warning_level = level;
    }
    json_free(a);
    call_state(r, i, "done");
    tool_message(r->sid, id, name, result ? result : "", ok, plan, picture);
    free(result);
    free(plan);
    free(picture);
}

/* ---------------- the turn ---------------- */

static void note_locked(run *r, const char *title, const char *content) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    if (title) jw_kstr(&w, "title", title);
    jw_kstr(&w, "content", content);
    jw_kbool(&w, "note", true);
    jw_kint(&w, "t", (int64_t)os_time());
    jw_obj_end(&w);
    save_locked(r->sid, w.buf, NULL);
    jw_free(&w);
}

// Report observed tool outcomes only. No extra inference or claims that a task passed.
static void budget_note_locked(run *r) {
    char text[320];
    snprintf(text, sizeof(text), "Turn stopped at the %s limit. Successful file writes/edits: %d. "
             "Foreground command results: %d (%d failed). Open plan steps: %d. Completion unconfirmed.",
             r->timed_out ? "time" : "token", r->writes, r->commands, r->command_errors, r->pending_steps);
    note_locked(r, text, text);
}

// The turn ends, unless the user wrote meanwhile (force: it ends anyway, and their messages are saved for the next
// turn). From here a new message starts a new turn. False when the turn goes on.
static bool end_turn(run *r, bool force) {
    char *changed = r->ended ? NULL : changes_event(r->sid, r->from);
    pthread_mutex_lock(&g_mu);
    if (r->ended || (!force && (r->nqueued || r->nevents) && !r->cancel)) {
        const bool ended = r->ended;
        pthread_mutex_unlock(&g_mu);
        free(changed);
        return ended;
    }
    if (r->timed_out || (force && !r->remaining)) budget_note_locked(r);
    ev_emit(r->sid, changed);
    free(changed);
    for (int i = 0; i < r->nevents; i++) {
        save_locked(r->sid, r->events[i], NULL);
        free(r->events[i]);
    }
    r->nevents = 0;
    for (int i = 0; i < r->nqueued; i++) {
        save_locked(r->sid, r->queued[i], NULL);
        free(r->queued[i]);
    }
    r->nqueued = 0;
    for (run **p = &g_runs; *p; p = &(*p)->next)
        if (*p == r) { *p = r->next; break; }
    r->ended = true;
    g_activity = os_time();
    emit_undo(r->sid);
    emit_busy(r->sid, false);
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return true;
}

// Use the same cancellation path as Stop, including during prefill, a tool or a silent stream.
static void *turn_timer(void *arg) {
    run *r = arg;
    struct timespec until = {.tv_sec = (time_t)r->deadline,
                             .tv_nsec = (long)((r->deadline - (time_t)r->deadline) * 1e9)};
    pthread_mutex_lock(&g_mu);
    while (!r->ended && !r->cancel) {
        if (os_time() >= r->deadline) {
            r->cancel = r->interrupt = 1;
            r->timed_out = true;
            emit_error(r->sid, "stopped: turn time budget exhausted");
            pthread_cond_broadcast(&g_cv);
            break;
        }
        pthread_cond_timedwait(&g_cv, &g_mu, &until);
    }
    pthread_mutex_unlock(&g_mu);
    return NULL;
}

static void finish(run *r) {
    end_turn(r, true);
    if (r->timer_started) pthread_join(r->timer, NULL);
    for (int i = 0; i < MAX_CALLS; i++) free(r->calls[i].args.p);
    free(r->reasoning.p);
    free(r->content.p);
    free(r->approval_summary);
    free(r);
}

static void stats_json(jw *w, const model_reply *rep) {
    jw_key(w, "stats");
    jw_obj(w);
    jw_kint(w, "prompt", rep->prompt_tokens);
    jw_kint(w, "cached", rep->cached_tokens);
    jw_kint(w, "generated", rep->gen_tokens);
    jw_knum(w, "tps", rep->gen_tps);
    jw_knum(w, "ttft", rep->ttft);
    jw_obj_end(w);
}

// cut: the user wrote, so the reply stopped where it was
static void save_reply(run *r, const model_reply *rep, bool with_calls, bool cut) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "assistant");
    jw_kstr(&w, "content", rep->content);
    if (rep->reasoning[0]) jw_kstr(&w, "reasoning_content", rep->reasoning);
    if (with_calls) { jw_key(&w, "tool_calls"); jw_raw(&w, rep->tool_calls); }
    jw_kint(&w, "t", (int64_t)(os_time()));
    stats_json(&w, rep);
    if (cut) jw_kbool(&w, "interrupted", true);
    else if (rep->err[0]) jw_kstr(&w, "error", rep->err);
    jw_obj_end(&w);
    save_message(r->sid, w.buf, r);
    jw_free(&w);
}

static void no_call(void *ud, int i, const char *id, const char *name, const char *args) {
    (void)ud, (void)i, (void)id, (void)name, (void)args;
}

static bool blank(const char *s) {
    while (*s == ' ' || *s == '\n') s++;
    return !*s;
}

// The summary call came back as tool calls: after the request, its reply and a "no" to each call, as messages
// (JSON array), so that asking again reads only these few tokens more.
static jval *refused_calls(const char *ask, const model_reply *rep) {
    char err[64];
    jval *calls = json_parse(rep->tool_calls, strlen(rep->tool_calls), err, sizeof(err));
    jw w;
    jw_init(&w);
    jw_arr(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    jw_kstr(&w, "content", ask);
    jw_obj_end(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "assistant");
    jw_kstr(&w, "content", rep->content);
    if (rep->reasoning[0]) jw_kstr(&w, "reasoning_content", rep->reasoning);
    jw_key(&w, "tool_calls");
    jw_raw(&w, rep->tool_calls);
    jw_obj_end(&w);
    for (const jval *c = calls ? calls->child : NULL; c; c = c->next) {
        jw_obj(&w);
        jw_kstr(&w, "role", "tool");
        jw_kstr(&w, "tool_call_id", json_str(json_get(c, "id"), ""));
        jw_kstr(&w, "content", "error: no tools now. Write the summary as text, under the headings, now.");
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    json_free(calls);
    jval *v = json_parse(w.buf, strlen(w.buf), err, sizeof(err));
    jw_free(&w);
    return v;
}

// All generations, including compaction retries, spend the same turn budget.
static void generate(run *r, const char *system, const char *context, const jval *msgs, const char *effort,
                     const char *tools, const char *ask, int limit, bool summary, const model_cb *cb, model_reply *rep) {
    if (limit > r->remaining) limit = r->remaining;
    int thinking = summary ? 96 : !strcmp(effort, "low") ? 128 : !strcmp(effort, "medium") ? 384 : 1536;
    if (thinking > limit / 3) thinking = limit / 3;
    char *req = prompt_bounded(system, context, msgs, effort, tools, ask, limit, run_vision(), g_local ? thinking : -1);
    pthread_mutex_lock(&g_mu);
    usage.running++;
    pthread_mutex_unlock(&g_mu);
    double start = asterism_now();
    activity call;
    model_cb tracked = *cb;
    tracked.activity = &call;
    activity_begin(&call, false);
    int result = model_chat(g_url, g_key, req, &tracked, rep);
    activity_end(&call);
    double seconds = asterism_now() - start;
    free(req);
    pthread_mutex_lock(&g_mu);
    usage.running--;
    // Save reported counts before the turn budget estimates missing usage.
    if (!result) {
        usage.completed++;
        usage.input = rep->prompt_tokens;
        usage.output = rep->gen_tokens;
        usage.seconds = seconds;
    }
    if (r->timed_out) snprintf(rep->err, sizeof(rep->err), "stopped: turn time budget exhausted");
    pthread_mutex_unlock(&g_mu);
    if (rep->gen_tokens <= 0) {   // usage is optional on external streaming APIs
        size_t bytes = strlen(rep->content) + strlen(rep->reasoning) + (rep->tool_calls ? strlen(rep->tool_calls) : 0);
        rep->gen_tokens = (int)(bytes / 3 + 1);
    }
    r->remaining = rep->gen_tokens < r->remaining ? r->remaining - rep->gen_tokens : 0;
}

// The session no longer fits the context. The model writes a summary at the end of the prompt the engine has
// already read, so it reads almost nothing new; the summary, with what the harness knows exactly, and the newest
// messages replace the rest. A message of the user does not stop it: it goes in after. A summary that comes as tool
// calls is asked for again; when the model writes none, the summary of the compaction before stands in for it.
static void compact(run *r, const char *system, const char *context, const char *tools, const jval *msgs,
                    const char *effort, int ctx) {
    char *ask = prompt_compact_ask(ctx);
    reset_live(r);
    emit_compacting(r, true);
    const model_cb cb = {.on_text = on_text, .on_call = no_call, .on_progress = on_progress, .ud = r, .cancel = &r->cancel};
    model_reply rep;
    generate(r, system, context, msgs, effort, tools, ask, prompt_summary_tokens(ctx), true, &cb, &rep);
    if (!r->cancel && r->remaining && !rep.err[0] && blank(rep.content) && rep.tool_calls) {
        jval *more = refused_calls(ask, &rep), *all = (jval *)msgs;   // put after the messages for this request only
        jval **end = &all->child;
        while (*end) end = &(*end)->next;
        if (more) { *end = more->child; all->len += more->len; }
        const int first = rep.gen_tokens;
        const double seconds = rep.gen_tps > 0 ? first / rep.gen_tps : 0;
        model_reply_free(&rep);
        reset_live(r);
        generate(r, system, context, msgs, effort, tools, NULL, prompt_summary_tokens(ctx), true, &cb, &rep);
        if (more) { *end = NULL; all->len -= more->len; }
        json_free(more);
        if (seconds && rep.gen_tps > 0) rep.gen_tps = (first + rep.gen_tokens) / (seconds + rep.gen_tokens / rep.gen_tps);
        rep.gen_tokens += first;
    }
    free(ask);
    if (!r->cancel) {
        const int kept = prompt_tail(msgs, ctx);
        const char *summary = !rep.err[0] && !blank(rep.content) ? rep.content : prompt_last_summary(msgs);
        char *ledger = prompt_ledger(r->sid, msgs, kept, summary, ctx);
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "role", "user");
        jw_kstr(&w, "content", ledger);
        jw_kbool(&w, "compact", true);
        jw_kint(&w, "kept", kept);
        if (*summary) jw_kstr(&w, "summary", summary);
        jw_kint(&w, "t", (int64_t)(os_time()));
        stats_json(&w, &rep);
        jw_obj_end(&w);
        save_message(r->sid, w.buf, r);
        jw_free(&w);
        free(ledger);
    }
    emit_compacting(r, false);
    model_reply_free(&rep);
}

// The session's context as the model saw it since the conversation's last compaction: it opens the prompt, so it
// stays the same while the conversation grows (a new diary entry or memory note would make the engine read the
// whole conversation again). It is made again after a compaction, which starts the prompt over anyway.
char *run_context(const session_info *s, const project *p, const char *workdir, const char *files, const jval *msgs) {
    int at = -1, k = 0;
    for (const jval *m = msgs->child; m; m = m->next, k++)
        if (json_bool(json_get(m, "compact"), false)) at = k;
    char head[24];
    const bool preview = g_local && !tool_needs_ok(s->mode, RISK_READ);
    snprintf(head, sizeof(head), "%d %d\n", at, preview);
    char *path = store_context_file(s->id);
    char *saved = os_read_file(path, NULL), *c;
    if (saved && !strncmp(saved, head, strlen(head))) c = strdup(saved + strlen(head));
    else {
        c = prompt_context(s, p, workdir, files, preview);
        char *all = tool_printf("%s%s", head, c);
        os_write_file(path, all, strlen(all));
        free(all);
    }
    free(saved);
    free(path);
    return c;
}

static void *turn(void *arg) {
    run *r = arg;
    session_info s;
    project p;
    char *wd = NULL, *workdir = NULL, *files = NULL, *system = NULL, *context = NULL, *tools = tools_json(g_local);
    bool stopped = true;   // the turn did not end well: stopped, failed, or cut short
    if (r->deadline) {
        r->timer_started = pthread_create(&r->timer, NULL, turn_timer, r) == 0;
        if (!r->timer_started) { emit_error(r->sid, "cannot start the turn timer"); goto out; }
    }
    if (!store_session_get(r->sid, &s) || !store_project_get(s.project, &p)) { emit_error(r->sid, "the session or its project is gone"); goto out; }
    wd = store_workdir(&s);
    char *fd = store_files_dir(r->sid);
    os_mkdirs(fd);
    workdir = os_abspath(wd, NULL);
    files = os_abspath(fd, NULL);
    free(fd);
    if (!os_is_dir(workdir)) {
        char *e = tool_printf("the work folder %s does not exist", workdir);
        emit_error(r->sid, e);
        free(e);
        goto out;
    }
    system = prompt_system(g_local ? tools : NULL);
    jval *first = store_messages(r->sid);
    context = run_context(&s, &p, workdir, files, first);
    json_free(first);
    const tool_ctx ctx = {.workdir = workdir, .files_dir = files, .session = r->sid, .project = s.project, .cancel = &r->cancel};
    const model_cb cb = {.on_text = on_text, .on_call = on_call, .on_progress = on_progress, .ud = r, .cancel = &r->interrupt};
    size_t fixed = strlen(system) + strlen(context) + (g_local ? 0 : strlen(tools));
    settings st;
    int step = 0, notes = 0, best_done = 0;
    for (; step < MAX_STEPS && !r->cancel; step++) {
        if (take_queued(r)) {
            notes = best_done = r->failures = r->reversals = r->edits = r->inspections = r->nseen = 0;
            memset(r->edit, 0, sizeof(r->edit));
            r->check_failed = r->changed_since_failure = r->reminded = false;
            r->passed_checks = r->pending_checks = 0;
            r->unchecked = 0;
        }
        if (!r->remaining) { emit_error(r->sid, "stopped: turn token budget exhausted"); break; }
        settings_get(&st);
        if (!store_session_get(r->sid, &s)) break;
        jval *msgs = store_messages(r->sid);
        if (prompt_full(msgs, fixed, st.context)) {
            compact(r, system, context, tools, msgs, s.effort, st.context);
            json_free(msgs);
            if (r->cancel) break;
            if (!r->remaining) { emit_error(r->sid, "stopped: turn token budget exhausted"); break; }
            msgs = store_messages(r->sid);
            free(context);
            context = run_context(&s, &p, workdir, files, msgs);
            fixed = strlen(system) + strlen(context) + (g_local ? 0 : strlen(tools));
        }
        int at;
        const jval *plan = plan_latest(msgs, r->from, &at);
        char *note = plan ? plan_note(plan) : NULL;   // what to say if the model stops now
        int done = plan ? (int)plan->len - plan_left(plan, NULL) : 0;
        if (done > best_done) {   // resubmitting the same unfinished plan is not progress
            best_done = done;
            notes = 0;
        }
        char *left = note ? tool_printf("the plan was left unfinished: %d of %d steps not done", plan_left(plan, NULL),
                                        (int)plan->len) : NULL;
        reset_live(r);
        model_reply rep;
        generate(r, system, context, msgs, s.effort, tools, NULL, 8192, false, &cb, &rep);
        json_free(msgs);
        const bool cut = rep.err[0] && r->interrupt && !r->cancel;   // the user wrote: their message goes in now
        bool failed = (rep.err[0] && !cut) || !strcmp(rep.finish, "length");
        const bool calls = rep.tool_calls && !failed && !cut && !r->cancel;
        if (rep.content[0] || rep.reasoning[0] || calls) save_reply(r, &rep, calls, cut);
        if (rep.err[0] && !cut && !r->cancel) emit_error(r->sid, rep.err);
        else if (!strcmp(rep.finish, "length")) emit_error(r->sid, r->remaining ?
            "the reply was cut: it reached the token limit" : "stopped: turn token budget exhausted");
        if (calls) {
            char err[64];
            jval *arr = json_parse(rep.tool_calls, strlen(rep.tool_calls), err, sizeof(err));
            int i = 0;
            for (const jval *c = arr ? arr->child : NULL; c; c = c->next, i++) {
                // every call gets a result, so the conversation stays well formed
                const char *skip = r->stall || r->looped ? "error: skipped after repeated calls"
                                 : r->cancel ? "error: stopped by the user"
                                 : waiting(r) ? "error: not run: the user wrote a new message first" : NULL;
                if (skip) tool_message(r->sid, json_str(json_get(c, "id"), ""), json_str(json_path(c, "function.name"), ""),
                                       skip, false, NULL, NULL);
                else do_call(r, &ctx, c, i);
            }
            json_free(arr);
        }
        model_reply_free(&rep);
        if (r->stall) { emit_error(r->sid, r->stall); free(note); free(left); break; }
        if (r->looped) {
            char e[96];
            snprintf(e, sizeof(e), "stopped: the same call gave the same result %d times", LOOP_STOP);
            emit_error(r->sid, e);
            free(note);
            free(left);
            end_turn(r, true);
            break;
        }
        bool go_on = calls || cut || (!failed && !r->cancel && (waiting(r) || told(r)));
        // Never replay arbitrary commands automatically. Ask once for evidence after a failed
        // command and subsequent edits, even when the plan has already been marked done.
        const bool retest = r->pending_checks != 0;
        const bool verify = !note && !r->denied && (retest || r->changed_since_failure) && !r->reminded;
        if (!go_on && verify && !failed && !r->cancel) {
            note = strdup((r->pending_checks & CHECK_UI) ?
                          "[Note from the harness: verify the current UI with test_ui, using real controls and "
                          "checks, or state the blocker. Respect permissions and user limits.]" : retest ?
                          "[Note from the harness: the terminal test failed or is out of date. Rerun test_terminal "
                          "after fixing any failure, or state the blocker. Respect permissions and user limits.]" :
                          "[Note from the harness: files changed after a command failed. If it was a relevant check, "
                          "verify the fix now or state what is still unverified. Respect permissions and user limits.]");
            r->reminded = true;
            notes = 0;
        }
        if (!go_on && note && !failed && !r->cancel) {
            if (notes < MAX_NOTES) {
                pthread_mutex_lock(&g_mu);
                note_locked(r, verify ? ((r->pending_checks & CHECK_UI) ? "Checking the interface" : "Checking changes after a failed command") : NULL, note);
                pthread_mutex_unlock(&g_mu);
                notes++;
                go_on = true;
            } else { emit_error(r->sid, left); failed = true; }
        }
        free(note);
        free(left);
        if (!go_on && end_turn(r, failed || r->cancel)) {
            stopped = failed || r->cancel;
            break;
        }
    }
    if (step == MAX_STEPS) {
        char e[64];
        snprintf(e, sizeof(e), "stopped after %d model calls in one turn", MAX_STEPS);
        emit_error(r->sid, e);
    }
    if (strcmp(p.id, CHAT_PROJECT)) {   // the project's diary: what this turn did
        jval *msgs = store_messages(r->sid);
        diary_turn(p.id, s.title, msgs, r->from);
        json_free(msgs);
    }
out:
    free(wd);
    free(workdir);
    free(files);
    free(system);
    free(context);
    free(tools);
    char sid[sizeof(r->sid)];
    memcpy(sid, r->sid, sizeof(sid));
    const int from = r->from;
    finish(r);
    pthread_mutex_lock(&g_mu);
    const bool down = g_down;
    pthread_mutex_unlock(&g_mu);
    if (!down) goal_turn_ended(sid, from, stopped);   // a long goal goes on with its next step
    return NULL;
}

// A message of the user as saved: the text, where its attached files are (for the model) and the time.
// steer: written while a turn was running.
static char *user_message(const char *sid, const char *text, const char *const *files, int nfiles, bool steer) {
    buf content = {0};
    put(&content, text, strlen(text));
    if (nfiles) {   // point the model at the attachments; it reads them with its tools
        char *dir = store_files_dir(sid);
        char *head = tool_printf("%s[Attached, in %s:", *text ? "\n\n" : "", dir);
        put(&content, head, strlen(head));
        free(head);
        for (int i = 0; i < nfiles; i++) {
            char path[4200], line[512];
            snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
            long long sz = os_size(path);
            snprintf(line, sizeof(line), "%s %s (%lld bytes)", i ? "," : "", files[i], sz < 0 ? 0 : sz);
            put(&content, line, strlen(line));
        }
        put(&content, "]", 1);
        free(dir);
    }
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    jw_kstr(&w, "content", content.p);
    jw_kint(&w, "t", (int64_t)(os_time()));
    if (nfiles) {
        jw_key(&w, "files");
        jw_arr(&w);
        for (int i = 0; i < nfiles; i++) jw_str(&w, files[i]);
        jw_arr_end(&w);
        char *dir = store_files_dir(sid);
        bool any = false;
        for (int i = 0; i < nfiles; i++) {   // the attached pictures, for the model to see
            char *path = tool_printf("%s/%s", dir, files[i]);
            if (tool_picture_kind(path)) {
                if (!any) { jw_key(&w, "pictures"); jw_arr(&w); }
                any = true;
                jw_str(&w, path);
            }
            free(path);
        }
        if (any) jw_arr_end(&w);
        free(dir);
    }
    if (steer) jw_kbool(&w, "steer", true);
    jw_obj_end(&w);
    free(content.p);
    return w.buf;
}

// "/skill NAME": the user asks to keep what was done in this session as a skill
static const char *expand(const char *text, char *out, size_t n) {
    if (strncmp(text, "/skill", 6) || (text[6] && text[6] != ' ')) return text;
    const char *name = text + 6;
    while (*name == ' ') name++;
    snprintf(out, n,
             "Make a skill from what was done in this session, so it can be done again: call the skill tool with action "
             "create, the name %s, a one-line description of when to use it, and the steps as instructions, with the "
             "commands and files that worked and the mistakes to avoid.",
             *name ? name : "of your choice (short, lowercase words joined by -)");
    return out;
}

// A turn for the session, starting with msg, which is saved now (g_mu held).
static run *new_run(const char *sid, const char *msg) {
    g_activity = os_time();
    run *r = calloc(1, sizeof(run));
    snprintf(r->sid, sizeof(r->sid), "%s", sid);
    r->started = os_time();
    r->remaining = r->token_limit = limit_env("ASTERISM_TURN_TOKENS", 32768);
    int seconds = limit_env("ASTERISM_TURN_SECONDS", 0);
    if (seconds) r->deadline = r->started + seconds;
    r->next = g_runs;
    g_runs = r;
    r->from = save_locked(sid, msg, NULL);
    return r;
}

static bool launch(run *r, char *err, size_t errlen) {
    g_cancel_draft = 1;
    night_interrupt();
    emit_busy(r->sid, true);
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 4 << 20);
    const bool ok = pthread_create(&t, &at, turn, r) == 0;
    pthread_attr_destroy(&at);
    if (!ok) {
        finish(r);
        snprintf(err, errlen, "cannot start a thread");
    }
    return ok;
}

// The session was given something to do: it goes first in the list, and a new one is named by the first words.
static void touch_session(session_info *s, const char *text) {
    if (!strcmp(s->title, "New session") && *text) {
        size_t n = strcspn(text, "\n");
        if (n > 60) n = 60;
        while (n < strlen(text) && n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80) n--;   // a whole character
        snprintf(s->title, sizeof(s->title), "%.*s%s", (int)n, text, strlen(text) > n ? "…" : "");
    }
    store_session_put(s);
    ev_changed("sessions");
}

bool run_send(const char *sid, const char *text, const char *const *files, int nfiles, bool *queued, char *err,
              size_t errlen) {
    char expanded[600];
    if (text) text = expand(text, expanded, sizeof(expanded));
    session_info s;
    if (queued) *queued = false;
    if (!store_session_get(sid, &s)) { snprintf(err, errlen, "there is no session %s", sid ? sid : ""); return false; }
    if (text && !nfiles && !strncmp(text, "/goal", 5) && (!text[5] || text[5] == ' ' || text[5] == '\n')) {
        const char *g = text + 5 + strspn(text + 5, " \n");
        if (!goal_command(sid, g, err, errlen)) return false;
        if (strcmp(g, "pause") && strcmp(g, "resume") && strcmp(g, "drop")) touch_session(&s, g);
        return true;
    }
    if (!text || (!*text && !nfiles)) { snprintf(err, errlen, "the message is empty"); return false; }
    pthread_mutex_lock(&g_mu);
    if (g_down || g_switching || !*g_url) {
        pthread_mutex_unlock(&g_mu);
        snprintf(err, errlen, "the inference engine is unavailable");
        return false;
    }
    run *r = find(sid);
    if (r) {   // the turn is running: the message waits for its next step
        const char *no = r->cancel ? "the session is stopping: send it again in a moment"
                       : r->nqueued == MAX_QUEUED ? "too many messages are waiting: let the model read them" : NULL;
        if (no) {
            pthread_mutex_unlock(&g_mu);
            snprintf(err, errlen, "%s", no);
            return false;
        }
        r->queued[r->nqueued++] = user_message(sid, text, files, nfiles, true);
        r->interrupt = 1;
        g_activity = os_time();
        emit_queued(r);
        pthread_cond_broadcast(&g_cv);   // an approval waiting for the user ends
        pthread_mutex_unlock(&g_mu);
        if (queued) *queued = true;
        return true;
    }
    char *msg = user_message(sid, text, files, nfiles, false);
    r = new_run(sid, msg);
    pthread_mutex_unlock(&g_mu);
    free(msg);
    touch_session(&s, text);
    return launch(r, err, errlen);
}

/* ---------------- a message read while it is typed ---------------- */

typedef struct {
    char sid[64];
    char *text;
    char *files[32];
    int nfiles;
} draft;

static bool g_drafting;   // one read at a time (g_mu)

bool run_pause(void) {
    pthread_mutex_lock(&g_mu);
    bool ok = !g_down && !g_runs && !g_drafting && !g_switching;
    if (ok) g_switching = true;
    pthread_mutex_unlock(&g_mu);
    return ok;
}

void run_resume(void) {
    pthread_mutex_lock(&g_mu);
    g_switching = false;
    pthread_mutex_unlock(&g_mu);
}

bool run_any(void) {
    pthread_mutex_lock(&g_mu);
    const bool any = g_runs || g_drafting;
    pthread_mutex_unlock(&g_mu);
    return any;
}

double run_last_activity(void) {
    pthread_mutex_lock(&g_mu);
    const double t = g_activity;
    pthread_mutex_unlock(&g_mu);
    return t;
}

static void *draft_read(void *arg) {
    draft *d = arg;
    session_info s;
    project p;
    if (store_session_get(d->sid, &s) && store_project_get(s.project, &p)) {
        char *wd = store_workdir(&s), *fd = store_files_dir(d->sid);
        char *workdir = os_abspath(wd, NULL), *files = os_abspath(fd, NULL);
        jval *msgs = store_messages(d->sid);
        char *tools = tools_json(g_local), *system = prompt_system(g_local ? tools : NULL);
        char *context = run_context(&s, &p, workdir, files, msgs);
        settings st;
        settings_get(&st);
        // a conversation about to be compacted starts otherwise: nothing to read ahead
        if (!prompt_full(msgs, strlen(system) + strlen(context) + (g_local ? 0 : strlen(tools)), st.context)) {
            char *msg = user_message(d->sid, d->text, (const char *const *)d->files, d->nfiles, false);
            char perr[64];
            jval *m = json_parse(msg, strlen(msg), perr, sizeof(perr));
            free(msg);
            jval **last = &msgs->child;
            while (*last) last = &(*last)->next;
            *last = m;
            msgs->len++;
            char *req = prompt_bounded(system, context, msgs, s.effort, tools, NULL, 0, run_vision(), g_local ? 0 : -1);
            char url[1100], auth[300] = "";
            snprintf(url, sizeof(url), "%s/read_ahead", g_url);
            if (*g_key) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", g_key);
            hc_result res;
            hc_request("POST", url, auth, req, strlen(req), NULL, NULL, &g_cancel_draft, &res);
            free(req);
        }
        json_free(msgs);
        free(system);
        free(context);
        free(tools);
        free(workdir);
        free(files);
        free(wd);
        free(fd);
    }
    free(d->text);
    for (int i = 0; i < d->nfiles; i++) free(d->files[i]);
    free(d);
    pthread_mutex_lock(&g_mu);
    g_drafting = false;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return NULL;
}

bool run_draft(const char *sid, const char *text, const char *const *files, int nfiles) {
    session_info s;
    if (!store_session_get(sid, &s) || (!*text && !nfiles)) return false;
    pthread_mutex_lock(&g_mu);
    const bool go = !g_down && !g_switching && *g_url && !g_runs && !g_drafting &&
                    strcmp(g_engine, "vllm") && strcmp(g_engine, "ollama");
    if (go) { g_cancel_draft = 0; g_drafting = true; }
    g_activity = os_time();
    pthread_mutex_unlock(&g_mu);
    if (!go) return false;
    night_interrupt();
    draft *d = calloc(1, sizeof(draft));
    snprintf(d->sid, sizeof(d->sid), "%s", sid);
    d->text = strdup(text);
    for (int i = 0; i < nfiles && i < 32; i++) d->files[d->nfiles++] = strdup(files[i]);
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    const bool ok = pthread_create(&t, &at, draft_read, d) == 0;
    pthread_attr_destroy(&at);
    if (!ok) {
        free(d->text);
        for (int i = 0; i < d->nfiles; i++) free(d->files[i]);
        free(d);
        pthread_mutex_lock(&g_mu);
        g_drafting = false;
        pthread_mutex_unlock(&g_mu);
    }
    return ok;
}

// A message from the harness about something that happened (a background command ended): role user, "event": true,
// its "title" for the screen.
static char *event_message(const char *title, const char *text, bool steer) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    jw_kstr(&w, "content", text);
    jw_kbool(&w, "event", true);
    jw_kstr(&w, "title", title);
    jw_kint(&w, "t", (int64_t)(os_time()));
    if (steer) jw_kbool(&w, "steer", true);
    jw_obj_end(&w);
    return w.buf;
}

bool run_start(const char *sid, char *(*make)(const char *sid, int at, void *ud), void *ud, char *err, size_t errlen) {
    pthread_mutex_lock(&g_mu);
    if (g_down || g_switching || !*g_url || find(sid)) {
        pthread_mutex_unlock(&g_mu);
        snprintf(err, errlen, "%s", g_down ? "the server is stopping" : "the session is busy");
        return false;
    }
    jval *msgs = store_messages(sid);
    char *msg = make(sid, (int)msgs->len, ud);
    json_free(msgs);
    run *r = new_run(sid, msg);
    pthread_mutex_unlock(&g_mu);
    free(msg);
    return launch(r, err, errlen);
}

bool run_tell(const char *sid, const char *title, const char *text) {
    session_info s;
    if (!store_session_get(sid, &s)) return false;
    pthread_mutex_lock(&g_mu);
    if (g_down || g_switching || !*g_url) {
        pthread_mutex_unlock(&g_mu);
        return false;
    }
    run *r = find(sid);
    if (r) {   // at the turn's next step; it does not cut the model's reply, nor answer what waits for the user
        const bool room = r->nevents < MAX_QUEUED;
        if (room) r->events[r->nevents++] = event_message(title, text, true);
        pthread_mutex_unlock(&g_mu);
        return room;
    }
    char *msg = event_message(title, text, false);
    r = new_run(sid, msg);
    pthread_mutex_unlock(&g_mu);
    free(msg);
    char err[64];
    return launch(r, err, sizeof(err));
}

// message `at` of msgs is one the user wrote to start a turn
static bool user_turn_at(const jval *msgs, int at) {
    const jval *m = at >= 0 ? json_at(msgs, (size_t)at) : NULL;
    return m && !strcmp(json_str(json_get(m, "role"), ""), "user") && !json_bool(json_get(m, "compact"), false) &&
           !json_bool(json_get(m, "event"), false) && !json_bool(json_get(m, "steer"), false) &&
           !json_bool(json_get(m, "note"), false) && !json_bool(json_get(m, "undo"), false);
}

static void emit_rewound(const char *sid, int at) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "rewound");
    jw_kstr(&w, "session", sid);
    jw_kint(&w, "at", at);
    jw_obj_end(&w);
    emit(sid, &w);
}

bool run_edit(const char *sid, int at, const char *text, const char *const *files, int nfiles, char *err, size_t errlen) {
    session_info s;
    if (!store_session_get(sid, &s)) { snprintf(err, errlen, "there is no session %s", sid); return false; }
    if (!*text && !nfiles) { snprintf(err, errlen, "the message is empty"); return false; }
    pthread_mutex_lock(&g_mu);
    jval *msgs = store_messages(sid);
    const char *no = g_switching || !*g_url ? "the inference engine is unavailable" : g_down ? "the server is stopping" : find(sid) ? "the session is busy: stop it first"
                   : !user_turn_at(msgs, at) ? "that is not a message of yours" : NULL;
    json_free(msgs);
    if (no) {
        pthread_mutex_unlock(&g_mu);
        snprintf(err, errlen, "%s", no);
        return false;
    }
    store_truncate(sid, at);
    undo_forget_from(sid, at);
    emit_rewound(sid, at);
    emit_undo(sid);
    char *msg = user_message(sid, text, files, nfiles, false);
    run *r = new_run(sid, msg);
    pthread_mutex_unlock(&g_mu);
    free(msg);
    touch_session(&s, "");
    return launch(r, err, errlen);
}

char *run_branch(const char *sid, int at, char *err, size_t errlen) {
    jval *msgs = store_messages(sid);
    const jval *m = user_turn_at(msgs, at) ? json_at(msgs, (size_t)at) : NULL;
    char *out = NULL;
    session_info b;
    if (!m) snprintf(err, errlen, "that is not a message of yours");
    else if (!store_branch(sid, at, &b)) snprintf(err, errlen, "cannot make the branch");
    else {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        const char *text = json_str(json_get(m, "content"), ""), *note = json_get(m, "files") ? strstr(text, "[Attached, in ") : NULL;
        size_t n = note ? (size_t)(note - text) : strlen(text);
        while (n && (text[n - 1] == '\n' || text[n - 1] == ' ')) n--;   // the files stay in the folder; the text alone
        jw_kstr(&w, "id", b.id);
        jw_key(&w, "text");
        jw_strn(&w, text, n);
        jw_obj_end(&w);
        out = w.buf;
        ev_changed("sessions");
    }
    json_free(msgs);
    return out;
}

bool run_undo(const char *sid, char *err, size_t errlen) {
    const int latest = undo_latest(sid);
    pthread_mutex_lock(&g_mu);   // no turn starts meanwhile
    bool ok = !find(sid);
    if (!ok) snprintf(err, errlen, "the session is busy: stop it first");
    int turn;
    char *what = ok ? undo_last(sid, &turn, err, errlen) : NULL;
    if (what) {
        char *text = tool_printf("[The user undid the file changes of the turn that started at message %d: %s.]", turn, what);
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "role", "user");
        jw_kstr(&w, "content", text);
        jw_kbool(&w, "undo", true);
        jw_kint(&w, "t", (int64_t)(os_time()));
        jw_obj_end(&w);
        save_locked(sid, w.buf, NULL);
        jw_free(&w);
        free(text);
        free(what);
        emit_undo(sid);
    } else ok = false;
    pthread_mutex_unlock(&g_mu);
    if (ok) {   // that turn's changes are gone
        char *changed = changes_event(sid, latest);
        ev_emit(sid, changed);
        free(changed);
    }
    return ok;
}

bool run_busy(const char *sid) {
    pthread_mutex_lock(&g_mu);
    bool b = find(sid) != NULL;
    pthread_mutex_unlock(&g_mu);
    return b;
}

bool run_stop(const char *sid) {
    pthread_mutex_lock(&g_mu);
    run *r = find(sid);
    if (r) r->cancel = r->interrupt = 1;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return r != NULL;
}

bool run_answer(const char *sid, const char *id, const char *text) {
    pthread_mutex_lock(&g_mu);
    run *r = find(sid);
    const bool ok = r && r->question[0] && !strcmp(r->question, id) && !r->reply && text && *text;
    if (ok) r->reply = strdup(text);
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return ok;
}

char *run_question_option(const char *sid, const char *id, int n) {
    pthread_mutex_lock(&g_mu);
    run *r = find(sid);
    char *out = NULL;
    if (r && r->question[0] && !strcmp(r->question, id)) {
        char err[64];
        jval *o = json_parse(r->question_options, strlen(r->question_options), err, sizeof(err));
        const char *t = json_str(json_at(o, (size_t)(n < 0 ? 0 : n)), NULL);
        if (t && n >= 0) out = strdup(t);
        json_free(o);
    }
    pthread_mutex_unlock(&g_mu);
    return out;
}

bool run_approve(const char *sid, const char *id, bool allow, bool always) {
    pthread_mutex_lock(&g_mu);
    run *r = find(sid);
    bool ok = r && r->approval[0] && !strcmp(r->approval, id) && r->answer < 0;
    if (ok) r->answer = allow ? (always ? 2 : 1) : 0;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return ok;
}

char *run_snapshot(const char *sid, uint64_t *seq, char **messages) {
    pthread_mutex_lock(&g_mu);
    *seq = ev_last();
    *messages = store_messages_text(sid);
    run *r = find(sid);
    char *out = NULL;
    if (r) {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kint(&w, "started", (int64_t)(r->started));
        jw_kstr(&w, "reasoning", r->reasoning.p ? r->reasoning.p : "");
        jw_kstr(&w, "content", r->content.p ? r->content.p : "");
        jw_kbool(&w, "saved", r->saved);
        jw_kbool(&w, "compacting", r->compacting);
        if (r->read_total) {
            jw_key(&w, "progress");
            jw_obj(&w);
            jw_kint(&w, "done", r->read_done);
            jw_kint(&w, "total", r->read_total);
            jw_knum(&w, "secs", r->read_secs);
            jw_obj_end(&w);
        }
        jw_key(&w, "calls");
        jw_arr(&w);
        for (int i = 0; i < r->ncalls; i++) {
            jw_obj(&w);
            jw_kstr(&w, "id", r->calls[i].id);
            jw_kstr(&w, "name", r->calls[i].name);
            jw_kstr(&w, "args", r->calls[i].args.p ? r->calls[i].args.p : "");
            jw_kstr(&w, "state", r->calls[i].state ? r->calls[i].state : "writing");
            jw_obj_end(&w);
        }
        jw_arr_end(&w);
        jw_key(&w, "approval");
        if (r->approval[0]) {
            jw_obj(&w);
            jw_kstr(&w, "id", r->approval);
            jw_kint(&w, "i", r->approval_call);
            jw_kstr(&w, "tool", r->approval_tool);
            jw_kstr(&w, "risk", r->approval_risk ? r->approval_risk : "");
            jw_kstr(&w, "summary", r->approval_summary ? r->approval_summary : "");
            jw_obj_end(&w);
        } else jw_null(&w);
        jw_key(&w, "question");
        if (r->question[0]) {
            jw_obj(&w);
            jw_kstr(&w, "id", r->question);
            jw_kint(&w, "i", r->question_call);
            jw_kstr(&w, "text", r->question_text);
            jw_key(&w, "options");
            jw_raw(&w, r->question_options);
            jw_obj_end(&w);
        } else jw_null(&w);
        jw_key(&w, "queued");
        queued_json(&w, r);
        jw_obj_end(&w);
        out = w.buf;
    }
    pthread_mutex_unlock(&g_mu);
    return out;
}

char *run_active_json(void) {
    jw w;
    jw_init(&w);
    jw_arr(&w);
    pthread_mutex_lock(&g_mu);
    for (run *r = g_runs; r; r = r->next) jw_str(&w, r->sid);
    pthread_mutex_unlock(&g_mu);
    jw_arr_end(&w);
    return w.buf;
}

void run_shutdown(void) {
    pthread_mutex_lock(&g_mu);
    g_down = true;
    g_cancel_draft = 1;
    for (run *r = g_runs; r; r = r->next) r->cancel = r->interrupt = 1;
    pthread_cond_broadcast(&g_cv);
    for (int i = 0; (g_runs || g_drafting) && i < 20; i++) {   // up to 10 s for commands to be killed and replies saved
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_nsec += 500000000L;
        if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&g_cv, &g_mu, &dl);
    }
    pthread_mutex_unlock(&g_mu);
}
