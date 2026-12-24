// Map data-a attributes to handlers. Each feature registers its actions alongside its code.
#include "actions/internal.h"

static void a_help(const char *v, const jval *f) { show_modal(M_HELP, v); }
static void a_resume(const char *v, const jval *f) { go_view(V_CHAT); }

static void a_view(const char *v, const jval *f) {
    view_id panel;
    if (!strcmp(v, "api")) panel = V_API;
    else if (!strcmp(v, "explore")) panel = V_EXPLORE;
    else if (!strcmp(v, "asters")) panel = V_ASTERS;
    else if (!strcmp(v, "settings")) panel = V_SETTINGS;
    else if (!strcmp(v, "monitor")) panel = V_MONITOR;
    else return;
    go_view(S.view == panel ? V_CHAT : panel);
}

static void a_close(const char *v, const jval *f) {
    if (S.modal) close_modal();
    else if (S.view != V_CHAT) go_view(V_CHAT);
}

static void a_toast(const char *v, const jval *f) {
    const int id = atoi(v);
    for (int i = 0; i < S.ntoasts; i++) {
        if (S.toasts[i].id != id) continue;
        char sid[32];
        snprintf(sid, sizeof(sid), "%s", S.toasts[i].session);
        memmove(&S.toasts[i], &S.toasts[i + 1], sizeof(toast) * (size_t)(--S.ntoasts - i));
        S.dirty |= R_TOASTS;
        if (*sid && session_get(sid)) open_session(sid);
        return;
    }
}

static void a_trace(const char *v, const jval *f) {
    net_req("POST", "/v1/diag/trace?tokens=16", NULL, on_done, 0);
    toast_add("Recording a trace of the next 16 tokens.", NULL, false);
}

static void a_noop(const char *v, const jval *f) {}

static const action_entry navigation[] = {
    {"resume", a_resume},
    {"help", a_help},
    {"api", api_action},
    {"explore", explore_action},
    {"view", a_view},
    {"close", a_close},
    {"toast", a_toast},
    {"trace", a_trace},
    {"noop", a_noop},
    {NULL, NULL}
};

void app_action(const char *name, const char *value, const char *fields) {
    static const action_entry *const groups[] = {
        navigation, session_actions, project_actions, aster_actions,
        settings_actions, model_actions, update_actions
    };
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        for (const action_entry *entry = groups[i]; entry->name; ++entry) {
            if (strcmp(entry->name, name)) continue;
            char err[64];
            jval *form = fields && *fields ? json_parse(fields, strlen(fields), err, sizeof(err)) : NULL;
            entry->fn(value ? value : "", form);
            json_free(form);
            return;
        }
    }
}
