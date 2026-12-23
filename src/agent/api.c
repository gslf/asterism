// The agent's HTTP API, used by the web UI and by `asterism chat`. JSON in, JSON out; /api/events streams events.
//   GET  /api/state                          projects, settings, Telegram, what is running
//   POST /api/settings                       {mode, effort, context, sandbox_net, telegram_token, telegram_unpair,
//                                             search_url, whisper, whisper_model, mcp (the text of mcp.json),
//                                             remote_key ("" = this computer only)}
//   POST /api/login                          {key}: another computer, with the remote key; sets the cookie
//   POST /api/projects                       {name, folder, mode}       POST|DELETE /api/projects/ID
//   DELETE /api/projects/ID/allow/N          forget a call allowed for good
//   DELETE /api/memory/SCOPE/ID              forget a memory (SCOPE: global or a project id)
//   GET  /api/sessions[?project=ID]          POST /api/sessions {project, title}
//   GET  /api/sessions/ID                    the session, its messages and files, the turn in progress
//   POST|DELETE /api/sessions/ID             {title, mode, effort}
//   POST /api/sessions/ID/send               {text, files}    .../stop    .../approve {id, allow, always}    .../undo
//                                            text "/goal TEXT|pause|resume|drop": the session's long goal
//   POST /api/sessions/ID/draft              {text, files}: the message being typed, read ahead by the engine
//   POST /api/sessions/ID/edit               {at, text, files}: message `at` again, the rest dropped; a turn starts
//   POST /api/sessions/ID/branch             {at}: a new session with the messages before `at` -> {id, text}
//   POST /api/sessions/ID/answer             {id, text}: the answer to the model's question
//   GET  /api/sessions/ID/diff?turn=N&path=P one of a turn's changed files: its diff; .../changed?... the file itself
//   GET  /api/sessions/ID/files[/NAME]       POST .../files?name=NAME (raw body)    DELETE .../files/NAME
//   GET  /api/search?q=WORDS                 the messages of every session that hold all the words
//   GET  /api/asters                         POST /api/asters {...}   POST|DELETE /api/asters/ID   POST .../ID/run
//   GET  /api/events?after=SEQ&session=ID    server-sent events
//   POST /api/night                          the night work now (night.h)
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../util.h"
#include "../runtime.h"
#include "../openai.h"
#include "../server.h"
#include "../update.h"
#include <unistd.h>
#include "../explore.h"
#include <pthread.h>
#include "allow.h"
#include "changes.h"
#include "api.h"
#include "diary.h"
#include "mcp.h"
#include "memory.h"
#include "night.h"
#include "skills.h"
#include "asters.h"
#include "events.h"
#include "goal.h"
#include "os.h"
#include "run.h"
#include "sandbox.h"
#include "store.h"
#include "undo.h"
#include "telegram.h"
#include "tools/tools.h"

static void reply(http_conn *c, int status, jw *w) {
    http_send_json(c, status, w->buf);
    jw_free(w);
}

static void fail(http_conn *c, int status, const char *msg) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "error", msg);
    jw_obj_end(&w);
    reply(c, status, &w);
}

static void ok(http_conn *c) { http_send_json(c, 200, "{\"ok\":true}"); }

static int hexval(char h) { return h >= '0' && h <= '9' ? h - '0' : (h | 32) >= 'a' && (h | 32) <= 'f' ? (h | 32) - 'a' + 10 : -1; }

static void url_decode(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (*s == '%' && hexval(s[1]) >= 0 && hexval(s[2]) >= 0) { *o++ = (char)(hexval(s[1]) * 16 + hexval(s[2])); s += 2; }
        else *o++ = *s == '+' ? ' ' : *s;
    }
    *o = 0;
}

static bool query(const char *q, const char *key, char *out, size_t n) {
    size_t kl = strlen(key);
    for (const char *p = q; p && *p; p = strchr(p, '&') ? strchr(p, '&') + 1 : NULL) {
        if (strncmp(p, key, kl) || p[kl] != '=') continue;
        size_t vl = strcspn(p + kl + 1, "&");
        snprintf(out, n, "%.*s", (int)(vl < n ? vl : n - 1), p + kl + 1);
        url_decode(out);
        return true;
    }
    return false;
}

