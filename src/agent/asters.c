// Read, update and remove scheduled task records under the file lock.
#define _GNU_SOURCE
#include "asters/internal.h"

pthread_mutex_t asters_mu = PTHREAD_MUTEX_INITIALIZER;   // aster files
pthread_cond_t asters_changed = PTHREAD_COND_INITIALIZER;     // wakes the scheduler after a change
static bool when_valid(const char *w) {
    return !strcmp(w, "always") || !strcmp(w, "fails") || !strcmp(w, "succeeds") || !strcmp(w, "changes");
}

static void file_of(const char *id, char *out, size_t n) { snprintf(out, n, "%s/asters/%s.json", store_root(), id); }

static bool id_ok(const char *id) {
    if (!*id || strlen(id) >= 32) return false;
    for (const char *p = id; *p; p++) if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9'))) return false;
    return true;
}

void aster_json(jw *w, const aster *a) {
    jw_obj(w);
    jw_kstr(w, "id", a->id);
    jw_kstr(w, "name", a->name);
    jw_kstr(w, "project", a->project);
    jw_kstr(w, "schedule", a->schedule);
    jw_kstr(w, "check", a->check);
    jw_kstr(w, "when", a->when);
    jw_kstr(w, "until", a->until);
    jw_kstr(w, "mode", a->mode);
    jw_kstr(w, "prompt", a->prompt ? a->prompt : "");
    jw_kbool(w, "enabled", a->enabled);
    jw_kint(w, "created", (int64_t)(a->created));
    jw_kint(w, "last_run", (int64_t)(a->last_run));
    jw_kint(w, "next_run", (int64_t)(a->next_run));
    jw_kstr(w, "last_note", a->last_note);
    jw_kstr(w, "last_session", a->last_session);
    char h[24];
    snprintf(h, sizeof(h), "%llx", a->check_hash);
    jw_kstr(w, "check_hash", h);
    jw_obj_end(w);
}

static void fields(aster *a, const jval *v) {
#define S(f) do { const jval *x = json_get(v, #f); if (x && x->type == JSTR) snprintf(a->f, sizeof(a->f), "%s", x->str); } while (0)
    S(name); S(project); S(schedule); S(check); S(when); S(until); S(mode); S(last_note); S(last_session);
#undef S
    const jval *p = json_get(v, "prompt");
    if (p && p->type == JSTR) { free(a->prompt); a->prompt = strdup(p->str); }
    const jval *e = json_get(v, "enabled");
    if (e && e->type == JBOOL) a->enabled = e->b;
}

static bool load(const char *path, aster *a) {
    char *t = os_read_file(path, NULL);
    if (!t) return false;
    char err[64];
    jval *v = json_parse(t, strlen(t), err, sizeof(err));
    free(t);
    if (!v) return false;
    memset(a, 0, sizeof(*a));
    snprintf(a->id, sizeof(a->id), "%s", json_str(json_get(v, "id"), ""));
    fields(a, v);
    a->created = json_num(json_get(v, "created"), 0);
    a->last_run = json_num(json_get(v, "last_run"), 0);
    a->next_run = json_num(json_get(v, "next_run"), 0);
    a->check_hash = strtoull(json_str(json_get(v, "check_hash"), "0"), NULL, 16);
    if (!a->prompt) a->prompt = strdup("");
    json_free(v);
    return id_ok(a->id);
}

static bool save(const aster *a) {
    char path[4096];
    file_of(a->id, path, sizeof(path));
    jw w;
    jw_init(&w);
    aster_json(&w, a);
    bool ok = os_write_file(path, w.buf, w.len);
    jw_free(&w);
    return ok;
}

void aster_clear(aster *a) {
    free(a->prompt);
    a->prompt = NULL;
}

void asters_free(aster *a, int n) {
    for (int i = 0; i < n; i++) aster_clear(&a[i]);
    free(a);
}

bool aster_get(const char *id, aster *a) {
    if (!id_ok(id)) return false;
    char path[4096];
    file_of(id, path, sizeof(path));
    pthread_mutex_lock(&asters_mu);
    bool ok = load(path, a);
    pthread_mutex_unlock(&asters_mu);
    return ok;
}

int asters_list(aster **out) {
    char dir[4096];
    snprintf(dir, sizeof(dir), "%s/asters", store_root());
    pthread_mutex_lock(&asters_mu);
    int n, k = 0;
    char **names = os_list(dir, &n);
    *out = calloc((size_t)n + 1, sizeof(aster));
    for (int i = 0; i < n; i++) {
        char path[4200];
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (strstr(names[i], ".json") && load(path, &(*out)[k])) k++;
    }
    pthread_mutex_unlock(&asters_mu);
    os_free_list(names, n);
    return k;
}

