// The UI's state: loading it from the server, the event stream that keeps it current, timers and toasts.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "js.h"
#include "net.h"
#include "text/fmt.h"

ui_state S = {.append_from = -1, .diff_turn = -1, .reveal = -1, .edit_at = -1};

double now_s(void) { return js_now() / 1000; }

void js_op(const char *op, const char *arg) { js_do(op, (int)strlen(op), arg, (int)strlen(arg)); }

void save_pref(const char *key, const char *value) {
    buf b = {0};
    buf_f(&b, "%s=%s", key, value);
    js_op("save", buf_str(&b));
    buf_free(&b);
}

/* ---------------- small helpers ---------------- */

bool idset_has(const idset *s, const char *id) {
    for (int i = 0; i < s->n; i++) if (!strcmp(s->id[i], id)) return true;
    return false;
}

void idset_put(idset *s, const char *id, bool on) {
    for (int i = 0; i < s->n; i++)
        if (!strcmp(s->id[i], id)) {
            if (!on) s->id[i][0] = 0, memmove(s->id[i], s->id[i + 1], sizeof(s->id[0]) * (size_t)(--s->n - i));
            return;
        }
    if (on && s->n < MAX_IDS) snprintf(s->id[s->n++], sizeof(s->id[0]), "%s", id);
}

jval *jtake(jval *obj, const char *key) {
    for (jval **p = obj ? &obj->child : NULL; p && *p; p = &(*p)->next)
        if ((*p)->key && !strcmp((*p)->key, key)) {
            jval *v = *p;
            *p = v->next;
            v->next = NULL;
            obj->len--;
            return v;
        }
    return NULL;
}

void jpush(jval *arr, jval *v) {
    jval **p = &arr->child;
    while (*p) p = &(*p)->next;
    *p = v;
    v->next = NULL;
    arr->len++;
}

static const jval *find_id(const jval *arr, const char *id) {
    for (const jval *x = arr ? arr->child : NULL; x; x = x->next)
        if (!strcmp(json_str(json_get(x, "id"), ""), id)) return x;
    return NULL;
}

const jval *project_get(const char *id) { return find_id(json_get(S.st, "projects"), id); }
const jval *session_get(const char *id) { return find_id(S.sessions, id); }

const char *setting(const char *key) { return json_str(json_get(json_get(S.st, "settings"), key), ""); }

void toast_add(const char *text, const char *session, bool error) {
    if (S.ntoasts == MAX_TOASTS) memmove(S.toasts, S.toasts + 1, sizeof(toast) * --S.ntoasts);
    toast *t = &S.toasts[S.ntoasts++];
    t->id = ++S.toast_ids;
    snprintf(t->text, sizeof(t->text), "%s", text);
    snprintf(t->session, sizeof(t->session), "%s", session ? session : "");
    t->error = error;
    t->until = now_s() + (error ? 12 : 8);
    S.dirty |= R_TOASTS;
}

static void poll_diag(void);

bool has_monitor(void) {
    return json_bool(json_get(S.st, "diagnostics"), json_bool(json_get(S.st, "engine"), false));
}

void go_view(view_id v) {
    S.view = v;
    js_op("chat", v == V_CHAT ? "1" : "0");
    // Switching pages keeps the current draft DOM. Only a different session resets it.
    S.dirty |= R_SIDE | R_HEAD | R_VIEW;
    if (v == V_CHAT) S.dirty |= R_CONTROLS | R_ATTACH;
    js_op("top", "");
    if (v == V_API) {
        json_free(S.api);
        S.api = NULL;
        S.api_down = false;
        api_poll();
    }
    if (v == V_ASTERS) load_asters();
    if (v == V_MONITOR) poll_diag();
}

/* ---------------- loading ---------------- */

static void reopen_chat(void) {
    char *last = js_load("last", 4);
    if (last && *last && session_get(last)) open_session(last);
    else open_draft("chat");
    free(last);
}

static void poll_readiness(void);

