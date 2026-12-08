// Projects, sessions, messages and settings as small JSON files (see store.h for the layout).
// One mutex guards every write and every read of a file that can be written meanwhile.
#define _GNU_SOURCE
#include "store.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "os.h"

static char g_root[2048];
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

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

static void path_of(char *out, size_t n, const char *a, const char *b, const char *c) {
    snprintf(out, n, "%s/%s%s%s%s%s", g_root, a, b ? "/" : "", b ? b : "", c ? "/" : "", c ? c : "");
}

// a safe id: letters, digits, '-' and '_' only, so it can never name a path outside the data folder
static bool id_ok(const char *id) {
    if (!id || !*id || strlen(id) >= 32) return false;
    for (const char *p = id; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_'))
            return false;
    return true;
}

static jval *read_json(const char *path) {
    size_t n;
    char *t = os_read_file(path, &n);
    if (!t) return NULL;
    char err[64];
    jval *v = json_parse(t, n, err, sizeof(err));
    free(t);
    return v;
}

static void copy(char *dst, size_t n, const jval *o, const char *key, const char *def) {
    snprintf(dst, n, "%s", json_str(json_get(o, key), def));
}

/* ---------------- projects ---------------- */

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
    jval *v = read_json(path);
    if (!v) return false;
    memset(p, 0, sizeof(*p));
    copy(p->id, sizeof(p->id), v, "id", "");
    copy(p->name, sizeof(p->name), v, "name", "");
    copy(p->folder, sizeof(p->folder), v, "folder", "");
    copy(p->mode, sizeof(p->mode), v, "mode", "auto");
    p->created = json_num(json_get(v, "created"), 0);
    json_free(v);
    return id_ok(p->id);
}

bool store_project_put(const project *p) {
    if (!id_ok(p->id)) return false;
    char path[4096];
    path_of(path, sizeof(path), "projects", NULL, NULL);
    snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s.json", p->id);
    jw w;
    jw_init(&w);
    project_json(&w, p);
    pthread_mutex_lock(&g_mu);
    bool ok = os_write_file(path, w.buf, w.len);
    pthread_mutex_unlock(&g_mu);
    jw_free(&w);
    return ok;
}

