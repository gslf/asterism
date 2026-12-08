// The agent loop. A turn: build the request (system text, the session's messages, the tools), stream the model's
// reply as events, save it, run its tool calls (asking first when the permission mode wants it), save their
// results, and call the model again until it answers without a tool call.
// - The user can write while a turn runs: the message waits, the model's reply in progress is cut (it is saved,
//   marked interrupted), calls not started yet are not run, and the message goes in at the next step.
// - When the model made a plan (tools/plan.c) and stops with steps left, the harness tells it so and the turn goes
//   on; after MAX_NOTES such notes with no progress the turn ends with an error.
// The request itself is built in prompt.c.
// The live state of a turn and the event that reports each change are updated together under g_mu, and so are the
// saved messages: run_snapshot then gives a state that matches the event stream exactly up to its number.
#define _GNU_SOURCE
#include "run.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../json.h"
#include "events.h"
#include "model.h"
#include "os.h"
#include "prompt.h"
#include "store.h"
#include "tools/tools.h"

#define MAX_STEPS 200          // model calls in one turn
#define MAX_CALLS 16           // tool calls shown live per model call
#define MAX_QUEUED 8           // messages waiting for the next step
#define MAX_NOTES 3            // notes in a row about an unfinished plan that did not move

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

typedef struct run {
    char sid[32];
    volatile int cancel;             // the user stopped the turn
    volatile int interrupt;          // the model call must end now: stopped, or the user wrote
    char *queued[MAX_QUEUED];        // the user's messages waiting for the next step (JSON objects)
    int nqueued;
    int from;                        // the message that started the turn
    bool ended;                      // a new message starts a new turn now
    buf reasoning, content;          // the model call in progress
    live_call calls[MAX_CALLS];
    int ncalls;
    bool saved;                      // the model call's reply is saved: its text is in the messages now
    char approval[16];               // pending approval id, "" when none
    char *approval_summary;
    char approval_tool[64];
    const char *approval_risk;
    int approval_call;
    int answer;                      // -1 waiting, 0 denied, 1 allowed
    double started;
    struct run *next;
} run;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static run *g_runs;
static char g_url[1024], g_key[256];
static char *g_tools;

void run_init(const char *model_url, const char *api_key) {
    snprintf(g_url, sizeof(g_url), "%s", model_url);
    while (*g_url && g_url[strlen(g_url) - 1] == '/') g_url[strlen(g_url) - 1] = 0;
    snprintf(g_key, sizeof(g_key), "%s", api_key ? api_key : "");
    if (!g_tools) g_tools = tools_json();
}

const char *run_model_url(void) { return g_url; }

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

// The messages the user wrote meanwhile go in now, after the results of the calls before them. True when any did.
static bool take_queued(run *r) {
    pthread_mutex_lock(&g_mu);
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

// Ask the user about a call and wait for the answer. 1 allowed, 0 denied, -1 stopped or the user wrote instead.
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
    const bool allowed = answer == 1;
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

// plan: the plan a plan call saved, or NULL
static void tool_message(const char *sid, const char *call_id, const char *name, const char *result, bool ok,
                         const char *plan) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "tool");
    jw_kstr(&w, "tool_call_id", call_id);
    jw_kstr(&w, "name", name);
    jw_kstr(&w, "content", result);
    jw_kbool(&w, "ok", ok);
    if (plan) { jw_key(&w, "plan"); jw_raw(&w, plan); }
    jw_kint(&w, "t", (int64_t)(os_time()));
    jw_obj_end(&w);
    save_message(sid, w.buf, NULL);
    jw_free(&w);
}

static void do_call(run *r, const tool_ctx *ctx, const jval *call, int i) {
    const char *id = json_str(json_get(call, "id"), ""), *name = json_str(json_path(call, "function.name"), "");
    const char *args = json_str(json_path(call, "function.arguments"), "{}");
    char err[96];
    jval *a = json_parse(args, strlen(args), err, sizeof(err));
    const tool *t = tool_find(name);
    char *result = NULL, *plan = NULL;
    bool ok = false;
    if (!t) result = tool_printf("error: there is no tool called %s", name);
    else if (!a || a->type != JOBJ) result = tool_printf("error: the arguments are not a JSON object (%s)", err);
    else {
        session_info s;
        if (!store_session_get(r->sid, &s)) snprintf(s.mode, sizeof(s.mode), "manual");   // the mode may change mid-turn
        const tool_risk risk = tool_risk_of(t, ctx, a);
        const int answer = tool_needs_ok(s.mode, risk) ? ask(r, i, name, a, risk) : 1;
        if (r->cancel) result = tool_printf("error: stopped by the user");
        else if (answer < 0) result = tool_printf("error: not run: the user wrote a message instead of answering");
        else if (!answer) result = tool_printf("error: the user did not allow this call");
        else {
            call_state(r, i, "running");
            result = tool_run(name, args, ctx, &ok);
            if (ok && !strcmp(name, "plan")) plan = plan_json(a, err, sizeof(err));
        }
    }
    json_free(a);
    call_state(r, i, "done");
    tool_message(r->sid, id, name, result ? result : "", ok, plan);
    free(result);
    free(plan);
}

