// Memory: what the model keeps for later. Three places, each a JSON array of {id, text, rule, files, t}:
//   <data>/memory/global.json          for every session
//   <data>/memory/<project>.json       for the sessions of one project
//   <data>/sessions/<id>/notes.json    the notes of one session, which stay when it is summarized
// Rules (standing instructions of the user) are shown at the start of every session; the rest is found with a search
// by words, no second model. A note can name files: when one changed since, the note says so.
#define _GNU_SOURCE
#include "memory.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "os.h"
#include "store.h"

#define TEXT_MAX 2000      // bytes of one memory
#define FOUND_MAX 8        // results of a search
#define RULES_MAX 4000     // bytes of rules shown at the start of a session

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static char *file_of(const char *scope) {
    char *p = malloc(4200);
    if (!strncmp(scope, "session:", 8)) snprintf(p, 4200, "%s/sessions/%s/notes.json", store_root(), scope + 8);
    else snprintf(p, 4200, "%s/memory/%s.json", store_root(), scope);
    return p;
}

static jval *load(const char *scope) {   // g_mu held
    char *path = file_of(scope);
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

static void put_entry(jw *w, const jval *e) {
    jw_obj(w);
    jw_kstr(w, "id", json_str(json_get(e, "id"), ""));
    jw_kstr(w, "text", json_str(json_get(e, "text"), ""));
    jw_kbool(w, "rule", json_bool(json_get(e, "rule"), false));
    jw_key(w, "files");
    jw_arr(w);
    const jval *fs = json_get(e, "files");
    for (const jval *f = fs ? fs->child : NULL; f; f = f->next) {
        jw_obj(w);
        jw_kstr(w, "path", json_str(json_get(f, "path"), ""));
        jw_knum(w, "mtime", json_num(json_get(f, "mtime"), 0));
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_knum(w, "t", json_num(json_get(e, "t"), 0));
    jw_obj_end(w);
}

static bool save(const char *scope, const jval *all, const char *skip_id, jw *extra) {   // g_mu held
    // Night work can finish after the project was removed.
    if (strcmp(scope, "global") && strncmp(scope, "session:", 8) && !store_project_accepts_new(scope)) return false;
    jw w;
    jw_init(&w);
    jw_arr(&w);
    for (const jval *e = all->child; e; e = e->next)
        if (!skip_id || strcmp(json_str(json_get(e, "id"), ""), skip_id)) put_entry(&w, e);
    if (extra) jw_raw(&w, extra->buf);
    jw_arr_end(&w);
    char *path = file_of(scope), *dir = strdup(path);
    *strrchr(dir, '/') = 0;
    if (strncmp(scope, "session:", 8)) os_mkdirs(dir);   // never recreate a deleted session
    const bool ok = os_write_file(path, w.buf, w.len);
    jw_free(&w);
    free(path);
    free(dir);
    return ok;
}

bool memory_save(const char *scope, const char *text, bool rule, const char *const *files, int nfiles, char id[16]) {
    if (!text || !*text) return false;
    snprintf(id, 16, "m%llx", (unsigned long long)(os_time() * 1000) & 0xfffffffffull);
    jw e;
    jw_init(&e);
    jw_obj(&e);
    jw_kstr(&e, "id", id);
    jw_key(&e, "text");
    jw_strn(&e, text, strlen(text) > TEXT_MAX ? TEXT_MAX : strlen(text));
    jw_kbool(&e, "rule", rule);
    jw_key(&e, "files");
    jw_arr(&e);
    for (int i = 0; i < nfiles; i++) {
        jw_obj(&e);
        jw_kstr(&e, "path", files[i]);
        jw_knum(&e, "mtime", os_mtime(files[i]));
        jw_obj_end(&e);
    }
    jw_arr_end(&e);
    jw_knum(&e, "t", os_time());
    jw_obj_end(&e);
    pthread_mutex_lock(&g_mu);
    jval *all = load(scope);
    const bool ok = save(scope, all, NULL, &e);
    json_free(all);
    pthread_mutex_unlock(&g_mu);
    jw_free(&e);
    return ok;
}

bool memory_delete(const char *scope, const char *id) {
    pthread_mutex_lock(&g_mu);
    jval *all = load(scope);
    bool found = false;
    for (const jval *e = all->child; e && !found; e = e->next) found = !strcmp(json_str(json_get(e, "id"), ""), id);
    const bool ok = found && save(scope, all, id, NULL);
    json_free(all);
    pthread_mutex_unlock(&g_mu);
    return ok;
}

typedef struct { char *p; size_t n, cap; } text;

static void addn(text *t, const char *s, size_t n) {
    if (t->n + n + 1 > t->cap) {
        while (t->n + n + 1 > t->cap) t->cap = t->cap ? t->cap * 2 : 1024;
        t->p = realloc(t->p, t->cap);
    }
    memcpy(t->p + t->n, s, n);
    t->n += n;
    t->p[t->n] = 0;
}

static void adds(text *t, const char *s) { addn(t, s, strlen(s)); }

// one memory as the model reads it: "[id, date, scope] text (file x changed since)"
static void show(text *t, const jval *e, const char *scope) {
    char head[160], when[32];
    struct tm tm;
    os_localtime(json_num(json_get(e, "t"), 0), &tm);
    strftime(when, sizeof(when), "%Y-%m-%d", &tm);
    snprintf(head, sizeof(head), "[%s, %s, %s%s] ", json_str(json_get(e, "id"), ""), when,
             !strcmp(scope, "global") ? "global" : !strncmp(scope, "session:", 8) ? "session" : "project",
             json_bool(json_get(e, "rule"), false) ? ", rule" : "");
    adds(t, head);
    adds(t, json_str(json_get(e, "text"), ""));
    const jval *fs = json_get(e, "files");
    for (const jval *f = fs ? fs->child : NULL; f; f = f->next) {
        const char *path = json_str(json_get(f, "path"), "");
        const double was = json_num(json_get(f, "mtime"), 0), now = os_mtime(path);
        if (now != was) {
            adds(t, now ? " (" : " (gone: ");
            adds(t, path);
            adds(t, now ? " changed since)" : ")");
        }
    }
    adds(t, "\n");
}

static int words_found(const char *hay, char words[][64], int nw) {
    int n = 0;
    for (int i = 0; i < nw; i++) n += os_find_nocase(hay, words[i]) != NULL;
    return n;
}

char *memory_search(const char *project, const char *session, const char *query) {
    char words[16][64];
    int nw = 0;
    for (const char *p = query; *p && nw < 16;) {
        while (*p && !isalnum((unsigned char)*p) && (unsigned char)*p < 0x80) p++;
        size_t n = 0;
        while (p[n] && (isalnum((unsigned char)p[n]) || (unsigned char)p[n] >= 0x80 || p[n] == '_' || p[n] == '-')) n++;
        if (n >= 2) snprintf(words[nw++], 64, "%.*s", (int)(n < 63 ? n : 63), p);
        p += n;
    }
    char sess[48];
    snprintf(sess, sizeof(sess), "session:%s", session ? session : "");
    const char *scopes[] = {sess, project, "global"};
    typedef struct { int score; double t; char *line; } hit;
    hit hits[FOUND_MAX];
    int nh = 0;
    pthread_mutex_lock(&g_mu);
    for (int s = 0; s < 3; s++) {
        if (!scopes[s] || !*scopes[s] || (s == 0 && !session)) continue;
        jval *all = load(scopes[s]);
        for (const jval *e = all->child; e; e = e->next) {
            const int score = nw ? words_found(json_str(json_get(e, "text"), ""), words, nw) : 1;
            if (!score) continue;
            const double t = json_num(json_get(e, "t"), 0);
            int at = nh < FOUND_MAX ? nh++ : -1;
            if (at < 0) {   // full: replace the weakest if this one is better
                for (int k = 0; k < FOUND_MAX; k++)
                    if (hits[k].score < score || (hits[k].score == score && hits[k].t < t)) { at = k; break; }
                if (at < 0) continue;
                free(hits[at].line);
            }
            text one = {0};
            show(&one, e, scopes[s]);
            hits[at] = (hit){score, t, one.p};
        }
        json_free(all);
    }
    pthread_mutex_unlock(&g_mu);
    for (int i = 1; i < nh; i++)   // best first, then newest
        for (int k = i; k > 0 && (hits[k].score > hits[k - 1].score ||
                                  (hits[k].score == hits[k - 1].score && hits[k].t > hits[k - 1].t)); k--) {
            hit x = hits[k];
            hits[k] = hits[k - 1];
            hits[k - 1] = x;
        }
    text out = {0};
    if (!nh) adds(&out, "nothing found");
    for (int i = 0; i < nh; i++) {
        adds(&out, hits[i].line);
        free(hits[i].line);
    }
    return out.p;
}

char *memory_rules(const char *project) {
    text t = {0};
    const char *scopes[] = {"global", project};
    pthread_mutex_lock(&g_mu);
    for (int s = 0; s < 2; s++) {
        if (!scopes[s] || !*scopes[s]) continue;
        jval *all = load(scopes[s]);
        for (const jval *e = all->child; e && t.n < RULES_MAX; e = e->next)
            if (json_bool(json_get(e, "rule"), false)) {
                adds(&t, "- ");
                adds(&t, json_str(json_get(e, "text"), ""));
                adds(&t, "\n");
            }
        json_free(all);
    }
    pthread_mutex_unlock(&g_mu);
    return t.p;
}

int memory_count(const char *project) {
    int n = 0;
    const char *scopes[] = {"global", project};
    pthread_mutex_lock(&g_mu);
    for (int s = 0; s < 2; s++) {
        if (!scopes[s] || !*scopes[s]) continue;
        jval *all = load(scopes[s]);
        for (const jval *e = all->child; e; e = e->next) n += !json_bool(json_get(e, "rule"), false);
        json_free(all);
    }
    pthread_mutex_unlock(&g_mu);
    return n;
}

char *memory_notes(const char *session) {
    char scope[48];
    snprintf(scope, sizeof(scope), "session:%s", session);
    text t = {0};
    pthread_mutex_lock(&g_mu);
    jval *all = load(scope);
    for (const jval *e = all->child; e; e = e->next) {
        adds(&t, "- ");
        adds(&t, json_str(json_get(e, "text"), ""));
        adds(&t, "\n");
    }
    json_free(all);
    pthread_mutex_unlock(&g_mu);
    return t.p;
}

char *memory_list(const char *project, const char *session) {
    char sess[48];
    snprintf(sess, sizeof(sess), "session:%s", session ? session : "");
    const char *scopes[] = {sess, project, "global"};
    text t = {0};
    pthread_mutex_lock(&g_mu);
    for (int s = 0; s < 3; s++) {
        if (!scopes[s] || !*scopes[s] || (s == 0 && !session)) continue;
        jval *all = load(scopes[s]);
        for (const jval *e = all->child; e; e = e->next) show(&t, e, scopes[s]);
        json_free(all);
    }
    pthread_mutex_unlock(&g_mu);
    if (!t.p) adds(&t, "no memories yet");
    return t.p;
}

char *memory_json(const char *const *scopes, int n) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < n; i++) {
        jval *all = load(scopes[i]);
        if (all->len) {
            jw_key(&w, scopes[i]);
            jw_arr(&w);
            for (const jval *e = all->child; e; e = e->next) put_entry(&w, e);
            jw_arr_end(&w);
        }
        json_free(all);
    }
    pthread_mutex_unlock(&g_mu);
    jw_obj_end(&w);
    return w.buf;
}

bool memory_delete_scope(const char *scope) {
    char *path = file_of(scope);
    pthread_mutex_lock(&g_mu);
    bool ok = os_rmtree(path);
    pthread_mutex_unlock(&g_mu);
    free(path);
    return ok;
}
