// The sandbox of commands (sandbox.c): bubblewrap on Linux. Elsewhere, or when it cannot start, commands run as
// they are, and every command that is not judged read-only asks the user first in auto mode.
#ifndef ASTERISM_AGENT_SANDBOX_H
#define ASTERISM_AGENT_SANDBOX_H

#include <stdbool.h>

bool sandbox_ready(void);   // bubblewrap is there and works here (tried once)
// The argument list that runs `cmd` with `shell -c` in the sandbox: workdir and files writable, net: with network.
// NULL-terminated, malloc'ed; free with sandbox_free.
char **sandbox_argv(const char *shell, const char *cmd, const char *workdir, const char *files, bool net);
char **sandbox_ui_argv(const char *workdir, const char *capture, const char *driver);
void sandbox_free(char **argv);

#endif
