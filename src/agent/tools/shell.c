// run_command: a shell command in the work folder, with a time limit and the user's stop button. In the sandbox
// (sandbox.c) when there is one, unless the call asks to run outside it; its risk then depends on the command judge.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../jobs.h"
#include "../os.h"
#include "../sandbox.h"
#include "../store.h"
#include "tools.h"

#define KEEP_HEAD 4096   // a long output keeps its start and its end (where errors usually are)

char *tool_run_command(const tool_ctx *c, const jval *a, bool *ok) {
    const char *cmd = arg_str(a, "command", NULL);
    if (!cmd || !*cmd) return tool_printf("error: command is missing");
    const bool background = arg_bool(a, "background", false);
    long long t = arg_int(a, "timeout", background ? 3600 : 120);
    const long long most = background ? 86400 : 1800;
    t = t < 1 ? 1 : t > most ? most : t;
    const bool bash = os_exists("/bin/bash");
    const char *shell = bash ? "/bin/bash" : "/bin/sh";
    char *script = bash ? tool_printf("set -o pipefail; %s", cmd) : strdup(cmd);
    char *plain[] = {(char *)shell, "-c", script, NULL}, **box = NULL;
    if (sandbox_ready() && !arg_bool(a, "outside_sandbox", false)) {
        settings st;
        settings_get(&st);
        box = sandbox_argv(shell, script, c->workdir, c->files_dir, st.sandbox_net);
    }
    if (background) {
        char log[1200], err[200];
        const int id = jobs_start(c->session, cmd, box ? box : plain, c->workdir, (double)t, log, sizeof(log), err,
                                  sizeof(err));
        sandbox_free(box);
        free(script);
        if (id < 0) return tool_printf("error: %s", err);
        *ok = true;
        return tool_printf("Started as background command %d. You are told when it ends, also after this turn. Its "
                           "output goes to %s.", id, log);
    }
    os_result r;
    const int rc = os_run(box ? box : plain, c->workdir, NULL, 0, (double)t, 8 << 20, c->cancel, &r);
    sandbox_free(box);
    free(script);
    if (rc != 0) {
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
    *ok = !r.cancelled && !r.timed_out && r.status == 0;
    os_result_free(&r);
    return res;
}

char *tool_jobs(const tool_ctx *c, const jval *a, bool *ok) {
    const char *action = arg_str(a, "action", "list");
    if (!strcmp(action, "stop")) {
        const long long id = arg_int(a, "id", 0);
        if (!jobs_stop(c->session, (int)id)) return tool_printf("error: there is no background command %lld running", id);
        *ok = true;
        return tool_printf("Background command %lld stopped.", id);
    }
    *ok = true;
    return jobs_text(c->session);
}

tool_risk risk_run_command(const tool_ctx *c, const jval *a) {
    if (judge_reads_only(c, arg_str(a, "command", ""))) return RISK_READ;
    if (sandbox_ready() && !arg_bool(a, "outside_sandbox", false)) return RISK_WRITE;   // it can only change the work folder
    return RISK_EXEC;
}

tool_risk risk_test_terminal(const tool_ctx *c, const jval *a) {
    return sandbox_ready() ? RISK_WRITE : RISK_EXEC;
}

char *tool_test_terminal(const tool_ctx *c, const jval *a, bool *ok) {
    static const char driver[] = {
#embed "terminal.py"
    };
    const char *keys[] = {"command", "peer", "send", "expect", "reply"};
    jw args;
    jw_init(&args);
    jw_obj(&args);
    for (int i = 0; i < 5; i++) {
        const char *v = arg_str(a, keys[i], "");
        if ((!*v && (i == 0 || i == 2)) || strlen(v) > 1024 || strpbrk(v, "\n\r")) {
            jw_free(&args);
            return tool_printf("error: %s must be a single line of up to 1024 bytes", keys[i]);
        }
        jw_kstr(&args, keys[i], v);
    }
    jw_obj_end(&args);
    if (!*arg_str(a, "peer", "") && (!*arg_str(a, "expect", "") || *arg_str(a, "reply", ""))) {
        jw_free(&args);
        return tool_printf("error: for a single program supply expect and omit reply");
    }

    // Only the embedded driver is executed. Model arguments travel as JSON on stdin.
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "exec /usr/bin/python3 -I -c 'import sys; exec(sys.stdin.buffer.read(%zu))'", sizeof(driver));
    char *input = malloc(sizeof(driver) + args.len);
    memcpy(input, driver, sizeof(driver));
    memcpy(input + sizeof(driver), args.buf, args.len);
    char *plain[] = {"/bin/sh", "-c", cmd, NULL}, **box = NULL;
    if (sandbox_ready()) {
        settings st;
        settings_get(&st);
        box = sandbox_argv("/bin/sh", cmd, c->workdir, c->files_dir, st.sandbox_net);
    }
    os_result r;
    int rc = os_run(box ? box : plain, c->workdir, input, sizeof(driver) + args.len, 12, 4096, c->cancel, &r);
    sandbox_free(box);
    free(input);
    jw_free(&args);
    *ok = !rc && !r.cancelled && !r.timed_out && r.status == 0;
    char *out = tool_printf("%s%s", r.out, r.cancelled ? "stopped by the user" : r.timed_out ? "terminal test timed out" : "");
    os_result_free(&r);
    return out;
}