// arg 1: a fresh start (first load, a lost stream, a reset): the busy list is current only then, and the stream
// opens once the server's position is known.
static void on_state(int status, jval **body, intptr_t fresh) {
    if (status != 200 || !*body) {
        if (fresh) {   // the server is away: try again a bit later
            S.offline = true;
            S.dirty |= R_CARD;
            js_timer(T_STREAM, 2000);
        } else toast_add(net_error(status, *body), NULL, true);
        return;
    }
    if (S.st) {
        const char *names[] = {"inference_engine", "model_id", "model_url"};
        for (int i = 0; i < 3; i++) {
            if (!strcmp(json_str(json_get(S.st, names[i]), ""), json_str(json_get(*body, names[i]), ""))) continue;
            explore_reset();
            json_free(S.diag);
            S.diag = NULL;
            S.diag_down = S.polling_diag = false;
            S.nh = 0;
            S.diag_epoch++;
            if (S.view == V_MONITOR) S.dirty |= R_VIEW;
            break;
        }
        const char *params[] = {"settings.temperature", "settings.min_p", "settings.top_p", "settings.top_k"};
        for (int i = 0; i < 4; i++)
            if (json_num(json_path(S.st, params[i]), -1) != json_num(json_path(*body, params[i]), -1)) explore_reset();
    }
    json_free(S.st);
    json_free(S.downloads);
    S.downloads = NULL;
    json_free(S.readiness);
    S.readiness = NULL;
    S.readiness_down = false;
    S.state_epoch++;
    S.st = *body;
    *body = NULL;
    const bool was_setup = S.setup;
    S.setup = !strcmp(json_str(json_get(S.st, "inference_engine"), ""), "setup");
    const uint64_t seq = (uint64_t)json_int(json_get(S.st, "seq"), 0);
    if (fresh) {
        S.running.n = 0;
        for (const jval *x = json_get(S.st, "busy") ? json_get(S.st, "busy")->child : NULL; x; x = x->next)
            idset_put(&S.running, json_str(x, ""), true);
        if (!S.glob_seq) S.glob_seq = seq;   // the first start: events from now on
        else if (seq < S.glob_seq) {         // the server started again: its events count from zero
            S.glob_seq = seq;
            S.cur_seq = 0;
            if (S.cur[0]) reload_session();
        }
        if (S.offline) {
            S.offline = false;
            refetch(F_SESSIONS | F_ASTERS);
        }
        stream_open();
    }
    if (json_get(S.st, "readiness")) poll_readiness();
    if (S.view == V_MONITOR && !S.diag) poll_diag();
    if (S.setup && !was_setup) go_view(V_SETTINGS);
    else if (!S.setup && was_setup && S.ready) reopen_chat();
    S.dirty |= R_SIDE | R_HEAD | R_CONTROLS | R_CARD;
    if (S.view == V_SETTINGS || S.view == V_ASTERS || (S.view == V_CHAT && !S.nmsgs)) S.dirty |= R_VIEW;
}

void load_state(void) { net_req("GET", "/api/state", NULL, on_state, 0); }

static void on_check(int status, jval **body, intptr_t arg) {
    if (status == 404 && !strcmp(S.cur, json_str(json_get(S.sess, "id"), "-"))) {
        toast_add("The session was deleted.", NULL, false);
        open_draft("chat");
    }
}

static void on_sessions(int status, jval **body, intptr_t arg) {
    if (status != 200 || !*body) return;
    json_free(S.sessions);
    S.sessions = *body;
    *body = NULL;
    S.dirty |= R_SIDE | R_HEAD;
    if (!S.ready) {   // reopen the session of last time
        S.ready = true;
        if (S.setup) return;
        reopen_chat();
    } else if (S.cur[0] && !S.loading && !session_get(S.cur)) {   // gone, or made after this list: ask
        char url[96];
        snprintf(url, sizeof(url), "/api/sessions/%s", S.cur);
        net_req("GET", url, NULL, on_check, 0);
    }
}

void load_sessions(void) { net_req("GET", "/api/sessions", NULL, on_sessions, 0); }

static void on_asters(int status, jval **body, intptr_t arg) {
    if (status != 200 || !*body) return;
    json_free(S.asters);
    S.asters = *body;
    *body = NULL;
    if (S.view == V_ASTERS) S.dirty |= R_VIEW;
}

void load_asters(void) { net_req("GET", "/api/asters", NULL, on_asters, 0); }

