// The sandbox of commands, with bubblewrap (Linux): the system is read-only, the work folder and the session's
// files folder can be written, /tmp is private, the places of keys are hidden, and there is no network unless the
// settings allow it. A command that needs more asks the user to run outside it.
#define _GNU_SOURCE
#include "sandbox.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "os.h"
#include "tools/tools.h"

static const char *bwrap_path(void) {
    static const char *const PLACES[] = {"/usr/bin/bwrap", "/bin/bwrap", "/usr/local/bin/bwrap"};
    for (size_t i = 0; i < sizeof(PLACES) / sizeof(PLACES[0]); i++)
        if (os_exists(PLACES[i])) return PLACES[i];
    return NULL;
}

static int g_ready = -1;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static void probe(void) {
    g_ready = 0;
    const char *bw = bwrap_path();
    if (!bw) return;
    char *argv[] = {(char *)bw, "--ro-bind", "/", "/", "--dev", "/dev", "--unshare-net", "--die-with-parent", "true", NULL};
    os_result r;
    if (os_run(argv, NULL, NULL, 0, 10, 4096, NULL, &r) == 0 && r.status == 0) g_ready = 1;
    os_result_free(&r);
}

bool sandbox_ready(void) {
    pthread_once(&g_once, probe);
    return g_ready == 1;
}

typedef struct { char **v; int n, cap; } argv_t;

static void push(argv_t *a, const char *s) {
    if (a->n + 2 > a->cap) {
        a->cap = a->cap ? a->cap * 2 : 64;
        a->v = realloc(a->v, sizeof(char *) * (size_t)a->cap);
    }
    a->v[a->n++] = strdup(s);
    a->v[a->n] = NULL;
}

char **sandbox_argv(const char *shell, const char *cmd, const char *workdir, const char *files, bool net) {
    argv_t a = {0};
    push(&a, bwrap_path());
    push(&a, "--die-with-parent");
    push(&a, "--unshare-pid");
    push(&a, "--unshare-ipc");
    if (!net) push(&a, "--unshare-net");
    push(&a, "--ro-bind");
    push(&a, "/");
    push(&a, "/");
    push(&a, "--dev");
    push(&a, "/dev");
    push(&a, "--proc");
    push(&a, "/proc");
    push(&a, "--tmpfs");
    push(&a, "/tmp");
    const char *rw[] = {workdir, files};
    for (int i = 0; i < 2; i++) {
        if (!rw[i] || !*rw[i] || !os_is_dir(rw[i])) continue;
        push(&a, "--bind");
        push(&a, rw[i]);
        push(&a, rw[i]);
    }
    int n;
    char **secrets = tool_secret_places(&n);   // after the binds: hidden even inside the work folder
    for (int i = 0; i < n; i++) {
        if (!os_exists(secrets[i])) continue;
        if (os_is_dir(secrets[i])) {
            push(&a, "--tmpfs");
            push(&a, secrets[i]);
        } else {
            push(&a, "--ro-bind");
            push(&a, "/dev/null");
            push(&a, secrets[i]);
        }
    }
    os_free_list(secrets, n);
    push(&a, "--chdir");
    push(&a, workdir);
    push(&a, "--");
    push(&a, shell);
    push(&a, "-c");
    push(&a, cmd);
    return a.v;
}

// No host display, user environment, or external network. The only possible
// writable bind is one fresh screenshot file, never the session directory.
char **sandbox_ui_argv(const char *workdir, const char *capture, const char *driver) {
    argv_t a = {0};
    const char *args[] = {
        bwrap_path(), "--unshare-all", "--die-with-parent", "--new-session", "--clearenv",
        "--setenv", "PATH", "/usr/bin:/bin", "--setenv", "HOME", "/tmp/home",
        "--setenv", "LANG", "C.UTF-8", "--setenv", "XDG_RUNTIME_DIR", "/tmp/runtime",
        "--ro-bind", "/usr", "/usr", "--ro-bind", "/etc", "/etc", "--ro-bind-try", "/bin", "/bin",
        "--ro-bind-try", "/lib", "/lib", "--ro-bind-try", "/lib64", "/lib64",
        "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp", "--dir", "/tmp/home",
        "--perms", "0700", "--dir", "/tmp/runtime", "--ro-bind", workdir, "/project", NULL
    };
    for (int i = 0; args[i]; i++) push(&a, args[i]);
    int n;
    char **secrets = tool_secret_places(&n);
    for (int i = 0; i < n; i++) {
        if (!os_inside(secrets[i], workdir) || !os_exists(secrets[i])) continue;
        char *dest = tool_printf("/project/%s", secrets[i] + strlen(workdir));
        if (os_is_dir(secrets[i])) push(&a, "--tmpfs");
        else { push(&a, "--ro-bind"); push(&a, "/dev/null"); }
        push(&a, dest);
        free(dest);
    }
    os_free_list(secrets, n);
    if (capture) {
        push(&a, "--bind");
        push(&a, capture);
        push(&a, "/capture.png");
    }
    const char *run[] = {"--chdir", "/project", "--", "/usr/bin/python3", "-I", "-c", driver, NULL};
    for (int i = 0; run[i]; i++) push(&a, run[i]);
    return a.v;
}

void sandbox_free(char **argv) {
    for (char **p = argv; p && *p; p++) free(*p);
    free(argv);
}
