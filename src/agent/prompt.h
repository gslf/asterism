// The request to the model for one step of a turn (prompt.c).
#ifndef ASTERISM_AGENT_PROMPT_H
#define ASTERISM_AGENT_PROMPT_H

#include "../json.h"
#include "store.h"

// The system text: the same for every session, so the engine reuses its reading (with the tools) across sessions.
char *prompt_system(void);

// What the model must know about one session: project, work folder, files folder, the date it started.
// It is fixed for the session and goes in front of the first message of each request.
char *prompt_context(const session_info *s, const project *p, const char *workdir, const char *files);

// The streaming chat request: the system text, the session's context, the messages that fit `context` tokens,
// and the tools (a JSON array).
char *prompt_request(const char *system, const char *session, const jval *msgs, const char *effort, int context,
                     const char *tools);

#endif
