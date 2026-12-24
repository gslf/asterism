// Manage active turns, engine selection and shutdown.
#define _GNU_SOURCE
#include "run/internal.h"

run_manager runner = {
    .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER,
    .engine = "external", .model = "asterism", .vision = -1,
};

void turn_put(buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        while (b->n + n + 1 > b->cap) b->cap = b->cap ? b->cap * 2 : 1024;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

run_usage run_last_usage(void) {
    pthread_mutex_lock(&runner.mu);
    run_usage copy = runner.totals;
    pthread_mutex_unlock(&runner.mu);
    return copy;
}
const char *run_engine(void) { return runner.engine; }
const char *run_model_id(void) { return runner.model; }
int turn_limit_env(const char *name, int fallback) {
    const char *s = getenv(name);
    if (!s || !*s) return fallback;
    char *end;
    long n = strtol(s, &end, 10);
    return !*end && n > 0 && n <= 1000000 ? (int)n : fallback;
}

void run_init(const char *model_url, const char *api_key, bool local, const char *engine, const char *model) {
    pthread_mutex_lock(&runner.mu);
    runner.vision = -1;
    runner.local = local;
    runner.totals = (run_usage){0};
    activity_reset();
    runner.engine = engine;
    runner.model = model;
    snprintf(runner.url, sizeof(runner.url), "%s", model_url);
    while (*runner.url && runner.url[strlen(runner.url) - 1] == '/') runner.url[strlen(runner.url) - 1] = 0;
    snprintf(runner.key, sizeof(runner.key), "%s", api_key ? api_key : "");
    runner.activity = os_time();   // idle time counts from the start
    pthread_mutex_unlock(&runner.mu);
}

const char *run_model_url(void) { return runner.url; }
const char *run_model_key(void) { return runner.key; }

bool run_ready(void) {
    pthread_mutex_lock(&runner.mu);
    bool ready = *runner.url && !runner.switching;
    pthread_mutex_unlock(&runner.mu);
    return ready;
}

bool run_vision(void) {
    if (!strcmp(runner.engine, "vllm") || !strcmp(runner.engine, "ollama")) return false;
    if (runner.vision >= 0) return runner.vision;
    char url[1100], auth[300] = "";
    snprintf(url, sizeof(url), "%s/models", runner.url);
    if (*runner.key) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", runner.key);
    hc_result res;
    char *body = hc_fetch("GET", url, *auth ? auth : NULL, NULL, &res);
    char err[64];
    jval *v = body && res.status == 200 ? json_parse(body, strlen(body), err, sizeof(err)) : NULL;
    if (v) runner.vision = json_bool(json_get(json_at(json_get(v, "data"), 0), "vision"), false);
    json_free(v);
    free(body);
    return runner.vision > 0;
}

run *turn_find(const char *sid) {
    for (run *r = runner.runs; r; r = r->next) if (!strcmp(r->sid, sid)) return r;
    return NULL;
}

bool run_pause(void) {
    pthread_mutex_lock(&runner.mu);
    bool ok = !runner.down && !runner.runs && !runner.drafting && !runner.switching;
    if (ok) runner.switching = true;
    pthread_mutex_unlock(&runner.mu);
    return ok;
}

void run_resume(void) {
    pthread_mutex_lock(&runner.mu);
    runner.switching = false;
    pthread_mutex_unlock(&runner.mu);
}

bool run_any(void) {
    pthread_mutex_lock(&runner.mu);
    const bool any = runner.runs || runner.drafting;
    pthread_mutex_unlock(&runner.mu);
    return any;
}

double run_last_activity(void) {
    pthread_mutex_lock(&runner.mu);
    const double t = runner.activity;
    pthread_mutex_unlock(&runner.mu);
    return t;
}

bool run_busy(const char *sid) {
    pthread_mutex_lock(&runner.mu);
    bool b = turn_find(sid) != NULL;
    pthread_mutex_unlock(&runner.mu);
    return b;
}

bool run_delete_session(const char *sid) {
    if (run_busy(sid) || !jobs_forget(sid)) return false;
    pthread_mutex_lock(&runner.mu);   // exclude new turns and undo while removing the session
    bool ok = !turn_find(sid) && store_session_delete(sid);
    if (ok) ev_forget(sid);
    pthread_mutex_unlock(&runner.mu);
    return ok;
}

bool run_stop(const char *sid) {
    pthread_mutex_lock(&runner.mu);
    run *r = turn_find(sid);
    if (r) r->cancel = r->interrupt = 1;
    pthread_cond_broadcast(&runner.cv);
    pthread_mutex_unlock(&runner.mu);
    return r != NULL;
}

bool run_answer(const char *sid, const char *id, const char *text) {
    pthread_mutex_lock(&runner.mu);
    run *r = turn_find(sid);
    const bool ok = r && r->question[0] && !strcmp(r->question, id) && !r->reply && text && *text;
    if (ok) r->reply = strdup(text);
    pthread_cond_broadcast(&runner.cv);
    pthread_mutex_unlock(&runner.mu);
    return ok;
}

char *run_question_option(const char *sid, const char *id, int n) {
    pthread_mutex_lock(&runner.mu);
    run *r = turn_find(sid);
    char *out = NULL;
    if (r && r->question[0] && !strcmp(r->question, id)) {
        char err[64];
        jval *o = json_parse(r->question_options, strlen(r->question_options), err, sizeof(err));
        const char *t = json_str(json_at(o, (size_t)(n < 0 ? 0 : n)), NULL);
        if (t && n >= 0) out = strdup(t);
        json_free(o);
    }
    pthread_mutex_unlock(&runner.mu);
    return out;
}

bool run_approve(const char *sid, const char *id, bool allow, bool always) {
    pthread_mutex_lock(&runner.mu);
    run *r = turn_find(sid);
    bool ok = r && r->approval[0] && !strcmp(r->approval, id) && r->answer < 0;
    if (ok) r->answer = allow ? (always ? 2 : 1) : 0;
    pthread_cond_broadcast(&runner.cv);
    pthread_mutex_unlock(&runner.mu);
    return ok;
}

void run_shutdown(void) {
    pthread_mutex_lock(&runner.mu);
    runner.down = true;
    runner.cancel_draft = 1;
    for (run *r = runner.runs; r; r = r->next) r->cancel = r->interrupt = 1;
    pthread_cond_broadcast(&runner.cv);
    for (int i = 0; (runner.runs || runner.drafting) && i < 20; i++) {   // up to 10 s for commands to be killed and replies saved
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_nsec += 500000000L;
        if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&runner.cv, &runner.mu, &dl);
    }
    pthread_mutex_unlock(&runner.mu);
}