bool store_project_get(const char *id, project *p) {
    if (!id_ok(id)) return false;
    char path[4096];
    path_of(path, sizeof(path), "projects", NULL, NULL);
    snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s.json", id);
    pthread_mutex_lock(&g_mu);
    bool ok = project_load(path, p);
    pthread_mutex_unlock(&g_mu);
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
    path_of(dir, sizeof(dir), "projects", NULL, NULL);
    pthread_mutex_lock(&g_mu);
    int n, k = 0;
    char **names = os_list(dir, &n);
    *out = calloc((size_t)n + 1, sizeof(project));
    for (int i = 0; i < n; i++) {
        char path[4200];
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (strstr(names[i], ".json") && project_load(path, &(*out)[k])) k++;
    }
    pthread_mutex_unlock(&g_mu);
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

bool store_project_delete(const char *id) {
    if (!id_ok(id) || !strcmp(id, CHAT_PROJECT)) return false;
    session_info *ss;
    int n = store_sessions(id, &ss);
    for (int i = 0; i < n; i++) store_session_delete(ss[i].id);
    free(ss);
    char path[4096];
    path_of(path, sizeof(path), "projects", NULL, NULL);
    snprintf(path + strlen(path), sizeof(path) - strlen(path), "/%s.json", id);
    pthread_mutex_lock(&g_mu);
    bool ok = remove(path) == 0;
    pthread_mutex_unlock(&g_mu);
    return ok;
}

/* ---------------- sessions ---------------- */

void session_json(jw *w, const session_info *s) {
    jw_obj(w);
    jw_kstr(w, "id", s->id);
    jw_kstr(w, "project", s->project);
    jw_kstr(w, "title", s->title);
    jw_kstr(w, "mode", s->mode);
    jw_kstr(w, "effort", s->effort);
    jw_kstr(w, "aster", s->aster);
    jw_kint(w, "created", (int64_t)(s->created));
    jw_kint(w, "updated", (int64_t)(s->updated));
    jw_obj_end(w);
}

static bool session_load(const char *path, session_info *s) {
    jval *v = read_json(path);
    if (!v) return false;
    memset(s, 0, sizeof(*s));
    copy(s->id, sizeof(s->id), v, "id", "");
    copy(s->project, sizeof(s->project), v, "project", CHAT_PROJECT);
    copy(s->title, sizeof(s->title), v, "title", "");
    copy(s->mode, sizeof(s->mode), v, "mode", "auto");
    copy(s->effort, sizeof(s->effort), v, "effort", "medium");
    copy(s->aster, sizeof(s->aster), v, "aster", "");
    s->created = json_num(json_get(v, "created"), 0);
    s->updated = json_num(json_get(v, "updated"), 0);
    json_free(v);
    return id_ok(s->id);
}

bool store_session_get(const char *id, session_info *s) {
    if (!id_ok(id)) return false;
    char path[4096];
    path_of(path, sizeof(path), "sessions", id, "session.json");
    pthread_mutex_lock(&g_mu);
    bool ok = session_load(path, s);
    pthread_mutex_unlock(&g_mu);
    return ok;
}

bool store_session_put(session_info *s) {
    if (!id_ok(s->id)) return false;
    s->updated = os_time();
    char dir[4096], path[4200];
    path_of(dir, sizeof(dir), "sessions", s->id, "files");
    path_of(path, sizeof(path), "sessions", s->id, "session.json");
    jw w;
    jw_init(&w);
    session_json(&w, s);
    pthread_mutex_lock(&g_mu);
    bool ok = os_mkdirs(dir) && os_write_file(path, w.buf, w.len);
    pthread_mutex_unlock(&g_mu);
    jw_free(&w);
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
    return store_session_put(s);
}

static int cmp_sessions(const void *a, const void *b) {
    const session_info *x = a, *y = b;
    return x->updated < y->updated ? 1 : x->updated > y->updated ? -1 : strcmp(y->id, x->id);
}

int store_sessions(const char *project_id, session_info **out) {
    char dir[4096];
    path_of(dir, sizeof(dir), "sessions", NULL, NULL);
    pthread_mutex_lock(&g_mu);
    int n, k = 0;
    char **names = os_list(dir, &n);
    *out = calloc((size_t)n + 1, sizeof(session_info));
    for (int i = 0; i < n; i++) {
        char path[4300];
        snprintf(path, sizeof(path), "%s/%s/session.json", dir, names[i]);
        session_info *s = &(*out)[k];
        if (session_load(path, s) && (!project_id || !strcmp(s->project, project_id))) k++;
    }
    pthread_mutex_unlock(&g_mu);
    os_free_list(names, n);
    qsort(*out, (size_t)k, sizeof(session_info), cmp_sessions);
    return k;
}

bool store_session_delete(const char *id) {
    if (!id_ok(id)) return false;
    char dir[4096];
    path_of(dir, sizeof(dir), "sessions", id, NULL);
    pthread_mutex_lock(&g_mu);
    bool ok = os_is_dir(dir) && os_rmtree(dir);
    pthread_mutex_unlock(&g_mu);
    return ok;
}

char *store_files_dir(const char *id) {
    char path[4096];
    path_of(path, sizeof(path), "sessions", id, "files");
    return strdup(path);
}

char *store_workdir(const session_info *s) {
    project p;
    if (store_project_get(s->project, &p) && p.folder[0]) return strdup(p.folder);
    return store_files_dir(s->id);
}

jval *store_messages(const char *id) {
    char path[4096];
    path_of(path, sizeof(path), "sessions", id, "messages.jsonl");
    char err[64];
    jval *arr = json_parse("[]", 2, err, sizeof(err));
    if (!id_ok(id)) return arr;
    pthread_mutex_lock(&g_mu);
    char *text = os_read_file(path, NULL);
    pthread_mutex_unlock(&g_mu);
    jval **tail = &arr->child;
    for (char *line = text; line && *line;) {
        char *nl = strchr(line, '\n');
        size_t n = nl ? (size_t)(nl - line) : strlen(line);
        jval *m = n ? json_parse(line, n, err, sizeof(err)) : NULL;
        if (m && m->type == JOBJ) {
            *tail = m;
            tail = &m->next;
            arr->len++;
        } else json_free(m);
        line = nl ? nl + 1 : NULL;
    }
    free(text);
    return arr;
}

char *store_messages_text(const char *id) {
    char path[4096];
    path_of(path, sizeof(path), "sessions", id, "messages.jsonl");
    size_t n = 0;
    pthread_mutex_lock(&g_mu);
    char *text = id_ok(id) ? os_read_file(path, &n) : NULL;
    pthread_mutex_unlock(&g_mu);
    char *out = malloc(n + 3), *o = out;   // the lines, joined with commas
    *o++ = '[';
    for (size_t i = 0; i < n; i++) {
        if (text[i] != '\n') *o++ = text[i];
        else if (i + 1 < n) *o++ = ',';
    }
    *o++ = ']';
    *o = 0;
    free(text);
    return out;
}

int store_append(const char *id, const char *message_json) {
    if (!id_ok(id) || strchr(message_json, '\n')) return -1;   // the writer escapes newlines: one line each
    char path[4096];
    path_of(path, sizeof(path), "sessions", id, "messages.jsonl");
    pthread_mutex_lock(&g_mu);
    size_t n = 0;
    char *text = os_read_file(path, &n);
    int index = 0;
    for (size_t i = 0; i < n; i++) index += text[i] == '\n';
    free(text);
    if (!os_append_file(path, message_json) || !os_append_file(path, "\n")) index = -1;
    pthread_mutex_unlock(&g_mu);
    return index;
}

/* ---------------- settings ---------------- */

void settings_get(settings *s) {
    char path[4096];
    path_of(path, sizeof(path), "settings.json", NULL, NULL);
    pthread_mutex_lock(&g_mu);
    jval *v = read_json(path);
    pthread_mutex_unlock(&g_mu);
    memset(s, 0, sizeof(*s));
    copy(s->mode, sizeof(s->mode), v, "mode", "auto");
    copy(s->effort, sizeof(s->effort), v, "effort", "medium");
    copy(s->tg_token, sizeof(s->tg_token), v, "telegram_token", "");
    copy(s->tg_api, sizeof(s->tg_api), v, "telegram_api", "https://api.telegram.org");
    copy(s->tg_session, sizeof(s->tg_session), v, "telegram_session", "");
    s->tg_owner = (long long)json_num(json_get(v, "telegram_owner"), 0);
    s->context = (int)json_num(json_get(v, "context"), 32768);
    if (!mode_valid(s->mode)) snprintf(s->mode, sizeof(s->mode), "auto");
    if (!effort_valid(s->effort)) snprintf(s->effort, sizeof(s->effort), "medium");
    json_free(v);
}

bool settings_put(const settings *s) {
    char path[4096];
    path_of(path, sizeof(path), "settings.json", NULL, NULL);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "mode", s->mode);
    jw_kstr(&w, "effort", s->effort);
    jw_kstr(&w, "telegram_token", s->tg_token);
    jw_kint(&w, "telegram_owner", s->tg_owner);
    jw_kstr(&w, "telegram_api", s->tg_api);
    jw_kstr(&w, "telegram_session", s->tg_session);
    jw_kint(&w, "context", s->context);
    jw_obj_end(&w);
    pthread_mutex_lock(&g_mu);
    bool ok = os_write_file(path, w.buf, w.len);
    pthread_mutex_unlock(&g_mu);
    jw_free(&w);
    return ok;
}

bool store_open(const char *dir, char *err, size_t errlen) {
    char *abs = os_abspath(dir, NULL);
    snprintf(g_root, sizeof(g_root), "%s", abs);
    free(abs);
    const char *sub[] = {"projects", "sessions", "asters"};
    for (int i = 0; i < 3; i++) {
        char p[4096];
        path_of(p, sizeof(p), sub[i], NULL, NULL);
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
