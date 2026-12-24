// Project records and the guard that prevents writes during removal.
#define _GNU_SOURCE
#include "internal.h"
#include <strings.h>

void project_json(jw *w, const project *p) {
    jw_obj(w);
    jw_kstr(w, "id", p->id);
    jw_kstr(w, "name", p->name);
    jw_kstr(w, "folder", p->folder);
    jw_kstr(w, "mode", p->mode);
    jw_kint(w, "created", (int64_t)(p->created));
    jw_obj_end(w);
}

static bool project_load(const char *path, project *p) {
    jval *v = store_read_json(path);
    if (!v) return false;
    memset(p, 0, sizeof(*p));
    store_copy(p->id, sizeof(p->id), v, "id", "");
    store_copy(p->name, sizeof(p->name), v, "name", "");
    store_copy(p->folder, sizeof(p->folder), v, "folder", "");
    store_copy(p->mode, sizeof(p->mode), v, "mode", "auto");
    p->created = json_num(json_get(v, "created"), 0);
    json_free(v);
    return store_id_ok(p->id);
}

// Block new children while the project service stops jobs and removes sessions.
// Never hold the storage lock while waiting for a worker or another subsystem.
static char removing[32];

static void project_path(char path[4096], const char *id) {
    snprintf(path, 4096, "%s/projects/%s.json", store_root(), id);
}

bool project_available_locked(const char *id) {
    if (!store_id_ok(id) || !strcmp(removing, id)) return false;
    char path[4096];
    project_path(path, id);
    project p;
    return project_load(path, &p) && !strcmp(p.id, id);
}

bool store_project_accepts_new(const char *id) {
    pthread_mutex_lock(&store_mutex);
    bool available = project_available_locked(id);
    pthread_mutex_unlock(&store_mutex);
    return available;
}

static bool write_project(const project *p, bool update) {
    if (!store_id_ok(p->id)) return false;
    char path[4096];
    project_path(path, p->id);
    jw w;
    jw_init(&w);
    project_json(&w, p);
    pthread_mutex_lock(&store_mutex);
    bool ok = strcmp(removing, p->id) && (!update || os_exists(path)) && os_write_file(path, w.buf, w.len);
    pthread_mutex_unlock(&store_mutex);
    jw_free(&w);
    return ok;
}

bool store_project_put(const project *p) { return write_project(p, false); }
bool store_project_update(const project *p) { return write_project(p, true); }

bool store_project_get(const char *id, project *p) {
    if (!store_id_ok(id)) return false;
    char path[4096];
    project_path(path, id);
    pthread_mutex_lock(&store_mutex);
    bool ok = project_load(path, p) && !strcmp(p->id, id);
    pthread_mutex_unlock(&store_mutex);
    return ok;
}

static int cmp_projects(const void *a, const void *b) {
    const project *x = a, *y = b;
    if (!strcmp(x->id, CHAT_PROJECT)) return -1;
    if (!strcmp(y->id, CHAT_PROJECT)) return 1;
    return strcasecmp(x->name, y->name);
}

int store_projects(project **out) {
    char dir[4096];
    store_path_of(dir, sizeof(dir), "projects", NULL, NULL);
    pthread_mutex_lock(&store_mutex);
    int n, k = 0;
    char **names = os_list(dir, &n);
    *out = calloc((size_t)n + 1, sizeof(project));
    for (int i = 0; i < n; i++) {
        char path[4200];
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (strstr(names[i], ".json") && project_load(path, &(*out)[k])) k++;
    }
    pthread_mutex_unlock(&store_mutex);
    os_free_list(names, n);
    qsort(*out, (size_t)k, sizeof(project), cmp_projects);
    return k;
}

bool store_project_find(const char *name_or_id, project *p) {
    if (store_project_get(name_or_id, p)) return true;
    project *all;
    int n = store_projects(&all);
    bool found = false;
    for (int i = 0; i < n && !found; i++)
        if (!strcasecmp(all[i].name, name_or_id)) { *p = all[i]; found = true; }
    free(all);
    return found;
}

bool store_project_begin_removal(const char *id) {
    pthread_mutex_lock(&store_mutex);
    bool ok = !removing[0] && project_available_locked(id);
    if (ok) snprintf(removing, sizeof(removing), "%s", id);
    pthread_mutex_unlock(&store_mutex);
    return ok;
}

// Keep the project record on failure so a partial cleanup can be retried.
bool store_project_finish_removal(const char *id, bool remove_record) {
    pthread_mutex_lock(&store_mutex);
    bool ok = removing[0] && !strcmp(removing, id);
    if (ok) {
        if (remove_record) {
            char path[4096];
            project_path(path, id);
            ok = strcmp(id, CHAT_PROJECT) && remove(path) == 0;
        }
        removing[0] = 0;
    }
    pthread_mutex_unlock(&store_mutex);
    return ok;
}
