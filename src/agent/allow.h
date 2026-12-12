// Calls the user allowed for good in a project (allow.c): "Always" on an approval. A rule covers the same command
// (run_command), any address of the same site or any search (web), or any call of the same tool (the others), up to the risk
// of the call that was allowed.
#ifndef ASTERISM_AGENT_ALLOW_H
#define ASTERISM_AGENT_ALLOW_H

#include <stdbool.h>

#include "../json.h"

bool allow_has(const char *project, const char *tool, const jval *args, int risk);
bool allow_add(const char *project, const char *tool, const jval *args, int risk);
char *allow_json(const char *project);   // [{tool, match}], in the order they were added (malloc'ed)
bool allow_remove(const char *project, int index);
void allow_delete_project(const char *project);

#endif
