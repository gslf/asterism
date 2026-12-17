// Night work (night.c): while the computer is idle and nobody uses the agent, once a day, the engine prepares the
// next day. The sessions worked in since the last run leave what later sessions should know in their project's
// memory; then the opening of each project used lately (instructions, tools and the project's part of the session
// context) is read and kept on disk, so the first message of a new session there starts at once.
#ifndef ASTERISM_AGENT_NIGHT_H
#define ASTERISM_AGENT_NIGHT_H

#include <stdbool.h>

// on its own only with the local engine (another server would charge for it and keeps no openings)
void night_start(bool automatic);
void night_stop(void);
void night_interrupt(void);   // a foreground turn takes priority
bool night_now(void);   // run it now, in the background; false when it already runs
bool night_running(void);

#endif
