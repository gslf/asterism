// Load a session snapshot and reconcile it with live events.
#include "internal.h"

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

void session_snapshot(jval *root) {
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
    S.dirty |= R_SIDE | R_HEAD;
    S.dirty |= R_THREAD | R_CONTROLS | R_ATTACH | R_PLAN;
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
    session_snapshot(*body);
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
    session_url(&u, NULL);
    net_req("GET", buf_str(&u), NULL, on_session, 0);
    buf_free(&u);
}
