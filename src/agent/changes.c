// What each turn changed. File tools save each path as it was before they touch it (undo.c); a path as the turn
// left it is what the next turn that touched it saved, or the path as it is now. Files commands wrote in the
// session's files folder count too, by their time: they have no "before", so no diff.
#define _GNU_SOURCE
#include "changes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diff.h"
#include "os.h"
#include "store.h"
#include "tools/tools.h"
#include "undo.h"

#define MAX_TURNS 32         // turns with saved paths looked at (undo keeps fewer)
#define DIFF_MAX (2 << 20)   // files larger than this are not compared

typedef struct {
    char *path;     // absolute
    char *before;   // the file before the turn (a saved copy), NULL when it did not exist or is not known
    char *after;    // the file as the turn left it, NULL when it did not exist
    bool lost;      // too large to save: neither side is known
    bool command;   // written by a command in the files folder
} change;

typedef struct { change *v; int n, cap; } changes;

typedef struct { int turn; char *dir; jval *paths; } saved;   // one turn's saved paths

typedef struct {
    saved s[MAX_TURNS];
    int ns;          // oldest first
    jval *msgs;
    char *files;     // the files folder
    char **names;    // its files
    int nnames;
    int copied;      // the turns before this message are another session's (a branch)
} session_data;

static void add(changes *l, const char *path, char *before, char *after, bool lost, bool command) {
    if (l->n == l->cap) l->v = realloc(l->v, sizeof(change) * (size_t)(l->cap = l->cap ? l->cap * 2 : 8));
    l->v[l->n++] = (change){strdup(path), before, after, lost, command};
}

static void changes_free(changes *l) {
    for (int i = 0; i < l->n; i++) { free(l->v[i].path); free(l->v[i].before); free(l->v[i].after); }
    free(l->v);
}

static void load(session_data *d, const char *sid) {
    memset(d, 0, sizeof(*d));
    int t[MAX_TURNS];
    const int n = undo_turns(sid, t, MAX_TURNS);
    for (int i = n - 1; i >= 0; i--, d->ns++) {   // oldest first
        d->s[d->ns].turn = t[i];
        d->s[d->ns].paths = undo_paths(sid, t[i], &d->s[d->ns].dir);
    }
    d->msgs = store_messages(sid);
    d->files = store_files_dir(sid);
    d->names = os_list(d->files, &d->nnames);
    session_info s;
    d->copied = store_session_get(sid, &s) ? s.copied : 0;
}

static void unload(session_data *d) {
    for (int i = 0; i < d->ns; i++) { free(d->s[i].dir); json_free(d->s[i].paths); }
    json_free(d->msgs);
    free(d->files);
    os_free_list(d->names, d->nnames);
}

static const jval *saved_entry(const saved *s, const char *path) {
    for (const jval *e = s->paths ? s->paths->child : NULL; e; e = e->next)
        if (!strcmp(json_str(json_get(e, "path"), ""), path)) return e;
    return NULL;
}

static char *copy_path(const saved *s, const jval *e) {
    const char *copy = json_str(json_get(e, "copy"), NULL);
    return copy ? tool_printf("%s/%s", s->dir, copy) : NULL;
}

// A message that starts a turn: the user's or a long goal's step, not one written into a turn or by the harness.
static bool starts_turn(const jval *m) {
    return !strcmp(json_str(json_get(m, "role"), ""), "user") && !json_bool(json_get(m, "steer"), false) &&
           !json_bool(json_get(m, "note"), false) &&
           (!json_bool(json_get(m, "compact"), false) || json_bool(json_get(m, "goal"), false)) &&
           !json_bool(json_get(m, "undo"), false);
}

// When the turn that message `turn` started began, and when the next one did (a large number when none).
static bool span(const jval *msgs, int turn, double *from, double *to) {
    const jval *m = json_at(msgs, (size_t)turn);
    if (!m || !starts_turn(m)) return false;
    *from = json_num(json_get(m, "t"), 0);
    *to = 1e18;
    for (const jval *x = m->next; x; x = x->next)
        if (starts_turn(x)) { *to = json_num(json_get(x, "t"), 1e18); break; }
    return true;
}

static changes turn_changes(const session_data *d, int turn) {
    changes l = {0};
    if (turn < d->copied) return l;   // what the session it came from changed: shown there
    int at = -1;
    for (int i = 0; i < d->ns; i++) if (d->s[i].turn == turn) at = i;
    for (const jval *e = at >= 0 && d->s[at].paths ? d->s[at].paths->child : NULL; e; e = e->next) {
        const char *path = json_str(json_get(e, "path"), "");
        bool lost = json_bool(json_get(e, "lost"), false);
        char *before = copy_path(&d->s[at], e), *after = NULL;
        bool later = false;
        for (int i = at + 1; i < d->ns && !later; i++) {
            const jval *x = saved_entry(&d->s[i], path);
            if (!x) continue;
            later = true;
            lost |= json_bool(json_get(x, "lost"), false);
            after = copy_path(&d->s[i], x);
        }
        if (!later && os_exists(path)) after = strdup(path);
        add(&l, path, before, after, lost, false);
    }
    // files written in the files folder while the turn ran, but not the ones the user attached to start it
    double from, to;
    if (span(d->msgs, turn, &from, &to)) {
        const jval *attached = json_get(json_at(d->msgs, (size_t)turn), "files");
        for (int i = 0; i < d->nnames; i++) {
            char *p = tool_printf("%s/%s", d->files, d->names[i]);
            const double t = os_mtime(p);
            bool skip = t < from || t >= to || os_is_dir(p);
            for (const jval *f = attached ? attached->child : NULL; f && !skip; f = f->next) skip = !strcmp(json_str(f, ""), d->names[i]);
            for (int j = 0; j < l.n && !skip; j++) skip = !strcmp(l.v[j].path, p);
            if (!skip) add(&l, p, NULL, strdup(p), false, true);
            free(p);
        }
    }
    return l;
}

