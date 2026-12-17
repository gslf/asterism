// The request to the model for one step of a turn, and the parts of context compaction (prompt.c).
#ifndef ASTERISM_AGENT_PROMPT_H
#define ASTERISM_AGENT_PROMPT_H

#include "../json.h"
#include "store.h"

// The system text: the same for every session, so the engine reuses its reading (with the tools) across sessions.
// Pass tools_json(true) for the local engine, NULL for an external model.
char *prompt_system(const char *local_tools);

// What the model must know about one session: project, work folder, the user's rules, how many memories there are,
// the project's diary, then the session's files folder and the date it started. It goes in front of the first
// message of each request. The part before the session's own is the same for every new session of the project:
// prompt_context_project, which the night work reads ahead (night.h).
char *prompt_context(const session_info *s, const project *p, const char *workdir, const char *files, bool preview);
char *prompt_context_project(const project *p);

// The streaming chat request: the system text, the session's context, the session's messages and the tools (a JSON
// array). After a compaction the messages are its summary and the messages it kept. ask: a last user message
// (NULL: none); max_tokens: 0 for the server's default. pictures: messages with "pictures" (paths of PNG or JPEG
// files: attachments, screenshots) carry them as images, the newest PROMPT_PICTURES of them.
#define PROMPT_PICTURES 24
char *prompt_request(const char *system, const char *session, const jval *msgs, const char *effort, const char *tools,
                     const char *ask, int max_tokens, bool pictures);

// For a nonnegative thinking budget use prompt_system(tools) and the built-in
// server. Full schemas go to the parser only. Negative selects the external API.
char *prompt_bounded(const char *system, const char *session, const jval *msgs, const char *effort, const char *tools,
                     const char *ask, int max_tokens, bool pictures, int thinking);

// Compaction. A compaction is a message {"role":"user","compact":true,"kept":K,"content":LEDGER,"summary":S} at the end of the
// session: from then on the prompt is the ledger, then the messages from K on (compaction messages left out).
// The full history stays saved.
int prompt_tokens(const jval *msgs, size_t fixed_bytes);   // the next request's prompt, estimated; fixed: system + tools
bool prompt_full(const jval *msgs, size_t fixed_bytes, int context);   // time to compact
int prompt_summary_tokens(int context);                     // the most the summary may take, reasoning included
int prompt_tail(const jval *msgs, int context);             // the first message to keep
char *prompt_compact_ask(int context);                      // the request for the summary, at the end of the prompt
// The ledger: the user's messages before `kept`, the files changed, the commands, the plan, then the model's summary.
// The session's notes (memory.h) go in too.
char *prompt_ledger(const char *session, const jval *msgs, int kept, const char *summary, int context);
// The model's summary in the latest compaction (its "summary"), "" when there is none.
const char *prompt_last_summary(const jval *msgs);

#endif