static void sample(float *series, double value) {
    if (S.nh == HIST_N) memmove(series, series + 1, sizeof(float) * (HIST_N - 1));
    series[S.nh == HIST_N ? HIST_N - 1 : S.nh] = (float)value;
}

static void sample_gpus(void) {
    const jval *arr = json_get(S.diag, "host_gpus");
    const jval *g = arr ? arr->child : NULL;
    for (int i = 0; i < GPU_HISTORY_N; i++) {
        gpu_history *h = &S.gpus[i];
        if (!g) {
            h->id[0] = 0;
            continue;
        }
        const char *id = json_str(json_get(g, "id"), "");
        bool reset = !S.nh || strcmp(h->id, id);
        if (reset) snprintf(h->id, sizeof(h->id), "%s", id);
        // Keep gaps distinct from zero and never join lines across device changes.
        float *series[] = {h->load, h->used, h->temp, h->power, h->awake, h->clock};
        const char *keys[] = {"utilization_fraction", "vram_used_bytes", "temperature_celsius",
                              "power_watts", "awake_fraction", "clock_mhz"};
        for (size_t j = 0; j < sizeof(series) / sizeof(*series); j++) {
            if (reset && S.nh) series[j][S.nh - 1] = -1;
            sample(series[j], json_num(json_get(g, keys[j]), -1));
        }
        g = g->next;
    }
}

static void on_diag(int status, jval **body, intptr_t arg) {
    if (arg != S.diag_epoch) return;
    S.polling_diag = false;
    S.diag_down = status != 200 || !*body || (*body)->type != JOBJ;
    if (S.diag_down) {
        json_free(S.diag);
        S.diag = NULL;
        S.nh = 0;
        S.dirty |= R_CARD | (S.view == V_MONITOR ? R_VIEW | R_HEAD : 0);
        return;
    }
    json_free(S.diag);
    S.diag = *body;
    *body = NULL;
    if (S.view == V_MONITOR || !json_get(S.diag, "diag")) {
        const jval *d = json_get(S.diag, "diag"), *c = json_get(S.diag, "cache");
        if (d) {
            double read = json_num(json_get(c, "bytes_read"), 0);
            sample(S.h_tps, json_num(json_get(d, "decode_tps_8"), 0));
            sample(S.h_hit, json_num(json_get(c, "hit_rate_recent"), 0));
            sample(S.h_ssd, S.nh && read >= S.last_ssd ? (read - S.last_ssd) / 1e6 : 0);
            S.last_ssd = read;
        } else {
            double now = now_s(), dt = now - S.last_sample;
            double generated = json_num(json_get(S.diag, "generation_tokens_total"), -1);
            if (dt > 3 || dt < 0 || generated < S.last_generated) S.nh = 0;
            S.live_tps = S.nh && dt > 0 && S.last_generated >= 0 ? (generated - S.last_generated) / dt : 0;
            S.last_sample = now;
            S.last_generated = generated;
            double running = json_num(json_get(S.diag, "running"), 0);
            sample(S.h_tps, S.live_tps);
            sample(S.h_cpu, json_num(json_get(S.diag, "host_cpu_fraction"), 0));
            sample(S.h_ram, json_num(json_get(S.diag, "host_ram_fraction"), 0));
            sample(S.h_running, running);
            sample(S.h_waiting, json_num(json_get(S.diag, "waiting"), 0));
            sample(S.h_kv, json_num(json_get(S.diag, "kv_fraction"), 0));
        }
        sample_gpus();
        if (S.nh < HIST_N) S.nh++;
        if (S.view == V_MONITOR) S.dirty |= R_VIEW | R_HEAD;
    }
    S.dirty |= R_CARD;
}

static void poll_diag(void) {
    if (S.offline || S.polling_diag || !has_monitor()) return;
    S.polling_diag = true;
    net_req("GET", "/v1/diag", NULL, on_diag, S.diag_epoch);
}

/* ---------------- the event stream ---------------- */

// Events come from the last one applied: to the open session if one is open (its snapshot said where it stands),
// else to everything. Events already applied come again then, and are skipped by their number (events.c).
void stream_open(void) {
    uint64_t from = S.glob_seq;
    if (S.cur[0] && !S.loading && S.cur_seq < from) from = S.cur_seq;
    char url[96];
    snprintf(url, sizeof(url), "/api/events?after=%llu", (unsigned long long)from);
    js_sse(url, (int)strlen(url));
    S.stream_on = true;
}

