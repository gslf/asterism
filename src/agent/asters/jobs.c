// Run a scheduled task, observe its result and prune old sessions.
#define _GNU_SOURCE
#include "internal.h"

void schedule_set_next(aster *cur, const aster *from) { cur->next_run = from->next_run; }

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
        if (!strcmp(ss[i].aster, a->id) && ++kept > ASTER_KEEP) run_delete_session(ss[i].id);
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
    schedule_update(a->id, set_done, a);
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
    schedule_update(a.id, set_outcome, &a);
    ev_changed("asters");
    prune(&a);
    aster_clear(&a);
    return NULL;
}

void schedule_start_fire(const char *id) {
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
    schedule_start_fire(id);
    return true;
}
