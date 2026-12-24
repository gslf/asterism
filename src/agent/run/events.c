// Commit messages and publish matching stream events.
#define _GNU_SOURCE
#include "internal.h"

void turn_emit(const char *sid, jw *w) {   // w holds an event object; it is freed
    ev_emit(sid, w->buf);
    jw_free(w);
}

void turn_emit_busy(const char *sid, bool busy) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "busy");
    jw_kstr(&w, "session", sid);
    jw_kbool(&w, "busy", busy);
    jw_obj_end(&w);
    turn_emit(sid, &w);
}

// the latest turn the user can undo (-1: none)
void turn_emit_undo(const char *sid) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "undo");
    jw_kstr(&w, "session", sid);
    jw_kint(&w, "turn", undo_latest(sid));
    jw_obj_end(&w);
    turn_emit(sid, &w);
}

// the files a turn changed, as they are now (changes.h); computed before runner.mu is taken, emitted under it
char *turn_changes_event(const char *sid, int turn) {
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

void turn_emit_error(const char *sid, const char *text) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "error");
    jw_kstr(&w, "session", sid);
    jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    turn_emit(sid, &w);
}

// Save a message (a JSON object) and tell the readers; "n" is its index in the session, so a reader that loaded the
// session meanwhile can tell whether it already has it. Returns the index.
// reply_of: the run whose model reply this message is (it is marked saved), or NULL.
int turn_save_locked(const char *sid, const char *msg, run *reply_of) {   // runner.mu held
    size_t n = strlen(msg);
    char *ev = malloc(n + 128);
    int index = store_append(sid, msg);
    snprintf(ev, n + 128, "{\"type\":\"message\",\"session\":\"%s\",\"n\":%d,\"message\":%s}", sid, index, msg);
    ev_emit(sid, ev);
    if (reply_of) reply_of->saved = true;
    free(ev);
    return index;
}

int turn_save_message(const char *sid, const char *msg, run *reply_of) {
    pthread_mutex_lock(&runner.mu);
    int index = turn_save_locked(sid, msg, reply_of);
    pthread_mutex_unlock(&runner.mu);
    return index;
}

void turn_queued_json(jw *w, const run *r) {   // runner.mu held
    jw_arr(w);
    for (int i = 0; i < r->nqueued; i++) jw_raw(w, r->queued[i]);
    jw_arr_end(w);
}

void turn_emit_queued(run *r) {   // runner.mu held: the messages waiting, all of them
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "queued");
    jw_kstr(&w, "session", r->sid);
    jw_key(&w, "messages");
    turn_queued_json(&w, r);
    jw_obj_end(&w);
    turn_emit(r->sid, &w);
}

void turn_emit_compacting(run *r, bool on) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "compacting");
    jw_kstr(&w, "session", r->sid);
    jw_kbool(&w, "on", on);
    jw_obj_end(&w);
    pthread_mutex_lock(&runner.mu);
    r->compacting = on;
    turn_emit(r->sid, &w);
    pthread_mutex_unlock(&runner.mu);
}

// The messages the user wrote meanwhile go in now, after the results of the calls before them (and what the harness
// was told meanwhile, before them). True when any did.
bool turn_take_queued(run *r) {
    pthread_mutex_lock(&runner.mu);
    for (int i = 0; i < r->nevents; i++) {
        turn_save_locked(r->sid, r->events[i], NULL);
        free(r->events[i]);
    }
    r->nevents = 0;
    const bool any = r->nqueued > 0;
    for (int i = 0; i < r->nqueued; i++) {
        turn_save_locked(r->sid, r->queued[i], NULL);
        free(r->queued[i]);
    }
    r->nqueued = 0;
    if (any) turn_emit_queued(r);
    r->interrupt = r->cancel;
    pthread_mutex_unlock(&runner.mu);
    return any;
}

bool turn_waiting(run *r) {   // a message of the user waits for the next step
    pthread_mutex_lock(&runner.mu);
    const bool w = r->nqueued > 0;
    pthread_mutex_unlock(&runner.mu);
    return w;
}

bool turn_told(run *r) {   // a message of the harness (run_tell) waits for the next step
    pthread_mutex_lock(&runner.mu);
    const bool w = r->nevents > 0;
    pthread_mutex_unlock(&runner.mu);
    return w;
}
