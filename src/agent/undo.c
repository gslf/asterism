// The saved paths of a turn live in <session>/undo/<turn>/: manifest.jsonl has one line per path,
// {"path": ABS, "copy": "N"} (the copy is the file or folder N next to it), "copy": null when the path did not
// exist, or "lost": true when it was too large to save. Only the latest KEEP_TURNS turns are kept.
#define _GNU_SOURCE
#include "undo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../json.h"
#include "os.h"
#include "store.h"
#include "tools/tools.h"

#define TURN_MAX_BYTES (256LL << 20)   // copies of one turn, at most
#define KEEP_TURNS 20

static char *turn_dir(const char *sid, int turn) {
    char *root = store_undo_dir(sid);
    char *d = tool_printf("%s/%d", root, turn);
    free(root);
    return d;
}

static int newest_first(const void *a, const void *b) { return *(const int *)b - *(const int *)a; }

int undo_turns(const char *sid, int *out, int max) {
    char *root = store_undo_dir(sid);
    int n, k = 0;
    char **names = os_list(root, &n);
    int *all = malloc(sizeof(int) * (size_t)(n ? n : 1));
    for (int i = 0; i < n; i++) {
        char *end;
        long t = strtol(names[i], &end, 10);
        if (!*end && t >= 0) all[k++] = (int)t;
    }
    qsort(all, (size_t)k, sizeof(int), newest_first);
    if (k > max) k = max;
    memcpy(out, all, sizeof(int) * (size_t)k);
    free(all);
    os_free_list(names, n);
    free(root);
    return k;
}

static jval *manifest(const char *dir) {   // a JSON array of the lines
    char *path = tool_printf("%s/manifest.jsonl", dir);
    size_t n;
    char *text = os_read_file(path, &n);
    free(path);
    jw w;
    jw_init(&w);
    jw_arr(&w);
    for (char *p = text; p && *p;) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        if (*p) jw_raw(&w, p);
        p = nl ? nl + 1 : p + strlen(p);
    }
    jw_arr_end(&w);
    free(text);
    jval *v = json_parse(w.buf, w.len, NULL, 0);
    jw_free(&w);
    return v;
}

jval *undo_paths(const char *sid, int turn, char **dir) {
    *dir = turn_dir(sid, turn);
    return manifest(*dir);
}

void undo_save(const char *sid, int turn, const char *abs) {
    char *dir = turn_dir(sid, turn);
    jval *m = manifest(dir);
    long long used = 0;
    int k = 0;
    bool known = false;
    for (const jval *e = m ? m->child : NULL; e; e = e->next, k++) {
        known |= !strcmp(json_str(json_get(e, "path"), ""), abs);
        const char *copy = json_str(json_get(e, "copy"), NULL);
        if (copy) {
            char *p = tool_printf("%s/%s", dir, copy);
            used += os_du(p);
            free(p);
        }
    }
    json_free(m);
    if (!known) {
        if (!os_is_dir(dir)) {   // a new turn: forget the oldest
            int all[KEEP_TURNS + 1];
            int n = undo_turns(sid, all, KEEP_TURNS + 1);
            for (int i = KEEP_TURNS - 1; i < n; i++) {
                char *old = turn_dir(sid, all[i]);
                os_rmtree(old);
                free(old);
            }
            os_mkdirs(dir);
        }
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "path", abs);
        jw_key(&w, "copy");
        if (!os_exists(abs)) jw_null(&w);
        else if (used + os_du(abs) > TURN_MAX_BYTES) {
            jw_null(&w);
            jw_kbool(&w, "lost", true);
        } else {
            char name[16], *to;
            snprintf(name, sizeof(name), "%d", k);
            to = tool_printf("%s/%s", dir, name);
            if (os_copy(abs, to)) jw_str(&w, name);
            else {
                jw_null(&w);
                jw_kbool(&w, "lost", true);
            }
            free(to);
        }
        jw_obj_end(&w);
        char *line = tool_printf("%s\n", w.buf);
        char *path = tool_printf("%s/manifest.jsonl", dir);
        os_append_file(path, line);
        free(path);
        free(line);
        jw_free(&w);
    }
    free(dir);
}

int undo_latest(const char *sid) {
    int t;
    return undo_turns(sid, &t, 1) ? t : -1;
}

static void list_add(char **list, const char *path) {
    char *more = tool_printf("%s%s%s", *list ? *list : "", *list ? ", " : "", path);
    free(*list);
    *list = more;
}

char *undo_last(const char *sid, int *turn, char *err, size_t errlen) {
    *turn = undo_latest(sid);
    if (*turn < 0) {
        snprintf(err, errlen, "no changes to undo");
        return NULL;
    }
    char *dir = turn_dir(sid, *turn);
    jval *m = manifest(dir);
    const int n = m ? (int)m->len : 0;
    char *restored = NULL, *removed = NULL, *lost = NULL;
    for (int i = n - 1; i >= 0; i--) {   // newest first: a path saved twice in a turn ends as it was first
        const jval *e = json_at(m, (size_t)i);
        const char *path = json_str(json_get(e, "path"), "");
        const char *copy = json_str(json_get(e, "copy"), NULL);
        if (json_bool(json_get(e, "lost"), false)) { list_add(&lost, path); continue; }
        os_rmtree(path);
        if (copy) {
            char *from = tool_printf("%s/%s", dir, copy);
            char *parent = strdup(path);
            char *slash = NULL;
            for (char *p = parent; *p; p++)
                if (*p == '/' || *p == '\\') slash = p;
            if (slash && slash != parent) {
                *slash = 0;
                os_mkdirs(parent);
            }
            free(parent);
            if (os_copy(from, path)) list_add(&restored, path);
            else list_add(&lost, path);
            free(from);
        } else list_add(&removed, path);
    }
    json_free(m);
    os_rmtree(dir);
    free(dir);
    char *out = tool_printf("%s%s%s%s%s%s", restored ? "restored " : "", restored ? restored : "",
                            removed ? (restored ? "; removed " : "removed ") : "", removed ? removed : "",
                            lost ? (restored || removed ? "; not saved, so not undone: " : "not saved, so not undone: ") : "",
                            lost ? lost : "");
    free(restored);
    free(removed);
    free(lost);
    return out;
}

void undo_forget_from(const char *sid, int from) {
    int all[KEEP_TURNS + 1];
    const int n = undo_turns(sid, all, KEEP_TURNS + 1);
    for (int i = 0; i < n; i++) {
        if (all[i] < from) continue;
        char *dir = turn_dir(sid, all[i]);
        os_rmtree(dir);
        free(dir);
    }
}
