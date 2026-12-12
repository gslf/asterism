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

void go_view(view_id v) {
    S.view = v;
    S.dirty |= R_SIDE | R_HEAD | R_VIEW | R_COMPOSER;
    js_op("top", "");
    if (v == V_ASTERS) load_asters();
    if (v == V_MONITOR) S.nh = 0;
}

/* ---------------- loading ---------------- */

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
    json_free(S.st);
    S.st = *body;
    *body = NULL;
    const uint64_t seq = (uint64_t)json_int(json_get(S.st, "seq"), 0);
    if (fresh) {
        S.running.n = 0;
        for (const jval *x = json_get(S.st, "busy") ? json_get(S.st, "busy")->child : NULL; x; x = x->next)
            idset_put(&S.running, json_str(x, ""), true);
        if (!S.glob_seq) S.glob_seq = seq;   // the first start: events from now on
        else if (seq < S.glob_seq) {         // the server started again: its events count from zero
            S.glob_seq = seq;
            S.cur_seq = 0;
            if (S.cur[0]) open_session(S.cur);
        }
        if (S.offline) {
            S.offline = false;
            refetch(F_SESSIONS | F_ASTERS);
        }
        stream_open();
    }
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
        char *last = js_load("last", 4);
        if (last && *last && session_get(last)) open_session(last);
        else open_draft("chat");
        free(last);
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

static void on_diag(int status, jval **body, intptr_t arg) {
    S.diag_down = status != 200 || !*body;
    if (S.diag_down) { S.dirty |= R_CARD | (S.view == V_MONITOR ? R_VIEW : 0); return; }
    json_free(S.diag);
    S.diag = *body;
    *body = NULL;
    if (S.view == V_MONITOR) {   // one point a second for the sparklines
        const jval *d = json_get(S.diag, "diag"), *c = json_get(S.diag, "cache");
        const double read = json_num(json_get(c, "bytes_read"), 0);
        float ssd = S.nh && read >= S.last_ssd ? (float)((read - S.last_ssd) / 1e6) : 0;
        if (S.nh == HIST_N) {
            memmove(S.h_tps, S.h_tps + 1, sizeof(float) * (HIST_N - 1));
            memmove(S.h_hit, S.h_hit + 1, sizeof(float) * (HIST_N - 1));
            memmove(S.h_ssd, S.h_ssd + 1, sizeof(float) * (HIST_N - 1));
            S.nh--;
        }
        S.h_tps[S.nh] = (float)json_num(json_get(d, "decode_tps_8"), 0);
        S.h_hit[S.nh] = (float)json_num(json_get(c, "hit_rate_recent"), 0);
        S.h_ssd[S.nh++] = ssd;
        S.last_ssd = read;
        S.dirty |= R_VIEW | R_HEAD;
    }
    S.dirty |= R_CARD;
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

static void tick(void) {
    S.ticks++;
    const double now = now_s();
    int keep = 0;
    for (int i = 0; i < S.ntoasts; i++)
        if (S.toasts[i].until > now) S.toasts[keep++] = S.toasts[i];
    if (keep != S.ntoasts) { S.ntoasts = keep; S.dirty |= R_TOASTS; }
    if (S.busy && S.view == V_CHAT) S.dirty |= R_STATUS;
    const bool engine = json_bool(json_get(S.st, "engine"), false);
    if (engine && (S.view == V_MONITOR || S.ticks % 3 == 0)) net_req("GET", "/v1/diag", NULL, on_diag, 0);
    js_timer(T_TICK, 1000);
}

void app_timer(int id) {
    if (id == T_TICK) tick();
    else if (id == T_STREAM) net_req("GET", "/api/state", NULL, on_state, 1);
    else if (id == T_REFETCH) {
        unsigned f = S.refetch;
        S.refetch = 0;
        if (f & F_STATE) load_state();
        if (f & F_SESSIONS) load_sessions();
        if (f & F_ASTERS) load_asters();
    }
}
