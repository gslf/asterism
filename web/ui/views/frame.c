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
    const jval *p = project_get(cur_project());
    const char *title = S.cur[0] ? cur_value("title") : "";
    const char *folder = json_str(json_get(p, "folder"), "");
    buf_s(b, "<div class=\"htext\"><div class=\"title\">");
    buf_esc(b, *title ? title : "New session");
    buf_s(b, "</div><div class=\"sub\">");
    buf_esc(b, json_str(json_get(p, "name"), "Chat"));
    buf_s(b, " · <span class=\"path\" title=\"The work folder: tools run here\">");
    if (S.workdir[0]) buf_esc(b, S.workdir);
    else if (*folder) buf_esc(b, folder);
    else buf_s(b, "files stay with the session");
    buf_s(b, "</span></div></div>");
    if (S.cur[0]) {
        int n = S.files ? (int)S.files->len : 0;
        buf_f(b, "<div class=\"hact\"><button class=\"btn\" data-a=\"files\" title=\"The session's files\">📎 Files%s",
              n ? " · " : "");
        if (n) buf_f(b, "%d", n);
        buf_s(b, "</button></div>");
    }
}

void view_head(buf *b) {
    switch (S.view) {
    case V_CHAT: head_chat(b); break;
    case V_ASTERS:
        buf_s(b, "<div class=\"htext\"><div class=\"title\">Asters</div><div class=\"sub\">Agents that wake on a "
                 "schedule</div></div><div class=\"hact\"><button class=\"btn primary\" data-a=\"aster-new\">+ New "
                 "aster</button></div>");
        break;
    case V_SETTINGS: buf_s(b, "<div class=\"htext\"><div class=\"title\">Settings</div></div>"); break;
    case V_MONITOR:
        buf_s(b, "<div class=\"htext\"><div class=\"title\">Monitor</div><div class=\"sub\">The engine, live</div></div>");
        if (S.diag && strcmp(json_str(json_get(S.diag, "state"), "idle"), "idle"))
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
