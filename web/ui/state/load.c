// Refresh the initial state, sessions and scheduled tasks.
#include "internal.h"

// arg 1: a fresh start (first load, a lost stream, a reset): the busy list is current only then, and the stream
// opens once the server's position is known.
void ui_on_state(int status, jval **body, intptr_t fresh) {
    if (status != 200 || !*body) {
        if (fresh) {   // the server is away: try again a bit later
            S.offline = true;
            S.dirty |= R_CARD | R_CONTROLS;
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
            if (S.view == V_MONITOR || S.view == V_EXPLORE) S.dirty |= R_VIEW;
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
    if (json_get(S.st, "readiness")) ui_poll_readiness();
    if (S.view == V_MONITOR && !S.diag) ui_poll_diag();
    // Startup uses the setup route until activation publishes the model. Keep the
    // current page and draft intact throughout that transition.
    if (S.setup && !was_setup && !json_bool(json_path(S.st, "readiness.activating"), false) && S.view == V_CHAT)
        go_view(V_SETTINGS);
    S.dirty |= R_SIDE | R_HEAD | R_CONTROLS | R_CARD;
    if (S.view == V_SETTINGS || S.view == V_ASTERS) S.dirty |= R_VIEW;
}

void load_state(void) { net_req("GET", "/api/state", NULL, ui_on_state, 0); }

static void on_check(int status, jval **body, intptr_t arg) {
    char *id = (char *)arg;
    if (status == 404 && !strcmp(S.cur, id)) {
        toast_add("The session was deleted.", NULL, false);
        open_draft("chat");
    }
    free(id);
}

static void on_sessions(int status, jval **body, intptr_t arg) {
    if (status != 200 || !*body) return;
    json_free(S.sessions);
    S.sessions = *body;
    *body = NULL;
    S.dirty |= R_SIDE | R_HEAD;
    if (!S.ready) {   // reopen the session of last time
        S.ready = true;
        if (S.view == V_CHAT && !S.cur[0] && !S.draft_project[0]) ui_reopen_chat();
    } else if (S.cur[0] && !S.loading && !session_get(S.cur)) {   // gone, or made after this list: ask
        char url[96];
        snprintf(url, sizeof(url), "/api/sessions/%s", S.cur);
        net_req("GET", url, NULL, on_check, (intptr_t)strdup(S.cur));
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