static jval *body(http_req *r) {
    char err[64];
    jval *v = r->body_len ? json_parse(r->body, r->body_len, err, sizeof(err)) : NULL;
    if (v && v->type != JOBJ) { json_free(v); v = NULL; }
    if (!v) v = json_parse("{}", 2, err, sizeof(err));
    return v;
}

static void set_str(char *dst, size_t n, const jval *b, const char *key) {
    const jval *v = json_get(b, key);
    if (v && v->type == JSTR) snprintf(dst, n, "%s", v->str);
}

// a file name of a session: no folders, not "." or ".."
static bool name_ok(const char *n) {
    return *n && strlen(n) < 200 && !strchr(n, '/') && !strchr(n, '\\') && strcmp(n, ".") && strcmp(n, "..");
}

/* ---------------- state and settings ---------------- */

static void model_action(http_req *r, http_conn *c, runtime_action action, jval *b) {
    const char *engine = json_str(json_get(b, "inference_engine"), "");
    const char *id = json_str(json_get(b, "model_id"), "");
    if (strncmp(r->remote, "127.", 4)) fail(c, 403, "model management is local only");
    else if (action != MEASURE && !catalog_find(engine, id)) fail(c, 400, "unknown engine or model");
    else {
        const char *error = runtime_submit(action, engine, id);
        if (error) fail(c, 409, error);
        else ok(c);
    }
    json_free(b);
}

static void updates(http_req *r, http_conn *c, const char *action) {
    char type[100];
    if (strncmp(r->remote, "127.", 4) || !http_header(r, "Content-Type", type, sizeof(type)) ||
        strncasecmp(type, "application/json", 16) || (type[16] && type[16] != ';')) {
        fail(c, 403, "Use Settings on the server computer.");
        return;
    }
    jval *b = body(r);
    bool exiting = false;
    const char *error = update_action(action, json_str(json_get(b, "version"), ""), &exiting);
    json_free(b);
    if (error) { fail(c, 409, error); return; }
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kint(&w, "pid", getpid());
    if (!exiting) update_state(&w);
    jw_obj_end(&w);
    if (exiting) http_conn_close_after(c);
    reply(c, 200, &w);
    if (exiting) server_request_exit(strcmp(action, "stop") != 0);
}

static void state(http_req *r, http_conn *c) {
    settings st;
    settings_get(&st);
    project *ps;
    int n = store_projects(&ps);
    char *tg = tg_status_json(), *busy = run_active_json();
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "version", ASTERISM_VERSION);
    jw_kint(&w, "seq", (int64_t)ev_last());
    runtime_state(&w);
    if (!strncmp(r->remote, "127.", 4)) update_state(&w);
    jw_kstr(&w, "data", store_root());
    jw_kstr(&w, "home", os_home());
    jw_key(&w, "busy");
    jw_raw(&w, busy);
    jw_key(&w, "settings");
    jw_obj(&w);
    jw_kstr(&w, "inference_engine", st.inference_engine);
    jw_kstr(&w, "model_id", st.model_id);
    jw_kstr(&w, "mode", st.mode);
    jw_kstr(&w, "effort", st.effort);
    sampling_fields(&w, &st, NULL, NULL);
    jw_kint(&w, "context", st.context);
    jw_kbool(&w, "sandbox_net", st.sandbox_net);
    jw_kstr(&w, "search_url", st.search_url);
    jw_kstr(&w, "whisper", st.whisper);
    jw_kstr(&w, "whisper_model", st.whisper_model);
    jw_kbool(&w, "remote", st.remote_key[0] != 0);   // the key itself is not shown
    char *mcp = mcp_config_text();
    jw_kstr(&w, "mcp", mcp);
    free(mcp);
    jw_obj_end(&w);
    jw_key(&w, "mcp");
    mcp_status_json(&w);
    jw_kbool(&w, "sandbox", sandbox_ready());
    jw_key(&w, "telegram");
    jw_raw(&w, tg);
    jw_key(&w, "projects");
    jw_arr(&w);
    for (int i = 0; i < n; i++) project_json(&w, &ps[i]);
    jw_arr_end(&w);
    jw_key(&w, "allow");   // the calls allowed for good, by project
    jw_obj(&w);
    for (int i = 0; i < n; i++) {
        char *rules = allow_json(ps[i].id);
        jw_key(&w, ps[i].id);
        jw_raw(&w, rules);
        free(rules);
    }
    jw_obj_end(&w);
    const char **scopes = malloc(sizeof(char *) * ((size_t)n + 1));   // what the model remembers, by scope
    scopes[0] = "global";
    for (int i = 0; i < n; i++) scopes[i + 1] = ps[i].id;
    char *mem = memory_json(scopes, n + 1);
    free(scopes);
    jw_key(&w, "memory");
    jw_raw(&w, mem);
    free(mem);
    skill *sk;
    const int nsk = skills_find(&sk);
    jw_key(&w, "skills");
    jw_arr(&w);
    for (int i = 0; i < nsk; i++) {
        jw_obj(&w);
        jw_kstr(&w, "name", sk[i].name);
        jw_kstr(&w, "description", sk[i].description);
        jw_kstr(&w, "dir", sk[i].dir);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    free(sk);
    jw_obj_end(&w);
    reply(c, 200, &w);
    free(ps);
    free(tg);
    free(busy);
}

