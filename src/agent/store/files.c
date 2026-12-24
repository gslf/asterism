// File ownership, uploads and working directories for sessions and branches.
#define _GNU_SOURCE
#include "internal.h"

// Temporary tool output belongs to this session, even on a branch. If a
// tool crashes before removing it, session deletion will still clean it up.
char *store_temp_dir(const char *id) {
    if (!store_id_ok(id)) return NULL;
    char path[4096], metadata[4096];
    store_path_of(path, sizeof(path), "sessions", id, "tmp-XXXXXX");
    store_path_of(metadata, sizeof(metadata), "sessions", id, "session.json");
    pthread_mutex_lock(&store_mutex);
    bool ok = os_exists(metadata) && mkdtemp(path) != NULL;
    pthread_mutex_unlock(&store_mutex);
    return ok ? strdup(path) : NULL;
}

// Serialize uploads with deletion, including when a branch shares its files.
bool store_save_attachment(const char *id, const char *name, const void *data, size_t len) {
    if (!store_id_ok(id) || !name || !*name || strlen(name) >= 200 || strchr(name, '/') || strchr(name, '\\') ||
        !strcmp(name, ".") || !strcmp(name, "..")) return false;
    char path[4096], dir[4096];
    store_path_of(path, sizeof(path), "sessions", id, "session.json");
    session_info s;
    pthread_mutex_lock(&store_mutex);
    bool ok = store_session_load(path, &s) && !strcmp(s.id, id);
    if (ok) {
        store_path_of(dir, sizeof(dir), "sessions", s.files_of[0] ? s.files_of : id, "files");
        char file[4400];
        snprintf(file, sizeof(file), "%s/%s", dir, name);
        ok = os_plain_dir(dir) && os_write_file(file, data, len);
    }
    pthread_mutex_unlock(&store_mutex);
    return ok;
}

char *store_files_dir(const char *id) {
    session_info s;
    char path[4096];
    store_path_of(path, sizeof(path), "sessions", store_session_get(id, &s) && s.files_of[0] ? s.files_of : id, "files");
    return strdup(path);
}

char *store_context_file(const char *id) {
    char path[4096];
    store_path_of(path, sizeof(path), "sessions", id, "context.txt");
    return strdup(path);
}

char *store_undo_dir(const char *id) {
    char path[4096];
    store_path_of(path, sizeof(path), "sessions", id, "undo");
    return strdup(path);
}

char *store_workdir(const session_info *s) {
    project p;
    if (store_project_get(s->project, &p) && p.folder[0]) return strdup(p.folder);
    return store_files_dir(s->id);
}
