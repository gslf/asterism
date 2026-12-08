// Dialogs: a project, an aster, the files of the open session. The overlay closes them; a dialog's fields go to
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
    if (chat) buf_s(b, "<p class=\"mu\">Chat holds the sessions that belong to no project. It has no work folder: "
                       "each session works in its own files folder.</p>");
    else {
        input(b, "Name", "name", json_str(json_get(p, "name"), ""), "My project", NULL, true);
        input(b, "Work folder", "folder", json_str(json_get(p, "folder"), ""), "~/code/my-project",
              "Optional. Tools read, write and run here. A new folder is made if the one above it exists.", false);
    }
    buf_s(b, "<label>Permissions");
    select_mode(b, "name=\"mode\"", json_str(json_get(p, "mode"), setting("mode")));
    buf_s(b, "<small>For new sessions of this project.</small></label>");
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
    buf_s(b, "</select><small>Its runs work in the project's folder.</small></label>");
    input(b, "Schedule", "schedule", json_str(json_get(a, "schedule"), "every 1h"), "every 1h",
          "every 30m · every 2h · every day at 08:00 · every weekday at 18:00 · every mon,fri at 09:30", false);
    buf_s(b, "<label>What to do<textarea name=\"prompt\" rows=\"4\" placeholder=\"Check the free space on / and tell me "
             "if it is under 10%.\">");
    buf_esc(b, json_str(json_get(a, "prompt"), ""));
    buf_s(b, "</textarea></label>");
    input(b, "Check command", "check", json_str(json_get(a, "check"), ""), "df --output=pcent / | tail -1",
          "Optional. Runs before the model; its output goes to the model.", false);
    static const char *const WHEN[] = {"always", "fails", "succeeds", "changes"};
    static const char *const WHEN_LABELS[] = {"Always wake the model", "Wake it when the check fails",
                                              "Wake it when the check succeeds", "Wake it when the output changes"};
    buf_s(b, "<label>When");
    select_of(b, "name=\"when\"", WHEN, WHEN_LABELS, 4, json_str(json_get(a, "when"), "always"));
    buf_s(b, "</label><label>Permissions");
    select_mode(b, "name=\"mode\"", json_str(json_get(a, "mode"), "auto"));
    buf_s(b, "<small>A run that needs your approval waits for it here or on Telegram.</small></label>");
    buf_f(b, "<label class=\"check\"><input type=\"checkbox\" name=\"enabled\"%s> On</label>",
          json_bool(json_get(a, "enabled"), true) ? " checked" : "");
    close_dialog(b, "aster-save", a ? "Save" : "Create", a ? "aster-del" : NULL);
}

static void files(buf *b) {
    buf_s(b, "<div class=\"overlay\" data-a=\"close\"><div class=\"dialog wide\" data-a=\"noop\"><h3>Files of this "
             "session</h3><p class=\"mu\">In <code>");
    buf_esc(b, S.files_dir);
    buf_s(b, "</code>. Attach new ones with 📎 or by dropping them on the page.</p>");
    if (!S.files || !S.files->len) buf_s(b, "<div class=\"none\">No files yet.</div>");
    else {
        buf_s(b, "<table class=\"files\">");
        for (const jval *f = S.files->child; f; f = f->next) {
            const char *name = json_str(json_get(f, "name"), "");
            buf_s(b, "<tr><td><a download href=\"/api/sessions/");
            buf_url(b, S.cur);
            buf_s(b, "/files/");
            buf_url(b, name);
            buf_s(b, "\">📄 ");
            buf_esc(b, name);
            buf_s(b, "</a></td><td class=\"num\">");
            fmt_size(b, json_num(json_get(f, "size"), 0));
            buf_s(b, "</td><td><button class=\"icon\" data-a=\"file-del\" data-v=\"");
            buf_esc(b, name);
            buf_s(b, "\" title=\"Delete\">✕</button></td></tr>");
        }
        buf_s(b, "</table>");
    }
    buf_s(b, "<div class=\"dbtn\"><span class=\"grow\"></span><button class=\"btn\" data-a=\"close\">Close</button>"
             "</div></div></div>");
}

void view_modal(buf *b) {
    if (S.modal == M_PROJECT) project(b);
    else if (S.modal == M_ASTER) aster(b);
    else if (S.modal == M_FILES) files(b);
}
