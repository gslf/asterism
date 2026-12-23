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
static void a_undo(const char *v, const jval *f) { session_undo(); }
static void a_approve(const char *v, const jval *f) { session_approve(atoi(v)); }
static void a_answer(const char *v, const jval *f) { session_answer(atoi(v)); }
static void a_goal(const char *v, const jval *f) {
    if (!strcmp(v, "pause") || !strcmp(v, "resume") || !strcmp(v, "drop")) session_goal(v);
}
static void a_search(const char *v, const jval *f) { search_run(v); }
static void a_draft(const char *v, const jval *f) { session_draft(v); }
static void a_edit(const char *v, const jval *f) {
    session_edit(atoi(v));
    S.dirty |= R_HIST;
}
static void a_branch(const char *v, const jval *f) { session_branch(atoi(v)); }
static void a_hit(const char *v, const jval *f) {   // "SESSION:MESSAGE"
    char sid[32];
    const char *colon = strchr(v, ':');
    if (!colon || colon - v >= (long)sizeof(sid)) return;
    snprintf(sid, sizeof(sid), "%.*s", (int)(colon - v), v);
    open_at(sid, atoi(colon + 1));
}
static void a_diff(const char *v, const jval *f) {   // "TURN:I"
    const char *colon = strchr(v, ':');
    if (colon) session_diff(atoi(v), atoi(colon + 1));
}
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

static void a_copy(const char *v, const jval *f) {
    js_op("copy", v);
    toast_add("Copied", NULL, false);
}

/* ---------------- asters ---------------- */

static void a_aster_new(const char *v, const jval *f) { show_modal(M_ASTER, NULL); }
static void a_aster_edit(const char *v, const jval *f) { show_modal(M_ASTER, v); }

static void a_aster_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    static const char *keys[] = {"name", "project", "schedule", "check", "when", "until", "mode", "prompt"};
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

static void on_update(int status, jval **body, intptr_t arg) {
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
    else if (!strcmp(S.update_action, "check")) {
        json_free(S.update_check);
        S.update_check = *body;
        *body = NULL;
    } else {
        char pid[24];
        snprintf(pid, sizeof(pid), "%lld", (long long)json_int(json_get(*body, "pid"), 0));
        js_op(!strcmp(S.update_action, "stop") ? "stopped" : "restart", pid);
    }
    S.update_action[0] = 0;
    S.dirty |= R_UPDATES;
}

static void a_update(const char *v, const jval *f) {
    if (*S.update_action) return;
    if (!strcmp(v, "apply") && !confirm("Install the checked version and restart Asterism? Save any edits first.")) return;
    if (!strcmp(v, "rollback") && !confirm("Restore the previous program version and restart? Models and data stay in place.")) return;
    if (!strcmp(v, "stop") && !confirm("Stop Asterism and its local inference engine?")) return;
    const jval *u = json_get(S.update_check ? S.update_check : S.st, "updates");
    char url[64];
    snprintf(url, sizeof(url), "/api/updates/%s", v);
    snprintf(S.update_action, sizeof(S.update_action), "%s", v);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "version", field(u, !strcmp(v, "rollback") ? "previous" : "latest"));
    jw_obj_end(&w);
    net_req("POST", url, w.buf, on_update, 0);
    jw_free(&w);
    S.dirty |= R_UPDATES;
}

static void on_settings(int status, jval **body, intptr_t arg) {
    if (status != 200) { toast_add(net_error(status, *body), NULL, true); return; }
    toast_add((const char *)arg, NULL, false);
}

static void post_settings(jw *w, const char *done) {
    jw_obj_end(w);
    net_req("POST", "/api/settings", w->buf, on_settings, (intptr_t)done);
    jw_free(w);
}

static void a_engine(const char *v, const jval *f) {
    S.model_id[0] = 0;
    snprintf(S.inference_engine, sizeof(S.inference_engine), "%s", v);
    S.dirty |= R_VIEW | R_CARD;
}

static void a_model_choice(const char *v, const jval *f) {
    snprintf(S.model_id, sizeof(S.model_id), "%s", v);
    S.dirty |= R_VIEW | R_CARD;
}

static void a_model_download(const char *v, const jval *f) {
    if (!confirm("Download the selected model from Hugging Face? Check the size and available disk space first.")) return;
    jw w;
    jw_init(&w);
    jw_val(&w, f);
    net_req("POST", "/api/download", w.buf, on_settings, (intptr_t)"Download started.");
    jw_free(&w);
}

static void a_benchmark(const char *v, const jval *f) {
    net_req("POST", "/api/benchmark", "{}", on_settings, (intptr_t)"Benchmark started.");
}

static void a_model_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "inference_engine", field(f, "inference_engine"));
    jw_kstr(&w, "model_id", field(f, "model_id"));
    post_settings(&w, "Preparing the selected model.");
}

