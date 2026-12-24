// State snapshots, model activation, settings and desktop updates.
#define _GNU_SOURCE
#include "internal.h"
#include <strings.h>
#include <unistd.h>
#include "../../util.h"
#include "../../server.h"
#include "../../update.h"
#include "../allow.h"
#include "../events.h"
#include "../mcp.h"
#include "../memory.h"
#include "../os.h"
#include "../run.h"
#include "../sandbox.h"
#include "../skills.h"
#include "../store.h"
#include "../telegram.h"

void api_model_action(http_req *r, http_conn *c, runtime_action action, jval *b) {
    const char *engine = json_str(json_get(b, "inference_engine"), "");
    const char *id = json_str(json_get(b, "model_id"), "");
    if (strncmp(r->remote, "127.", 4)) api_fail(c, 403, "model management is local only");
    else if (action != MEASURE && !catalog_find(engine, id)) api_fail(c, 400, "unknown engine or model");
    else {
        const char *error = runtime_submit(action, engine, id);
        if (error) api_fail(c, 409, error);
        else api_ok(c);
    }
    json_free(b);
}

void api_updates(http_req *r, http_conn *c, const char *action) {
    char type[100];
    if (strncmp(r->remote, "127.", 4) || !http_header(r, "Content-Type", type, sizeof(type)) ||
        strncasecmp(type, "application/json", 16) || (type[16] && type[16] != ';')) {
        api_fail(c, 403, "Use Settings on the server computer.");
        return;
    }
    jval *b = api_body(r);
    if (!strcmp(action, "stop") && json_get(b, "pid") && json_int(json_get(b, "pid"), -1) != getpid()) {
        json_free(b);
        api_fail(c, 409, "The desktop server changed. Retry the command.");
        return;
    }
    bool exiting = false;
    const char *error = update_action(action, json_str(json_get(b, "version"), ""), &exiting);
    json_free(b);
    if (error) { api_fail(c, 409, error); return; }
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kint(&w, "pid", getpid());
    if (!exiting) update_state(&w);
    jw_obj_end(&w);
    if (exiting) http_conn_close_after(c);
    api_reply(c, 200, &w);
    if (exiting) server_request_exit(strcmp(action, "stop") != 0);
}

void api_state(http_req *r, http_conn *c) {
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
    jw_kstr(&w, "listen_host", server_listen_host());
    jw_kint(&w, "listen_port", server_listen_port());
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
    api_reply(c, 200, &w);
    free(ps);
    free(tg);
    free(busy);
}

void api_set_settings(http_req *r, http_conn *c) {
    jval *b = api_body(r);
    settings st;
    settings_get(&st);
    if (json_get(b, "inference_engine") || json_get(b, "model_id")) {
        api_model_action(r, c, ACTIVATE, b);
        return;
    }
    bool tuning = json_get(b, "temperature") || json_get(b, "min_p") || json_get(b, "top_p") || json_get(b, "top_k");
    if (tuning && !sampling_update(&st, b)) {
        json_free(b);
        api_fail(c, 400, "Expected temperature 0–2, min_p 0–1, top_p above 0 up to 1 and integer top_k 0–1024.");
        return;
    }
    api_set_str(st.mode, sizeof(st.mode), b, "mode");
    api_set_str(st.effort, sizeof(st.effort), b, "effort");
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
    api_set_str(st.search_url, sizeof(st.search_url), b, "search_url");
    api_set_str(st.whisper, sizeof(st.whisper), b, "whisper");
    api_set_str(st.whisper_model, sizeof(st.whisper_model), b, "whisper_model");
    const jval *rk = json_get(b, "remote_key");
    if (rk && rk->type == JSTR) {
        size_t ok_chars = strspn(rk->str, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.");
        if (rk->len && (rk->len < 12 || rk->len >= sizeof(st.remote_key) || ok_chars != rk->len)) {
            json_free(b);
            api_fail(c, 400, "the key needs at least 12 letters, digits, - _ or .");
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
            api_fail(c, 400, err);
            return;
        }
    }
    json_free(b);
    if (st.search_url[0] && strncmp(st.search_url, "http://", 7) && strncmp(st.search_url, "https://", 8)) {
        api_fail(c, 400, "the search address must start with http:// or https://");
        return;
    }
    if (!mode_valid(st.mode) || !effort_valid(st.effort) || st.context < 4096) { api_fail(c, 400, "bad mode, effort or context"); return; }
    if (!settings_put(&st)) { api_fail(c, 500, "cannot save the settings"); return; }
    if (tuning && !runtime_retune()) {
        api_fail(c, 409, "Settings saved. Reactivate Ollama to apply min_p and top_k.");
        ev_changed("settings");
        return;
    }
    ev_changed("settings");
    api_state(r, c);
}
