// Launch and supervise child processes without copying the model into a fork.
#define _GNU_SOURCE
#include "internal.h"

static void out_add(os_result *r, size_t *cap, size_t max_out, const char *p, size_t n) {
    if (r->out_len + n > max_out) { r->truncated = true; n = max_out > r->out_len ? max_out - r->out_len : 0; }
    if (!n) return;
    if (r->out_len + n + 1 > *cap) {
        while (r->out_len + n + 1 > *cap) *cap = *cap ? *cap * 2 : 4096;
        r->out = realloc(r->out, *cap);
    }
    memcpy(r->out + r->out_len, p, n);
    r->out_len += n;
    r->out[r->out_len] = 0;
}

static void fail(os_result *r, const char *what) {
    size_t cap = 0;
    char msg[512];
    snprintf(msg, sizeof(msg), "%s: %s", what, strerror(errno));
    out_add(r, &cap, sizeof(msg), msg, strlen(msg));
    r->status = -1;
}

#ifdef _WIN32
int os_run(char *const argv[], const char *cwd, const char *in, size_t in_len, double timeout_s, size_t max_out,
           volatile int *cancel, os_result *r) {
    memset(r, 0, sizeof(*r));
    errno = ENOSYS;
    fail(r, "running programs is not available on Windows yet");
    return -1;
}

int os_run_logged(char *const argv[], const char *cwd, const char *log, double timeout_s, volatile int *cancel,
                  int *status, bool *timed_out) {
    *status = -1;
    *timed_out = false;
    return -1;
}

int os_start(char *const argv[], const char *cwd, char *const env_more[], const char *errlog, int *to, int *from) {
    return -1;
}

int os_run_quiet(char *const argv[], const char *cwd, double timeout_s, size_t max_out, volatile int *cancel, os_result *r) {
    return os_run(argv, cwd, NULL, 0, timeout_s, max_out, cancel, r);
}

