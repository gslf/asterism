// Edit, branch and steer the current session, including approvals and undo.
#include "internal.h"

// the text of message k as the user wrote it: without the note about where its files are
static void user_text(int k, buf *out) {
    const jval *m = json_at(S.msgs, (size_t)k);
    const char *text = json_str(json_get(m, "content"), "");
    size_t n = strlen(text);
    const char *note = json_get(m, "files") ? strstr(text, "[Attached, in ") : NULL;
    if (note) n = (size_t)(note - text);
    while (n && (text[n - 1] == '\n' || text[n - 1] == ' ')) n--;
    buf_put(out, text, n);
}

void session_edit(int k) {
    if (k < 0 || S.busy) {
        if (S.edit_at >= 0) js_op("clear", "#input");
        S.edit_at = -1;
        S.dirty |= R_ATTACH;
        return;
    }
    buf t = {0};
    user_text(k, &t);
    S.edit_at = k;
    S.dirty |= R_ATTACH;
    js_op("fill", buf_str(&t));
    buf_free(&t);
}

static void on_branched(int status, jval **body, intptr_t arg) {
    if (status != 200 || !*body) { toast_add(net_error(status, *body), NULL, true); return; }
    free(S.fill);
    S.fill = strdup(json_str(json_get(*body, "text"), ""));
    open_session(json_str(json_get(*body, "id"), ""));
}

void session_branch(int k) {
    if (!S.cur[0]) return;
    char body[48];
    snprintf(body, sizeof(body), "{\"at\":%d}", k);
    buf u = {0};
    session_url(&u, "branch");
    net_req("POST", buf_str(&u), body, on_branched, 0);
    buf_free(&u);
}

static void post_simple(const char *what, const char *body) {
    buf u = {0};
    session_url(&u, what);
    net_req("POST", buf_str(&u), body, session_sent, 0);
    buf_free(&u);
}

void session_stop(void) { if (S.cur[0]) post_simple("stop", NULL); }
void session_undo(void) { if (S.cur[0]) post_simple("undo", NULL); }

// pause, resume or drop the session's long goal: the "/goal" command
void session_goal(const char *what) {
    if (!S.cur[0]) return;
    char text[32];
    snprintf(text, sizeof(text), "/goal %s", what);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    post_simple("send", w.buf);
    jw_free(&w);
}

void session_approve(int answer) {
    if (!S.approval[0]) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "id", S.approval);
    jw_kbool(&w, "allow", answer > 0);
    jw_kbool(&w, "always", answer == 2);
    jw_obj_end(&w);
    post_simple("approve", w.buf);
    jw_free(&w);
}

void session_answer(int option) {
    const jval *o = json_at(S.question_options, (size_t)option);
    if (!S.question[0] || !o) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "id", S.question);
    jw_kstr(&w, "text", json_str(o, ""));
    jw_obj_end(&w);
    post_simple("answer", w.buf);
    jw_free(&w);
}

static void on_diff(int status, jval **body, intptr_t turn) {
    if (S.diff_turn != (int)turn) return;   // closed meanwhile
    if (status == 200) buf_s(&S.diff, json_str(json_get(*body, "diff"), ""));
    else snprintf(S.diff_err, sizeof(S.diff_err), "%s", net_error(status, *body));
    if (status == 200 && !S.diff.n) snprintf(S.diff_err, sizeof(S.diff_err), "No changes in the text");
    redraw_message(changes_anchor((int)turn));
}

void session_diff(int turn, int i) {
    char key[16];
    snprintf(key, sizeof(key), "%d", turn);
    const jval *f = json_at(json_get(S.changes, key), (size_t)i);
    if (!f) return;
    const char *path = json_str(json_get(f, "path"), "");
    const bool same = S.diff_turn == turn && !strcmp(S.diff_path, path);
    if (S.diff_turn >= 0) redraw_message(changes_anchor(S.diff_turn));
    buf_clear(&S.diff);
    S.diff_err[0] = 0;
    S.diff_turn = same ? -1 : turn;
    if (same) return;
    snprintf(S.diff_path, sizeof(S.diff_path), "%s", path);
    redraw_message(changes_anchor(turn));
    if (strcmp(json_str(json_get(f, "kind"), ""), "text")) return;   // nothing to compare: the file opens instead
    buf u = {0};
    buf_s(&u, "/api/sessions/");
    buf_url(&u, S.cur);
    buf_f(&u, "/diff?turn=%d&path=", turn);
    buf_url(&u, path);
    net_req("GET", buf_str(&u), NULL, on_diff, turn);
    buf_free(&u);
}

static void on_set(int status, jval **body, intptr_t arg) {
    if (status != 200 || !*body) { toast_add(net_error(status, *body), NULL, true); return; }
    json_free(S.sess);
    S.sess = *body;
    *body = NULL;
    S.dirty |= R_CONTROLS | R_HEAD;
}

void session_set(const char *key, const char *value) {
    if (!S.cur[0]) {   // a draft keeps it until its session is made
        snprintf(!strcmp(key, "mode") ? S.draft_mode : S.draft_effort, sizeof(S.draft_mode), "%s", value);
        S.dirty |= R_CONTROLS;
        return;
    }
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, key, value);
    jw_obj_end(&w);
    buf u = {0};
    session_url(&u, NULL);
    net_req("POST", buf_str(&u), w.buf, on_set, 0);
    buf_free(&u);
    jw_free(&w);
}
