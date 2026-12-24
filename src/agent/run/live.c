// Accumulate streaming model output and snapshot an active turn.
#define _GNU_SOURCE
#include "internal.h"

void turn_on_text(void *ud, const char *r, size_t nr, const char *c, size_t nc) {
    run *x = ud;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "delta");
    jw_kstr(&w, "session", x->sid);
    if (nr) { jw_key(&w, "r"); jw_strn(&w, r, nr); }
    if (nc) { jw_key(&w, "c"); jw_strn(&w, c, nc); }
    jw_obj_end(&w);
    pthread_mutex_lock(&runner.mu);
    if (nr) turn_put(&x->reasoning, r, nr);
    if (nc) turn_put(&x->content, c, nc);
    turn_emit(x->sid, &w);
    pthread_mutex_unlock(&runner.mu);
}

void turn_on_progress(void *ud, int done, int total, double secs) {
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
    pthread_mutex_lock(&runner.mu);
    x->read_done = done;
    x->read_total = total;
    x->read_secs = secs;
    turn_emit(x->sid, &w);
    pthread_mutex_unlock(&runner.mu);
}

void turn_on_call(void *ud, int i, const char *id, const char *name, const char *args) {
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
    pthread_mutex_lock(&runner.mu);
    if (i >= x->ncalls) x->ncalls = i + 1;
    live_call *c = &x->calls[i];
    if (!c->state) c->state = "writing";
    if (*id && !c->id[0]) snprintf(c->id, sizeof(c->id), "%s", id);
    if (*name && !c->name[0]) snprintf(c->name, sizeof(c->name), "%s", name);
    turn_put(&c->args, args, strlen(args));
    turn_emit(x->sid, &w);
    pthread_mutex_unlock(&runner.mu);
}

// a new model call starts: the live state of the previous one goes (no event: readers clear it on the first delta)
void turn_reset_live(run *r) {
    pthread_mutex_lock(&runner.mu);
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
    pthread_mutex_unlock(&runner.mu);
}

void turn_set_state(run *r, int i, const char *state) {   // runner.mu held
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
    turn_emit(r->sid, &w);
}

void turn_call_state(run *r, int i, const char *state) {
    pthread_mutex_lock(&runner.mu);
    turn_set_state(r, i, state);
    pthread_mutex_unlock(&runner.mu);
}

char *run_snapshot(const char *sid, uint64_t *seq, char **messages) {
    pthread_mutex_lock(&runner.mu);
    *seq = ev_last();
    *messages = store_messages_text(sid);
    run *r = turn_find(sid);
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
        turn_queued_json(&w, r);
        jw_obj_end(&w);
        out = w.buf;
    }
    pthread_mutex_unlock(&runner.mu);
    return out;
}

char *run_active_json(void) {
    jw w;
    jw_init(&w);
    jw_arr(&w);
    pthread_mutex_lock(&runner.mu);
    for (run *r = runner.runs; r; r = r->next) jw_str(&w, r->sid);
    pthread_mutex_unlock(&runner.mu);
    jw_arr_end(&w);
    return w.buf;
}
