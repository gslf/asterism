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
}

void close_session(void) {
    json_free(S.sess);
    json_free(S.msgs);
    json_free(S.files);
    S.sess = S.msgs = S.files = NULL;
    S.nmsgs = 0;
    S.cur[0] = S.workdir[0] = S.files_dir[0] = S.err[0] = S.approval[0] = 0;
    S.busy = S.loading = S.creating = false;
    S.cur_seq = 0;
    S.npicks = S.then = 0;
    free(S.send_text);
    S.send_text = NULL;
    live_clear();
}

void open_draft(const char *project) {
    close_session();
    snprintf(S.draft_project, sizeof(S.draft_project), "%s", project && *project ? project : "chat");
    S.draft_mode[0] = S.draft_effort[0] = 0;
    S.view = V_CHAT;
    S.dirty |= R_ALL & ~R_MODAL;
    save_pref("last", "");
    js_op("focus", "#input");
}

/* ---------------- loading a session ---------------- */

// Take the turn in progress from a snapshot. A reply already saved (its text is in the messages) stays in the live
// state until the next model call: it is not drawn twice.
static void take_live(const jval *live) {
    live_clear();
    S.approval[0] = 0;
    if (!live || live->type != JOBJ) return;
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
}

static void take_snapshot(jval *root) {
    json_free(S.sess);
    json_free(S.msgs);
    json_free(S.files);
    S.sess = jtake(root, "session");
    S.msgs = jtake(root, "messages");
    S.files = jtake(root, "files");
    S.nmsgs = S.msgs ? (int)S.msgs->len : 0;
    snprintf(S.cur, sizeof(S.cur), "%s", json_str(json_get(S.sess, "id"), ""));
    snprintf(S.workdir, sizeof(S.workdir), "%s", json_str(json_get(root, "workdir"), ""));
    snprintf(S.files_dir, sizeof(S.files_dir), "%s", json_str(json_get(root, "files_dir"), ""));
    S.cur_seq = (uint64_t)json_int(json_get(root, "seq"), 0);
    S.busy = json_bool(json_get(root, "busy"), false);
    take_live(S.busy ? json_get(root, "live") : NULL);
    S.loading = false;
    S.dirty |= R_SIDE | R_HEAD | R_VIEW | R_CONTROLS | R_ATTACH;
    save_pref("last", S.cur);
    stream_open();   // from the snapshot's position: what happened since comes now
    js_op("bottom", "");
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
    S.view = V_CHAT;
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
    jw_obj_end(&w);
    buf u = {0};
    url_of(&u, "send");
    net_req("POST", buf_str(&u), w.buf, on_sent, 0);
    buf_free(&u);
    jw_free(&w);
    free(S.send_text);
    S.send_text = NULL;
    S.npicks = 0;
    S.dirty |= R_ATTACH;
}

void session_send(const char *text) {
    if (S.busy || S.send_text) { toast_add("Wait for the answer, or press Stop.", NULL, false); return; }
    bool files = false;
    for (int i = 0; i < S.npicks; i++) files |= S.picks[i].state != P_FAILED;
    if (!*text && !files) return;
    S.send_text = strdup(text);
    S.err[0] = 0;
    S.dirty |= R_LIVE;
    js_op("clear", "#input");
    if (S.cur[0]) try_send();
    else create(THEN_SEND);
}

static void post_simple(const char *what, const char *body) {
    buf u = {0};
    url_of(&u, what);
    net_req("POST", buf_str(&u), body, on_sent, 0);
    buf_free(&u);
}

void session_stop(void) { if (S.cur[0]) post_simple("stop", NULL); }

void session_approve(bool allow) {
    if (!S.approval[0]) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "id", S.approval);
    jw_kbool(&w, "allow", allow);
    jw_obj_end(&w);
    post_simple("approve", w.buf);
    jw_free(&w);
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

/* ---------------- files ---------------- */

static void on_files(int status, jval **body, intptr_t arg) {
    if (status != 200 || !*body || (*body)->type != JARR) return;
    json_free(S.files);
    S.files = *body;
    *body = NULL;
    S.dirty |= R_HEAD | (S.modal == M_FILES ? R_MODAL : 0);
}

void load_files(void) {
    if (!S.cur[0]) return;
    buf u = {0};
    url_of(&u, "files");
    net_req("GET", buf_str(&u), NULL, on_files, 0);
    buf_free(&u);
}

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
