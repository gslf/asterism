// Ownership and lifetime of the open conversation or unsaved draft.
#include "session/internal.h"

void session_url(buf *b, const char *what) {   // /api/sessions/ID[/what]
    buf_s(b, "/api/sessions/");
    buf_url(b, S.cur);
    if (what) buf_f(b, "/%s", what);
}

/* ---------------- what is open ---------------- */

const char *cur_project(void) {
    if (!S.cur[0]) return S.draft_project;
    const jval *s = session_get(S.cur);
    return json_str(json_get(s ? s : S.sess, "project"), "chat");
}

const char *cur_value(const char *key) {
    if (S.cur[0]) {
        const jval *s = session_get(S.cur);
        return json_str(json_get(s ? s : S.sess, key), "");
    }
    if (!strcmp(key, "mode"))
        return S.draft_mode[0] ? S.draft_mode : json_str(json_get(project_get(S.draft_project), "mode"), setting("mode"));
    if (!strcmp(key, "effort")) return S.draft_effort[0] ? S.draft_effort : setting("effort");
    return "";
}

int message_owner(int k) {
    const jval *t = json_at(S.msgs, (size_t)k);
    const char *id = json_str(json_get(t, "tool_call_id"), NULL);
    int i = 0, owner = -1;
    for (const jval *m = S.msgs ? S.msgs->child : NULL; id && m && i < k; m = m->next, i++)
        for (const jval *c = json_get(m, "tool_calls") ? json_get(m, "tool_calls")->child : NULL; c; c = c->next)
            if (!strcmp(json_str(json_get(c, "id"), ""), id)) owner = i;
    return owner;
}

void live_clear(void) {
    buf_clear(&S.reasoning);
    buf_clear(&S.content);
    for (int i = 0; i < MAX_CALLS; i++) {
        buf_free(&S.calls[i].args);
        memset(&S.calls[i], 0, sizeof(live_call));
    }
    S.ncalls = 0;
    S.saved = false;
    S.read_done = S.read_total = 0;
}

void close_session(void) {
    json_free(S.sess);
    json_free(S.msgs);
    json_free(S.queued);
    S.sess = S.msgs = S.queued = NULL;
    S.nmsgs = 0;
    S.cur[0] = S.workdir[0] = S.files_dir[0] = S.err[0] = S.approval[0] = 0;
    S.busy = S.loading = S.creating = S.compacting = false;
    S.undo = S.edit_at = -1;
    S.draft_sig = 0;
    json_free(S.changes);
    S.changes = NULL;
    S.changes_ver++;
    json_free(S.goal);
    S.goal = NULL;
    S.diff_turn = -1;
    S.cur_seq = 0;
    S.npicks = S.then = 0;
    free(S.send_text);
    S.send_text = NULL;
    live_clear();
    question_clear();
    js_op("forget", "");   // the details opened or closed belong to the session left
}

void open_draft(const char *project) {
    // project may point into the session record that close_session releases.
    if (project != S.draft_project)
        snprintf(S.draft_project, sizeof(S.draft_project), "%s", project && *project ? project : "chat");
    close_session();
    S.draft_mode[0] = S.draft_effort[0] = 0;
    go_view(V_CHAT);
    S.dirty |= R_ALL & ~R_MODAL;
    save_pref("last", "");
    js_op("focus", "#input");
}

void question_clear(void) {
    S.question[0] = 0;
    buf_clear(&S.question_text);
    json_free(S.question_options);
    S.question_options = NULL;
}

static void on_deleted(int status, jval **body, intptr_t arg) {
    char *id = (char *)arg;
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
    else if (!strcmp(id, S.cur)) open_draft(cur_project());
    free(id);
}

void session_delete(const char *id) {
    const char *q = "Delete this session, its messages, attachments, generated files and undo history? "
                    "Background commands will stop. Files shared with other branches and files in the project work folder will stay.";
    if (!js_confirm(q, (int)strlen(q))) return;
    buf u = {0};
    buf_s(&u, "/api/sessions/");
    buf_url(&u, id);
    net_req("DELETE", buf_str(&u), NULL, on_deleted, (intptr_t)strdup(id));
    buf_free(&u);
}
