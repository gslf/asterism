// Projects, sessions, messages and settings as small JSON files (see store.h for the layout).
// One mutex guards every write and every read of a file that can be written meanwhile.
#define _GNU_SOURCE
#include "store.h"

#include <pthread.h>
#include <math.h>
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
    if (s->files_of[0]) jw_kstr(w, "files_of", s->files_of);
    if (s->copied) jw_kint(w, "copied", s->copied);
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
    copy(s->files_of, sizeof(s->files_of), v, "files_of", "");
    s->copied = (int)json_num(json_get(v, "copied"), 0);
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

// another session than `except` works in the files folder of `owner`
static bool files_used(const char *owner, const char *except) {
    session_info *all;
    const int n = store_sessions(NULL, &all);
    bool used = false;
    for (int i = 0; i < n && !used; i++) used = strcmp(all[i].id, except) && !strcmp(all[i].files_of, owner);
    free(all);
    return used;
}

// A session's folder goes, but its files folder stays while a branch works in it; the files folder of a session
// deleted earlier goes with the last branch that used it.
bool store_session_delete(const char *id) {
    session_info s;
    if (!id_ok(id) || !store_session_get(id, &s)) return false;
    const bool keep_files = files_used(id, id);
    const bool drop_origin = s.files_of[0] && id_ok(s.files_of) && !files_used(s.files_of, id);
    char dir[4096], origin[4096], gone[4200];
    path_of(dir, sizeof(dir), "sessions", id, NULL);
    path_of(origin, sizeof(origin), "sessions", s.files_of[0] ? s.files_of : id, NULL);
    snprintf(gone, sizeof(gone), "%s/session.json", origin);
    pthread_mutex_lock(&g_mu);
    bool ok = os_is_dir(dir);
    if (ok && keep_files) {
        int n;
        char **names = os_list(dir, &n);
        for (int i = 0; i < n; i++) {
            if (!strcmp(names[i], "files")) continue;
            char child[4400];
            snprintf(child, sizeof(child), "%s/%s", dir, names[i]);
            ok &= os_rmtree(child);
        }
        os_free_list(names, n);
    } else if (ok) ok = os_rmtree(dir);
    if (drop_origin && !os_exists(gone)) os_rmtree(origin);
    pthread_mutex_unlock(&g_mu);
    return ok;
}

char *store_files_dir(const char *id) {
    session_info s;
    char path[4096];
    path_of(path, sizeof(path), "sessions", store_session_get(id, &s) && s.files_of[0] ? s.files_of : id, "files");
    return strdup(path);
}

char *store_context_file(const char *id) {
    char path[4096];
    path_of(path, sizeof(path), "sessions", id, "context.txt");
    return strdup(path);
}

