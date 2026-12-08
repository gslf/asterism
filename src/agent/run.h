// Turns: a user message goes to the model; the model's tool calls run (after the user's OK when the session's
// permission mode asks for it) and their results go back, until the model answers without calling a tool.
// Each turn runs in its own thread; one turn at a time per session. Messages sent during a turn steer it.
#ifndef ASTERISM_AGENT_RUN_H
#define ASTERISM_AGENT_RUN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// model_url: OpenAI-compatible base, e.g. http://127.0.0.1:8080/v1; api_key may be NULL
void run_init(const char *model_url, const char *api_key);
const char *run_model_url(void);
void run_shutdown(void);   // stops every turn and waits for them

// Add a user message to a session and start a turn. files: names in the session's files folder to point the model
// at (NULL = none). While a turn runs, the message waits for its next step instead and *queued (may be NULL) says
// so. False with a reason when the session is missing, stopping, or has too many messages waiting.
bool run_send(const char *sid, const char *text, const char *const *files, int nfiles, bool *queued, char *err,
              size_t errlen);
bool run_busy(const char *sid);
bool run_stop(const char *sid);
// Answer a pending approval. False when there is no such approval.
bool run_approve(const char *sid, const char *approval_id, bool allow);
// A session as it is now, taken in one piece: *messages gets its messages (a JSON array), *seq the number of the
// last event they include. Returns the turn in progress as JSON (text so far, whether that reply is already
// saved, calls, pending approval), or NULL when the session is idle. Events after *seq are what changed since.
char *run_snapshot(const char *sid, uint64_t *seq, char **messages);
// Sessions with a turn in progress, as a JSON array of ids.
char *run_active_json(void);

#endif