static void set_settings(http_req *r, http_conn *c) {
    jval *b = body(r);
    settings st;
    settings_get(&st);
    if (json_get(b, "inference_engine") || json_get(b, "model_id")) {
        model_action(r, c, ACTIVATE, b);
        return;
    }
    bool tuning = json_get(b, "temperature") || json_get(b, "min_p") || json_get(b, "top_p") || json_get(b, "top_k");
    if (tuning && !sampling_update(&st, b)) {
        json_free(b);
        fail(c, 400, "Expected temperature 0–2, min_p 0–1, top_p above 0 up to 1 and integer top_k 0–1024.");
        return;
    }
    set_str(st.mode, sizeof(st.mode), b, "mode");
    set_str(st.effort, sizeof(st.effort), b, "effort");
    const jval *ctx = json_get(b, "context");
    if (ctx && ctx->type == JNUM) st.context = (int)ctx->num;
    const jval *net = json_get(b, "sandbox_net");
    if (net && net->type == JBOOL) st.sandbox_net = net->b;
    const jval *tok = json_get(b, "telegram_token");
    if (tok && tok->type == JSTR && strcmp(tok->str, st.tg_token)) {   // a new bot: pair again
        snprintf(st.tg_token, sizeof(st.tg_token), "%s", tok->str);
        st.tg_owner = 0;
    }
    if (json_bool(json_get(b, "telegram_unpair"), false)) st.tg_owner = 0;
    set_str(st.search_url, sizeof(st.search_url), b, "search_url");
    set_str(st.whisper, sizeof(st.whisper), b, "whisper");
    set_str(st.whisper_model, sizeof(st.whisper_model), b, "whisper_model");
    const jval *rk = json_get(b, "remote_key");
    if (rk && rk->type == JSTR) {
        size_t ok_chars = strspn(rk->str, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.");
        if (rk->len && (rk->len < 12 || rk->len >= sizeof(st.remote_key) || ok_chars != rk->len)) {
            json_free(b);
            fail(c, 400, "the key needs at least 12 letters, digits, - _ or .");
            return;
        }
        snprintf(st.remote_key, sizeof(st.remote_key), "%s", rk->str);
    }
    const jval *mcp = json_get(b, "mcp");
    char err[300];
    if (mcp && mcp->type == JSTR) {
        char *now = mcp_config_text();
        const bool same = !strcmp(now, mcp->str);
        free(now);
        if (!same && !mcp_config_set(mcp->str, err, sizeof(err))) {
            json_free(b);
            fail(c, 400, err);
            return;
        }
    }
    json_free(b);
    if (st.search_url[0] && strncmp(st.search_url, "http://", 7) && strncmp(st.search_url, "https://", 8)) {
        fail(c, 400, "the search address must start with http:// or https://");
        return;
    }
    if (!mode_valid(st.mode) || !effort_valid(st.effort) || st.context < 4096) { fail(c, 400, "bad mode, effort or context"); return; }
    if (!settings_put(&st)) { fail(c, 500, "cannot save the settings"); return; }
    if (tuning && !runtime_retune()) {
        fail(c, 409, "Settings saved. Reactivate Ollama to apply min_p and top_k.");
        ev_changed("settings");
        return;
    }
    ev_changed("settings");
    state(r, c);
}

/* ---------------- projects ---------------- */

static bool project_fields(project *p, const jval *b, char *err, size_t n) {
    set_str(p->name, sizeof(p->name), b, "name");
    set_str(p->mode, sizeof(p->mode), b, "mode");
    const jval *f = json_get(b, "folder");
    if (f && f->type == JSTR) {
        if (!*f->str) p->folder[0] = 0;
        else {
            char *abs = os_abspath(f->str, os_home());
            snprintf(p->folder, sizeof(p->folder), "%s", abs);
            char *parent = strdup(abs), *slash = strrchr(parent, '/');
            if (slash && slash != parent) *slash = 0;
            bool made = os_is_dir(abs) || (os_is_dir(parent) && os_mkdirs(abs));   // a new folder, in one that exists
            free(parent);
            free(abs);
            if (!made) { snprintf(err, n, "the folder %s does not exist", p->folder); return false; }
        }
    }
    while (p->name[0] == ' ') memmove(p->name, p->name + 1, strlen(p->name));
    if (!p->name[0]) { snprintf(err, n, "a project needs a name"); return false; }
    if (!mode_valid(p->mode)) { snprintf(err, n, "mode must be manual, auto or full"); return false; }
    return true;
}

static void projects(http_req *r, http_conn *c, const char *id) {
    char err[1200];
    project p;
    if (!id) {   // POST /api/projects
        memset(&p, 0, sizeof(p));
        store_new_id('p', p.id);
        settings st;
        settings_get(&st);
        snprintf(p.mode, sizeof(p.mode), "%s", st.mode);
        p.created = os_time();
    } else if (!store_project_get(id, &p)) { fail(c, 404, "no such project"); return; }
    if (!strcmp(r->method, "DELETE")) {
        session_info *ss;
        int n = store_sessions(p.id, &ss);
        for (int i = 0; i < n; i++) run_stop(ss[i].id);
        free(ss);
        asters_delete_project(p.id);
        allow_delete_project(p.id);
        memory_delete_scope(p.id);
        diary_delete(p.id);
        if (!store_project_delete(p.id)) { fail(c, 400, "the Chat project cannot be deleted"); return; }
        ev_changed("projects");
        ev_changed("sessions");
        ok(c);
        return;
    }
    jval *b = body(r);
    bool good = project_fields(&p, b, err, sizeof(err));
    json_free(b);
    if (good && !strcmp(p.id, CHAT_PROJECT) && p.folder[0]) { good = false; snprintf(err, sizeof(err), "Chat has no folder"); }
    if (!good) { fail(c, 400, err); return; }
    if (!store_project_put(&p)) { fail(c, 500, "cannot save the project"); return; }
    ev_changed("projects");
    jw w;
    jw_init(&w);
    project_json(&w, &p);
    reply(c, 200, &w);
}

/* ---------------- sessions ---------------- */

static void files_json(jw *w, const char *sid) {
    char *dir = store_files_dir(sid);
    int n;
    char **names = os_list(dir, &n);
    jw_arr(w);
    for (int i = 0; i < n; i++) {
        char path[4400];
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (os_is_dir(path)) continue;
        jw_obj(w);
        jw_kstr(w, "name", names[i]);
        jw_kint(w, "size", os_size(path));
        jw_obj_end(w);
    }
    jw_arr_end(w);
    os_free_list(names, n);
    free(dir);
}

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
    reply(c, 200, &w);
    free(msgs);
    free(live);
    free(workdir);
    free(files);
}

