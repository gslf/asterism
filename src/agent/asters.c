// Asters on disk (asters/<id>.json) and the scheduler thread that starts their runs.
#define _GNU_SOURCE
#include "asters.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "events.h"
#include "os.h"
#include "run.h"
#include "schedule.h"
#include "store.h"
#include "telegram.h"

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // aster files
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;     // wakes the scheduler after a change
static pthread_t g_thread;
static volatile int g_stop;
static bool g_started;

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
    pthread_mutex_lock(&g_mu);
    bool ok = load(path, a);
    pthread_mutex_unlock(&g_mu);
    return ok;
}

int asters_list(aster **out) {
    char dir[4096];
    snprintf(dir, sizeof(dir), "%s/asters", store_root());
    pthread_mutex_lock(&g_mu);
    int n, k = 0;
    char **names = os_list(dir, &n);
    *out = calloc((size_t)n + 1, sizeof(aster));
    for (int i = 0; i < n; i++) {
        char path[4200];
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (strstr(names[i], ".json") && load(path, &(*out)[k])) k++;
    }
    pthread_mutex_unlock(&g_mu);
    os_free_list(names, n);
    return k;
}

bool aster_set(const char *id, const jval *v, char out_id[32], char *err, size_t errlen) {
    aster a;
    const bool create = !id || !*id;
    char path[4096];
    pthread_mutex_lock(&g_mu);   // held from load to save, so a run finishing meanwhile cannot undo the edit
    if (create) {
        memset(&a, 0, sizeof(a));
        store_new_id('a', a.id);
        snprintf(a.project, sizeof(a.project), CHAT_PROJECT);
        snprintf(a.when, sizeof(a.when), "always");
        snprintf(a.mode, sizeof(a.mode), "auto");
        a.enabled = true;
        a.created = os_time();
    } else if (file_of(id, path, sizeof(path)), !id_ok(id) || !load(path, &a)) {
        pthread_mutex_unlock(&g_mu);
        snprintf(err, errlen, "there is no aster %s", id);
        return false;
    }
    char old_schedule[96];
    snprintf(old_schedule, sizeof(old_schedule), "%s", a.schedule);
    const bool was_enabled = a.enabled;
    fields(&a, v);
    schedule s;
    project p;
    bool ok = false;
    if (!a.name[0]) snprintf(err, errlen, "an aster needs a name");
    else if (!a.prompt || !a.prompt[0]) snprintf(err, errlen, "an aster needs a prompt: what to do on each run");
    else if (!sched_parse(a.schedule, &s, err, errlen)) {}
    else if (!store_project_get(a.project, &p)) snprintf(err, errlen, "there is no project %s", a.project);
    else if (!when_valid(a.when)) snprintf(err, errlen, "when must be always, fails, succeeds or changes");
    else if (strcmp(a.when, "always") && !a.check[0]) snprintf(err, errlen, "when=%s needs a check command", a.when);
    else if (!mode_valid(a.mode)) snprintf(err, errlen, "mode must be manual, auto or full");
    else ok = true;
    if (ok) {
        // a new schedule, or an aster turned back on, counts from now (a run time that passed meanwhile is skipped)
        if (create || strcmp(old_schedule, a.schedule) || !a.next_run || (a.enabled && !was_enabled))
            a.next_run = sched_next(&s, os_time());
        ok = save(&a);
        pthread_cond_broadcast(&g_cv);
        if (!ok) snprintf(err, errlen, "cannot save the aster");
        else if (out_id) snprintf(out_id, 32, "%s", a.id);
    }
    pthread_mutex_unlock(&g_mu);
    if (ok) ev_changed("asters");
    aster_clear(&a);
    return ok;
}

// Load, change and save one aster under the lock, so a concurrent edit is not lost.
static void update(const char *id, void (*change)(aster *cur, const aster *from), const aster *from) {
    char path[4096];
    file_of(id, path, sizeof(path));
    aster cur;
    pthread_mutex_lock(&g_mu);
    if (load(path, &cur)) {
        change(&cur, from);
        save(&cur);
        aster_clear(&cur);
    }
    pthread_mutex_unlock(&g_mu);
}

