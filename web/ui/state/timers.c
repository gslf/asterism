// Open the event stream and schedule readiness, refresh and reconnect timers.
#include "internal.h"

// Replay from the earlier cursor. Event handlers discard duplicates.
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
    net_req("GET", "/api/state", NULL, ui_on_state, 1);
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
    if (epoch != S.state_epoch) { ui_poll_readiness(); return; }
    S.readiness_down = status != 200 || !*body || (*body)->type != JOBJ;
    if (!S.readiness_down) {
        json_free(S.readiness);
        S.readiness = *body;
        *body = NULL;
        bool activating = json_bool(json_get(S.readiness, "activating"), false);
        // Recover even if the activation event was missed while the stream connected.
        if (activating != json_bool(json_path(S.st, "readiness.activating"), false)) refetch(F_STATE);
        if (!S.readiness_timer && activating) {
            S.readiness_timer = true;
            js_timer(T_READINESS, 300);
        }
    }
    S.dirty |= R_CARD;
}

void ui_poll_readiness(void) {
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
    if (S.busy) S.dirty |= R_STATUS;
    if (S.ticks % 4 == 0) ui_poll_readiness();
    const jval *transfers = S.downloads ? S.downloads : json_get(S.st, "downloads");
    if (S.st && !S.offline && !S.polling_downloads &&
        (json_bool(json_get(S.st, "downloading"), false) || (transfers && transfers->len) ||
         (S.view == V_SETTINGS && S.ticks % 5 == 0))) {
        S.polling_downloads = true;
        net_req("GET", "/api/downloads", NULL, on_downloads, S.state_epoch);
    }
    if (S.view == V_MONITOR || S.running.n || S.busy || json_num(json_get(S.diag, "active_calls"), 0) > 0 ||
        (json_bool(json_get(S.st, "engine"), false) && S.ticks % 3 == 0)) ui_poll_diag();
    js_timer(T_TICK, 1000);
}

void app_timer(int id) {
    if (id == T_TICK) tick();
    else if (id == T_READINESS) { S.readiness_timer = false; ui_poll_readiness(); }
    else if (id == T_EXPLORE) explore_tick();
    else if (id == T_STREAM) net_req("GET", "/api/state", NULL, ui_on_state, 1);
    else if (id == T_REFETCH) {
        unsigned f = S.refetch;
        S.refetch = 0;
        if (f & F_STATE) load_state();
        if (f & F_SESSIONS) load_sessions();
        if (f & F_ASTERS) load_asters();
    }
}
