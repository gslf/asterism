// Calls the user allowed for good in a project, with "Always" on an approval: the same command, any address of the
// same site, or any call of the same tool up to the same risk. Kept in <data>/allow/<project>.json as an array of
// {tool, match, risk}.
#define _GNU_SOURCE
#include "allow.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "os.h"
#include "store.h"

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static char *file_of(const char *project) {
    char *p = malloc(4200);
    snprintf(p, 4200, "%s/allow/%s.json", store_root(), project);
    return p;
}

static jval *load(const char *project) {
    char *path = file_of(project);
    size_t n;
    char *t = os_read_file(path, &n);
    free(path);
    char err[64];
    jval *v = t ? json_parse(t, n, err, sizeof(err)) : NULL;
    free(t);
    if (!v || v->type != JARR) {
        json_free(v);
        v = json_parse("[]", 2, err, sizeof(err));
    }
    return v;
}

static void put_rule(jw *w, const char *tool, const char *match, long long risk) {
    jw_obj(w);
    jw_kstr(w, "tool", tool);
    jw_kstr(w, "match", match);
    jw_kint(w, "risk", risk);
    jw_obj_end(w);
}

// The rules, without the one at index `skip` (-1: none), plus `tool` (NULL: none), saved. g_mu held.
static bool save(const char *project, const jval *rules, int skip, const char *tool, const char *match, int risk) {
    jw w;
    jw_init(&w);
    jw_arr(&w);
    int k = 0;
    for (const jval *r = rules->child; r; r = r->next, k++) {
        const char *t = json_str(json_get(r, "tool"), ""), *m = json_str(json_get(r, "match"), "");
        if (k == skip || (tool && !strcmp(t, tool) && !strcmp(m, match))) continue;
        put_rule(&w, t, m, json_int(json_get(r, "risk"), 0));
    }
    if (tool) put_rule(&w, tool, match, risk);
    jw_arr_end(&w);
    char *path = file_of(project), *dir = strdup(path);
    *strrchr(dir, '/') = 0;
    os_mkdirs(dir);
    const bool ok = os_write_file(path, w.buf, w.len);
    jw_free(&w);
    free(path);
    free(dir);
    return ok;
}

// What a rule of this call must match: the command, the site, or nothing (any call of the tool).
static char *match_of(const char *tool, const jval *args) {
    if (!strcmp(tool, "test_terminal") || !strcmp(tool, "test_ui")) {
        jw w;
        jw_init(&w);
        jw_val(&w, args);   // both programs and the exact input are part of the approval
        return w.buf;
    }
    if (!strcmp(tool, "run_command")) {
        const char *c = json_str(json_get(args, "command"), "");
        while (*c == ' ' || *c == '\t' || *c == '\n') c++;
        char *m = strdup(c);
        for (size_t n = strlen(m); n && strchr(" \t\n", m[n - 1]); n--) m[n - 1] = 0;
        return m;
    }
    if (!strcmp(tool, "web")) {
        if (!strcmp(json_str(json_get(args, "action"), ""), "search")) return strdup("search");
        const char *u = json_str(json_get(args, "url"), ""), *h = strstr(u, "://");
        if (!h || !strncmp(u, "file:", 5)) return strdup("file");
        h += 3;
        return strndup(h, strcspn(h, "/?#:"));
    }
    return strdup("");
}

bool allow_has(const char *project, const char *tool, const jval *args, int risk) {
    char *m = match_of(tool, args);
    pthread_mutex_lock(&g_mu);
    jval *rules = load(project);
    bool yes = false;
    for (const jval *r = rules->child; r && !yes; r = r->next)
        yes = !strcmp(json_str(json_get(r, "tool"), ""), tool) && !strcmp(json_str(json_get(r, "match"), ""), m) &&
              risk <= json_int(json_get(r, "risk"), 0);
    json_free(rules);
    pthread_mutex_unlock(&g_mu);
    free(m);
    return yes;
}

bool allow_add(const char *project, const char *tool, const jval *args, int risk) {
    char *m = match_of(tool, args);
    pthread_mutex_lock(&g_mu);
    jval *rules = load(project);
    const bool ok = save(project, rules, -1, tool, m, risk);   // the same rule at another risk is replaced
    json_free(rules);
    pthread_mutex_unlock(&g_mu);
    free(m);
    return ok;
}

char *allow_json(const char *project) {
    pthread_mutex_lock(&g_mu);
    jval *rules = load(project);
    pthread_mutex_unlock(&g_mu);
    jw w;
    jw_init(&w);
    jw_arr(&w);
    for (const jval *r = rules->child; r; r = r->next) {
        jw_obj(&w);
        jw_kstr(&w, "tool", json_str(json_get(r, "tool"), ""));
        jw_kstr(&w, "match", json_str(json_get(r, "match"), ""));
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    json_free(rules);
    return w.buf;
}

bool allow_remove(const char *project, int index) {
    pthread_mutex_lock(&g_mu);
    jval *rules = load(project);
    const bool ok = index >= 0 && (size_t)index < rules->len && save(project, rules, index, NULL, NULL, 0);
    json_free(rules);
    pthread_mutex_unlock(&g_mu);
    return ok;
}

bool allow_delete_project(const char *project) {
    char *path = file_of(project);
    pthread_mutex_lock(&g_mu);
    bool ok = os_rmtree(path);
    pthread_mutex_unlock(&g_mu);
    free(path);
    return ok;
}