static void sessions_list(http_req *r, http_conn *c) {
    char pid[64] = "";
    query(r->query, "project", pid, sizeof(pid));
    session_info *ss;
    int n = store_sessions(*pid ? pid : NULL, &ss);
    jw w;
    jw_init(&w);
    jw_arr(&w);
    for (int i = 0; i < n; i++) session_json(&w, &ss[i]);
    jw_arr_end(&w);
    reply(c, 200, &w);
    free(ss);
}

static void session_new(http_req *r, http_conn *c) {
    jval *b = body(r);
    session_info s;
    const bool good = store_session_new(json_str(json_get(b, "project"), CHAT_PROJECT), json_str(json_get(b, "title"), NULL), &s);
    json_free(b);
    if (!good) { fail(c, 404, "no such project"); return; }
    ev_changed("sessions");
    session_full(c, &s);
}

static void session_update(http_req *r, http_conn *c, session_info *s) {
    jval *b = body(r);
    set_str(s->title, sizeof(s->title), b, "title");
    set_str(s->mode, sizeof(s->mode), b, "mode");
    set_str(s->effort, sizeof(s->effort), b, "effort");
    json_free(b);
    if (!mode_valid(s->mode) || !effort_valid(s->effort)) { fail(c, 400, "bad mode or effort"); return; }
    if (!store_session_put(s)) { fail(c, 500, "cannot save the session"); return; }
    ev_changed("sessions");
    jw w;
    jw_init(&w);
    session_json(&w, s);
    reply(c, 200, &w);
}