char *store_undo_dir(const char *id) {
    char path[4096];
    path_of(path, sizeof(path), "sessions", id, "undo");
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

bool store_truncate(const char *id, int n) {
    if (!id_ok(id) || n < 0) return false;
    char path[4096];
    path_of(path, sizeof(path), "sessions", id, "messages.jsonl");
    pthread_mutex_lock(&g_mu);
    size_t len = 0;
    char *text = os_read_file(path, &len);
    size_t cut = 0;
    for (int k = 0; text && cut < len && k < n; k++) {
        const char *nl = memchr(text + cut, '\n', len - cut);
        cut = nl ? (size_t)(nl - text) + 1 : len;
    }
    const bool ok = text && os_write_file(path, text, cut);
    pthread_mutex_unlock(&g_mu);
    free(text);
    return ok;
}

bool store_branch(const char *id, int n, session_info *out) {
    session_info s;
    if (!store_session_get(id, &s)) return false;
    *out = s;
    store_new_id('s', out->id);
    snprintf(out->title, sizeof(out->title), "%.140s (branch)", s.title);
    out->aster[0] = 0;
    if (!s.files_of[0]) snprintf(out->files_of, sizeof(out->files_of), "%s", s.id);
    out->copied = n;
    if (!store_session_put(out)) return false;
    char from[4096], to[4096];
    path_of(from, sizeof(from), "sessions", id, "messages.jsonl");
    path_of(to, sizeof(to), "sessions", out->id, "messages.jsonl");
    pthread_mutex_lock(&g_mu);
    size_t len = 0;
    char *text = os_read_file(from, &len);
    size_t cut = 0;
    for (int k = 0; text && cut < len && k < n; k++) {
        const char *nl = memchr(text + cut, '\n', len - cut);
        cut = nl ? (size_t)(nl - text) + 1 : len;
    }
    bool ok = os_write_file(to, text ? text : "", cut);
    free(text);
    // the same context: the prompt starts as the origin's did, so the engine resumes where they part
    path_of(from, sizeof(from), "sessions", id, "context.txt");
    path_of(to, sizeof(to), "sessions", out->id, "context.txt");
    if (os_exists(from)) ok &= os_copy(from, to);
    pthread_mutex_unlock(&g_mu);
    return ok;
}

/* ---------------- settings ---------------- */

bool sampling_update(settings *s, const jval *v) {
    double temp = json_num(json_get(v, "temperature"), json_get(v, "temperature") ? -1 : s->temperature);
    double minp = json_num(json_get(v, "min_p"), json_get(v, "min_p") ? -1 : s->min_p);
    double topp = json_num(json_get(v, "top_p"), json_get(v, "top_p") ? -1 : s->top_p);
    double topk = json_num(json_get(v, "top_k"), json_get(v, "top_k") ? -1 : s->top_k);
    if (!(temp >= 0 && temp <= 2 && minp >= 0 && minp <= 1 && topp > 0 && topp <= 1 &&
          topk >= 0 && topk <= 1024 && topk == (int)topk)) return false;
    s->temperature = temp;
    s->min_p = minp;
    s->top_p = topp;
    s->top_k = (int)topk;
    return true;
}

// The generic OpenAI endpoint accepts only the standard fields. The
// managed Ollama model also carries min_p and top_k in its Modelfile.
void sampling_fields(jw *w, const settings *s, const jval *overrides, const char *engine) {
    if (!json_get(overrides, "temperature")) jw_knum(w, "temperature", s->temperature);
    if (!json_get(overrides, "top_p")) jw_knum(w, "top_p", s->top_p);
    if (engine && (!strcmp(engine, "external") || !strcmp(engine, "ollama"))) return;
    if (!json_get(overrides, "min_p")) jw_knum(w, "min_p", s->min_p);
    if (!json_get(overrides, "top_k")) jw_kint(w, "top_k", !s->top_k && engine && !strcmp(engine, "vllm") ? -1 : s->top_k);
}

void settings_get(settings *s) { settings_read(g_root, s); }

void settings_read(const char *dir, settings *s) {
    char path[4096];
    char *def = dir ? NULL : os_data_dir();
    snprintf(path, sizeof(path), "%s/settings.json", dir ? dir : def);
    free(def);
    pthread_mutex_lock(&g_mu);
    jval *v = read_json(path);
    pthread_mutex_unlock(&g_mu);
    memset(s, 0, sizeof(*s));
    copy(s->mode, sizeof(s->mode), v, "mode", "auto");
    copy(s->effort, sizeof(s->effort), v, "effort", "medium");
    copy(s->inference_engine, sizeof(s->inference_engine), v, "inference_engine", "");
    copy(s->model_id, sizeof(s->model_id), v, "model_id", "");
    copy(s->tg_token, sizeof(s->tg_token), v, "telegram_token", "");
    copy(s->tg_api, sizeof(s->tg_api), v, "telegram_api", "https://api.telegram.org");
    copy(s->tg_session, sizeof(s->tg_session), v, "telegram_session", "");
    s->tg_owner = (long long)json_num(json_get(v, "telegram_owner"), 0);
    s->temperature = 0.5;
    s->top_p = 0.95;
    s->top_k = 20;
    sampling_update(s, v);
    s->context = (int)json_num(json_get(v, "context"), 32768);
    s->sandbox_net = json_bool(json_get(v, "sandbox_net"), false);
    copy(s->search_url, sizeof(s->search_url), v, "search_url", "");
    copy(s->whisper, sizeof(s->whisper), v, "whisper", "");
    copy(s->whisper_model, sizeof(s->whisper_model), v, "whisper_model", "");
    copy(s->remote_key, sizeof(s->remote_key), v, "remote_key", "");
    if (!mode_valid(s->mode)) snprintf(s->mode, sizeof(s->mode), "auto");
    if (!effort_valid(s->effort)) snprintf(s->effort, sizeof(s->effort), "medium");
    json_free(v);
}

// Merge just the selection on activation. Concurrent settings edits (including
// Telegram pairing) must neither be lost nor overwrite a successful switch.
static bool write_settings(const settings *s, const char *engine, const char *model) {
    char path[4096];
    path_of(path, sizeof(path), "settings.json", NULL, NULL);
    pthread_mutex_lock(&g_mu);
    jval *old = read_json(path);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "inference_engine", engine ? engine : json_str(json_get(old, "inference_engine"), ""));
    jw_kstr(&w, "model_id", model ? model : json_str(json_get(old, "model_id"), ""));
    if (!s) {
        for (const jval *k = old ? old->child : NULL; k; k = k->next) {
            if (!strcmp(k->key, "inference_engine") || !strcmp(k->key, "model_id")) continue;
            jw_key(&w, k->key);
            jw_val(&w, k);
        }
    } else {
        jw_kstr(&w, "mode", s->mode);
        jw_kstr(&w, "effort", s->effort);
        jw_kstr(&w, "telegram_token", s->tg_token);
        jw_kint(&w, "telegram_owner", s->tg_owner);
        jw_kstr(&w, "telegram_api", s->tg_api);
        jw_kstr(&w, "telegram_session", s->tg_session);
        sampling_fields(&w, s, NULL, NULL);
        jw_kint(&w, "context", s->context);
        jw_kbool(&w, "sandbox_net", s->sandbox_net);
        jw_kstr(&w, "search_url", s->search_url);
        jw_kstr(&w, "whisper", s->whisper);
        jw_kstr(&w, "whisper_model", s->whisper_model);
        jw_kstr(&w, "remote_key", s->remote_key);
    }
    json_free(old);
    jw_obj_end(&w);
    bool ok = os_write_file(path, w.buf, w.len);
    pthread_mutex_unlock(&g_mu);
    jw_free(&w);
    return ok;
}

bool settings_put(const settings *s) { return write_settings(s, NULL, NULL); }
bool settings_select(const char *engine, const char *model) { return write_settings(NULL, engine, model); }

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
