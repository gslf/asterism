// Server events (see src/agent/api.c, run.c): each changes the state and marks what to draw again.
// Every event has a number. An event counts once for the page (lists, toasts) and once for the open session
// (the reply being written); numbers already applied are skipped, since the stream may repeat them.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"

static int last_assistant(void) {
    int k = 0, last = -1;
    for (const jval *m = S.msgs ? S.msgs->child : NULL; m; m = m->next, k++)
        if (!strcmp(json_str(json_get(m, "role"), ""), "assistant")) last = k;
    return last;
}

// the open turn's calls changed: they are drawn in the live area, or in the saved reply's cards
static void calls_changed(void) {
    if (S.saved) redraw_message(last_assistant());
    else S.dirty |= R_LIVE;
}

static void append(buf *b, const char *s) { if (s) buf_s(b, s); }

static void on_message(jval *ev) {
    const int n = (int)json_int(json_get(ev, "n"), -1);
    if (!S.msgs || n < S.nmsgs) return;      // already here
    if (n > S.nmsgs) { open_session(S.cur); return; }   // one went missing: load the session again
    jval *m = jtake(ev, "message");
    if (!m) return;
    jpush(S.msgs, m);
    S.nmsgs++;
    if (S.append_from < 0) S.append_from = n;
    const char *role = json_str(json_get(m, "role"), "");
    if (!strcmp(role, "assistant") || json_bool(json_get(m, "compact"), false)) {   // the reply is saved: its text leaves the live area
        buf_clear(&S.reasoning);
        buf_clear(&S.content);
        S.saved = true;
        S.dirty |= R_LIVE;
    } else if (!strcmp(role, "tool")) {
        int owner = message_owner(n);
        if (owner >= 0) redraw_message(owner);
        if (json_get(m, "plan")) S.dirty |= R_PLAN;
    } else if (!strcmp(role, "user")) {
        S.err[0] = 0;
        S.dirty |= R_LIVE | R_PLAN;
    }
}

static void session_event(const char *type, jval *ev) {
    if (!strcmp(type, "message")) on_message(ev);
    else if (!strcmp(type, "compacting")) {
        S.compacting = json_bool(json_get(ev, "on"), false);
        S.dirty |= R_LIVE;
    } else if (!strcmp(type, "progress")) {
        if (S.saved) live_clear();   // the next model call
        S.read_done = (int)json_int(json_get(ev, "done"), 0);
        S.read_total = (int)json_int(json_get(ev, "total"), 0);
        S.read_secs = json_num(json_get(ev, "secs"), 0);
        S.read_at = now_s();
        S.dirty |= R_STATUS;
    } else if (!strcmp(type, "delta")) {
        if (S.saved) live_clear();   // the next model call
        S.read_total = 0;
        append(&S.reasoning, json_str(json_get(ev, "r"), NULL));
        append(&S.content, json_str(json_get(ev, "c"), NULL));
        S.dirty |= R_LIVE;
    } else if (!strcmp(type, "call")) {
        const int i = (int)json_int(json_get(ev, "i"), -1);
        if (i < 0 || i >= MAX_CALLS) return;
        if (S.saved) live_clear();
        S.read_total = 0;
        live_call *c = &S.calls[i];
        if (i >= S.ncalls) S.ncalls = i + 1;
        if (!c->id[0]) snprintf(c->id, sizeof(c->id), "%s", json_str(json_get(ev, "id"), ""));
        if (!c->name[0]) snprintf(c->name, sizeof(c->name), "%s", json_str(json_get(ev, "name"), ""));
        if (!c->state[0]) snprintf(c->state, sizeof(c->state), "writing");
        append(&c->args, json_str(json_get(ev, "a"), NULL));
        S.dirty |= R_LIVE;
    } else if (!strcmp(type, "tool")) {
        const int i = (int)json_int(json_get(ev, "i"), -1);
        if (i < 0 || i >= MAX_CALLS) return;
        snprintf(S.calls[i].state, sizeof(S.calls[i].state), "%s", json_str(json_get(ev, "state"), ""));
        calls_changed();
    } else if (!strcmp(type, "approval")) {
        if (json_bool(json_get(ev, "pending"), false)) {
            snprintf(S.approval, sizeof(S.approval), "%s", json_str(json_get(ev, "id"), ""));
            snprintf(S.approval_tool, sizeof(S.approval_tool), "%s", json_str(json_get(ev, "tool"), ""));
            snprintf(S.approval_risk, sizeof(S.approval_risk), "%s", json_str(json_get(ev, "risk"), ""));
            S.approval_i = (int)json_int(json_get(ev, "i"), 0);
            buf_clear(&S.approval_summary);
            append(&S.approval_summary, json_str(json_get(ev, "summary"), ""));
        } else if (!strcmp(S.approval, json_str(json_get(ev, "id"), ""))) S.approval[0] = 0;
        S.dirty |= R_LIVE;
        calls_changed();
    } else if (!strcmp(type, "question")) {
        question_clear();
        if (json_bool(json_get(ev, "pending"), false)) {
            snprintf(S.question, sizeof(S.question), "%s", json_str(json_get(ev, "id"), ""));
            buf_s(&S.question_text, json_str(json_get(ev, "text"), ""));
            S.question_options = jtake(ev, "options");
        }
        S.dirty |= R_LIVE;
        calls_changed();
    } else if (!strcmp(type, "changes")) {   // one turn's changed files, all of them
        char key[16];
        const int turn = (int)json_int(json_get(ev, "turn"), -1);
        snprintf(key, sizeof(key), "%d", turn);
        redraw_message(changes_anchor(turn));   // where they were shown, and below where they go now
        if (!S.changes) S.changes = json_parse("{}", 2, NULL, 0);
        json_free(jtake(S.changes, key));
        jval *files = jtake(ev, "files");
        if (files && files->len) {
            free(files->key);
            files->key = strdup(key);
            jpush(S.changes, files);
        } else json_free(files);
        S.changes_ver++;
        redraw_message(changes_anchor(turn));
    } else if (!strcmp(type, "goal")) {
        json_free(S.goal);
        S.goal = jtake(ev, "goal");
        if (S.goal && S.goal->type != JOBJ) { json_free(S.goal); S.goal = NULL; }
        S.dirty |= R_PLAN;
    } else if (!strcmp(type, "rewound")) {   // an earlier message was edited: the rest is gone
        open_session(S.cur);
    } else if (!strcmp(type, "undo")) {
        S.undo = (int)json_int(json_get(ev, "turn"), -1);
        S.dirty |= R_HIST;
    } else if (!strcmp(type, "busy")) {
        S.busy = json_bool(json_get(ev, "busy"), false);
        S.dirty |= R_HIST;   // the undo button shows only between turns
        if (S.busy) S.started = now_s();
        else {
            live_clear();
            question_clear();
            S.approval[0] = 0;
            json_free(S.queued);
            S.queued = NULL;
        }
        S.dirty |= R_LIVE | R_CONTROLS | R_PLAN;
    } else if (!strcmp(type, "queued")) {   // the messages waiting for the next step, all of them
        json_free(S.queued);
        S.queued = jtake(ev, "messages");
        S.dirty |= R_LIVE;
    } else if (!strcmp(type, "error")) {
        snprintf(S.err, sizeof(S.err), "%s", json_str(json_get(ev, "text"), ""));
        S.dirty |= R_LIVE;
    }
}

