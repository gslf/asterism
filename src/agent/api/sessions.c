// Session snapshots, turn controls and conversation edits.
#define _GNU_SOURCE
#include "internal.h"
#include "../changes.h"
#include "../events.h"
#include "../goal.h"
#include "../os.h"
#include "../run.h"
#include "../undo.h"

static void session_full(http_conn *c, const session_info *s) {
    uint64_t seq;
    char *msgs, *live = run_snapshot(s->id, &seq, &msgs);
    char *workdir = store_workdir(s), *files = store_files_dir(s->id);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kint(&w, "seq", (int64_t)seq);
    jw_key(&w, "session");
    session_json(&w, s);
    jw_kbool(&w, "busy", live != NULL);
    jw_kint(&w, "undo", undo_latest(s->id));
    jw_key(&w, "changes");
    changes_all_json(&w, s->id);
    jw_key(&w, "goal");
    goal_json(&w, s->id);
    jw_kstr(&w, "workdir", workdir);
    jw_kstr(&w, "files_dir", files);
    jw_key(&w, "messages");
    jw_raw(&w, msgs);
    jw_key(&w, "live");
    jw_raw(&w, live ? live : "null");
    jw_obj_end(&w);
    api_reply(c, 200, &w);
    free(msgs);
    free(live);
    free(workdir);
    free(files);
}

static void sessions_list(http_req *r, http_conn *c) {
    char pid[64] = "";
    api_query(r->query, "project", pid, sizeof(pid));
    session_info *ss;
    int n = store_sessions(*pid ? pid : NULL, &ss);
    jw w;
    jw_init(&w);
    jw_arr(&w);
    for (int i = 0; i < n; i++) session_json(&w, &ss[i]);
    jw_arr_end(&w);
    api_reply(c, 200, &w);
    free(ss);
}

static void session_new(http_req *r, http_conn *c) {
    jval *b = api_body(r);
    session_info s;
    const bool good = store_session_new(json_str(json_get(b, "project"), CHAT_PROJECT), json_str(json_get(b, "title"), NULL), &s);
    json_free(b);
    if (!good) { api_fail(c, 404, "no such project"); return; }
    ev_changed("sessions");
    session_full(c, &s);
}

static void session_update(http_req *r, http_conn *c, session_info *s) {
    jval *b = api_body(r);
    api_set_str(s->title, sizeof(s->title), b, "title");
    api_set_str(s->mode, sizeof(s->mode), b, "mode");
    api_set_str(s->effort, sizeof(s->effort), b, "effort");
    json_free(b);
    if (!mode_valid(s->mode) || !effort_valid(s->effort)) { api_fail(c, 400, "bad mode or effort"); return; }
    if (!store_session_put(s)) { api_fail(c, 500, "cannot save the session"); return; }
    ev_changed("sessions");
    jw w;
    jw_init(&w);
    session_json(&w, s);
    api_reply(c, 200, &w);
}

static int attached_files(const jval *b, const char **files) {
    const jval *fl = json_get(b, "files");
    int nf = 0;
    for (const jval *f = fl && fl->type == JARR ? fl->child : NULL; f && nf < 32; f = f->next)
        if (f->type == JSTR && api_file_name_ok(f->str)) files[nf++] = f->str;
    return nf;
}

static void session_send(http_req *r, http_conn *c, const session_info *s) {
    jval *b = api_body(r);
    const char *files[32];
    int nf = attached_files(b, files);
    char err[256];
    bool queued;
    const bool good = run_send(s->id, json_str(json_get(b, "text"), ""), files, nf, &queued, err, sizeof(err));
    json_free(b);
    if (good) http_send_json(c, 200, queued ? "{\"ok\":true,\"queued\":true}" : "{\"ok\":true,\"queued\":false}");
    else api_fail(c, 409, err);
}

static void session_draft(http_req *r, http_conn *c, const session_info *s) {
    jval *b = api_body(r);
    const char *files[32];
    int nf = attached_files(b, files);
    const bool reading = run_draft(s->id, json_str(json_get(b, "text"), ""), files, nf);
    json_free(b);
    http_send_json(c, 200, reading ? "{\"ok\":true,\"reading\":true}" : "{\"ok\":true,\"reading\":false}");
}