void app_sse_lost(void) {
    S.stream_on = false;
    js_sse("", 0);
    js_timer(T_STREAM, 1500);
}

void refetch(unsigned what) {
    if (!S.refetch) js_timer(T_REFETCH, 40);   // a burst of changes is loaded once
    S.refetch |= what;
}

/* ---------------- start and timers ---------------- */

void app_start(void) {
    fmt_tz = js_tz();
    char *theme = js_load("theme", 5);
    snprintf(S.theme, sizeof(S.theme), "%s", theme && *theme ? theme : "auto");
    free(theme);
    S.dirty = R_ALL & ~R_MODAL;
    net_req("GET", "/api/state", NULL, on_state, 1);
    load_sessions();
    load_asters();
    js_timer(T_TICK, 1000);
}

static void on_downloads(int status, jval **body, intptr_t epoch) {
    S.polling_downloads = false;
    if (status != 200 || !*body || (*body)->type != JARR || epoch != S.state_epoch) return;
    const jval *old = S.downloads ? S.downloads : json_get(S.st, "downloads");
    if ((old && old->len) || (*body)->len) S.dirty |= R_DOWNLOADS;
    json_free(S.downloads);
    S.downloads = *body;
    *body = NULL;
}

static void on_readiness(int status, jval **body, intptr_t epoch) {
    S.polling_readiness = false;
    if (epoch != S.state_epoch) { poll_readiness(); return; }
    S.readiness_down = status != 200 || !*body || (*body)->type != JOBJ;
    if (!S.readiness_down) {
        json_free(S.readiness);
        S.readiness = *body;
        *body = NULL;
        if (!S.readiness_timer && json_bool(json_get(S.readiness, "activating"), false)) {
            S.readiness_timer = true;
            js_timer(T_READINESS, 300);
        }
    }
    S.dirty |= R_CARD;
}

static void poll_readiness(void) {
    if (S.offline || S.polling_readiness || !S.st) return;
    S.polling_readiness = true;
    net_req("GET", "/api/readiness", NULL, on_readiness, S.state_epoch);
}

static void tick(void) {
    S.ticks++;
    const double now = now_s();
    int keep = 0;
    for (int i = 0; i < S.ntoasts; i++)
        if (S.toasts[i].until > now) S.toasts[keep++] = S.toasts[i];
    if (keep != S.ntoasts) { S.ntoasts = keep; S.dirty |= R_TOASTS; }
    if (S.view == V_API && !S.offline) api_poll();
    if (S.busy && S.view == V_CHAT) S.dirty |= R_STATUS;
    if (S.ticks % 4 == 0 && (!S.setup || S.readiness_down)) poll_readiness();
    const jval *transfers = S.downloads ? S.downloads : json_get(S.st, "downloads");
    if (S.st && !S.offline && !S.polling_downloads &&
        (json_bool(json_get(S.st, "downloading"), false) || (transfers && transfers->len) ||
         (S.view == V_SETTINGS && S.ticks % 5 == 0))) {
        S.polling_downloads = true;
        net_req("GET", "/api/downloads", NULL, on_downloads, S.state_epoch);
    }
    if (S.view == V_MONITOR || S.running.n || S.busy || json_num(json_get(S.diag, "active_calls"), 0) > 0 ||
        (json_bool(json_get(S.st, "engine"), false) && S.ticks % 3 == 0)) poll_diag();
    js_timer(T_TICK, 1000);
}

void app_timer(int id) {
    if (id == T_TICK) tick();
    else if (id == T_READINESS) { S.readiness_timer = false; poll_readiness(); }
    else if (id == T_EXPLORE) explore_tick();
    else if (id == T_STREAM) net_req("GET", "/api/state", NULL, on_state, 1);
    else if (id == T_REFETCH) {
        unsigned f = S.refetch;
        S.refetch = 0;
        if (f & F_STATE) load_state();
        if (f & F_SESSIONS) load_sessions();
        if (f & F_ASTERS) load_asters();
    }
}
