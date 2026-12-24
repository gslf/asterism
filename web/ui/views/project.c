// Keep destructive actions outside the scrolling list of permission rules.
#include <string.h>

#include "dialogs.h"

static void removal(buf *b, bool chat) {
    int count = project_session_count(S.modal_id);
    buf_s(b, "<div class=\"project-removal\"><div id=\"removal-scope\">");
    buf_f(b, "<strong>%d %s</strong> · Attachments and generated files", count, count == 1 ? "session" : "sessions");
    buf_s(b, chat ? "<br>Chat stays as your empty default project." :
                    "<br>Your external work folder stays untouched.");
    buf_f(b, "</div><button class=\"btn danger\" aria-describedby=\"removal-scope\" data-a=\"%s\" data-v=\"",
          chat ? "project-clear" : "project-del");
    buf_esc(b, S.modal_id);
    buf_f(b, "\"><svg class=\"ico\" aria-hidden=\"true\"><use href=\"#i-trash\"/></svg>%s</button></div>",
          chat ? "Clear Chat" : "Delete project");
}

void view_project(buf *b) {
    const jval *p = S.modal_id[0] ? project_get(S.modal_id) : NULL;
    const bool chat = !strcmp(S.modal_id, "chat");
    open_dialog(b, "project", p ? "Project settings" : "New project");
    buf_s(b, "<div class=\"project-fields\">");
    if (!chat) {
        dialog_input(b, "Name", "name", json_str(json_get(p, "name"), ""), "My project", NULL, true);
        dialog_input(b, "Work folder", "folder", json_str(json_get(p, "folder"), ""), "~/code/my-project", NULL, false);
    }
    buf_s(b, "<label>Permissions");
    select_mode(b, "name=\"mode\"", json_str(json_get(p, "mode"), setting("mode")));
    buf_s(b, "</label>");
    const jval *rules = p ? json_get(json_get(S.st, "allow"), S.modal_id) : NULL;
    if (rules && rules->len) {   // calls allowed for good
        buf_s(b, "<div class=\"rules\"><span class=\"rhead\">Always allowed</span>");
        int k = 0;
        for (const jval *r = rules->child; r; r = r->next, k++) {
            const char *match = json_str(json_get(r, "match"), "");
            buf_s(b, "<div class=\"rule\"><code>");
            buf_esc(b, json_str(json_get(r, "tool"), ""));
            if (*match) {
                buf_s(b, ": ");
                buf_esc(b, match);
            }
            buf_s(b, "</code><button class=\"x\" title=\"Remove\" data-a=\"rule-del\" data-v=\"");
            buf_esc(b, S.modal_id);
            buf_f(b, ":%d\">✕</button></div>", k);
        }
        buf_s(b, "</div>");
    }
    buf_s(b, "</div>");
    if (p) removal(b, chat);
    close_dialog(b, "project-save", p ? "Save" : "Create", NULL);
}
