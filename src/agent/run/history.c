// Edit, branch and undo turns using saved message boundaries.
#define _GNU_SOURCE
#include "internal.h"

static bool user_turn_at(const jval *msgs, int at) {
    const jval *m = at >= 0 ? json_at(msgs, (size_t)at) : NULL;
    return m && !strcmp(json_str(json_get(m, "role"), ""), "user") && !json_bool(json_get(m, "compact"), false) &&
           !json_bool(json_get(m, "event"), false) && !json_bool(json_get(m, "steer"), false) &&
           !json_bool(json_get(m, "note"), false) && !json_bool(json_get(m, "undo"), false);
}

static void emit_rewound(const char *sid, int at) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "rewound");
    jw_kstr(&w, "session", sid);
    jw_kint(&w, "at", at);
    jw_obj_end(&w);
    turn_emit(sid, &w);
}

bool run_edit(const char *sid, int at, const char *text, const char *const *files, int nfiles, char *err, size_t errlen) {
    session_info s;
    if (!store_session_get(sid, &s)) { snprintf(err, errlen, "there is no session %s", sid); return false; }
    if (!*text && !nfiles) { snprintf(err, errlen, "the message is empty"); return false; }
    pthread_mutex_lock(&runner.mu);
    jval *msgs = store_messages(sid);
    const char *no = runner.switching || !*runner.url ? "the inference engine is unavailable" : runner.down ? "the server is stopping" : turn_find(sid) ? "the session is busy: stop it first"
                   : !user_turn_at(msgs, at) ? "that is not a message of yours" : NULL;
    json_free(msgs);
    if (no) {
        pthread_mutex_unlock(&runner.mu);
        snprintf(err, errlen, "%s", no);
        return false;
    }
    store_truncate(sid, at);
    undo_forget_from(sid, at);
    emit_rewound(sid, at);
    turn_emit_undo(sid);
    char *msg = turn_user_message(sid, text, files, nfiles, false);
    run *r = turn_new_run(sid, msg);
    pthread_mutex_unlock(&runner.mu);
    free(msg);
    turn_touch_session(&s, "");
    return turn_launch(r, err, errlen);
}

char *run_branch(const char *sid, int at, char *err, size_t errlen) {
    jval *msgs = store_messages(sid);
    const jval *m = user_turn_at(msgs, at) ? json_at(msgs, (size_t)at) : NULL;
    char *out = NULL;
    session_info b;
    if (!m) snprintf(err, errlen, "that is not a message of yours");
    else if (!store_branch(sid, at, &b)) snprintf(err, errlen, "cannot make the branch");
    else {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        const char *text = json_str(json_get(m, "content"), ""), *note = json_get(m, "files") ? strstr(text, "[Attached, in ") : NULL;
        size_t n = note ? (size_t)(note - text) : strlen(text);
        while (n && (text[n - 1] == '\n' || text[n - 1] == ' ')) n--;   // the files stay in the folder; the text alone
        jw_kstr(&w, "id", b.id);
        jw_key(&w, "text");
        jw_strn(&w, text, n);
        jw_obj_end(&w);
        out = w.buf;
        ev_changed("sessions");
    }
    json_free(msgs);
    return out;
}

bool run_undo(const char *sid, char *err, size_t errlen) {
    const int latest = undo_latest(sid);
    pthread_mutex_lock(&runner.mu);   // no turn starts meanwhile
    bool ok = !turn_find(sid);
    if (!ok) snprintf(err, errlen, "the session is busy: stop it first");
    int turn;
    char *what = ok ? undo_last(sid, &turn, err, errlen) : NULL;
    if (what) {
        char *text = tool_printf("[The user undid the file changes of the turn that started at message %d: %s.]", turn, what);
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "role", "user");
        jw_kstr(&w, "content", text);
        jw_kbool(&w, "undo", true);
        jw_kint(&w, "t", (int64_t)(os_time()));
        jw_obj_end(&w);
        turn_save_locked(sid, w.buf, NULL);
        jw_free(&w);
        free(text);
        free(what);
        turn_emit_undo(sid);
    } else ok = false;
    pthread_mutex_unlock(&runner.mu);
    if (ok) {   // that turn's changes are gone
        char *changed = turn_changes_event(sid, latest);
        ev_emit(sid, changed);
        free(changed);
    }
    return ok;
}