static void session_send(http_req *r, http_conn *c, const session_info *s) {
    jval *b = body(r);
    const jval *fl = json_get(b, "files");
    const char *files[32];
    int nf = 0;
    for (const jval *f = fl && fl->type == JARR ? fl->child : NULL; f && nf < 32; f = f->next)
        if (f->type == JSTR && name_ok(f->str)) files[nf++] = f->str;
    char err[256];
    bool queued;
    const bool good = run_send(s->id, json_str(json_get(b, "text"), ""), files, nf, &queued, err, sizeof(err));
    json_free(b);
    if (good) http_send_json(c, 200, queued ? "{\"ok\":true,\"queued\":true}" : "{\"ok\":true,\"queued\":false}");
    else fail(c, 409, err);
}

static void session_draft(http_req *r, http_conn *c, const session_info *s) {
    jval *b = body(r);
    const jval *fl = json_get(b, "files");
    const char *files[32];
    int nf = 0;
    for (const jval *f = fl && fl->type == JARR ? fl->child : NULL; f && nf < 32; f = f->next)
        if (f->type == JSTR && name_ok(f->str)) files[nf++] = f->str;
    const bool reading = run_draft(s->id, json_str(json_get(b, "text"), ""), files, nf);
    json_free(b);
    http_send_json(c, 200, reading ? "{\"ok\":true,\"reading\":true}" : "{\"ok\":true,\"reading\":false}");
}

static void session_edit(http_req *r, http_conn *c, const session_info *s) {
    jval *b = body(r);
    const jval *fl = json_get(b, "files");
    const char *files[32];
    int nf = 0;
    for (const jval *f = fl && fl->type == JARR ? fl->child : NULL; f && nf < 32; f = f->next)
        if (f->type == JSTR && name_ok(f->str)) files[nf++] = f->str;
    char err[256];
    const bool good = run_edit(s->id, (int)json_int(json_get(b, "at"), -1), json_str(json_get(b, "text"), ""), files, nf,
                               err, sizeof(err));
    json_free(b);
    if (good) ok(c);
    else fail(c, 409, err);
}

static void session_branch(http_req *r, http_conn *c, const session_info *s) {
    jval *b = body(r);
    char err[256];
    char *out = run_branch(s->id, (int)json_int(json_get(b, "at"), -1), err, sizeof(err));
    json_free(b);
    if (out) http_send_json(c, 200, out);
    else fail(c, 409, err);
    free(out);
}

static const char *content_type(const char *name) {
    const char *dot = strrchr(name, '.');
    static const char *map[][2] = {
        {"png", "image/png"}, {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"gif", "image/gif"}, {"webp", "image/webp"},
        {"pdf", "application/pdf"}, {"json", "application/json"}, {"txt", "text/plain; charset=utf-8"},
        {"md", "text/plain; charset=utf-8"}, {"csv", "text/plain; charset=utf-8"}, {"log", "text/plain; charset=utf-8"},
        {"c", "text/plain; charset=utf-8"}, {"h", "text/plain; charset=utf-8"}, {"py", "text/plain; charset=utf-8"},
        {"js", "text/plain; charset=utf-8"}, {"sh", "text/plain; charset=utf-8"}, {"html", "text/plain; charset=utf-8"}};
    for (size_t i = 0; dot && i < sizeof(map) / sizeof(map[0]); i++)
        if (!strcasecmp(dot + 1, map[i][0])) return map[i][1];
    return "application/octet-stream";   // never served as a page: a file must not run scripts here
}

