// Map sidebar and composer actions to session operations.
#include "internal.h"

static void a_open(const char *v, const jval *f) {
    if (!strcmp(v, S.cur)) go_view(V_CHAT);
    else open_session(v);
}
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
    search_run("");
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

const action_entry session_actions[] = {
    {"open", a_open},
    {"new", a_new},
    {"del-session", a_del_session},
    {"fold", a_fold},
    {"unfold", a_unfold},
    {"send", a_send},
    {"stop", a_stop},
    {"undo", a_undo},
    {"approve", a_approve},
    {"answer", a_answer},
    {"goal", a_goal},
    {"diff", a_diff},
    {"draft", a_draft},
    {"edit", a_edit},
    {"branch", a_branch},
    {"search", a_search},
    {"hit", a_hit},
    {"mode", a_mode},
    {"effort", a_effort},
    {"attach", a_attach},
    {"unattach", a_unattach},
    {"copy", a_copy},
    {NULL, NULL}
};
