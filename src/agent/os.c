// Operating-system services of the agent. Programs start with posix_spawn, so the 40 GB engine process is never
// copied: the child shares nothing but the file descriptors set up for it.
#define _GNU_SOURCE
#include "os.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef _WIN32
#include <windows.h>
#define mkdir_one(p) mkdir(p)
#define lstat stat
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#define mkdir_one(p) mkdir(p, 0755)
extern char **environ;
#endif

/* ---------------- running programs ---------------- */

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

/* ---------------- files and folders ---------------- */

bool os_is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool os_exists(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

long long os_size(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (long long)st.st_size : -1;
}

double os_mtime(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (double)st.st_mtime : 0;
}

bool os_mkdirs(const char *path) {
    char tmp[4096];
    snprintf(tmp, sizeof(tmp), "%s", path);
    if (!*tmp) return false;
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/' && *p != '\\') continue;
#ifdef _WIN32
        // The drive prefix in C:\Users is not a directory named "C:".
        if (p == tmp + 2 && tmp[1] == ':') continue;
#endif
        char c = *p;
        *p = 0;
        if (!os_is_dir(tmp) && mkdir_one(tmp) != 0 && errno != EEXIST) return false;
        *p = c;
    }
    return os_is_dir(tmp) || mkdir_one(tmp) == 0 || errno == EEXIST;
}

bool os_rmtree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return remove(path) == 0;
    int n;
    char **names = os_list(path, &n);
    bool ok = true;
    for (int i = 0; i < n; i++) {
        char child[4096];
        snprintf(child, sizeof(child), "%s/%s", path, names[i]);
        ok &= os_rmtree(child);
    }
    os_free_list(names, n);
    return rmdir(path) == 0 && ok;
}

long long os_du(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) return (long long)st.st_size;
    int n;
    char **names = os_list(path, &n);
    long long total = 0;
    for (int i = 0; i < n; i++) {
        char child[4096];
        snprintf(child, sizeof(child), "%s/%s", path, names[i]);
        total += os_du(child);
    }
    os_free_list(names, n);
    return total;
}

bool os_copy(const char *from, const char *to) {
    struct stat st;
    if (lstat(from, &st) != 0) return false;
#ifndef _WIN32
    if (S_ISLNK(st.st_mode)) {
        char target[4096];
        ssize_t k = readlink(from, target, sizeof(target) - 1);
        if (k < 0) return false;
        target[k] = 0;
        return symlink(target, to) == 0;
    }
#endif
    if (S_ISDIR(st.st_mode)) {
        if (!os_mkdirs(to)) return false;
        int n;
        char **names = os_list(from, &n);
        bool ok = true;
        for (int i = 0; i < n; i++) {
            char a[4096], b[4096];
            snprintf(a, sizeof(a), "%s/%s", from, names[i]);
            snprintf(b, sizeof(b), "%s/%s", to, names[i]);
            ok &= os_copy(a, b);
        }
        os_free_list(names, n);
        return ok;
    }
    size_t len;
    char *data = os_read_file(from, &len);
    if (!data) return false;
    bool ok = os_write_file(to, data, len);
    free(data);
#ifndef _WIN32
    if (ok) chmod(to, st.st_mode & 07777);
#endif
    return ok;
}

char *os_read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, n = 0;
    char *b = malloc(cap);
    for (size_t k; (k = fread(b + n, 1, cap - n - 1, f)) > 0;) {
        n += k;
        if (n + 1 == cap) b = realloc(b, cap *= 2);
    }
    fclose(f);
    b[n] = 0;
    if (len) *len = n;
    return b;
}

bool os_write_file(const char *path, const void *data, size_t n) {
    char tmp[4200];
    snprintf(tmp, sizeof(tmp), "%s.tmp%d", path, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, n, f) == n;
    ok &= fclose(f) == 0;
#ifdef _WIN32
    if (ok) remove(path);   // rename does not replace on Windows
#endif
    if (ok && rename(tmp, path) != 0) ok = false;
    if (!ok) remove(tmp);
    return ok;
}

bool os_append_file(const char *path, const char *text) {
    FILE *f = fopen(path, "ab");
    if (!f) return false;
    size_t n = strlen(text);
    bool ok = fwrite(text, 1, n, f) == n;
    return (fclose(f) == 0) && ok;
}