/* ---------------- the turn ---------------- */

// The turn ends, unless the user wrote meanwhile (force: it ends anyway, and their messages are saved for the next
// turn). From here a new message starts a new turn. False when the turn goes on.
static bool end_turn(run *r, bool force) {
    pthread_mutex_lock(&g_mu);
    if (r->ended || (!force && r->nqueued && !r->cancel)) {
        const bool ended = r->ended;
        pthread_mutex_unlock(&g_mu);
        return ended;
    }
    for (int i = 0; i < r->nqueued; i++) {
        save_locked(r->sid, r->queued[i], NULL);
        free(r->queued[i]);
    }
    r->nqueued = 0;
    for (run **p = &g_runs; *p; p = &(*p)->next)
        if (*p == r) { *p = r->next; break; }
    r->ended = true;
    emit_busy(r->sid, false);
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    return true;
}

static void finish(run *r) {
    end_turn(r, true);
    for (int i = 0; i < MAX_CALLS; i++) free(r->calls[i].args.p);
    free(r->reasoning.p);
    free(r->content.p);
    free(r->approval_summary);
    free(r);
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
    jw_key(&w, "stats");
    jw_obj(&w);
    jw_kint(&w, "prompt", rep->prompt_tokens);
    jw_kint(&w, "cached", rep->cached_tokens);
    jw_kint(&w, "generated", rep->gen_tokens);
    jw_knum(&w, "tps", rep->gen_tps);
    jw_knum(&w, "ttft", rep->ttft);
    jw_obj_end(&w);
    if (cut) jw_kbool(&w, "interrupted", true);
    else if (rep->err[0]) jw_kstr(&w, "error", rep->err);
    jw_obj_end(&w);
    save_message(r->sid, w.buf, r);
    jw_free(&w);
}