static int count_lines(const char *s, size_t n) {
    int k = 0;
    for (size_t i = 0; i < n; i++) k += s[i] == '\n';
    return k + (n && s[n - 1] != '\n');
}

// One change as JSON; false (nothing written) when it changed nothing after all.
static bool change_json(jw *w, const change *c) {
    if (!c->before && !c->after && !c->lost) return false;   // made and removed in the same turn
    const char *status = c->command ? "written" : c->lost ? (c->after || os_exists(c->path) ? "changed" : "deleted")
                       : !c->before ? "added" : !c->after ? "deleted" : "changed";
    const char *kind = "text";
    int added = 0, removed = 0;
    const long long size = c->after ? os_size(c->after) : 0;
    if ((c->before && os_is_dir(c->before)) || (c->after && os_is_dir(c->after))) kind = "folder";
    else if (c->lost || (c->before && os_size(c->before) > DIFF_MAX) || size > DIFF_MAX) kind = "large";
    else {
        size_t na = 0, nb = 0;
        char *a = c->before ? os_read_file(c->before, &na) : NULL, *b = c->after ? os_read_file(c->after, &nb) : NULL;
        if ((a && diff_binary(a, na)) || (b && diff_binary(b, nb))) kind = "binary";
        else if (c->command) added = count_lines(b ? b : "", nb);
        else diff_lines(a ? a : "", na, b ? b : "", nb, &removed, &added, NULL);
        const bool same = !c->command && a && b && na == nb && !memcmp(a, b, na);
        free(a);
        free(b);
        if (same) return false;
    }
    jw_obj(w);
    jw_kstr(w, "path", c->path);
    jw_kstr(w, "status", status);
    jw_kstr(w, "kind", kind);
    jw_kint(w, "added", added);
    jw_kint(w, "removed", removed);
    jw_kint(w, "size", size);
    jw_obj_end(w);
    return true;
}

void changes_turn_json(jw *w, const char *sid, int turn) {
    session_data d;
    load(&d, sid);
    changes l = turn_changes(&d, turn);
    jw_arr(w);
    for (int i = 0; i < l.n; i++) change_json(w, &l.v[i]);
    jw_arr_end(w);
    changes_free(&l);
    unload(&d);
}

void changes_all_json(jw *w, const char *sid) {
    session_data d;
    load(&d, sid);
    jw_obj(w);
    int k = 0;
    for (const jval *m = d.msgs ? d.msgs->child : NULL; m; m = m->next, k++) {
        if (!starts_turn(m)) continue;
        changes l = turn_changes(&d, k);
        if (l.n) {
            jw t;   // written apart: a turn whose changes all came to nothing is left out
            jw_init(&t);
            jw_arr(&t);
            int shown = 0;
            for (int i = 0; i < l.n; i++) shown += change_json(&t, &l.v[i]);
            jw_arr_end(&t);
            if (shown) {
                char key[16];
                snprintf(key, sizeof(key), "%d", k);
                jw_key(w, key);
                jw_raw(w, t.buf);
            }
            jw_free(&t);
        }
        changes_free(&l);
    }
    jw_obj_end(w);
    unload(&d);
}

// the change of path in the turn, or NULL
static const change *find(const changes *l, const char *path) {
    for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i].path, path)) return &l->v[i];
    return NULL;
}

char *changes_diff(const char *sid, int turn, const char *path, char *err, size_t errlen) {
    session_data d;
    load(&d, sid);
    changes l = turn_changes(&d, turn);
    const change *c = find(&l, path);
    char *out = NULL;
    if (!c) snprintf(err, errlen, "the turn did not change %s", path);
    else if (c->lost || (c->before && os_size(c->before) > DIFF_MAX) || (c->after && os_size(c->after) > DIFF_MAX))
        snprintf(err, errlen, "too large to compare");
    else {
        size_t na = 0, nb = 0;
        char *a = c->before ? os_read_file(c->before, &na) : NULL, *b = c->after ? os_read_file(c->after, &nb) : NULL;
        if ((a && diff_binary(a, na)) || (b && diff_binary(b, nb))) snprintf(err, errlen, "not a text file");
        else {
            int added, removed;
            diff_lines(a ? a : "", na, b ? b : "", nb, &removed, &added, &out);
        }
        free(a);
        free(b);
    }
    changes_free(&l);
    unload(&d);
    return out;
}

char *changes_after(const char *sid, int turn, const char *path) {
    session_data d;
    load(&d, sid);
    changes l = turn_changes(&d, turn);
    const change *c = find(&l, path);
    char *out = c && c->after && !os_is_dir(c->after) ? strdup(c->after) : NULL;
    changes_free(&l);
    unload(&d);
    return out;
}