static const char *title_of(const char *sid) {
    const char *t = json_str(json_get(session_get(sid), "title"), "");
    return *t ? t : "A session";
}

static void page_event(const char *type, const jval *ev, const char *sid, bool mine) {
    char text[600];
    if (!strcmp(type, "busy")) {
        idset_put(&S.running, sid, json_bool(json_get(ev, "busy"), false));
        S.dirty |= R_SIDE;
    } else if (!strcmp(type, "approval")) {
        const bool pending = json_bool(json_get(ev, "pending"), false);
        idset_put(&S.waiting, sid, pending);
        S.dirty |= R_SIDE;
        if (pending && !mine) {
            snprintf(text, sizeof(text), "%.200s is waiting for your approval.", title_of(sid));
            toast_add(text, sid, false);
        }
    } else if (!strcmp(type, "question")) {
        const bool pending = json_bool(json_get(ev, "pending"), false);
        idset_put(&S.waiting, sid, pending);
        S.dirty |= R_SIDE;
        if (pending && !mine) {
            snprintf(text, sizeof(text), "%.200s has a question.", title_of(sid));
            toast_add(text, sid, false);
        }
    } else if (!strcmp(type, "notify")) {
        toast_add(json_str(json_get(ev, "text"), ""), sid, false);
    } else if (!strcmp(type, "error") && !mine) {
        snprintf(text, sizeof(text), "%.120s: %.300s", title_of(sid), json_str(json_get(ev, "text"), ""));
        toast_add(text, sid, true);
    } else if (!strcmp(type, "changed")) {
        const char *what = json_str(json_get(ev, "what"), "");
        refetch(!strcmp(what, "sessions") ? F_SESSIONS : !strcmp(what, "asters") ? F_ASTERS : F_STATE);
    }
}

void app_event(const char *json) {
    char err[64];
    jval *ev = json_parse(json, strlen(json), err, sizeof(err));
    if (!ev) return;
    const char *type = json_str(json_get(ev, "type"), "");
    if (!strcmp(type, "reset")) {   // the page fell too far behind: load everything again
        refetch(F_STATE | F_SESSIONS | F_ASTERS);
        if (S.cur[0]) open_session(S.cur);
        json_free(ev);
        return;
    }
    const uint64_t seq = (uint64_t)json_int(json_get(ev, "seq"), 0);
    const char *sid = json_str(json_get(ev, "session"), "");
    const bool mine = S.cur[0] && !strcmp(sid, S.cur);
    if (seq > S.glob_seq) {
        S.glob_seq = seq;
        page_event(type, ev, sid, mine);
    }
    if (mine && !S.loading && seq > S.cur_seq) {
        S.cur_seq = seq;
        session_event(type, ev);
    }
    json_free(ev);
}
