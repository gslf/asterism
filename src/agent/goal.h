// Long goals (goal.c): work that takes many turns, done step by step with a clean context, paused and resumed.
#ifndef ASTERISM_AGENT_GOAL_H
#define ASTERISM_AGENT_GOAL_H

#include <stdbool.h>
#include <stddef.h>

#include "../json.h"

// "/goal TEXT" sets the session's goal and starts it, "/goal pause", "/goal resume" and "/goal drop" act on it.
// False and err when the command is wrong.
bool goal_command(const char *sid, const char *args, char *err, size_t errlen);
// The turn that started at message `from` ended (stopped: by the user, or it failed). The next step starts if the
// goal runs.
void goal_turn_ended(const char *sid, int from, bool stopped);
void goal_resume_all(void);   // at start: the goals that were running go on
// The model records a part it finished (done: the whole goal is reached). False and err when there is no goal.
bool goal_note(const char *sid, bool done, const char *note, char *err, size_t errlen);
void goal_json(jw *w, const char *sid);   // {text, state (running, paused, done), step, why, notes: [...]} or null

#endif