static void *turn(void *arg) {
    run *r = arg;
    session_info s;
    project p;
    char *wd = NULL, *workdir = NULL, *files = NULL, *system = NULL, *context = NULL;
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
    system = prompt_system();
    context = prompt_context(&s, &p, workdir, files);
    const tool_ctx ctx = {.workdir = workdir, .files_dir = files, .session = r->sid, .project = s.project, .cancel = &r->cancel};
    const model_cb cb = {.on_text = on_text, .on_call = on_call, .ud = r, .cancel = &r->interrupt};
    settings st;
    int step = 0, notes = 0, plan_at = -1;
    for (; step < MAX_STEPS && !r->cancel; step++) {
        if (take_queued(r)) notes = 0;
        settings_get(&st);
        if (!store_session_get(r->sid, &s)) break;
        jval *msgs = store_messages(r->sid);
        int at;
        const jval *plan = plan_latest(msgs, r->from, &at);
        char *note = plan ? plan_note(plan) : NULL;   // what to say if the model stops now
        if (at != plan_at) {   // the plan moved
            plan_at = at;
            notes = 0;
        }
        char *left = note ? tool_printf("the plan was left unfinished: %d of %d steps not done", plan_left(plan, NULL),
                                        (int)plan->len) : NULL;
        char *req = prompt_request(system, context, msgs, s.effort, st.context, g_tools);
        json_free(msgs);
        reset_live(r);
        model_reply rep;
        model_chat(g_url, g_key, req, &cb, &rep);
        free(req);
        const bool cut = rep.err[0] && r->interrupt && !r->cancel;   // the user wrote: their message goes in now
        const bool failed = (rep.err[0] && !cut) || !strcmp(rep.finish, "length");
        const bool calls = rep.tool_calls && !failed && !cut;
        if (rep.content[0] || rep.reasoning[0] || calls) save_reply(r, &rep, calls, cut);
        if (rep.err[0] && !cut && !r->cancel) emit_error(r->sid, rep.err);
        else if (!strcmp(rep.finish, "length")) emit_error(r->sid, "the reply was cut: it reached the token limit");
        if (calls) {
            char err[64];
            jval *arr = json_parse(rep.tool_calls, strlen(rep.tool_calls), err, sizeof(err));
            int i = 0;
            for (const jval *c = arr ? arr->child : NULL; c; c = c->next, i++) {
                // every call gets a result, so the conversation stays well formed
                const char *skip = r->cancel ? "error: stopped by the user"
                                 : waiting(r) ? "error: not run: the user wrote a new message first" : NULL;
                if (skip) tool_message(r->sid, json_str(json_get(c, "id"), ""), json_str(json_path(c, "function.name"), ""),
                                       skip, false, NULL);
                else do_call(r, &ctx, c, i);
            }
            json_free(arr);
        }
        model_reply_free(&rep);
        bool go_on = calls || cut || (!failed && !r->cancel && waiting(r));
        if (!go_on && note && !failed && !r->cancel) {
            if (notes < MAX_NOTES) {
                jw w;
                jw_init(&w);
                jw_obj(&w);
                jw_kstr(&w, "role", "user");
                jw_kstr(&w, "content", note);
                jw_kbool(&w, "note", true);
                jw_kint(&w, "t", (int64_t)(os_time()));
                jw_obj_end(&w);
                save_message(r->sid, w.buf, NULL);
                jw_free(&w);
                notes++;
                go_on = true;
            } else emit_error(r->sid, left);
        }
        free(note);
        free(left);
        if (!go_on && end_turn(r, failed || r->cancel)) break;
    }
    if (step == MAX_STEPS) {
        char e[64];
        snprintf(e, sizeof(e), "stopped after %d model calls in one turn", MAX_STEPS);
        emit_error(r->sid, e);
    }
out:
    free(wd);
    free(workdir);
    free(files);
    free(system);
    free(context);
    finish(r);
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
    }
    if (steer) jw_kbool(&w, "steer", true);
    jw_obj_end(&w);
    free(content.p);
    return w.buf;
}

bool run_send(const char *sid, const char *text, const char *const *files, int nfiles, bool *queued, char *err,
              size_t errlen) {
    session_info s;
    if (queued) *queued = false;
    if (!store_session_get(sid, &s)) { snprintf(err, errlen, "there is no session %s", sid ? sid : ""); return false; }
    if (!text || (!*text && !nfiles)) { snprintf(err, errlen, "the message is empty"); return false; }
    pthread_mutex_lock(&g_mu);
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
        emit_queued(r);
        pthread_cond_broadcast(&g_cv);   // an approval waiting for the user ends
        pthread_mutex_unlock(&g_mu);
        if (queued) *queued = true;
        return true;
    }
    r = calloc(1, sizeof(run));
    snprintf(r->sid, sizeof(r->sid), "%s", sid);
    r->started = os_time();
    r->next = g_runs;
    g_runs = r;
    char *msg = user_message(sid, text, files, nfiles, false);
    r->from = save_locked(sid, msg, NULL);
    pthread_mutex_unlock(&g_mu);
    free(msg);
    if (!strcmp(s.title, "New session") && *text) {   // the first words name the session
        size_t n = strcspn(text, "\n");
        if (n > 60) n = 60;
        snprintf(s.title, sizeof(s.title), "%.*s%s", (int)n, text, strlen(text) > n ? "…" : "");
    }
    store_session_put(&s);
    ev_changed("sessions");
    emit_busy(sid, true);
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 4 << 20);
    if (pthread_create(&t, &at, turn, r) != 0) {
        finish(r);
        snprintf(err, errlen, "cannot start a thread");
        pthread_attr_destroy(&at);
        return false;
    }
    pthread_attr_destroy(&at);
    return true;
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

bool run_approve(const char *sid, const char *id, bool allow) {
    pthread_mutex_lock(&g_mu);
    run *r = find(sid);
    bool ok = r && r->approval[0] && !strcmp(r->approval, id) && r->answer < 0;
    if (ok) r->answer = allow ? 1 : 0;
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
    for (run *r = g_runs; r; r = r->next) r->cancel = r->interrupt = 1;
    pthread_cond_broadcast(&g_cv);
    for (int i = 0; g_runs && i < 20; i++) {   // up to 10 s for commands to be killed and replies saved
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_nsec += 500000000L;
        if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&g_cv, &g_mu, &dl);
    }
    pthread_mutex_unlock(&g_mu);
}
