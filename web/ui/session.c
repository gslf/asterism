// The open session: opening one, drafts, sending, stopping, approvals and the files attached to the next message.
// A draft is a session that does not exist yet: it is made on the server with the first message or file.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "js.h"
#include "net.h"

enum { THEN_SEND = 1, THEN_UPLOAD = 2 };

static void url_of(buf *b, const char *what) {   // /api/sessions/ID[/what]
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
    close_session();
    snprintf(S.draft_project, sizeof(S.draft_project), "%s", project && *project ? project : "chat");
    S.draft_mode[0] = S.draft_effort[0] = 0;
    go_view(V_CHAT);
    S.dirty |= R_ALL & ~R_MODAL;
    save_pref("last", "");
    js_op("focus", "#input");
}

/* ---------------- loading a session ---------------- */

// Take the turn in progress from a snapshot. A reply already saved (its text is in the messages) stays in the live
// state until the next model call: it is not drawn twice.
static void take_live(jval *live) {
    live_clear();
    question_clear();
    S.approval[0] = 0;
    json_free(S.queued);
    S.queued = NULL;
    if (!live || live->type != JOBJ) return;
    S.queued = jtake(live, "queued");
    S.started = json_num(json_get(live, "started"), now_s());
    buf_s(&S.reasoning, json_str(json_get(live, "reasoning"), ""));
    buf_s(&S.content, json_str(json_get(live, "content"), ""));
    int i = 0;
    for (const jval *c = json_get(live, "calls") ? json_get(live, "calls")->child : NULL; c && i < MAX_CALLS; c = c->next, i++) {
        snprintf(S.calls[i].id, sizeof(S.calls[i].id), "%s", json_str(json_get(c, "id"), ""));
        snprintf(S.calls[i].name, sizeof(S.calls[i].name), "%s", json_str(json_get(c, "name"), ""));
        snprintf(S.calls[i].state, sizeof(S.calls[i].state), "%s", json_str(json_get(c, "state"), "writing"));
        buf_s(&S.calls[i].args, json_str(json_get(c, "args"), ""));
    }
    S.ncalls = i;
    S.saved = json_bool(json_get(live, "saved"), false);
    S.compacting = json_bool(json_get(live, "compacting"), false);
    const jval *pg = json_get(live, "progress");
    S.read_done = (int)json_int(json_get(pg, "done"), 0);
    S.read_total = (int)json_int(json_get(pg, "total"), 0);
    S.read_secs = json_num(json_get(pg, "secs"), 0);
    S.read_at = now_s();
    if (S.saved) { buf_clear(&S.reasoning); buf_clear(&S.content); }
    const jval *a = json_get(live, "approval");
    if (a && a->type == JOBJ) {
        snprintf(S.approval, sizeof(S.approval), "%s", json_str(json_get(a, "id"), ""));
        S.approval_i = (int)json_int(json_get(a, "i"), 0);
        snprintf(S.approval_tool, sizeof(S.approval_tool), "%s", json_str(json_get(a, "tool"), ""));
        snprintf(S.approval_risk, sizeof(S.approval_risk), "%s", json_str(json_get(a, "risk"), ""));
        buf_clear(&S.approval_summary);
        buf_s(&S.approval_summary, json_str(json_get(a, "summary"), ""));
    }
    jval *q = json_get(live, "question");
    if (q && q->type == JOBJ) {
        snprintf(S.question, sizeof(S.question), "%s", json_str(json_get(q, "id"), ""));
        buf_s(&S.question_text, json_str(json_get(q, "text"), ""));
        S.question_options = jtake(q, "options");
    }
}

