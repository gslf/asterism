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

static void head_chat(buf *b) {
    const char *title = S.cur[0] ? cur_value("title") : "";
    buf_s(b, "<div class=\"htext\"><div class=\"title\">");
    buf_esc(b, *title ? title : "New session");
    buf_s(b, "</div><div class=\"sub\">");
    buf_esc(b, json_str(json_get(project_get(cur_project()), "name"), "Chat"));
    buf_s(b, "</div></div>");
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
    if (S.view != V_CHAT) return;
    const char *work = S.workdir[0] ? S.workdir : json_str(json_get(project_get(cur_project()), "folder"), "");
    if (*work) folder(b, "📁", work);
    if (S.files_dir[0] && strcmp(work, S.files_dir)) folder(b, "📎", S.files_dir);
}

void view_head(buf *b) {
    switch (S.view) {
    case V_CHAT: head_chat(b); break;
    case V_ASTERS:
        buf_s(b, "<div class=\"htext\"><div class=\"title\">Asters</div></div><div class=\"hact\"><button class=\"btn "
                 "primary\" data-a=\"aster-new\">+ New aster</button></div>");
        break;
    case V_SETTINGS: buf_s(b, "<div class=\"htext\"><div class=\"title\">Settings</div></div>"); break;
    case V_SEARCH: buf_s(b, "<div class=\"htext\"><div class=\"title\">Search</div></div>"); break;
    case V_EXPLORE: buf_s(b, "<div class=\"htext\"><div class=\"title\">Explorer</div></div>"); break;
    case V_API: buf_s(b, "<div class=\"htext\"><div class=\"title\">OpenAI-compatible API</div></div>"); break;
    case V_MONITOR:
        buf_s(b, "<div class=\"htext\"><div class=\"title\">Monitor</div></div>");
        if (S.diag && json_num(json_get(S.diag, "active_calls"),0) > 0)
            buf_f(b, "<div class=\"live\">%d active · %.1f s</div>",
                  (int)json_num(json_get(S.diag, "active_calls"), 0), json_num(json_get(S.diag, "call_seconds"),0));
        else if (S.diag && strcmp(json_str(json_get(S.diag, "state"), "idle"), "idle"))
            buf_f(b, "<div class=\"live\">%.2f tok/s</div>", json_num(json_path(S.diag, "diag.decode_tps_8"), 0));
        break;
    }
}

static void main_chat(buf *b) {
    buf_s(b, "<div class=\"thread\"><div id=\"hist\">");
    view_hist(b);
    buf_s(b, "</div><div id=\"live\">");
    view_live(b);
    buf_s(b, "</div></div>");
}

void view_main(buf *b) {
    switch (S.view) {
    case V_CHAT: main_chat(b); break;
    case V_ASTERS: view_asters(b); break;
    case V_SETTINGS: view_settings(b); break;
    case V_EXPLORE: view_explore(b); break;
    case V_API: view_api(b); break;
    case V_MONITOR: view_monitor(b); break;
    case V_SEARCH: view_search(b); break;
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
