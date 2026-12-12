// Listing folders, finding files by glob and searching text in them.
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../os.h"
#include "tools.h"

#ifndef _WIN32
#include <regex.h>
#endif

#define MAX_LINES 500       // entries or matches shown
#define MAX_FILES 50000     // files looked at in one search
#define MAX_FILE (4 << 20)  // larger files are not searched

static const char *SKIP[] = {".git", "node_modules", "__pycache__", ".cache"};

static bool skipped(const char *name) {
    for (size_t i = 0; i < sizeof(SKIP) / sizeof(SKIP[0]); i++) if (!strcmp(name, SKIP[i])) return true;
    return false;
}

bool glob_match(const char *p, const char *s) {
    for (; *p; p++, s++) {
        if (p[0] == '*' && p[1] == '*') {          // any run of characters, folders included
            p += 2;
            if (*p == '/') p++;                    // "**/" also matches no folder at all
            for (const char *t = s;; t++) {
                if (glob_match(p, t)) return true;
                if (!*t) return false;
            }
        }
        if (*p == '*') {                           // any run of characters within a name
            p++;
            for (const char *t = s;; t++) {
                if (glob_match(p, t)) return true;
                if (!*t || *t == '/') return false;
            }
        }
        if (!*s || (*p == '?' ? *s == '/' : *p != *s)) return false;
    }
    return !*s;
}

// a pattern without '/' is matched against the name alone, like find -name
static bool path_matches(const char *pattern, const char *rel) {
    if (!strchr(pattern, '/')) {
        const char *base = strrchr(rel, '/');
        return glob_match(pattern, base ? base + 1 : rel);
    }
    return glob_match(pattern, rel);
}

typedef struct { char *p; size_t n, cap; int lines, dropped, files; } out_t;

