// run_command: a shell command in the work folder, with a time limit and the user's stop button.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../os.h"
#include "tools.h"

#define KEEP_HEAD 4096   // a long output keeps its start and its end (where errors usually are)

char *tool_run_command(const tool_ctx *c, const jval *a, bool *ok) {
    const char *cmd = arg_str(a, "command", NULL);
    if (!cmd || !*cmd) return tool_printf("error: command is missing");
    long long t = arg_int(a, "timeout", 120);
    t = t < 1 ? 1 : t > 1800 ? 1800 : t;
    char *argv[] = {os_exists("/bin/bash") ? "/bin/bash" : "/bin/sh", "-c", (char *)cmd, NULL};
    os_result r;
    if (os_run(argv, c->workdir, NULL, 0, (double)t, 8 << 20, c->cancel, &r) != 0) {
        char *e = tool_printf("error: %s", r.out);
        os_result_free(&r);
        return e;
    }
    char status[96];
    if (r.cancelled) snprintf(status, sizeof(status), "stopped by the user");
    else if (r.timed_out) snprintf(status, sizeof(status), "stopped after %lld s (timeout)", t);
    else snprintf(status, sizeof(status), "exit code %d", r.status);
    char *res;
    if (r.out_len + 64 <= TOOL_OUT_MAX) res = tool_printf("%s%s%s", r.out, r.out_len && r.out[r.out_len - 1] != '\n' ? "\n" : "",
                                                         status);
    else {
        size_t tail = TOOL_OUT_MAX - KEEP_HEAD - 128;
        res = tool_printf("%.*s\n[... %zu bytes not shown ...]\n%s\n%s%s", KEEP_HEAD, r.out,
                          r.out_len - KEEP_HEAD - tail, r.out + r.out_len - tail, status,
                          r.truncated ? " (output was longer than 8 MB)" : "");
    }
    if (!r.out_len) {
        free(res);
        res = tool_printf("(no output) %s", status);
    }
    *ok = r.status == 0;
    os_result_free(&r);
    return res;
}
