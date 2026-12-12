// MCP servers (mcp.c): programs that offer tools through the Model Context Protocol, set up by the user in
// <data>/mcp.json the usual way: {"mcpServers": {"NAME": {"command": "...", "args": [...], "env": {...}}}}.
#ifndef ASTERISM_AGENT_MCP_H
#define ASTERISM_AGENT_MCP_H

#include <stdbool.h>
#include <stddef.h>

#include "../json.h"

bool mcp_configured(void);   // some server is set up: the model gets the mcp tool
char *mcp_config_text(void);   // the file as the user wrote it, "" when none (malloc'ed)
// Check and save a new configuration ("" removes it); the servers running stop. False and err when it is wrong.
bool mcp_config_set(const char *text, char *err, size_t errlen);
void mcp_status_json(jw *w);   // [{name, state (off, up, failed), tools, error}]
void mcp_shutdown(void);

// For the mcp tool. Every result is malloc'ed text for the model; *ok false when it is an error.
char *mcp_list(volatile int *cancel, bool *ok);
char *mcp_schema(const char *server, const char *tool, volatile int *cancel, bool *ok);
// arguments: a JSON object (text). Pictures in the result are saved in files_dir; the first one is *picture.
char *mcp_call(const char *server, const char *tool, const char *arguments, const char *files_dir,
               volatile int *cancel, char **picture, bool *ok);

#endif