static int cmp_names(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

char **os_list(const char *dir, int *n) {
    *n = 0;
    DIR *d = opendir(dir);
    if (!d) return NULL;
    int cap = 0;
    char **v = NULL;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (*n == cap) { cap = cap ? cap * 2 : 32; v = realloc(v, sizeof(char *) * (size_t)cap); }
        v[(*n)++] = strdup(e->d_name);
    }
    closedir(d);
    if (*n) qsort(v, (size_t)*n, sizeof(char *), cmp_names);
    return v;
}

void os_free_list(char **names, int n) {
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
}

/* ---------------- paths ---------------- */

const char *os_home(void) {
#ifdef _WIN32
    const char *h = getenv("USERPROFILE");
#else
    const char *h = getenv("HOME");
#endif
    return h && *h ? h : ".";
}

char *os_data_dir(void) {
    char buf[4096];
#ifdef _WIN32
    const char *la = getenv("LOCALAPPDATA");
    snprintf(buf, sizeof(buf), "%s/asterism", la && *la ? la : os_home());
#else
    const char *x = getenv("XDG_DATA_HOME");
    if (x && *x) snprintf(buf, sizeof(buf), "%s/asterism", x);
    else snprintf(buf, sizeof(buf), "%s/.local/share/asterism", os_home());
#endif
    return strdup(buf);
}

// Lexical normalization of an absolute path: "//", "/./" and "/x/../" removed; no trailing slash.
static void normalize(char *p) {
    for (char *c = p; *c; c++) if (*c == '\\') *c = '/';
    char *out = p, *in = p;
    const char *root = p;
#ifdef _WIN32
    if (p[0] && p[1] == ':') { in += 2; out += 2; root = p + 2; }
#endif
    while (*in) {
        if (*in == '/') {
            while (*in == '/') in++;
            *out++ = '/';
            continue;
        }
        const char *seg = in;
        while (*in && *in != '/') in++;
        size_t n = (size_t)(in - seg);
        if (n == 1 && seg[0] == '.') { if (out > root + 1) out--; continue; }
        if (n == 2 && seg[0] == '.' && seg[1] == '.') {
            if (out > root + 1) out--;   // drop the slash before ..
            while (out > root + 1 && out[-1] != '/') out--;
            if (out > root + 1) out--;
            continue;
        }
        memmove(out, seg, n);
        out += n;
    }
    while (out > root + 1 && out[-1] == '/') out--;
    if (out == root) *out++ = '/';
    *out = 0;
}

char *os_abspath(const char *path, const char *base) {
    char *buf = malloc(8192);
    if (path[0] == '~' && (path[1] == '/' || !path[1])) snprintf(buf, 8192, "%s%s", os_home(), path + 1);
#ifdef _WIN32
    else if (path[0] && path[1] == ':') snprintf(buf, 8192, "%s", path);
#endif
    else if (path[0] == '/' || path[0] == '\\') snprintf(buf, 8192, "%s", path);
    else {
        char cwd[4096];
        if (!base && !getcwd(cwd, sizeof(cwd))) snprintf(cwd, sizeof(cwd), "/");
        snprintf(buf, 8192, "%s/%s", base ? base : cwd, path);
    }
    normalize(buf);
#ifndef _WIN32
    // resolve links in the longest part that exists, so a link cannot make an outside path look inside
    size_t n = strlen(buf);
    for (size_t cut = n; cut > 0; cut--) {
        if (cut != n && buf[cut] != '/') continue;
        char save = buf[cut];
        buf[cut] = 0;
        char *real = realpath(buf, NULL);
        buf[cut] = save;
        if (!real) continue;
        char *joined = malloc(8192);
        snprintf(joined, 8192, "%s%s", strcmp(real, "/") ? real : "", buf + cut);
        if (!*joined) snprintf(joined, 8192, "/");
        free(real);
        free(buf);
        normalize(joined);
        return joined;
    }
#endif
    return buf;
}

bool os_inside(const char *path, const char *dir) {
    size_t n = strlen(dir);
    if (n == 1 && dir[0] == '/') return path[0] == '/';
    return !strncmp(path, dir, n) && (path[n] == 0 || path[n] == '/');
}

const char *os_name(void) {
#ifdef _WIN32
    return "Windows";
#else
    return "Linux";
#endif
}

double os_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

void os_localtime(double t, struct tm *out) {
    time_t tt = (time_t)t;
#ifdef _WIN32
    localtime_s(out, &tt);
#else
    localtime_r(&tt, out);
#endif
}

const char *os_find_nocase(const char *hay, const char *needle) {
    const size_t n = strlen(needle);
    for (; *hay; hay++)
        if (!strncasecmp(hay, needle, n)) return hay;
    return n ? NULL : hay;
}

void os_sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
#endif
}
