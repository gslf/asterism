// Turns: a user message goes to the model; the model's tool calls run (after the user's OK when the session's
// permission mode asks for it) and their results go back, until the model answers without calling a tool.
// Each turn runs in its own thread; one turn at a time per session. Messages sent during a turn steer it.
#ifndef ASTERISM_AGENT_RUN_H
#define ASTERISM_AGENT_RUN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../json.h"
#include "store.h"

// model_url: OpenAI-compatible base, e.g. http://127.0.0.1:8080/v1; api_key may be NULL
void run_init(const char *model_url, const char *api_key, bool local, const char *engine, const char *model);
typedef struct {
    int running, completed, input, output;
    double seconds;
} run_usage;
run_usage run_last_usage(void);
const char *run_model_url(void);
const char *run_engine(void);
const char *run_model_id(void);
const char *run_model_key(void);
bool run_pause(void);
void run_resume(void);
bool run_ready(void);
bool run_any(void);                 // a turn runs, or a message is being read ahead
bool run_vision(void);              // the model reads pictures (the local engine with its vision encoder says so)
double run_last_activity(void);     // when a turn last started or ended, or the user last typed
// The session's context for the model (prompt.h), the same since its last compaction (kept in the session's folder).
char *run_context(const session_info *s, const project *p, const char *workdir, const char *files, const jval *msgs);
void run_shutdown(void);   // stops every turn and waits for them

// Add a user message to a session and start a turn. files: names in the session's files folder to point the model
// at (NULL = none). While a turn runs, the message waits for its next step instead and *queued (may be NULL) says
// so. False with a reason when the session is missing, stopping, or has too many messages waiting. "/goal ..." is
// a command for the session's long goal (goal.h), not a message.
bool run_send(const char *sid, const char *text, const char *const *files, int nfiles, bool *queued, char *err,
              size_t errlen);
// The message being typed in an idle session (and the files attached so far): the engine reads the conversation with
// it now, in the background, so the reply starts at once when it is sent. False when nothing was started: a turn
// runs, or another read does.
bool run_draft(const char *sid, const char *text, const char *const *files, int nfiles);
// A message from the harness about something that happened (a background command ended; title: one line for the
// screen). It goes in at the next step of the session's turn, or starts a turn.
bool run_tell(const char *sid, const char *title, const char *text);
// Start a turn with the message make() writes for the index it gets in the session. False when a turn runs.
bool run_start(const char *sid, char *(*make)(const char *sid, int at, void *ud), void *ud, char *err, size_t errlen);
// Edit message `at`, one the user wrote: the conversation is cut there (the file changes stay; their undo is
// forgotten) and a turn starts with the new text. False with a reason when it is not such a message or a turn runs.
bool run_edit(const char *sid, int at, const char *text, const char *const *files, int nfiles, char *err, size_t errlen);
// A branch before message `at`: a new session with the messages before it. Returns {"id", "text": that message's
// text} (malloc'ed), NULL with a reason.
char *run_branch(const char *sid, int at, char *err, size_t errlen);
// Undo the file changes of the session's latest turn that made some (undo.c); a note about it goes in the session.
bool run_undo(const char *sid, char *err, size_t errlen);
bool run_busy(const char *sid);
bool run_delete_session(const char *sid);   // idle only, including background commands and replay data
bool run_stop(const char *sid);
// Answer a pending approval; always: allow such calls in the project from now on (allow.h). False when there is no
// such approval.
bool run_approve(const char *sid, const char *approval_id, bool allow, bool always);
// Answer a pending question of the model (the ask_user tool). False when there is no such question.
bool run_answer(const char *sid, const char *question_id, const char *text);
char *run_question_option(const char *sid, const char *question_id, int n);   // option n of it, NULL when none
// A session as it is now, taken in one piece: *messages gets its messages (a JSON array), *seq the number of the
// last event they include. Returns the turn in progress as JSON (text so far, whether that reply is already
// saved, calls, pending approval), or NULL when the session is idle. Events after *seq are what changed since.
char *run_snapshot(const char *sid, uint64_t *seq, char **messages);
// Sessions with a turn in progress, as a JSON array of ids.
char *run_active_json(void);

#endif