static void set_next(aster *cur, const aster *from) { cur->next_run = from->next_run; }

static void set_done(aster *cur, const aster *from) {
    cur->last_run = os_time();
    cur->enabled = false;
    snprintf(cur->last_note, sizeof(cur->last_note), "%s", from->last_note);
}

static void set_outcome(aster *cur, const aster *from) {
    cur->last_run = os_time();
    cur->check_hash = from->check_hash;
    snprintf(cur->last_note, sizeof(cur->last_note), "%s", from->last_note);
    snprintf(cur->last_session, sizeof(cur->last_session), "%s", from->last_session);
}

bool aster_delete(const char *id) {
    if (!id_ok(id)) return false;
    char path[4096];
    file_of(id, path, sizeof(path));
    pthread_mutex_lock(&g_mu);
    bool ok = remove(path) == 0;
    pthread_mutex_unlock(&g_mu);
    if (ok) ev_changed("asters");
    return ok;
}

void asters_delete_project(const char *project_id) {
    aster *all;
    int n = asters_list(&all);
    for (int i = 0; i < n; i++) if (!strcmp(all[i].project, project_id)) aster_delete(all[i].id);
    asters_free(all, n);
}

/* ---------------- runs ---------------- */

static unsigned long long hash(const char *s) {
    unsigned long long h = 1469598103934665603ull;   // FNV-1a
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ull;
    return h;
}

// keep the last ASTER_KEEP sessions of an aster
static void prune(const aster *a) {
    session_info *ss;
    int n = store_sessions(a->project, &ss), kept = 0;
    for (int i = 0; i < n; i++)   // newest first
        if (!strcmp(ss[i].aster, a->id) && ++kept > ASTER_KEEP && !run_busy(ss[i].id)) store_session_delete(ss[i].id);
    free(ss);
}

// a shell command in the aster's project folder
static void run_check(const aster *a, const char *cmd, os_result *r) {
    project p;
    const char *cwd = store_project_get(a->project, &p) && p.folder[0] ? p.folder : os_home();
    char *argv[] = {os_exists("/bin/bash") ? "/bin/bash" : "/bin/sh", "-c", (char *)cmd, NULL};
    os_run(argv, cwd, NULL, 0, 120, 1 << 20, NULL, r);
}

// The until command succeeded: the aster is done. It turns off, and the user is told.
static bool until_done(aster *a, const char *when_text) {
    if (!a->until[0]) return false;
    os_result r;
    run_check(a, a->until, &r);
    const bool done = r.status == 0 && !r.timed_out;
    os_result_free(&r);
    if (!done) return false;
    snprintf(a->last_note, sizeof(a->last_note), "%s: done, its until command succeeded", when_text);
    update(a->id, set_done, a);
    char text[400];
    snprintf(text, sizeof(text), "%.120s is done: %.200s succeeded", a->name, a->until);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "notify");
    jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    ev_emit(NULL, w.buf);
    jw_free(&w);
    tg_notify(text);
    ev_changed("asters");
    return true;
}

