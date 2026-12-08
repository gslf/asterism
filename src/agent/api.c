// The agent's HTTP API, used by the web UI and by `asterism chat`. JSON in, JSON out; /api/events streams events.
//   GET  /api/state                          projects, settings, Telegram, what is running
//   POST /api/settings                       {mode, effort, context, telegram_token, telegram_unpair}
//   POST /api/projects                       {name, folder, mode}       POST|DELETE /api/projects/ID
//   GET  /api/sessions[?project=ID]          POST /api/sessions {project, title}
//   GET  /api/sessions/ID                    the session, its messages and files, the turn in progress
//   POST|DELETE /api/sessions/ID             {title, mode, effort}
//   POST /api/sessions/ID/send               {text, files}    .../stop    .../approve {id, allow}
//   GET  /api/sessions/ID/files[/NAME]       POST .../files?name=NAME (raw body)    DELETE .../files/NAME
//   GET  /api/asters                         POST /api/asters {...}   POST|DELETE /api/asters/ID   POST .../ID/run
//   GET  /api/events?after=SEQ&session=ID    server-sent events
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../util.h"
#include "api.h"
#include "asters.h"
#include "events.h"
#include "os.h"
#include "run.h"
#include "store.h"
#include "telegram.h"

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

static void state(http_conn *c, bool engine) {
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
    jw_kstr(&w, "model_url", run_model_url());
    jw_kbool(&w, "engine", engine);
    jw_kstr(&w, "data", store_root());
    jw_kstr(&w, "home", os_home());
    jw_key(&w, "busy");
    jw_raw(&w, busy);
    jw_key(&w, "settings");
    jw_obj(&w);
    jw_kstr(&w, "mode", st.mode);
    jw_kstr(&w, "effort", st.effort);
    jw_kint(&w, "context", st.context);
    jw_obj_end(&w);
    jw_key(&w, "telegram");
    jw_raw(&w, tg);
    jw_key(&w, "projects");
    jw_arr(&w);
    for (int i = 0; i < n; i++) project_json(&w, &ps[i]);
    jw_arr_end(&w);
    jw_obj_end(&w);
    reply(c, 200, &w);
    free(ps);
    free(tg);
    free(busy);
}

static void set_settings(http_req *r, http_conn *c, bool engine) {
    jval *b = body(r);
    settings st;
    settings_get(&st);
    set_str(st.mode, sizeof(st.mode), b, "mode");
    set_str(st.effort, sizeof(st.effort), b, "effort");
    const jval *ctx = json_get(b, "context");
    if (ctx && ctx->type == JNUM) st.context = (int)ctx->num;
    const jval *tok = json_get(b, "telegram_token");
    if (tok && tok->type == JSTR && strcmp(tok->str, st.tg_token)) {   // a new bot: pair again
        snprintf(st.tg_token, sizeof(st.tg_token), "%s", tok->str);
        st.tg_owner = 0;
    }
    if (json_bool(json_get(b, "telegram_unpair"), false)) st.tg_owner = 0;
    json_free(b);
    if (!mode_valid(st.mode) || !effort_valid(st.effort) || st.context < 4096) { fail(c, 400, "bad mode, effort or context"); return; }
    if (!settings_put(&st)) { fail(c, 500, "cannot save the settings"); return; }
    ev_changed("settings");
    state(c, engine);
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
    jw_kstr(&w, "workdir", workdir);
    jw_kstr(&w, "files_dir", files);
    jw_key(&w, "messages");
    jw_raw(&w, msgs);
    jw_key(&w, "files");
    files_json(&w, s->id);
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
    const bool good = run_send(s->id, json_str(json_get(b, "text"), ""), files, nf, err, sizeof(err));
    json_free(b);
    if (good) ok(c);
    else fail(c, 409, err);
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
        else {
            char ev[160];
            snprintf(ev, sizeof(ev), "{\"type\":\"files\",\"session\":\"%s\"}", s->id);
            ev_emit(s->id, ev);
            ok(c);
        }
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
    else if (!strcmp(what, "stop") && post) { run_stop(s.id); ok(c); }
    else if (!strcmp(what, "approve") && post) {
        jval *b = body(r);
        const bool done = run_approve(s.id, json_str(json_get(b, "id"), ""), json_bool(json_get(b, "allow"), false));
        json_free(b);
        if (done) ok(c);
        else fail(c, 404, "no such approval waiting");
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

/* ---------------- dispatch ---------------- */

void api_handle(http_req *r, http_conn *c, bool engine) {
    char path[1024];
    snprintf(path, sizeof(path), "%s", r->path);
    char *seg[8];
    int nseg = 0;
    for (char *t = strtok(path, "/"); t && nseg < 8; t = strtok(NULL, "/")) { url_decode(t); seg[nseg++] = t; }
    const bool get = !strcmp(r->method, "GET"), post = !strcmp(r->method, "POST");
    const char *what = nseg > 1 ? seg[1] : "";
    if (!strcmp(what, "state") && get) state(c, engine);
    else if (!strcmp(what, "settings") && post) set_settings(r, c, engine);
    else if (!strcmp(what, "projects") && (post || !strcmp(r->method, "DELETE"))) projects(r, c, nseg > 2 ? seg[2] : NULL);
    else if (!strcmp(what, "sessions")) sessions(r, c, seg, nseg);
    else if (!strcmp(what, "asters")) asters(r, c, seg, nseg);
    else if (!strcmp(what, "events") && get) events(r, c);
    else fail(c, 404, "not found");
}
