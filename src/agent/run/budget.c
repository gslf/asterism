// Enforce turn deadlines and finalize the turn unless a message arrived meanwhile.
#define _GNU_SOURCE
#include "internal.h"

void turn_note_locked(run *r, const char *title, const char *content) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    if (title) jw_kstr(&w, "title", title);
    jw_kstr(&w, "content", content);
    jw_kbool(&w, "note", true);
    jw_kint(&w, "t", (int64_t)os_time());
    jw_obj_end(&w);
    turn_save_locked(r->sid, w.buf, NULL);
    jw_free(&w);
}

// Report observed tool outcomes only. No extra inference or claims that a task passed.
static void budget_note_locked(run *r) {
    char text[320];
    snprintf(text, sizeof(text), "Turn stopped at the %s limit. Successful file writes/edits: %d. "
             "Foreground command results: %d (%d failed). Open plan steps: %d. Completion unconfirmed.",
             r->timed_out ? "time" : "token", r->writes, r->commands, r->command_errors, r->pending_steps);
    turn_note_locked(r, text, text);
}

// The turn ends, unless the user wrote meanwhile (force: it ends anyway, and their messages are saved for the next
// turn). From here a new message starts a new turn. False when the turn goes on.
bool turn_try_end(run *r, bool force) {
    char *changed = r->ended ? NULL : turn_changes_event(r->sid, r->from);
    pthread_mutex_lock(&runner.mu);
    if (r->ended || (!force && (r->nqueued || r->nevents) && !r->cancel)) {
        const bool ended = r->ended;
        pthread_mutex_unlock(&runner.mu);
        free(changed);
        return ended;
    }
    if (r->timed_out || (force && !r->remaining)) budget_note_locked(r);
    ev_emit(r->sid, changed);
    free(changed);
    for (int i = 0; i < r->nevents; i++) {
        turn_save_locked(r->sid, r->events[i], NULL);
        free(r->events[i]);
    }
    r->nevents = 0;
    for (int i = 0; i < r->nqueued; i++) {
        turn_save_locked(r->sid, r->queued[i], NULL);
        free(r->queued[i]);
    }
    r->nqueued = 0;
    for (run **p = &runner.runs; *p; p = &(*p)->next)
        if (*p == r) { *p = r->next; break; }
    r->ended = true;
    runner.activity = os_time();
    turn_emit_undo(r->sid);
    turn_emit_busy(r->sid, false);
    pthread_cond_broadcast(&runner.cv);
    pthread_mutex_unlock(&runner.mu);
    return true;
}

// Use the same cancellation path as Stop, including during prefill, a tool or a silent stream.
void *turn_timer(void *arg) {
    run *r = arg;
    struct timespec until = {.tv_sec = (time_t)r->deadline,
                             .tv_nsec = (long)((r->deadline - (time_t)r->deadline) * 1e9)};
    pthread_mutex_lock(&runner.mu);
    while (!r->ended && !r->cancel) {
        if (os_time() >= r->deadline) {
            r->cancel = r->interrupt = 1;
            r->timed_out = true;
            turn_emit_error(r->sid, "stopped: turn time budget exhausted");
            pthread_cond_broadcast(&runner.cv);
            break;
        }
        pthread_cond_timedwait(&runner.cv, &runner.mu, &until);
    }
    pthread_mutex_unlock(&runner.mu);
    return NULL;
}

void turn_finish(run *r) {
    turn_try_end(r, true);
    if (r->timer_started) pthread_join(r->timer, NULL);
    for (int i = 0; i < MAX_CALLS; i++) free(r->calls[i].args.p);
    free(r->reasoning.p);
    free(r->content.p);
    free(r->approval_summary);
    free(r);
}