static void take_snapshot(jval *root) {
    json_free(S.sess);
    json_free(S.msgs);
    S.sess = jtake(root, "session");
    S.msgs = jtake(root, "messages");
    S.nmsgs = S.msgs ? (int)S.msgs->len : 0;
    snprintf(S.cur, sizeof(S.cur), "%s", json_str(json_get(S.sess, "id"), ""));
    snprintf(S.workdir, sizeof(S.workdir), "%s", json_str(json_get(root, "workdir"), ""));
    snprintf(S.files_dir, sizeof(S.files_dir), "%s", json_str(json_get(root, "files_dir"), ""));
    S.cur_seq = (uint64_t)json_int(json_get(root, "seq"), 0);
    S.busy = json_bool(json_get(root, "busy"), false);
    S.undo = (int)json_int(json_get(root, "undo"), -1);
    json_free(S.changes);
    S.changes = jtake(root, "changes");
    S.changes_ver++;
    json_free(S.goal);
    S.goal = jtake(root, "goal");
    if (S.goal && S.goal->type != JOBJ) { json_free(S.goal); S.goal = NULL; }
    take_live(S.busy ? json_get(root, "live") : NULL);
    S.loading = false;
    S.dirty |= R_SIDE | R_HEAD | R_VIEW | R_CONTROLS | R_ATTACH | R_PLAN;
    save_pref("last", S.cur);
    stream_open();   // from the snapshot's position: what happened since comes now
    if (S.reveal >= 0) {   // a search result: its message, not the end
        char id[16];
        snprintf(id, sizeof(id), "m%d", S.reveal);
        js_op("reveal", id);
    } else js_op("bottom", "");
    S.reveal = -1;
    if (S.fill) {   // a branch: the message it parts at, to write again
        js_op("fill", S.fill);
        free(S.fill);
        S.fill = NULL;
    }
}

static void on_session(int status, jval **body, intptr_t arg) {
    const char *id = json_str(json_path(*body, "session.id"), "");
    if (status == 200 && strcmp(id, S.cur)) return;   // the user went elsewhere meanwhile
    if (status != 200) {
        S.loading = false;
        toast_add(net_error(status, *body), NULL, true);
        if (status == 404) open_draft("chat");
        return;
    }
    take_snapshot(*body);
}

void open_session(const char *id) {
    if (strcmp(id, S.cur)) {
        close_session();
        snprintf(S.cur, sizeof(S.cur), "%s", id);
        S.dirty |= R_ALL & ~R_MODAL;
    }
    if (S.view != V_CHAT) go_view(V_CHAT);
    reload_session();
}

void reload_session(void) {
    S.loading = true;
    buf u = {0};
    url_of(&u, NULL);
    net_req("GET", buf_str(&u), NULL, on_session, 0);
    buf_free(&u);
}

/* ---------------- making a draft's session ---------------- */

static void upload(pick *p);
static void try_send(void);

static void go_on(void) {   // the session exists: do what waited for it
    if (S.then & THEN_UPLOAD)
        for (int i = 0; i < S.npicks; i++) if (S.picks[i].state == P_WAIT) upload(&S.picks[i]);
    S.then = 0;
    try_send();
}

static void on_configured(int status, jval **body, intptr_t arg) {
    if (status == 200 && *body) { json_free(S.sess); S.sess = *body; *body = NULL; }
    go_on();
}

static void on_created(int status, jval **body, intptr_t arg) {
    S.creating = false;
    if (status != 200 || !*body) {
        toast_add(net_error(status, *body), NULL, true);
        free(S.send_text);
        S.send_text = NULL;
        S.npicks = S.then = 0;
        S.dirty |= R_ATTACH;
        return;
    }
    take_snapshot(*body);
    if (!S.draft_mode[0] && !S.draft_effort[0]) { go_on(); return; }
    jw w;   // the mode and effort chosen in the draft
    jw_init(&w);
    jw_obj(&w);
    if (S.draft_mode[0]) jw_kstr(&w, "mode", S.draft_mode);
    if (S.draft_effort[0]) jw_kstr(&w, "effort", S.draft_effort);
    jw_obj_end(&w);
    buf u = {0};
    url_of(&u, NULL);
    net_req("POST", buf_str(&u), w.buf, on_configured, 0);
    buf_free(&u);
    jw_free(&w);
}

