// Resolve paths and provide portable clock and string helpers.
#define _GNU_SOURCE
#include "os/internal.h"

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