static void session_files(http_req *r, http_conn *c, const session_info *s, const char *name) {
    char *dir = store_files_dir(s->id), path[4400];
    const bool get = !strcmp(r->method, "GET");
    char qname[256] = "";
    if (!name && !get) query(r->query, "name", qname, sizeof(qname));
    const char *n = name ? name : qname;
    snprintf(path, sizeof(path), "%s/%s", dir, n);
    if (!name && get) {
        jw w;
        jw_init(&w);
        files_json(&w, s->id);
        reply(c, 200, &w);
    } else if (!name_ok(n)) fail(c, 400, "bad file name");
    else if (get) {
        size_t len;
        char *data = os_is_dir(path) ? NULL : os_read_file(path, &len);
        if (!data) fail(c, 404, "no such file");
        else http_send(c, 200, content_type(n), data, len);
        free(data);
    } else if (!strcmp(r->method, "DELETE")) {
        if (remove(path) == 0) ok(c);
        else fail(c, 404, "no such file");
    } else {   // POST: upload
        os_mkdirs(dir);
        if (!os_write_file(path, r->body, r->body_len)) fail(c, 500, "cannot save the file");
        else ok(c);
    }
    free(dir);
}

static void sessions(http_req *r, http_conn *c, char **seg, int nseg) {
    const bool get = !strcmp(r->method, "GET"), post = !strcmp(r->method, "POST");
    if (nseg == 2) {
        if (get) sessions_list(r, c);
        else if (post) session_new(r, c);
        else fail(c, 405, "use GET or POST");
        return;
    }
    session_info s;
    if (!store_session_get(seg[2], &s)) { fail(c, 404, "no such session"); return; }
    const char *what = nseg > 3 ? seg[3] : "";
    if (!*what && get) session_full(c, &s);
    else if (!*what && post) session_update(r, c, &s);
    else if (!*what && !strcmp(r->method, "DELETE")) {
        if (run_busy(s.id)) { fail(c, 409, "the session is busy: stop it first"); return; }
        store_session_delete(s.id);
        ev_changed("sessions");
        ok(c);
    } else if (!strcmp(what, "send") && post) session_send(r, c, &s);
    else if (!strcmp(what, "draft") && post) session_draft(r, c, &s);
    else if (!strcmp(what, "edit") && post) session_edit(r, c, &s);
    else if (!strcmp(what, "branch") && post) session_branch(r, c, &s);
    else if (!strcmp(what, "stop") && post) { run_stop(s.id); ok(c); }
    else if (!strcmp(what, "undo") && post) {
        char err[200];
        if (run_undo(s.id, err, sizeof(err))) ok(c);
        else fail(c, 409, err);
    }
    else if (!strcmp(what, "approve") && post) {
        jval *b = body(r);
        const bool done = run_approve(s.id, json_str(json_get(b, "id"), ""), json_bool(json_get(b, "allow"), false),
                                      json_bool(json_get(b, "always"), false));
        json_free(b);
        if (done) ok(c);
        else fail(c, 404, "no such approval waiting");
    } else if (!strcmp(what, "answer") && post) {
        jval *b = body(r);
        const bool done = run_answer(s.id, json_str(json_get(b, "id"), ""), json_str(json_get(b, "text"), ""));
        json_free(b);
        if (done) ok(c);
        else fail(c, 404, "no such question waiting");
    } else if ((!strcmp(what, "diff") || !strcmp(what, "changed")) && get) {   // ?turn=N&path=P: one of a turn's files
        char turn[16] = "", path[1024] = "", err[300];
        query(r->query, "turn", turn, sizeof(turn));
        query(r->query, "path", path, sizeof(path));
        if (!strcmp(what, "diff")) {
            char *d = changes_diff(s.id, atoi(turn), path, err, sizeof(err));
            if (!d) { fail(c, 404, err); return; }
            jw w;
            jw_init(&w);
            jw_obj(&w);
            jw_kstr(&w, "diff", d);
            jw_obj_end(&w);
            reply(c, 200, &w);
            free(d);
            return;
        }
        char *at = changes_after(s.id, atoi(turn), path);
        size_t len;
        char *data = at ? os_read_file(at, &len) : NULL;
        if (!data) fail(c, 404, "no such file");
        else http_send(c, 200, content_type(path), data, len);
        free(data);
        free(at);
    } else if (!strcmp(what, "files")) session_files(r, c, &s, nseg > 4 ? seg[4] : NULL);
    else fail(c, 404, "not found");
}

/* ---------------- asters ---------------- */