static void a_sampling_save(const char *v, const jval *f) {
    static const char *keys[] = {"temperature", "min_p", "top_p", "top_k"};
    jw w;
    jw_init(&w);
    jw_obj(&w);
    for (int i = 0; i < 4; i++) {
        const char *value = field(f, keys[i]);
        char *end;
        double x = strtod(value, &end);
        if (!*value || *end) {
            jw_free(&w);
            toast_add("Enter a number in every field.", NULL, true);
            return;
        }
        jw_knum(&w, keys[i], x);
    }
    post_settings(&w, "Sampling settings saved.");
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

static void a_tools_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    static const char *keys[] = {"search_url", "whisper", "whisper_model", "mcp"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) jw_kstr(&w, keys[i], field(f, keys[i]));
    post_settings(&w, "Tools saved.");
}

static void a_sandbox_net(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kbool(&w, "sandbox_net", !strcmp(v, "1"));
    post_settings(&w, !strcmp(v, "1") ? "Commands can use the network." : "Commands have no network.");
}

static void on_rule_removed(int status, jval **body, intptr_t arg) {
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
    refetch(F_STATE);
}

static void a_mem_del(const char *v, const jval *f) {   // "SCOPE:ID"
    const char *colon = strchr(v, ':');
    if (!colon) return;
    char scope[32];
    snprintf(scope, sizeof(scope), "%.*s", (int)(colon - v), v);
    buf u = {0};
    url_id(&u, "/api/memory/", scope, "/");
    buf_url(&u, colon + 1);
    net_req("DELETE", buf_str(&u), NULL, on_rule_removed, 0);
    buf_free(&u);
}

static void a_rule_del(const char *v, const jval *f) {   // "PROJECT:N"
    const char *colon = strchr(v, ':');
    if (!colon) return;
    char project[32];
    snprintf(project, sizeof(project), "%.*s", (int)(colon - v), v);
    buf u = {0};
    url_id(&u, "/api/projects/", project, "/allow/");
    buf_s(&u, colon + 1);
    net_req("DELETE", buf_str(&u), NULL, on_rule_removed, 0);
    buf_free(&u);
}

static void a_tg_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "telegram_token", field(f, "token"));
    post_settings(&w, *field(f, "token") ? "Telegram bot saved. Now pair your account." : "Telegram is off.");
}

static void a_remote_save(const char *v, const jval *f) {
    if (!*field(f, "key")) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "remote_key", field(f, "key"));
    post_settings(&w, "Remote key saved.");
}

static void a_remote_off(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "remote_key", "");
    post_settings(&w, "Remote access is off.");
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
        else go_view(V_CHAT);
    } else if (!strcmp(v, "api")) go_view(V_API);
    else if (!strcmp(v, "explore")) go_view(V_EXPLORE);
    else go_view(!strcmp(v, "asters") ? V_ASTERS : !strcmp(v, "settings") ? V_SETTINGS : !strcmp(v, "search") ? V_SEARCH
                                                                                                   : V_MONITOR);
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
    {"send", a_send}, {"stop", a_stop}, {"undo", a_undo}, {"approve", a_approve}, {"answer", a_answer}, {"goal", a_goal}, {"diff", a_diff},
    {"draft", a_draft}, {"edit", a_edit}, {"branch", a_branch}, {"search", a_search}, {"hit", a_hit}, {"mode", a_mode}, {"effort", a_effort},
    {"attach", a_attach}, {"unattach", a_unattach}, {"copy", a_copy},
    {"project-new", a_project_new}, {"project-edit", a_project_edit}, {"project-save", a_project_save},
    {"project-del", a_project_del}, {"rule-del", a_rule_del}, {"mem-del", a_mem_del},
    {"aster-new", a_aster_new}, {"aster-edit", a_aster_edit}, {"aster-save", a_aster_save}, {"aster-del", a_aster_del},
    {"aster-run", a_aster_run}, {"aster-toggle", a_aster_toggle},
    {"engine", a_engine}, {"model-choice", a_model_choice}, {"model-download", a_model_download}, {"model-save", a_model_save}, {"benchmark", a_benchmark},
    {"update", a_update},
    {"sampling-save", a_sampling_save}, {"settings-save", a_settings_save}, {"tg-save", a_tg_save}, {"tg-unpair", a_tg_unpair},
    {"remote-save", a_remote_save}, {"remote-off", a_remote_off}, {"theme", a_theme},
    {"sandbox-net", a_sandbox_net}, {"tools-save", a_tools_save},
    {"api", api_action}, {"explore", explore_action}, {"view", a_view}, {"close", a_close}, {"toast", a_toast}, {"trace", a_trace}, {"noop", a_noop},
};

void app_action(const char *name, const char *value, const char *fields) {
    char err[64];
    jval *f = fields && *fields ? json_parse(fields, strlen(fields), err, sizeof(err)) : NULL;
    for (size_t i = 0; i < sizeof(ACTIONS) / sizeof(ACTIONS[0]); i++)
        if (!strcmp(ACTIONS[i].name, name)) { ACTIONS[i].fn(value ? value : "", f); break; }
    json_free(f);
}