void os_stop(int pid) {}
bool os_readable(int fd, int ms) { Sleep((DWORD)ms); return false; }   // nothing was started
#else
static void kill_group(pid_t pid) {
    kill(-pid, SIGTERM);
    for (int i = 0; i < 20; i++) {   // two seconds to exit cleanly, then SIGKILL
        if (waitpid(pid, NULL, WNOHANG) != 0) { kill(-pid, SIGKILL); return; }
        usleep(100000);
    }
    kill(-pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

static double mono(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

// Start argv in its own process group (a timeout kills what it started too), with the file actions given; fa is
// destroyed. Returns posix_spawn's result.
static int spawn_env(char *const argv[], const char *cwd, posix_spawn_file_actions_t *fa, pid_t *pid, char *const env[]) {
    if (cwd) posix_spawn_file_actions_addchdir_np(fa, cwd);
    posix_spawn_file_actions_addclosefrom_np(fa, 3);   // the server's sockets stay with the server
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    sigset_t none, defs;
    sigemptyset(&none);
    sigemptyset(&defs);
    sigaddset(&defs, SIGPIPE);   // the server ignores SIGPIPE; programs expect the default
    sigaddset(&defs, SIGINT);
    sigaddset(&defs, SIGTERM);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &defs);
    posix_spawnattr_setpgroup(&at, 0);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    const int rc = posix_spawnp(pid, argv[0], fa, &at, argv, env ? env : environ);
    posix_spawn_file_actions_destroy(fa);
    posix_spawnattr_destroy(&at);
    return rc;
}

static int spawn(char *const argv[], const char *cwd, posix_spawn_file_actions_t *fa, pid_t *pid) {
    return spawn_env(argv, cwd, fa, pid, NULL);
}

int os_spawn_group(char *const argv[]) {
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    pid_t pid;
    return spawn(argv, NULL, &fa, &pid) ? -1 : pid;
}

int os_start(char *const argv[], const char *cwd, char *const env_more[], const char *errlog, int *to, int *from) {
    int inp[2], outp[2];
    if (pipe2(inp, O_CLOEXEC) < 0) return -1;
    if (pipe2(outp, O_CLOEXEC) < 0) { close(inp[0]); close(inp[1]); return -1; }
    int n = 0, m = 0;
    while (environ[n]) n++;
    while (env_more && env_more[m]) m++;
    char **env = malloc(sizeof(char *) * (size_t)(n + m + 1));   // the new values first: the first one counts
    for (int i = 0; i < m; i++) env[i] = env_more[i];
    memcpy(env + m, environ, sizeof(char *) * (size_t)n);
    env[n + m] = NULL;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, inp[0], 0);
    posix_spawn_file_actions_adddup2(&fa, outp[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, errlog ? errlog : "/dev/null", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    pid_t pid;
    const int rc = spawn_env(argv, cwd, &fa, &pid, env);
    free(env);
    close(inp[0]);
    close(outp[1]);
    if (rc != 0) { close(inp[1]); close(outp[0]); return -1; }
    *to = inp[1];
    *from = outp[0];
    return pid;
}

void os_stop(int pid) { kill_group(pid); }

bool os_readable(int fd, int ms) {
    struct pollfd pf = {.fd = fd, .events = POLLIN};
    return poll(&pf, 1, ms) > 0;
}

int os_run_logged(char *const argv[], const char *cwd, const char *log, double timeout_s, volatile int *cancel,
                  int *status, bool *timed_out) {
    *status = -1;
    *timed_out = false;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid;
    if (spawn(argv, cwd, &fa, &pid) != 0) return -1;
    const double t0 = mono();
    int st = 0;
    for (;;) {
        const pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) break;
        if (w < 0 && errno != EINTR) return -1;
        if ((cancel && *cancel) || (timeout_s > 0 && mono() - t0 > timeout_s)) {
            *timed_out = !(cancel && *cancel);
            kill_group(pid);
            return 0;
        }
        usleep(200000);
    }
    *status = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return 0;
}

static int run(char *const argv[], const char *cwd, const char *in, size_t in_len, double timeout_s, size_t max_out,
               volatile int *cancel, os_result *r, bool quiet) {
    memset(r, 0, sizeof(*r));
    size_t cap = 0;
    int outp[2], inp[2] = {-1, -1};
    if (pipe2(outp, O_CLOEXEC) < 0) { fail(r, "pipe"); return -1; }
    if (in && pipe2(inp, O_CLOEXEC) < 0) { close(outp[0]); close(outp[1]); fail(r, "pipe"); return -1; }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (in) posix_spawn_file_actions_adddup2(&fa, inp[0], 0);
    else posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, outp[1], 1);
    if (quiet) posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    else posix_spawn_file_actions_adddup2(&fa, outp[1], 2);
    pid_t pid;
    int rc = spawn(argv, cwd, &fa, &pid);
    close(outp[1]);
    if (in) close(inp[0]);
    if (rc != 0) {
        errno = rc;
        char what[300];
        snprintf(what, sizeof(what), "cannot start %s", argv[0]);
        fail(r, what);
        close(outp[0]);
        if (in) close(inp[1]);
        return -1;
    }
    if (in) fcntl(inp[1], F_SETFL, O_NONBLOCK);
    size_t in_off = 0;
    if (in && !in_len) { close(inp[1]); inp[1] = -1; }
    const double t0 = mono();
    double exited_at = 0;   // a program can leave a background child holding the pipe: stop reading soon after
    int status = 0;
    bool done = false, eof = false;
    char buf[16384];
    while (!(done && eof)) {
        struct pollfd pf[2];
        int np = 0, io = -1, ii = -1;
        if (!eof) { pf[np] = (struct pollfd){.fd = outp[0], .events = POLLIN}; io = np++; }
        if (inp[1] >= 0) { pf[np] = (struct pollfd){.fd = inp[1], .events = POLLOUT}; ii = np++; }
        int pr = np ? poll(pf, (nfds_t)np, 100) : (usleep(100000), 0);
        if (pr > 0 && io >= 0 && pf[io].revents) {
            ssize_t k = read(outp[0], buf, sizeof(buf));
            if (k > 0) out_add(r, &cap, max_out, buf, (size_t)k);
            else if (k == 0 || errno != EINTR) eof = true;
        }
        if (pr > 0 && ii >= 0 && pf[ii].revents) {
            ssize_t w = write(inp[1], in + in_off, in_len - in_off);
            if (w > 0) in_off += (size_t)w;
            if (w < 0 && errno != EAGAIN && errno != EINTR) in_off = in_len;   // it stopped reading
            if (in_off >= in_len) { close(inp[1]); inp[1] = -1; }
        }
        if (!done && waitpid(pid, &status, WNOHANG) == pid) { done = true; exited_at = mono(); }
        if (done && !eof && mono() - exited_at > 1.0) break;
        if (!done && cancel && *cancel) { r->cancelled = true; kill_group(pid); break; }
        if (!done && timeout_s > 0 && mono() - t0 > timeout_s) { r->timed_out = true; kill_group(pid); break; }
    }
    close(outp[0]);
    if (inp[1] >= 0) close(inp[1]);
    if (r->timed_out || r->cancelled) r->status = -1;
    else r->status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (!r->out) r->out = calloc(1, 1);
    return 0;
}

int os_run(char *const argv[], const char *cwd, const char *in, size_t in_len, double timeout_s, size_t max_out,
           volatile int *cancel, os_result *r) {
    return run(argv, cwd, in, in_len, timeout_s, max_out, cancel, r, false);
}

int os_run_quiet(char *const argv[], const char *cwd, double timeout_s, size_t max_out, volatile int *cancel, os_result *r) {
    return run(argv, cwd, NULL, 0, timeout_s, max_out, cancel, r, true);
}
#endif

void os_result_free(os_result *r) {
    free(r->out);
    r->out = NULL;
}