static void addf(out_t *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void addf(out_t *o, const char *fmt, ...) {
    if (o->lines >= MAX_LINES) { o->dropped++; return; }
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (k < 0) return;
    if ((size_t)k >= sizeof(line)) k = sizeof(line) - 1;
    if (o->n + (size_t)k + 2 > o->cap) {
        while (o->n + (size_t)k + 2 > o->cap) o->cap = o->cap ? o->cap * 2 : 8192;
        o->p = realloc(o->p, o->cap);
    }
    memcpy(o->p + o->n, line, (size_t)k);
    o->n += (size_t)k;
    o->p[o->n++] = '\n';
    o->p[o->n] = 0;
    o->lines++;
}

static char *finish(out_t *o, const char *more) {
    if (o->dropped) {
        o->lines = 0;
        addf(o, "[%d more %s not shown]", o->dropped, more);
    }
    if (!o->p) addf(o, "(nothing found)");
    return o->p;
}

static void size_text(char *b, size_t n, long long sz) {
    if (sz < 1024) snprintf(b, n, "%lld B", sz);
    else if (sz < 1 << 20) snprintf(b, n, "%.1f KB", sz / 1024.0);
    else snprintf(b, n, "%.1f MB", sz / 1048576.0);
}

// Calls fn for every file under dir (rel is the path below the root, "" at the root).
typedef void (*file_fn)(void *ud, const char *abs, const char *rel);
static void walk(const char *dir, const char *rel, int *budget, file_fn fn, void *ud) {
    int n;
    char **names = os_list(dir, &n);
    for (int i = 0; i < n && *budget > 0; i++) {
        if (skipped(names[i])) continue;
        char abs[4096], r[4096];
        snprintf(abs, sizeof(abs), "%s/%s", dir, names[i]);
        snprintf(r, sizeof(r), "%s%s%s", rel, *rel ? "/" : "", names[i]);
        if (tool_secret(abs)) continue;
        if (os_is_dir(abs)) walk(abs, r, budget, fn, ud);
        else { (*budget)--; fn(ud, abs, r); }
    }
    os_free_list(names, n);
}

static void tree(out_t *o, const char *dir, int depth, int indent) {
    int n;
    char **names = os_list(dir, &n);
    for (int i = 0; i < n; i++) {
        char abs[4096], sz[32];
        snprintf(abs, sizeof(abs), "%s/%s", dir, names[i]);
        if (os_is_dir(abs)) {
            addf(o, "%*s%s/", indent, "", names[i]);
            if (depth > 1 && !skipped(names[i]) && !tool_secret(abs)) tree(o, abs, depth - 1, indent + 2);
        } else {
            size_text(sz, sizeof(sz), os_size(abs));
            addf(o, "%*s%s  %s", indent, "", names[i], sz);
        }
    }
    os_free_list(names, n);
}

typedef struct { out_t *o; const char *pattern; } find_ctx;

static void found(void *ud, const char *abs, const char *rel) {
    find_ctx *f = ud;
    if (!path_matches(f->pattern, rel)) return;
    char sz[32];
    size_text(sz, sizeof(sz), os_size(abs));
    addf(f->o, "%s  %s", rel, sz);
}

char *tool_list_files(const tool_ctx *c, const jval *a, bool *ok) {
    char *root = tool_path(c, arg_str(a, "path", "."));
    const char *pattern = arg_str(a, "pattern", NULL);
    if (!os_is_dir(root)) {
        char *r = tool_printf("error: %s is not a folder", root);
        free(root);
        return r;
    }
    out_t o = {0};
    addf(&o, "%s:", root);
    if (pattern && *pattern) {
        int budget = MAX_FILES;
        find_ctx f = {&o, pattern};
        walk(root, "", &budget, found, &f);
        if (o.lines == 1) addf(&o, "(no file matches %s)", pattern);
    } else {
        long long depth = arg_int(a, "depth", 2);
        tree(&o, root, depth < 1 ? 1 : depth > 6 ? 6 : (int)depth, 2);
        if (o.lines == 1) addf(&o, "(empty)");
    }
    free(root);
    *ok = true;
    return finish(&o, "entries");
}

typedef struct {
    out_t *o;
    const char *glob;
#ifdef _WIN32
    const char *needle;
    bool icase;
#else
    regex_t re;
#endif
} search_ctx;

static bool line_hit(search_ctx *s, const char *line) {
#ifdef _WIN32
    return (s->icase ? os_find_nocase(line, s->needle) : strstr(line, s->needle)) != NULL;
#else
    return regexec(&s->re, line, 0, NULL, 0) == 0;
#endif
}

static void search_file(void *ud, const char *abs, const char *rel) {
    search_ctx *s = ud;
    if (s->glob && !path_matches(s->glob, rel)) return;
    if (os_size(abs) > MAX_FILE) return;
    size_t n;
    char *text = os_read_file(abs, &n);
    if (!text || memchr(text, 0, n < 8192 ? n : 8192)) { free(text); return; }   // binary
    s->o->files++;
    long no = 1;
    for (char *p = text; p && *p; no++) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        if (line_hit(s, p)) addf(s->o, "%s:%ld: %.300s", *rel ? rel : abs, no, p);
        p = nl ? nl + 1 : NULL;
    }
    free(text);
}

char *tool_search_text(const tool_ctx *c, const jval *a, bool *ok) {
    const char *pattern = arg_str(a, "pattern", NULL);
    if (!pattern || !*pattern) return tool_printf("error: pattern is missing");
    search_ctx s = {.glob = arg_str(a, "glob", NULL)};
    if (s.glob && !*s.glob) s.glob = NULL;
#ifdef _WIN32
    s.needle = pattern;
    s.icase = arg_bool(a, "ignore_case", false);
#else
    int flags = REG_EXTENDED | REG_NOSUB | (arg_bool(a, "ignore_case", false) ? REG_ICASE : 0);
    int rc = regcomp(&s.re, pattern, flags);
    if (rc) {
        char msg[200];
        regerror(rc, &s.re, msg, sizeof(msg));
        return tool_printf("error: bad regular expression: %s", msg);
    }
#endif
    char *root = tool_path(c, arg_str(a, "path", "."));
    out_t o = {0};
    s.o = &o;
    if (os_is_dir(root)) {
        int budget = MAX_FILES;
        walk(root, "", &budget, search_file, &s);
    } else if (os_exists(root)) search_file(&s, root, "");
    else {
        char *e = tool_printf("error: %s does not exist", root);
#ifndef _WIN32
        regfree(&s.re);
#endif
        free(root);
        return e;
    }
#ifndef _WIN32
    regfree(&s.re);
#endif
    if (!o.lines) addf(&o, "no match in %d files under %s", o.files, root);
    free(root);
    *ok = true;
    return finish(&o, "matches");
}