static void asters(http_req *r, http_conn *c, char **seg, int nseg) {
    const bool get = !strcmp(r->method, "GET"), post = !strcmp(r->method, "POST");
    char err[400], id[32];
    if (nseg == 2 && get) {
        aster *all;
        int n = asters_list(&all);
        jw w;
        jw_init(&w);
        jw_arr(&w);
        for (int i = 0; i < n; i++) aster_json(&w, &all[i]);
        jw_arr_end(&w);
        reply(c, 200, &w);
        asters_free(all, n);
        return;
    }
    if (nseg == 4 && post && !strcmp(seg[3], "run")) {
        if (aster_run_now(seg[2], err, sizeof(err))) ok(c);
        else fail(c, 404, err);
        return;
    }
    if (nseg == 3 && !strcmp(r->method, "DELETE")) {
        if (aster_delete(seg[2])) ok(c);
        else fail(c, 404, "no such aster");
        return;
    }
    if ((nseg == 2 || nseg == 3) && post) {
        jval *b = body(r);
        const bool good = aster_set(nseg == 3 ? seg[2] : NULL, b, id, err, sizeof(err));
        json_free(b);
        aster a;
        if (!good || !aster_get(id, &a)) { fail(c, 400, err); return; }
        jw w;
        jw_init(&w);
        aster_json(&w, &a);
        reply(c, 200, &w);
        aster_clear(&a);
        return;
    }
    fail(c, 404, "not found");
}

/* ---------------- events ---------------- */

static void events(http_req *r, http_conn *c) {
    char after[32] = "", sid[64] = "";
    query(r->query, "after", after, sizeof(after));
    query(r->query, "session", sid, sizeof(sid));
    uint64_t seq = *after ? strtoull(after, NULL, 10) : ev_last();
    if (!http_sse_begin(c)) return;
    while (http_conn_alive(c)) {
        char *ev = ev_next(seq, *sid ? sid : NULL, 15000, &seq);
        bool sent = ev ? http_sse_data(c, ev) : http_write_raw(c, ": ping\n\n", 8);   // pings find closed connections
        free(ev);
        if (!sent) break;
    }
}

/* ---------------- search ---------------- */

#define FOUND_MAX 60       // results, at most
#define FOUND_PER 5        // results per session, at most

// where every word of the query is in text (ASCII case ignored): the first word's place, or -1
static long find_words(const char *text, char words[][64], int nw) {
    long first = -1;
    for (int i = 0; i < nw; i++) {
        const char *at = os_find_nocase(text, words[i]);
        if (!at) return -1;
        if (!i) first = at - text;
    }
    return first;
}

// a piece of text around position at, on one line, cut at character boundaries
static void snippet(jw *w, const char *text, long at) {
    const size_t n = strlen(text);
    size_t from = at > 50 ? (size_t)at - 50 : 0, to = (size_t)at + 110 < n ? (size_t)at + 110 : n;
    while (from > 0 && ((unsigned char)text[from] & 0xC0) == 0x80) from--;
    while (to < n && ((unsigned char)text[to] & 0xC0) == 0x80) to++;
    char *s = tool_printf("%s%.*s%s", from ? "…" : "", (int)(to - from), text + from, to < n ? "…" : "");
    for (char *p = s; *p; p++) if (*p == '\n' || *p == '\t' || *p == '\r') *p = ' ';
    jw_kstr(w, "text", s);
    free(s);
}

