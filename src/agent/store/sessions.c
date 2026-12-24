// Session metadata and listing. Creation and branching check the project under the same lock.
#define _GNU_SOURCE
#include "internal.h"
#include <errno.h>

void session_json(jw *w, const session_info *s) {
    jw_obj(w);
    jw_kstr(w, "id", s->id);
    jw_kstr(w, "project", s->project);
    jw_kstr(w, "title", s->title);
    jw_kstr(w, "mode", s->mode);
    jw_kstr(w, "effort", s->effort);
    jw_kstr(w, "aster", s->aster);
    if (s->files_of[0]) jw_kstr(w, "files_of", s->files_of);
    if (s->copied) jw_kint(w, "copied", s->copied);
    jw_kint(w, "created", (int64_t)(s->created));
    jw_kint(w, "updated", (int64_t)(s->updated));
    jw_obj_end(w);
}

bool store_session_load(const char *path, session_info *s) {
    jval *v = store_read_json(path);
    if (!v) return false;
    memset(s, 0, sizeof(*s));
    store_copy(s->id, sizeof(s->id), v, "id", "");
    store_copy(s->project, sizeof(s->project), v, "project", CHAT_PROJECT);
    store_copy(s->title, sizeof(s->title), v, "title", "");
    store_copy(s->mode, sizeof(s->mode), v, "mode", "auto");
    store_copy(s->effort, sizeof(s->effort), v, "effort", "medium");
    store_copy(s->aster, sizeof(s->aster), v, "aster", "");
    store_copy(s->files_of, sizeof(s->files_of), v, "files_of", "");
    s->copied = (int)json_num(json_get(v, "copied"), 0);
    s->created = json_num(json_get(v, "created"), 0);
    s->updated = json_num(json_get(v, "updated"), 0);
    json_free(v);
    return store_id_ok(s->id) && (!s->files_of[0] || (store_id_ok(s->files_of) && strcmp(s->id, s->files_of)));
}

bool store_session_get(const char *id, session_info *s) {
    if (!store_id_ok(id)) return false;
    char path[4096];
    store_path_of(path, sizeof(path), "sessions", id, "session.json");
    pthread_mutex_lock(&store_mutex);
    bool ok = store_session_load(path, s);
    pthread_mutex_unlock(&store_mutex);
    return ok;
}

// Called with store_mutex held. Only creation can make a new directory. A stale
// update received after deletion must never resurrect the session.
bool store_session_put_locked(session_info *s, bool create) {
    if (!store_id_ok(s->id)) return false;
    s->updated = os_time();
    char dir[4096], path[4200];
    store_path_of(dir, sizeof(dir), "sessions", s->id, "files");
    store_path_of(path, sizeof(path), "sessions", s->id, "session.json");
    jw w;
    jw_init(&w);
    session_json(&w, s);
    bool ok = (create ? os_mkdirs(dir) : os_exists(path)) && os_write_file(path, w.buf, w.len);
    jw_free(&w);
    return ok;
}

bool store_session_put(session_info *s) {
    pthread_mutex_lock(&store_mutex);
    bool ok = store_session_put_locked(s, false);
    pthread_mutex_unlock(&store_mutex);
    return ok;
}

bool store_session_new(const char *project_id, const char *title, session_info *s) {
    project p;
    if (!store_project_get(project_id, &p)) return false;
    settings st;
    settings_get(&st);
    memset(s, 0, sizeof(*s));
    store_new_id('s', s->id);
    snprintf(s->project, sizeof(s->project), "%s", p.id);
    snprintf(s->title, sizeof(s->title), "%s", title && *title ? title : "New session");
    snprintf(s->mode, sizeof(s->mode), "%s", mode_valid(p.mode) ? p.mode : st.mode);
    snprintf(s->effort, sizeof(s->effort), "%s", st.effort);
    s->created = os_time();
    pthread_mutex_lock(&store_mutex);
    bool ok = project_available_locked(s->project) && store_session_put_locked(s, true);
    pthread_mutex_unlock(&store_mutex);
    return ok;
}

static int cmp_sessions(const void *a, const void *b) {
    const session_info *x = a, *y = b;
    return x->updated < y->updated ? 1 : x->updated > y->updated ? -1 : strcmp(y->id, x->id);
}

// Deletion needs a complete inventory. Ordinary lists may still show readable sessions.
static int list_sessions(const char *project_id, session_info **out, bool strict) {
    char dir[4096];
    store_path_of(dir, sizeof(dir), "sessions", NULL, NULL);
    pthread_mutex_lock(&store_mutex);
    int n, k = 0;
    char **names;
    *out = NULL;
    if (!os_list_checked(dir, &names, &n)) {
        pthread_mutex_unlock(&store_mutex);
        return strict ? -1 : 0;
    }
    bool complete = true;
    *out = calloc((size_t)n + 1, sizeof(session_info));
    for (int i = 0; i < n; i++) {
        char path[4300];
        snprintf(path, sizeof(path), "%s/%s/session.json", dir, names[i]);
        session_info *s = &(*out)[k];
        if (!store_id_ok(names[i])) continue;
        if (store_session_load(path, s) && !strcmp(s->id, names[i])) {
            if (!project_id || !strcmp(s->project, project_id)) k++;
        } else if (strict && (os_exists(path) || errno != ENOENT)) {
            complete = false;
        }
    }
    pthread_mutex_unlock(&store_mutex);
    os_free_list(names, n);
    if (!complete) {
        free(*out);
        *out = NULL;
        return -1;
    }
    qsort(*out, (size_t)k, sizeof(session_info), cmp_sessions);
    return k;
}

int store_sessions(const char *project_id, session_info **out) {
    return list_sessions(project_id, out, false);
}

int store_sessions_for_removal(const char *project_id, session_info **out) {
    return list_sessions(project_id, out, true);
}
