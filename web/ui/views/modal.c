// Dialogs: a project, an aster. The overlay closes them; a dialog's fields go to
// its save action as a form (data-form). Errors from the server land in the dialog's error line ("merr").
#include <string.h>

#include "../text/fmt.h"
#include "views.h"

static void input(buf *b, const char *label, const char *name, const char *value, const char *placeholder,
                  const char *help, bool focus) {
    buf_f(b, "<label>%s<input name=\"%s\" value=\"", label, name);
    buf_esc(b, value);
    buf_s(b, "\" placeholder=\"");
    buf_esc(b, placeholder);
    buf_s(b, focus ? "\" data-focus>" : "\">");
    if (help) buf_f(b, "<small>%s</small>", help);
    buf_s(b, "</label>");
}

static void open_dialog(buf *b, const char *form, const char *title) {
    buf_f(b, "<div class=\"overlay\" data-a=\"close\"><div class=\"dialog\" data-a=\"noop\" data-form=\"%s\"><h3>%s</h3>",
          form, title);
}

static void close_dialog(buf *b, const char *save, const char *label, const char *del) {
    buf_s(b, "<div class=\"merr\" id=\"merr\">");
    view_modal_err(b);
    buf_s(b, "</div><div class=\"dbtn\">");
    if (del) {
        buf_f(b, "<button class=\"btn danger\" data-a=\"%s\" data-v=\"", del);
        buf_esc(b, S.modal_id);
        buf_s(b, "\">Delete</button>");
    }
    buf_f(b, "<span class=\"grow\"></span><button class=\"btn\" data-a=\"close\">Cancel</button><button class=\"btn "
             "primary\" data-a=\"%s\" data-submit>%s</button></div></div></div>", save, label);
}

void view_modal_err(buf *b) { buf_esc(b, S.modal_err); }

static void project(buf *b) {
    const jval *p = S.modal_id[0] ? project_get(S.modal_id) : NULL;
    const bool chat = !strcmp(S.modal_id, "chat");
    open_dialog(b, "project", p ? "Project settings" : "New project");
    if (!chat) {
        input(b, "Name", "name", json_str(json_get(p, "name"), ""), "My project", NULL, true);
        input(b, "Work folder", "folder", json_str(json_get(p, "folder"), ""), "~/code/my-project", NULL, false);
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
    close_dialog(b, "project-save", p ? "Save" : "Create", p && !chat ? "project-del" : NULL);
}

static const jval *aster_get(const char *id) {
    for (const jval *a = S.asters ? S.asters->child : NULL; a; a = a->next)
        if (!strcmp(json_str(json_get(a, "id"), ""), id)) return a;
    return NULL;
}

static void aster(buf *b) {
    const jval *a = S.modal_id[0] ? aster_get(S.modal_id) : NULL;
    open_dialog(b, "aster", a ? "Edit aster" : "New aster");
    input(b, "Name", "name", json_str(json_get(a, "name"), ""), "Disk space watch", NULL, true);
    buf_s(b, "<label>Project<select name=\"project\">");
    const char *cur = json_str(json_get(a, "project"), "chat");
    for (const jval *p = json_get(S.st, "projects") ? json_get(S.st, "projects")->child : NULL; p; p = p->next) {
        const char *id = json_str(json_get(p, "id"), "");
        buf_s(b, "<option value=\"");
        buf_esc(b, id);
        buf_s(b, strcmp(id, cur) ? "\">" : "\" selected>");
        buf_esc(b, json_str(json_get(p, "name"), ""));
        buf_s(b, "</option>");
    }
    buf_s(b, "</select></label>");
    input(b, "Schedule", "schedule", json_str(json_get(a, "schedule"), "every 1h"), "every 1h",
          "every 30m · every 2h · every day at 08:00 · every weekday at 18:00 · every mon,fri at 09:30", false);
    buf_s(b, "<label>What to do<textarea name=\"prompt\" rows=\"4\" placeholder=\"Check the free space on / and tell me "
             "if it is under 10%.\">");
    buf_esc(b, json_str(json_get(a, "prompt"), ""));
    buf_s(b, "</textarea></label>");
    input(b, "Check command", "check", json_str(json_get(a, "check"), ""), "df --output=pcent / | tail -1", NULL, false);
    static const char *const WHEN[] = {"always", "fails", "succeeds", "changes"};
    static const char *const WHEN_LABELS[] = {"Always wake the model", "Wake it when the check fails",
                                              "Wake it when the check succeeds", "Wake it when the output changes"};
    buf_s(b, "<label>When");
    select_of(b, "name=\"when\"", WHEN, WHEN_LABELS, 4, json_str(json_get(a, "when"), "always"));
    buf_s(b, "</label>");
    input(b, "Until", "until", json_str(json_get(a, "until"), ""), "make test", NULL, false);
    buf_s(b, "<label>Permissions");
    select_mode(b, "name=\"mode\"", json_str(json_get(a, "mode"), "auto"));
    buf_s(b, "</label>");
    buf_f(b, "<label class=\"check\"><input type=\"checkbox\" name=\"enabled\"%s> On</label>",
          json_bool(json_get(a, "enabled"), true) ? " checked" : "");
    close_dialog(b, "aster-save", a ? "Save" : "Create", a ? "aster-del" : NULL);
}

void view_modal(buf *b) {
    if (S.modal == M_PROJECT) project(b);
    else if (S.modal == M_ASTER) aster(b);
}
