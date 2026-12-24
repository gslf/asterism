// The frame around the views: the header, the main area, toasts, and the selectors several views share.
#include <string.h>

#include "views.h"

static const char *const MODES[] = {"manual", "auto", "full"};
static const char *const MODE_LABELS[] = {"Ask every time", "Ask for commands", "Full access"};
static const char *const EFFORTS[] = {"high", "medium", "low", "none"};
static const char *const EFFORT_LABELS[] = {"Thinking: high", "Thinking: medium", "Thinking: low", "Thinking: off"};

void select_of(buf *b, const char *attrs, const char *const *values, const char *const *labels, int n, const char *cur) {
    buf_f(b, "<select %s>", attrs);
    for (int i = 0; i < n; i++) {
        buf_s(b, "<option value=\"");
        buf_esc(b, values[i]);
        buf_s(b, !strcmp(values[i], cur) ? "\" selected>" : "\">");
        buf_esc(b, labels[i]);
        buf_s(b, "</option>");
    }
    buf_s(b, "</select>");
}

void select_mode(buf *b, const char *attrs, const char *cur) { select_of(b, attrs, MODES, MODE_LABELS, 3, cur); }

const char *mode_label(const char *mode) {
    for (int i = 0; i < 3; i++) if (!strcmp(MODES[i], mode)) return MODE_LABELS[i];
    return mode;
}
void select_effort(buf *b, const char *attrs, const char *cur) { select_of(b, attrs, EFFORTS, EFFORT_LABELS, 4, cur); }

void view_chat_title(buf *b) {
    const char *title = S.cur[0] ? cur_value("title") : "";
    buf_s(b, "<span class=\"crumb\">");
    buf_esc(b, json_str(json_get(project_get(cur_project()), "name"), "Chat"));
    buf_s(b, "</span><svg class=\"ico\" viewBox=\"0 0 24 24\"><path d=\"m9 6 6 6-6 6\"/></svg><span class=\"title\">");
    buf_esc(b, *title ? title : "New session");
    buf_s(b, "</span>");
}

static void folder(buf *b, const char *icon, const char *path) {
    buf_s(b, "<button class=\"dir\" data-a=\"copy\" data-v=\"");
    buf_esc(b, path);
    buf_f(b, "\" title=\"Copy\">%s <span>", icon);
    buf_esc(b, path);
    buf_s(b, "</span></button>");
}

// The folders of the open session: where its tools work, and its files folder when that is another one.
void view_foot(buf *b) {
    const char *work = S.workdir[0] ? S.workdir : json_str(json_get(project_get(cur_project()), "folder"), "");
    if (*work) folder(b, "<svg class=\"ico\"><use href=\"#i-folder\"/></svg>", work);
    if (S.files_dir[0] && strcmp(work, S.files_dir)) folder(b, "<svg class=\"ico\"><use href=\"#i-clip\"/></svg>", S.files_dir);
}

void view_head(buf *b) {
    static const char *const titles[] = {
        [V_CHAT] = "", [V_ASTERS] = "Asters", [V_SETTINGS] = "Settings",
        [V_MONITOR] = "Monitor", [V_API] = "OpenAI-compatible API", [V_EXPLORE] = "Explorer"
    };
    buf_f(b, "<h2 id=\"panel-title\">%s</h2>", titles[S.view]);
    if (S.view == V_API) help_button(b, "api");
    if (S.view == V_ASTERS)
        buf_s(b, "<button class=\"btn primary\" data-a=\"aster-new\">New aster</button>");
    if (S.view == V_MONITOR) {
        if (S.diag && json_num(json_get(S.diag, "active_calls"),0) > 0)
            buf_f(b, "<div class=\"live\">%d active · %.1f s</div>",
                  (int)json_num(json_get(S.diag, "active_calls"), 0), json_num(json_get(S.diag, "call_seconds"),0));
        else if (S.diag && strcmp(json_str(json_get(S.diag, "state"), "idle"), "idle"))
            buf_f(b, "<div class=\"live\">%.2f tok/s</div>", json_num(json_path(S.diag, "diag.decode_tps_8"), 0));
    }
}

void view_chat(buf *b) {
    buf_s(b, "<div class=\"thread\"><div id=\"hist\">");
    view_hist(b);
    buf_s(b, "</div><div id=\"live\">");
    view_live(b);
    buf_s(b, "</div></div>");
}

void view_main(buf *b) {
    switch (S.view) {
    case V_CHAT: break;
    case V_ASTERS: view_asters(b); break;
    case V_SETTINGS: view_settings(b); break;
    case V_EXPLORE: view_explore(b); break;
    case V_API: view_api(b); break;
    case V_MONITOR: view_monitor(b); break;
    }
}

void view_toasts(buf *b) {
    for (int i = 0; i < S.ntoasts; i++) {
        const toast *t = &S.toasts[i];
        buf_f(b, "<div class=\"toast%s%s\" data-a=\"toast\" data-v=\"%d\">", t->error ? " err" : "",
              t->session[0] ? " link" : "", t->id);
        buf_esc(b, t->text);
        buf_s(b, "</div>");
    }
}
