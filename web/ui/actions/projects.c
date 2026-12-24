// Project dialogs, edits and confirmed removal of project data.
#include "internal.h"

static void a_project_new(const char *v, const jval *f) { show_modal(M_PROJECT, NULL); }
static void a_project_edit(const char *v, const jval *f) { show_modal(M_PROJECT, v); }

static void a_project_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    if (json_get(f, "name")) jw_kstr(&w, "name", field(f, "name"));
    if (json_get(f, "folder")) jw_kstr(&w, "folder", field(f, "folder"));
    jw_kstr(&w, "mode", field(f, "mode"));
    jw_obj_end(&w);
    buf u = {0};
    url_id(&u, S.modal_id[0] ? "/api/projects/" : "/api/projects", S.modal_id, NULL);
    net_req("POST", buf_str(&u), w.buf, on_saved, !S.modal_id[0]);
    buf_free(&u);
    jw_free(&w);
}

static void on_project_deleted(int status, jval **body, intptr_t arg) {
    char *id = (char *)arg;
    bool editing = S.modal == M_PROJECT && !strcmp(S.modal_id, id);
    if (status != 200) {
        if (editing) {
            snprintf(S.modal_err, sizeof(S.modal_err), "%s", net_error(status, *body));
            S.dirty |= R_MERR;
        } else toast_add(net_error(status, *body), NULL, true);
    } else {
        if (editing) close_modal();
        if (!strcmp(cur_project(), id)) open_draft("chat");
        toast_add(!strcmp(id, "chat") ? "Chat cleared." : "Project deleted.", NULL, false);
    }
    refetch(F_STATE | F_SESSIONS | F_ASTERS);
    free(id);
}

static void remove_project(const char *id, bool clear) {
    const jval *p = project_get(id);
    const bool is_chat = !strcmp(id, "chat");
    if (!p || clear != is_chat) return;
    char question[600];
    snprintf(question, sizeof(question),
             "%s “%s”?\n\nThis permanently deletes all sessions, attachments, generated session files, "
             "memories, saved permissions and scheduled asters. %s\n\nThis cannot be undone.",
             clear ? "Clear" : "Delete project", json_str(json_get(p, "name"), ""),
             clear ? "The default project will stay." : "Your external work folder and original files will stay.");
    if (!confirm(question)) return;
    buf u = {0};
    url_id(&u, "/api/projects/", id, clear ? "/contents" : NULL);
    net_req("DELETE", buf_str(&u), NULL, on_project_deleted, (intptr_t)strdup(id));
    buf_free(&u);
}

static void a_project_del(const char *v, const jval *f) { remove_project(v, false); }
static void a_project_clear(const char *v, const jval *f) { remove_project(v, true); }

const action_entry project_actions[] = {
    {"project-new", a_project_new},
    {"project-edit", a_project_edit},
    {"project-save", a_project_save},
    {"project-del", a_project_del},
    {"project-clear", a_project_clear},
    {NULL, NULL}
};
