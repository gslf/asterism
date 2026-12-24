// The agent's HTTP API, used by the web UI and by `asterism chat`. JSON in, JSON out; /api/events streams events.
//   GET  /api/state                          projects, settings, Telegram, what is running
//   POST /api/settings                       {mode, effort, context, sandbox_net, telegram_token, telegram_unpair,
//                                             search_url, whisper, whisper_model, mcp (the text of mcp.json),
//                                             remote_key ("" = this computer only)}
//   POST /api/login                          {key}: another computer, with the remote key; sets the cookie
//   POST /api/projects                       {name, folder, mode}       POST|DELETE /api/projects/ID
//   DELETE /api/projects/chat/contents      clear the built-in project without removing it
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
#include "api/internal.h"
#include "../explore.h"
#include "../openai.h"
#include "allow.h"
#include "events.h"
#include "memory.h"
#include "night.h"
#include "run.h"

/* ---------------- events ---------------- */

static void events(http_req *r, http_conn *c) {
    char after[32] = "", sid[64] = "";
    api_query(r->query, "after", after, sizeof(after));
    api_query(r->query, "session", sid, sizeof(sid));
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

// Local edits, uploads and session management work throughout activation.
static bool needs_model(const char *route, char **seg, int nseg) {
    if (!strcmp(route, "explore") || !strcmp(route, "night")) return true;
    if (!strcmp(route, "asters")) return nseg == 4 && !strcmp(seg[3], "run");
    if (strcmp(route, "sessions") || nseg < 4) return false;
    return !strcmp(seg[3], "send") || !strcmp(seg[3], "edit") || !strcmp(seg[3], "draft");
}

void api_handle(http_req *r, http_conn *c) {
    char path[1024];
    snprintf(path, sizeof(path), "%s", r->path);
    char *seg[8];
    int nseg = 0;
    // Event streams and session requests arrive on different worker threads.
    char *save;
    for (char *t = strtok_r(path, "/", &save); t && nseg < 8; t = strtok_r(NULL, "/", &save)) {
        api_url_decode(t);
        seg[nseg++] = t;
    }
    const bool get = !strcmp(r->method, "GET"), post = !strcmp(r->method, "POST");
    const char *what = nseg > 1 ? seg[1] : "";
    if (!strcmp(what, "state") && get) api_state(r, c);
    else if (!strcmp(what, "openai") && nseg == 2 && (get || post)) openai_control(r, c);
    else if (!strcmp(what, "updates") && post && nseg == 3) api_updates(r, c, seg[2]);
    else if ((!strcmp(what, "downloads") || !strcmp(what, "readiness")) && get) {
        jw w;
        jw_init(&w);
        if (!strcmp(what, "downloads")) runtime_downloads(&w);
        else runtime_readiness(&w);
        api_reply(c, 200, &w);
    }
    else if (!strcmp(what, "settings") && post) api_set_settings(r, c);
    else if (!strcmp(what, "download") && post) api_model_action(r, c, DOWNLOAD, api_body(r));
    else if (!strcmp(what, "benchmark") && post) api_model_action(r, c, MEASURE, NULL);
    else if (post && needs_model(what, seg, nseg) && !run_ready())
        api_fail(c, 409, "Wait for the model or activate one in Settings.");
    else if (!strcmp(what, "explore") && post) {
        if (strncmp(r->remote, "127.", 4)) api_fail(c, 403, "token exploration is local only");
        else {
            jval *b = api_body(r);
            explore_request(c, b);
            json_free(b);
        }
    } else if (!strcmp(what, "memory") && nseg == 4 && !strcmp(r->method, "DELETE")) {
        if (!memory_delete(seg[2], seg[3])) api_fail(c, 404, "no such memory");
        else {
            ev_changed("settings");
            api_ok(c);
        }
    } else if (!strcmp(what, "projects") && nseg == 5 && !strcmp(seg[3], "allow") && !strcmp(r->method, "DELETE")) {
        if (!allow_remove(seg[2], atoi(seg[4]))) api_fail(c, 404, "no such rule");
        else {
            ev_changed("projects");
            api_ok(c);
        }
    } else if (!strcmp(what, "projects") && post && (nseg == 2 || nseg == 3)) {
        api_projects(r, c, nseg == 3 ? seg[2] : NULL);
    } else if (!strcmp(what, "projects") && !strcmp(r->method, "DELETE") && nseg >= 3) {
        bool chat = !strcmp(seg[2], CHAT_PROJECT);
        if (chat && nseg == 3) api_fail(c, 400, "Chat is the default project. Clear its contents instead.");
        else if ((!chat && nseg == 3) || (chat && nseg == 4 && !strcmp(seg[3], "contents")))
            api_projects(r, c, seg[2]);
        else api_fail(c, 404, "not found");
    }
    else if (!strcmp(what, "sessions")) api_sessions(r, c, seg, nseg);
    else if (!strcmp(what, "asters")) api_asters(r, c, seg, nseg);
    else if (!strcmp(what, "events") && get) events(r, c);
    else if (!strcmp(what, "search") && get) api_search(r, c);
    else if (!strcmp(what, "night") && post) {
        if (night_now()) api_ok(c);
        else api_fail(c, 409, "the night work runs already");
    } else api_fail(c, 404, "not found");
}
