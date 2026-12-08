// What the user's clicks do. An element with data-a="name" (and data-v="value") calls the action of that name;
// inside a data-form element the form's fields come along as a JSON object. To add a control: draw it with a
// data-a, and add a line to ACTIONS.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "js.h"
#include "net.h"

static const char *field(const jval *f, const char *name) { return json_str(json_get(f, name), ""); }

static bool confirm(const char *q) { return js_confirm(q, (int)strlen(q)) == 1; }

static void url_id(buf *b, const char *base, const char *id, const char *tail) {
    buf_s(b, base);
    buf_url(b, id);
    if (tail) buf_s(b, tail);
}

/* ---------------- dialogs ---------------- */

static void show_modal(modal_id m, const char *id) {
    S.modal = m;
    snprintf(S.modal_id, sizeof(S.modal_id), "%s", id ? id : "");
    S.modal_err[0] = 0;
    S.dirty |= R_MODAL;
}

static void close_modal(void) { show_modal(M_NONE, NULL); }

// a dialog's save: close it, or show the server's complaint in it
static void on_saved(int status, jval **body, intptr_t open_new_project) {
    if (status != 200) {
        snprintf(S.modal_err, sizeof(S.modal_err), "%s", net_error(status, *body));
        S.dirty |= R_MERR;
        return;
    }
    close_modal();
    if (open_new_project) open_draft(json_str(json_get(*body, "id"), "chat"));
}

static void on_done(int status, jval **body, intptr_t arg) {   // the change comes back as an event
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
}

/* ---------------- projects ---------------- */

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
    if (status != 200) { toast_add(net_error(status, *body), NULL, true); return; }
    close_modal();
    if (!strcmp(cur_project(), S.modal_id) || !S.cur[0]) open_draft("chat");
}

static void a_project_del(const char *v, const jval *f) {
    if (!confirm("Delete this project, its sessions and its asters? Its work folder stays as it is.")) return;
    buf u = {0};
    url_id(&u, "/api/projects/", v, NULL);
    net_req("DELETE", buf_str(&u), NULL, on_project_deleted, 0);
    buf_free(&u);
}

/* ---------------- sessions ---------------- */

static void a_open(const char *v, const jval *f) { open_session(v); }
static void a_new(const char *v, const jval *f) { open_draft(v); }
static void a_del_session(const char *v, const jval *f) { session_delete(v); }
static void a_send(const char *v, const jval *f) { session_send(field(f, "text")); }
static void a_stop(const char *v, const jval *f) { session_stop(); }
static void a_approve(const char *v, const jval *f) { session_approve(!strcmp(v, "1")); }
static void a_mode(const char *v, const jval *f) { session_set("mode", v); }
static void a_effort(const char *v, const jval *f) { session_set("effort", v); }
static void a_attach(const char *v, const jval *f) { js_op("pick", ""); }
static void a_unattach(const char *v, const jval *f) { pick_drop(v); }

static void a_fold(const char *v, const jval *f) {
    idset_put(&S.folded, v, !idset_has(&S.folded, v));
    S.dirty |= R_SIDE;
}

static void a_unfold(const char *v, const jval *f) {
    idset_put(&S.unfolded, v, !idset_has(&S.unfolded, v));
    S.dirty |= R_SIDE;
}

static void a_files(const char *v, const jval *f) {
    show_modal(M_FILES, NULL);
    load_files();
}

static void a_file_del(const char *v, const jval *f) {
    if (!confirm("Delete this file?")) return;
    buf u = {0};
    url_id(&u, "/api/sessions/", S.cur, "/files/");
    buf_url(&u, v);
    net_req("DELETE", buf_str(&u), NULL, on_done, 0);
    buf_free(&u);
    refetch(F_FILES);
}

/* ---------------- asters ---------------- */

static void a_aster_new(const char *v, const jval *f) { show_modal(M_ASTER, NULL); }
static void a_aster_edit(const char *v, const jval *f) { show_modal(M_ASTER, v); }

static void a_aster_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    static const char *keys[] = {"name", "project", "schedule", "check", "when", "mode", "prompt"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) jw_kstr(&w, keys[i], field(f, keys[i]));
    jw_kbool(&w, "enabled", json_bool(json_get(f, "enabled"), true));
    jw_obj_end(&w);
    buf u = {0};
    url_id(&u, S.modal_id[0] ? "/api/asters/" : "/api/asters", S.modal_id, NULL);
    net_req("POST", buf_str(&u), w.buf, on_saved, 0);
    buf_free(&u);
    jw_free(&w);
}

