// Memory (memory.c): what the model keeps across sessions, and notes within one session.
// A scope is "global", a project id, or "session:<id>". Rules are standing instructions of the user, shown at the
// start of every session; the other memories are found with memory_search.
#ifndef ASTERISM_AGENT_MEMORY_H
#define ASTERISM_AGENT_MEMORY_H

#include <stdbool.h>

// files: absolute paths the memory is about (their change time is kept). id gets the new memory's id.
bool memory_save(const char *scope, const char *text, bool rule, const char *const *files, int nfiles, char id[16]);
bool memory_delete(const char *scope, const char *id);
void memory_delete_scope(const char *scope);   // a project or session that is gone
// For the model: the memories of the session, the project and global that hold the query's words, best first.
char *memory_search(const char *project, const char *session, const char *query);
char *memory_list(const char *project, const char *session);
char *memory_rules(const char *project);   // global and project rules as "- text" lines; NULL when none
int memory_count(const char *project);     // global and project memories that are not rules
char *memory_notes(const char *session);   // the session's notes as "- text" lines; NULL when none
// For the UI: {scope: [memory...]} of the scopes that hold some (malloc'ed)
char *memory_json(const char *const *scopes, int n);

#endif