static void *fire(void *arg) {
    char *id = arg;
    aster a;
    if (!aster_get(id, &a)) { free(id); return NULL; }
    free(id);
    char note[256] = "", when_text[24];
    struct tm tm;
    os_localtime(os_time(), &tm);
    strftime(when_text, sizeof(when_text), "%Y-%m-%d %H:%M", &tm);
    bool wake = true;
    char *check_text = NULL;
    if (a.last_session[0] && run_busy(a.last_session)) {
        snprintf(note, sizeof(note), "skipped at %s: the previous run is still busy", when_text);
        wake = false;
    } else if (until_done(&a, when_text)) {
        aster_clear(&a);
        return NULL;
    } else if (a.check[0]) {
        os_result r;
        run_check(&a, a.check, &r);
        const unsigned long long h = hash(r.out);
        const bool first = !a.check_hash;
        if (!strcmp(a.when, "fails")) wake = r.status != 0;
        else if (!strcmp(a.when, "succeeds")) wake = r.status == 0;
        else if (!strcmp(a.when, "changes")) wake = !first && h != a.check_hash;
        a.check_hash = h;
        size_t n = r.out_len > 4000 ? 4000 : r.out_len;
        check_text = malloc(n + 256);
        snprintf(check_text, n + 256, "The check `%s` %s %d. Its output:\n```\n%.*s%s\n```", a.check,
                 r.timed_out ? "timed out; exit" : "ended with exit code", r.status, (int)n, r.out,
                 r.out_len > n ? "\n[cut]" : "");
        if (!wake && !strcmp(a.when, "changes") && first)
            snprintf(note, sizeof(note), "%s: first check, its output is recorded", when_text);
        else if (!wake) snprintf(note, sizeof(note), "%s: check exit %d, not woken (%s)", when_text, r.status, a.when);
        os_result_free(&r);
    }
    if (wake) {
        session_info s;
        char title[160];
        snprintf(title, sizeof(title), "⁂ %.100s · %s", a.name, when_text);
        if (store_session_new(a.project, title, &s)) {
            snprintf(s.aster, sizeof(s.aster), "%s", a.id);
            snprintf(s.mode, sizeof(s.mode), "%s", a.mode);
            store_session_put(&s);
            size_t n = strlen(a.prompt) + (check_text ? strlen(check_text) : 0) + 512;
            char *msg = malloc(n);
            snprintf(msg, n, "%s\n\n(This is a scheduled run of the aster \"%s\", %s, at %s. Nobody may be watching: "
                             "use the notify tool to tell the user what they should know.)%s%s",
                     a.prompt, a.name, a.schedule, when_text, check_text ? "\n\n" : "", check_text ? check_text : "");
            char err[256];
            if (run_send(s.id, msg, NULL, 0, NULL, err, sizeof(err))) {
                snprintf(note, sizeof(note), "%s: started a run", when_text);
                snprintf(a.last_session, sizeof(a.last_session), "%s", s.id);
            } else snprintf(note, sizeof(note), "%s: could not start: %.180s", when_text, err);
            free(msg);
            ev_changed("sessions");
        } else snprintf(note, sizeof(note), "%s: could not create a session", when_text);
    }
    free(check_text);
    snprintf(a.last_note, sizeof(a.last_note), "%s", note);
    update(a.id, set_outcome, &a);
    ev_changed("asters");
    prune(&a);
    aster_clear(&a);
    return NULL;
}

static void start_fire(const char *id) {
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    char *arg = strdup(id);
    if (pthread_create(&t, &at, fire, arg) != 0) free(arg);
    pthread_attr_destroy(&at);
}

bool aster_run_now(const char *id, char *err, size_t errlen) {
    aster a;
    if (!aster_get(id, &a)) { snprintf(err, errlen, "there is no aster %s", id); return false; }
    aster_clear(&a);
    start_fire(id);
    return true;
}

static void *scheduler(void *arg) {
    (void)arg;
    while (!g_stop) {
        aster *all;
        int n = asters_list(&all);
        const double now = os_time();
        double wake = now + 30;
        for (int i = 0; i < n; i++) {
            aster *a = &all[i];
            schedule s;
            char err[256];
            if (!a->enabled || !sched_parse(a->schedule, &s, err, sizeof(err))) continue;
            if (a->next_run <= now) {
                // the next run counts from now: a laptop that slept through runs does not make up for them
                a->next_run = sched_next(&s, now);
                update(a->id, set_next, a);
                start_fire(a->id);
            }
            if (a->next_run < wake) wake = a->next_run;
        }
        asters_free(all, n);
        pthread_mutex_lock(&g_mu);
        struct timespec dl = {(time_t)wake + 1, 0};
        if (!g_stop) pthread_cond_timedwait(&g_cv, &g_mu, &dl);
        pthread_mutex_unlock(&g_mu);
    }
    return NULL;
}

void asters_start(void) {
    g_stop = 0;
    g_started = pthread_create(&g_thread, NULL, scheduler, NULL) == 0;
}

void asters_stop(void) {
    if (!g_started) return;
    pthread_mutex_lock(&g_mu);
    g_stop = 1;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    pthread_join(g_thread, NULL);
    g_started = false;
}