static void session_edit(http_req *r, http_conn *c, const session_info *s) {
    jval *b = api_body(r);
    const char *files[32];
    int nf = attached_files(b, files);
    char err[256];
    const bool good = run_edit(s->id, (int)json_int(json_get(b, "at"), -1), json_str(json_get(b, "text"), ""), files, nf,
                               err, sizeof(err));
    json_free(b);
    if (good) api_ok(c);
    else api_fail(c, 409, err);
}

static void session_branch(http_req *r, http_conn *c, const session_info *s) {
    jval *b = api_body(r);
    char err[256];
    char *out = run_branch(s->id, (int)json_int(json_get(b, "at"), -1), err, sizeof(err));
    json_free(b);
    if (out) http_send_json(c, 200, out);
    else api_fail(c, 409, err);
    free(out);
}

void api_sessions(http_req *r, http_conn *c, char **seg, int nseg) {
    const bool get = !strcmp(r->method, "GET"), post = !strcmp(r->method, "POST");
    if (nseg == 2) {
        if (get) sessions_list(r, c);
        else if (post) session_new(r, c);
        else api_fail(c, 405, "use GET or POST");
        return;
    }
    session_info s;
    if (!store_session_get(seg[2], &s)) { api_fail(c, 404, "no such session"); return; }
    const char *what = nseg > 3 ? seg[3] : "";
    if (!*what && get) session_full(c, &s);
    else if (!*what && post) session_update(r, c, &s);
    else if (!*what && !strcmp(r->method, "DELETE")) {
        if (run_busy(s.id)) { api_fail(c, 409, "the session is busy: stop it first"); return; }
        if (!run_delete_session(s.id)) {
            api_fail(c, 500, "Could not clean up the session. Check for running commands or inaccessible files and retry.");
            return;
        }
        ev_changed("sessions");
        api_ok(c);
    } else if (!strcmp(what, "send") && post) session_send(r, c, &s);
    else if (!strcmp(what, "draft") && post) session_draft(r, c, &s);
    else if (!strcmp(what, "edit") && post) session_edit(r, c, &s);
    else if (!strcmp(what, "branch") && post) session_branch(r, c, &s);
    else if (!strcmp(what, "stop") && post) { run_stop(s.id); api_ok(c); }
    else if (!strcmp(what, "undo") && post) {
        char err[200];
        if (run_undo(s.id, err, sizeof(err))) api_ok(c);
        else api_fail(c, 409, err);
    }
    else if (!strcmp(what, "approve") && post) {
        jval *b = api_body(r);
        const bool done = run_approve(s.id, json_str(json_get(b, "id"), ""), json_bool(json_get(b, "allow"), false),
                                      json_bool(json_get(b, "always"), false));
        json_free(b);
        if (done) api_ok(c);
        else api_fail(c, 404, "no such approval waiting");
    } else if (!strcmp(what, "answer") && post) {
        jval *b = api_body(r);
        const bool done = run_answer(s.id, json_str(json_get(b, "id"), ""), json_str(json_get(b, "text"), ""));
        json_free(b);
        if (done) api_ok(c);
        else api_fail(c, 404, "no such question waiting");
    } else if ((!strcmp(what, "diff") || !strcmp(what, "changed")) && get) {   // ?turn=N&path=P: one of a turn's files
        char turn[16] = "", path[1024] = "", err[300];
        api_query(r->query, "turn", turn, sizeof(turn));
        api_query(r->query, "path", path, sizeof(path));
        if (!strcmp(what, "diff")) {
            char *d = changes_diff(s.id, atoi(turn), path, err, sizeof(err));
            if (!d) { api_fail(c, 404, err); return; }
            jw w;
            jw_init(&w);
            jw_obj(&w);
            jw_kstr(&w, "diff", d);
            jw_obj_end(&w);
            api_reply(c, 200, &w);
            free(d);
            return;
        }
        char *at = changes_after(s.id, atoi(turn), path);
        size_t len;
        char *data = at ? os_read_file(at, &len) : NULL;
        if (!data) api_fail(c, 404, "no such file");
        else http_send(c, 200, api_content_type(path), data, len);
        free(data);
        free(at);
    } else if (!strcmp(what, "files")) api_session_files(r, c, &s, nseg > 4 ? seg[4] : NULL);
    else api_fail(c, 404, "not found");
}
