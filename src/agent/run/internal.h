#ifndef ASTERISM_INTERNAL_TURN_H
#define ASTERISM_INTERNAL_TURN_H

#include "../run.h"
#include "../activity.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../json.h"
#include "../../util.h"
#include "../allow.h"
#include "../changes.h"
#include "../diary.h"
#include "../events.h"
#include "../goal.h"
#include "../hclient.h"
#include "../jobs.h"
#include "../model.h"
#include "../night.h"
#include "../os.h"
#include "../prompt.h"
#include "../sandbox.h"
#include "../store.h"
#include "../tools/tools.h"
#include "../undo.h"

#define MAX_STEPS 64           // model calls in one turn
#define MAX_CALLS 16           // tool calls shown live per model call
#define MAX_QUEUED 8           // messages waiting for the next step
#define MAX_NOTES 3            // notes in a row about an unfinished plan that did not move
#define LOOP_WARN 3            // the same call with the same result: the model is told
#define LOOP_STOP 5            // ... and the turn ends
#define MAX_SEEN 128           // calls remembered in a turn

typedef struct { char *p; size_t n, cap; } buf;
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

// Hold the mutex while changing a turn and publishing the matching event.
// This keeps run_snapshot consistent with the event sequence it returns.
typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    run *runs;
    double activity;
    bool switching, down, drafting, local;
    char url[1024], key[256];
    run_usage totals;
    const char *engine, *model;
    volatile int cancel_draft;
    atomic_int vision;
} run_manager;
extern run_manager runner;

// run.c
void turn_put(buf *b, const char *s, size_t n);
int turn_limit_env(const char *name, int fallback);
run *turn_find(const char *sid);

// events.c
void turn_emit(const char *sid, jw *w);
void turn_emit_busy(const char *sid, bool busy);
void turn_emit_undo(const char *sid);
char *turn_changes_event(const char *sid, int turn);
void turn_emit_error(const char *sid, const char *text);
int turn_save_locked(const char *sid, const char *msg, run *reply_of);
int turn_save_message(const char *sid, const char *msg, run *reply_of);
void turn_queued_json(jw *w, const run *r);
void turn_emit_queued(run *r);
void turn_emit_compacting(run *r, bool on);
bool turn_take_queued(run *r);
bool turn_waiting(run *r);
bool turn_told(run *r);

// live.c
void turn_on_text(void *ud, const char *r, size_t nr, const char *c, size_t nc);
void turn_on_progress(void *ud, int done, int total, double secs);
void turn_on_call(void *ud, int i, const char *id, const char *name, const char *args);
void turn_reset_live(run *r);
void turn_set_state(run *r, int i, const char *state);
void turn_call_state(run *r, int i, const char *state);

// approval.c
int turn_ask(run *r, int i, const char *name, const jval *args, tool_risk risk);
char *turn_question(run *r, int i, const jval *a);

// tools.c
void turn_tool_message(const char *sid, const char *call_id, const char *name, const char *result, bool ok,
                       const char *plan, const char *picture);
void turn_do_call(run *r, const tool_ctx *ctx, const jval *call, int i);

// budget.c
void turn_note_locked(run *r, const char *title, const char *content);
bool turn_try_end(run *r, bool force);
void *turn_timer(void *arg);
void turn_finish(run *r);

// generation.c
void turn_save_reply(run *r, const model_reply *rep, bool with_calls, bool cut);
void turn_generate(run *r, const char *system, const char *context, const jval *msgs, const char *effort,
                   const char *tools, const char *ask, int limit, bool summary, const model_cb *cb, model_reply *rep);
void turn_compact(run *r, const char *system, const char *context, const char *tools, const jval *msgs,
                  const char *effort, int ctx);

// turn.c
void *turn_worker(void *arg);

// messages.c
char *turn_user_message(const char *sid, const char *text, const char *const *files, int nfiles, bool steer);
run *turn_new_run(const char *sid, const char *msg);
bool turn_launch(run *r, char *err, size_t errlen);
void turn_touch_session(session_info *s, const char *text);

#endif
