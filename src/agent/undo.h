// Undo: before a file tool changes a path, the path as it was is saved for the turn (a copy, or the fact that it did
// not exist). Undoing puts back every path the session's latest turn with changes touched. Changes made by
// commands are not saved.
#ifndef ASTERISM_AGENT_UNDO_H
#define ASTERISM_AGENT_UNDO_H

#include <stdbool.h>
#include <stddef.h>

#include "../json.h"

// Save abs as it is now, once per path and turn (turn: the index of the message that started it).
void undo_save(const char *sid, int turn, const char *abs);
// The latest turn with saved changes, -1 when none.
int undo_latest(const char *sid);
// The turns with saved paths, newest first (at most max), and one turn's saved paths: a JSON array of
// {"path", "copy" (a name in dir, or null when the path did not exist), "lost"}; dir gets the turn's folder.
int undo_turns(const char *sid, int *out, int max);
jval *undo_paths(const char *sid, int turn, char **dir);
// Forget the saved paths of the turns from message `from` on (the conversation was cut there); the files stay.
void undo_forget_from(const char *sid, int from);
// Put back the latest turn's paths and forget them. Returns what was done, for the model and the user (malloc'ed),
// and the turn in *turn; NULL and err when there is nothing to undo.
char *undo_last(const char *sid, int *turn, char *err, size_t errlen);

#endif