static void create(int then) {
    S.then |= then;
    if (S.creating) return;
    S.creating = true;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "project", S.draft_project);
    jw_obj_end(&w);
    net_req("POST", "/api/sessions", w.buf, on_created, 0);
    jw_free(&w);
}

/* ---------------- sending ---------------- */

static void on_sent(int status, jval **body, intptr_t arg) {
    if (status == 200) return;
    snprintf(S.err, sizeof(S.err), "%s", net_error(status, *body));
    S.dirty |= R_LIVE;
}

// Send the waiting message once the session exists and no file is still on its way.
static void try_send(void) {
    if (!S.send_text || !S.cur[0]) return;
    for (int i = 0; i < S.npicks; i++) if (S.picks[i].state == P_WAIT || S.picks[i].state == P_UPLOADING) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "text", S.send_text);
    jw_key(&w, "files");
    jw_arr(&w);
    for (int i = 0; i < S.npicks; i++) if (S.picks[i].state == P_READY) jw_str(&w, S.picks[i].name);
    jw_arr_end(&w);
    if (S.edit_at >= 0) jw_kint(&w, "at", S.edit_at);
    jw_obj_end(&w);
    buf u = {0};
    url_of(&u, S.edit_at >= 0 ? "edit" : "send");
    S.edit_at = -1;
    S.draft_sig = 0;
    net_req("POST", buf_str(&u), w.buf, on_sent, 0);
    buf_free(&u);
    jw_free(&w);
    free(S.send_text);
    S.send_text = NULL;
    S.npicks = 0;
    S.dirty |= R_ATTACH;
}

// While a turn runs the message waits for its next step (the server says so with a "queued" event).
void session_send(const char *text) {
    if (S.send_text) { toast_add("The last message is still on its way.", NULL, false); return; }
    bool files = false;
    for (int i = 0; i < S.npicks; i++) files |= S.picks[i].state != P_FAILED;
    if (!*text && !files) return;
    S.send_text = strdup(text);
    S.err[0] = 0;
    S.dirty |= R_LIVE;
    js_op("bottom", "");   // the user sees their message go
    js_op("clear", "#input");
    if (S.cur[0]) try_send();
    else create(THEN_SEND);
}

// The message being typed, with the files attached so far: the engine reads the conversation with it while the user
// writes, so the reply starts at once. Only for an idle session, a message long enough, and once per version.
void session_draft(const char *text) {
    if (!S.cur[0] || S.busy || S.loading || S.edit_at >= 0 || S.send_text) return;
    unsigned sig = 2166136261u;
    int files = 0;
    for (const char *p = text; *p; p++) sig = (sig ^ (unsigned char)*p) * 16777619u;
    for (int i = 0; i < S.npicks; i++)
        if (S.picks[i].state == P_READY) {
            files++;
            for (const char *p = S.picks[i].name; *p; p++) sig = (sig ^ (unsigned char)*p) * 16777619u;
        }
    if ((strlen(text) < 20 && !files) || sig == S.draft_sig) return;
    S.draft_sig = sig;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "text", text);
    jw_key(&w, "files");
    jw_arr(&w);
    for (int i = 0; i < S.npicks; i++) if (S.picks[i].state == P_READY) jw_str(&w, S.picks[i].name);
    jw_arr_end(&w);
    jw_obj_end(&w);
    buf u = {0};
    url_of(&u, "draft");
    net_req("POST", buf_str(&u), w.buf, NULL, 0);
    buf_free(&u);
    jw_free(&w);
}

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
    url_of(&u, "branch");
    net_req("POST", buf_str(&u), body, on_branched, 0);
    buf_free(&u);
}

