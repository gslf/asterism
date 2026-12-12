// What each turn changed (changes.c), for the user to look at: the files, how many lines, the diffs.
#ifndef ASTERISM_AGENT_CHANGES_H
#define ASTERISM_AGENT_CHANGES_H

#include "../json.h"

// Every turn of the session that changed files: {"<turn>": [{"path", "status" (added, changed, deleted, written),
// "kind" (text, binary, folder, large), "added", "removed", "size"}], ...}. turn: the message that started it.
void changes_all_json(jw *w, const char *sid);
void changes_turn_json(jw *w, const char *sid, int turn);   // one turn's array ([] when none)
// The unified diff of one of a turn's paths, or NULL and err.
char *changes_diff(const char *sid, int turn, const char *path, char *err, size_t errlen);
// Where one of a turn's paths is as the turn left it (a later turn's copy, or the path itself); NULL when gone.
char *changes_after(const char *sid, int turn, const char *path);

#endif
