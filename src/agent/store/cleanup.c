// Remove private session data and release shared files after the last branch.
#define _GNU_SOURCE
#include "internal.h"
#include <errno.h>
#include <unistd.h>

// All branches point directly at the original files directory. Check for
// remaining users under the same lock as branch creation and deletion.
static bool shared_files_locked(const char *owner, const char *except, bool *shared) {
    char root[4096];
    store_path_of(root, sizeof(root), "sessions", NULL, NULL);
    int n;
    char **names;
    if (!os_list_checked(root, &names, &n)) return false;
    bool ok = true;
    *shared = false;
    for (int i = 0; i < n && ok && !*shared; i++) {
        if (!store_id_ok(names[i]) || !strcmp(names[i], except)) continue;
        char path[4096];
        store_path_of(path, sizeof(path), "sessions", names[i], "session.json");
        session_info other;
        if (store_session_load(path, &other)) *shared = !strcmp(other.files_of, owner);
        else if (os_exists(path) || (errno != ENOENT && errno != ENOTDIR)) ok = false;
    }
    os_free_list(names, n);
    return ok;
}

// Keep the metadata until deletion of all other entries succeeds, so a
// failed cleanup remains visible and can be retried through the same API.
static bool delete_locked(const char *id) {
    char dir[4096], metadata[4096];
    store_path_of(dir, sizeof(dir), "sessions", id, NULL);
    store_path_of(metadata, sizeof(metadata), "sessions", id, "session.json");
    session_info s;
    if (!os_plain_dir(dir) || !store_session_load(metadata, &s) || strcmp(s.id, id)) return false;
    const bool branch = s.files_of[0] != 0;
    bool shared;
    if (!shared_files_locked(branch ? s.files_of : id, id, &shared)) return false;
    if (branch && !shared) {
        char owner[4096], record[4096];
        store_path_of(owner, sizeof(owner), "sessions", s.files_of, NULL);
        store_path_of(record, sizeof(record), "sessions", s.files_of, "session.json");
        if (!os_exists(record) && (errno != ENOENT || !os_rmtree(owner))) return false;
    }
    int n;
    char **names;
    if (!os_list_checked(dir, &names, &n)) return false;
    bool ok = true;
    for (int i = 0; i < n; ++i) {
        if (!strcmp(names[i], "session.json") || (!branch && shared && !strcmp(names[i], "files"))) continue;
        char child[4096];
        store_path_of(child, sizeof(child), "sessions", id, names[i]);
        ok &= os_rmtree(child);
    }
    os_free_list(names, n);
    if (!ok || remove(metadata) != 0) return false;
    if (!branch && shared) return true;
    if (rmdir(dir) == 0) return true;
    store_session_put_locked(&s, true);   // e.g. a file appeared during removal
    return false;
}

bool store_session_delete(const char *id) {
    if (!store_id_ok(id)) return false;
    pthread_mutex_lock(&store_mutex);
    bool ok = delete_locked(id);
    pthread_mutex_unlock(&store_mutex);
    return ok;
}