static void a_aster_del(const char *v, const jval *f) {
    if (!confirm("Delete this aster? The sessions of its past runs stay.")) return;
    buf u = {0};
    url_id(&u, "/api/asters/", v, NULL);
    net_req("DELETE", buf_str(&u), NULL, on_done, 0);
    buf_free(&u);
    close_modal();
}

static void on_ran(int status, jval **body, intptr_t arg) {
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
    else toast_add("The aster is running.", NULL, false);
}

static void a_aster_run(const char *v, const jval *f) {
    buf u = {0};
    url_id(&u, "/api/asters/", v, "/run");
    net_req("POST", buf_str(&u), NULL, on_ran, 0);
    buf_free(&u);
}

static void a_aster_toggle(const char *v, const jval *f) {
    bool on = true;
    for (const jval *a = S.asters ? S.asters->child : NULL; a; a = a->next)
        if (!strcmp(json_str(json_get(a, "id"), ""), v)) on = json_bool(json_get(a, "enabled"), true);
    buf u = {0};
    url_id(&u, "/api/asters/", v, NULL);
    net_req("POST", buf_str(&u), on ? "{\"enabled\":false}" : "{\"enabled\":true}", on_done, 0);
    buf_free(&u);
}

/* ---------------- settings ---------------- */

static void on_settings(int status, jval **body, intptr_t arg) {
    if (status != 200) { toast_add(net_error(status, *body), NULL, true); return; }
    toast_add((const char *)arg, NULL, false);
}

static void post_settings(jw *w, const char *done) {
    jw_obj_end(w);
    net_req("POST", "/api/settings", w->buf, on_settings, (intptr_t)done);
    jw_free(w);
}

static void a_settings_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "mode", field(f, "mode"));
    jw_kstr(&w, "effort", field(f, "effort"));
    jw_kint(&w, "context", atoi(field(f, "context")));
    post_settings(&w, "Settings saved.");
}

static void a_tg_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "telegram_token", field(f, "token"));
    post_settings(&w, *field(f, "token") ? "Telegram bot saved. Now pair your account." : "Telegram is off.");
}

static void a_tg_unpair(const char *v, const jval *f) {
    if (!confirm("Unpair your Telegram account? You can pair again with a new code.")) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kbool(&w, "telegram_unpair", true);
    post_settings(&w, "Telegram unpaired.");
}

static void a_theme(const char *v, const jval *f) {
    snprintf(S.theme, sizeof(S.theme), "%s", v);
    js_op("theme", v);
    save_pref("theme", v);
}

/* ---------------- the rest ---------------- */

static void a_view(const char *v, const jval *f) {
    if (!strcmp(v, "chat")) {
        if (S.cur[0]) open_session(S.cur);
        else open_draft(S.draft_project);
    } else go_view(!strcmp(v, "asters") ? V_ASTERS : !strcmp(v, "settings") ? V_SETTINGS : V_MONITOR);
}

static void a_close(const char *v, const jval *f) { if (S.modal) close_modal(); }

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

typedef void (*action_fn)(const char *value, const jval *fields);

static const struct {
    const char *name;
    action_fn fn;
} ACTIONS[] = {
    {"open", a_open}, {"new", a_new}, {"del-session", a_del_session}, {"fold", a_fold}, {"unfold", a_unfold},
    {"send", a_send}, {"stop", a_stop}, {"approve", a_approve}, {"mode", a_mode}, {"effort", a_effort},
    {"attach", a_attach}, {"unattach", a_unattach}, {"files", a_files}, {"file-del", a_file_del},
    {"project-new", a_project_new}, {"project-edit", a_project_edit}, {"project-save", a_project_save},
    {"project-del", a_project_del},
    {"aster-new", a_aster_new}, {"aster-edit", a_aster_edit}, {"aster-save", a_aster_save}, {"aster-del", a_aster_del},
    {"aster-run", a_aster_run}, {"aster-toggle", a_aster_toggle},
    {"settings-save", a_settings_save}, {"tg-save", a_tg_save}, {"tg-unpair", a_tg_unpair}, {"theme", a_theme},
    {"view", a_view}, {"close", a_close}, {"toast", a_toast}, {"trace", a_trace}, {"noop", a_noop},
};

void app_action(const char *name, const char *value, const char *fields) {
    char err[64];
    jval *f = fields && *fields ? json_parse(fields, strlen(fields), err, sizeof(err)) : NULL;
    for (size_t i = 0; i < sizeof(ACTIONS) / sizeof(ACTIONS[0]); i++)
        if (!strcmp(ACTIONS[i].name, name)) { ACTIONS[i].fn(value ? value : "", f); break; }
    json_free(f);
}
