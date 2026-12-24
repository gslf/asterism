// Data root, validated IDs and JSON helpers shared by the storage modules.
#define _GNU_SOURCE
#include "store/internal.h"

static char g_root[2048];
pthread_mutex_t store_mutex = PTHREAD_MUTEX_INITIALIZER;

const char *store_root(void) { return g_root; }

bool mode_valid(const char *m) { return m && (!strcmp(m, "manual") || !strcmp(m, "auto") || !strcmp(m, "full")); }

bool effort_valid(const char *e) {
    return e && (!strcmp(e, "none") || !strcmp(e, "low") || !strcmp(e, "medium") || !strcmp(e, "high"));
}

void store_new_id(char kind, char out[32]) {
    static unsigned counter;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    unsigned c = counter++ & 0xff;
    pthread_mutex_unlock(&mu);
    snprintf(out, 32, "%c%llx%02x", kind, (unsigned long long)(os_time() * 1000), c);
}

void store_path_of(char *out, size_t n, const char *a, const char *b, const char *c) {
    snprintf(out, n, "%s/%s%s%s%s%s", g_root, a, b ? "/" : "", b ? b : "", c ? "/" : "", c ? c : "");
}

// a safe id: letters, digits, '-' and '_' only, so it can never name a path outside the data folder
bool store_id_ok(const char *id) {
    if (!id || !*id || strlen(id) >= 32) return false;
    for (const char *p = id; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_'))
            return false;
    return true;
}

jval *store_read_json(const char *path) {
    size_t n;
    char *t = os_read_file(path, &n);
    if (!t) return NULL;
    char err[64];
    jval *v = json_parse(t, n, err, sizeof(err));
    free(t);
    return v;
}

void store_copy(char *dst, size_t n, const jval *o, const char *key, const char *def) {
    snprintf(dst, n, "%s", json_str(json_get(o, key), def));
}

bool store_open(const char *dir, char *err, size_t errlen) {
    char *abs = os_abspath(dir, NULL);
    snprintf(g_root, sizeof(g_root), "%s", abs);
    free(abs);
    const char *sub[] = {"projects", "sessions", "asters"};
    for (int i = 0; i < 3; i++) {
        char p[4096];
        store_path_of(p, sizeof(p), sub[i], NULL, NULL);
        if (!os_mkdirs(p)) { snprintf(err, errlen, "cannot create %s", p); return false; }
    }
    project chat;
    if (!store_project_get(CHAT_PROJECT, &chat)) {
        memset(&chat, 0, sizeof(chat));
        snprintf(chat.id, sizeof(chat.id), CHAT_PROJECT);
        snprintf(chat.name, sizeof(chat.name), "Chat");
        snprintf(chat.mode, sizeof(chat.mode), "auto");
        chat.created = os_time();
        if (!store_project_put(&chat)) { snprintf(err, errlen, "cannot write in %s", g_root); return false; }
    }
    return true;
}