static void post_simple(const char *what, const char *body) {
    buf u = {0};
    url_of(&u, what);
    net_req("POST", buf_str(&u), body, on_sent, 0);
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

static void on_found(int status, jval **body, intptr_t n) {
    if ((int)n != S.query_n) return;   // an older query
    json_free(S.found);
    S.found = status == 200 && *body && (*body)->type == JARR ? *body : json_parse("[]", 2, NULL, 0);
    if (S.found == *body) *body = NULL;
    S.dirty |= R_FOUND;
}

void search_run(const char *query) {
    snprintf(S.query, sizeof(S.query), "%s", query);
    json_free(S.found);
    S.found = NULL;
    S.query_n++;
    S.dirty |= R_FOUND;
    if (!S.query[0]) return;
    buf u = {0};
    buf_s(&u, "/api/search?q=");
    buf_url(&u, S.query);
    net_req("GET", buf_str(&u), NULL, on_found, S.query_n);
    buf_free(&u);
}

void open_at(const char *id, int message) {
    S.reveal = message;
    open_session(id);
}

void question_clear(void) {
    S.question[0] = 0;
    buf_clear(&S.question_text);
    json_free(S.question_options);
    S.question_options = NULL;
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
    url_of(&u, NULL);
    net_req("POST", buf_str(&u), w.buf, on_set, 0);
    buf_free(&u);
    jw_free(&w);
}

static void on_deleted(int status, jval **body, intptr_t was_open) {
    if (status != 200) { toast_add(net_error(status, *body), NULL, true); return; }
    if (was_open) open_draft(cur_project());
}

void session_delete(const char *id) {
    const char *q = "Delete this session, its messages and its files?";
    if (!js_confirm(q, (int)strlen(q))) return;
    buf u = {0};
    buf_s(&u, "/api/sessions/");
    buf_url(&u, id);
    net_req("DELETE", buf_str(&u), NULL, on_deleted, !strcmp(id, S.cur));
    buf_free(&u);
}

/* ---------------- attachments ---------------- */

static pick *pick_by_slot(int slot) {
    for (int i = 0; i < S.npicks; i++) if (S.picks[i].slot == slot) return &S.picks[i];
    return NULL;
}

static void on_uploaded(int status, jval **body, intptr_t slot) {
    pick *p = pick_by_slot((int)slot);
    if (!p) return;
    p->state = status == 200 ? P_READY : P_FAILED;
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
    S.dirty |= R_ATTACH;
    try_send();
}

static void upload(pick *p) {
    p->state = P_UPLOADING;
    buf u = {0};
    url_of(&u, "files?name=");
    buf_url(&u, p->name);
    net_upload(buf_str(&u), p->slot, on_uploaded, p->slot);
    buf_free(&u);
}

void app_pick(int slot, const char *name, double size) {
    if (S.view != V_CHAT) return;
    if (S.npicks == MAX_PICKS) { toast_add("That is enough files for one message.", NULL, false); return; }
    for (int i = 0; i < S.npicks; i++)   // the same name again replaces it
        if (!strcmp(S.picks[i].name, name)) memmove(&S.picks[i], &S.picks[i + 1], sizeof(pick) * (size_t)(--S.npicks - i));
    pick *p = &S.picks[S.npicks++];
    p->slot = slot;
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->size = size;
    p->state = P_WAIT;
    S.dirty |= R_ATTACH;
    if (S.cur[0]) upload(p);
    else create(THEN_UPLOAD);
}

void pick_drop(const char *name) {
    for (int i = 0; i < S.npicks; i++) {
        if (strcmp(S.picks[i].name, name)) continue;
        if (S.picks[i].state == P_READY) {   // it is in the session's files: take it away again
            buf u = {0};
            url_of(&u, "files/");
            buf_url(&u, name);
            net_req("DELETE", buf_str(&u), NULL, NULL, 0);
            buf_free(&u);
        }
        memmove(&S.picks[i], &S.picks[i + 1], sizeof(pick) * (size_t)(--S.npicks - i));
        S.dirty |= R_ATTACH;
        return;
    }
}