bool aster_set(const char *id, const jval *v, char out_id[32], char *err, size_t errlen) {
    aster a;
    const bool create = !id || !*id;
    char path[4096];
    pthread_mutex_lock(&asters_mu);   // held from load to save, so a run finishing meanwhile cannot undo the edit
    if (create) {
        memset(&a, 0, sizeof(a));
        store_new_id('a', a.id);
        snprintf(a.project, sizeof(a.project), CHAT_PROJECT);
        snprintf(a.when, sizeof(a.when), "always");
        snprintf(a.mode, sizeof(a.mode), "auto");
        a.enabled = true;
        a.created = os_time();
    } else if (file_of(id, path, sizeof(path)), !id_ok(id) || !load(path, &a)) {
        pthread_mutex_unlock(&asters_mu);
        snprintf(err, errlen, "there is no aster %s", id);
        return false;
    }
    char old_schedule[96];
    snprintf(old_schedule, sizeof(old_schedule), "%s", a.schedule);
    const bool was_enabled = a.enabled;
    fields(&a, v);
    schedule s;
    bool ok = false;
    if (!a.name[0]) snprintf(err, errlen, "an aster needs a name");
    else if (!a.prompt || !a.prompt[0]) snprintf(err, errlen, "an aster needs a prompt: what to do on each run");
    else if (!sched_parse(a.schedule, &s, err, errlen)) {}
    else if (!store_project_accepts_new(a.project)) snprintf(err, errlen, "there is no project %s", a.project);
    else if (!when_valid(a.when)) snprintf(err, errlen, "when must be always, fails, succeeds or changes");
    else if (strcmp(a.when, "always") && !a.check[0]) snprintf(err, errlen, "when=%s needs a check command", a.when);
    else if (!mode_valid(a.mode)) snprintf(err, errlen, "mode must be manual, auto or full");
    else ok = true;
    if (ok) {
        // a new schedule, or an aster turned back on, counts from now (a run time that passed meanwhile is skipped)
        if (create || strcmp(old_schedule, a.schedule) || !a.next_run || (a.enabled && !was_enabled))
            a.next_run = sched_next(&s, os_time());
        ok = save(&a);
        pthread_cond_broadcast(&asters_changed);
        if (!ok) snprintf(err, errlen, "cannot save the aster");
        else if (out_id) snprintf(out_id, 32, "%s", a.id);
    }
    pthread_mutex_unlock(&asters_mu);
    if (ok) ev_changed("asters");
    aster_clear(&a);
    return ok;
}

// Load, change and save one aster under the lock, so a concurrent edit is not lost.
void schedule_update(const char *id, void (*change)(aster *cur, const aster *from), const aster *from) {
    char path[4096];
    file_of(id, path, sizeof(path));
    aster cur;
    pthread_mutex_lock(&asters_mu);
    if (load(path, &cur)) {
        change(&cur, from);
        save(&cur);
        aster_clear(&cur);
    }
    pthread_mutex_unlock(&asters_mu);
}

bool aster_delete(const char *id) {
    if (!id_ok(id)) return false;
    char path[4096];
    file_of(id, path, sizeof(path));
    pthread_mutex_lock(&asters_mu);
    bool ok = remove(path) == 0;
    pthread_mutex_unlock(&asters_mu);
    if (ok) ev_changed("asters");
    return ok;
}

bool asters_delete_project(const char *project_id) {
    // Read and delete under one lock so an edit cannot move an aster between projects.
    char dir[4096];
    snprintf(dir, sizeof(dir), "%s/asters", store_root());
    pthread_mutex_lock(&asters_mu);
    int n;
    char **names;
    bool ok = os_list_checked(dir, &names, &n), changed = false;
    for (int i = 0; ok && i < n; ++i) {
        const char *ext = strrchr(names[i], '.');
        if (!ext || strcmp(ext, ".json")) continue;
        char path[4400];
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        aster a;
        if (!load(path, &a)) { ok = false; break; }
        if (!strcmp(a.project, project_id)) {
            ok = remove(path) == 0;
            changed |= ok;
        }
        aster_clear(&a);
    }
    os_free_list(names, n);
    pthread_mutex_unlock(&asters_mu);
    if (changed) ev_changed("asters");
    return ok;
}