static void search(http_req *r, http_conn *c) {
    char q[256] = "", words[8][64];
    query(r->query, "q", q, sizeof(q));
    int nw = 0;
    char *save;
    for (char *t = strtok_r(q, " \t", &save); t && nw < 8; t = strtok_r(NULL, " \t", &save))
        snprintf(words[nw++], sizeof(words[0]), "%s", t);
    jw w;
    jw_init(&w);
    jw_arr(&w);
    session_info *ss;
    const int n = nw ? store_sessions(NULL, &ss) : 0;
    int found = 0;
    for (int i = 0; i < n && found < FOUND_MAX; i++) {   // newest sessions first
        int here = 0;
        const long t = find_words(ss[i].title, words, nw);
        if (t >= 0) {
            jw_obj(&w);
            jw_kstr(&w, "session", ss[i].id);
            jw_kstr(&w, "title", ss[i].title);
            jw_kstr(&w, "project", ss[i].project);
            jw_kint(&w, "n", -1);
            jw_kstr(&w, "text", "");
            jw_obj_end(&w);
            here++, found++;
        }
        jval *msgs = store_messages(ss[i].id);
        int k = 0;
        for (const jval *m = msgs->child; m && here < FOUND_PER && found < FOUND_MAX; m = m->next, k++) {
            const char *role = json_str(json_get(m, "role"), "");
            if ((strcmp(role, "user") && strcmp(role, "assistant")) || json_bool(json_get(m, "note"), false) ||
                json_bool(json_get(m, "compact"), false))
                continue;
            const char *text = json_str(json_get(m, "content"), "");
            const long at = find_words(text, words, nw);
            if (at < 0) continue;
            jw_obj(&w);
            jw_kstr(&w, "session", ss[i].id);
            jw_kstr(&w, "title", ss[i].title);
            jw_kstr(&w, "project", ss[i].project);
            jw_kint(&w, "n", k);
            jw_kstr(&w, "role", role);
            snippet(&w, text, at);
            jw_obj_end(&w);
            here++, found++;
        }
        json_free(msgs);
    }
    if (nw) free(ss);
    jw_arr_end(&w);
    reply(c, 200, &w);
}

/* ---------------- dispatch ---------------- */

void api_handle(http_req *r, http_conn *c) {
    char path[1024];
    snprintf(path, sizeof(path), "%s", r->path);
    char *seg[8];
    int nseg = 0;
    // Event streams and session requests arrive on different worker threads.
    char *save;
    for (char *t = strtok_r(path, "/", &save); t && nseg < 8; t = strtok_r(NULL, "/", &save)) {
        url_decode(t);
        seg[nseg++] = t;
    }
    const bool get = !strcmp(r->method, "GET"), post = !strcmp(r->method, "POST");
    const char *what = nseg > 1 ? seg[1] : "";
    if (!strcmp(what, "state") && get) state(r, c);
    else if (!strcmp(what, "openai") && nseg == 2 && (get || post)) openai_control(r, c);
    else if (!strcmp(what, "updates") && post && nseg == 3) updates(r, c, seg[2]);
    else if ((!strcmp(what, "downloads") || !strcmp(what, "readiness")) && get) {
        jw w;
        jw_init(&w);
        if (!strcmp(what, "downloads")) runtime_downloads(&w);
        else runtime_readiness(&w);
        reply(c, 200, &w);
    }
    else if (!strcmp(what, "settings") && post) set_settings(r, c);
    else if (!strcmp(what, "download") && post) model_action(r, c, DOWNLOAD, body(r));
    else if (!strcmp(what, "benchmark") && post) model_action(r, c, MEASURE, NULL);
    else if (!strcmp(what, "explore") && post) {
        if (strncmp(r->remote, "127.", 4)) fail(c, 403, "token exploration is local only");
        else {
            jval *b = body(r);
            explore_request(c, b);
            json_free(b);
        }
    }
    else if (!run_ready() && !get) fail(c, 409, "Wait for the model or activate one in Settings.");
    else if (!strcmp(what, "memory") && nseg == 4 && !strcmp(r->method, "DELETE")) {
        if (!memory_delete(seg[2], seg[3])) fail(c, 404, "no such memory");
        else {
            ev_changed("settings");
            ok(c);
        }
    } else if (!strcmp(what, "projects") && nseg == 5 && !strcmp(seg[3], "allow") && !strcmp(r->method, "DELETE")) {
        if (!allow_remove(seg[2], atoi(seg[4]))) fail(c, 404, "no such rule");
        else {
            ev_changed("projects");
            ok(c);
        }
    } else if (!strcmp(what, "projects") && (post || !strcmp(r->method, "DELETE"))) projects(r, c, nseg > 2 ? seg[2] : NULL);
    else if (!strcmp(what, "sessions")) sessions(r, c, seg, nseg);
    else if (!strcmp(what, "asters")) asters(r, c, seg, nseg);
    else if (!strcmp(what, "events") && get) events(r, c);
    else if (!strcmp(what, "search") && get) search(r, c);
    else if (!strcmp(what, "night") && post) {
        if (night_now()) ok(c);
        else fail(c, 409, "the night work runs already");
    } else fail(c, 404, "not found");
}
