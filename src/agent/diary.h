// The project diary (diary.c): three lines per turn, written by the harness, read at the start of new sessions.
#ifndef ASTERISM_AGENT_DIARY_H
#define ASTERISM_AGENT_DIARY_H

#include "../json.h"

// The turn that started at message `from` of msgs ended: write its entry.
void diary_turn(const char *project, const char *title, const jval *msgs, int from);
char *diary_recent(const char *project, int entries);   // the newest entries as text, NULL when none
void diary_delete(const char *project);

#endif
