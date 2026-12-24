// Authorize requests, report diagnostics and dispatch inference endpoints.
#define _GNU_SOURCE
#include "internal.h"

void srv_publish_diag(bool force) {
    if (!g_srv.eng) return;
    double now = asterism_now();
    if (!force && now - g_srv.diag_time < 0.5) return;
    jw w;
    jw_init(&w);
    engine_diag_json(g_srv.eng, &w);
    char *metrics = diag_prometheus();
    pthread_mutex_lock(&g_srv.diag_mu);
    free(g_srv.diag_json);
    free(g_srv.metrics);
    g_srv.diag_json = w.buf;
    g_srv.metrics = metrics;
    pthread_mutex_unlock(&g_srv.diag_mu);
    g_srv.diag_time = now;
}

void srv_send_error(http_conn *c, int status, const char *msg) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "error");
    jw_obj(&w);
    jw_kstr(&w, "message", msg);
    jw_kstr(&w, "type", status == 400 ? "invalid_request_error" : "server_error");
    jw_obj_end(&w);
    jw_obj_end(&w);
    http_send_json(c, status, w.buf);
    jw_free(&w);
}

static bool check_auth(http_req *r, http_conn *c) {
    char auth[512], key[512];
    const char *h = http_header(r, "Authorization", auth, sizeof(auth));
    const char *bearer = h && !strncasecmp(h, "Bearer ", 7) ? h + 7 : NULL;
    if (openai_authorized(bearer, http_header(r, "x-api-key", key, sizeof(key)), g_srv.api_key)) return true;
    srv_send_error(c, 401, "invalid api key");
    return false;
}

void srv_inference(http_req *r, http_conn *c, api_entry *entry) {
    const bool get = !strcmp(r->method, "GET"), post = !strcmp(r->method, "POST");
    const char *model = g_srv.eng ? g_srv.model_id : run_model_id();
    if (!strcmp(r->path, "/v1/inspect")) {
        // Only the child implements the private inspection endpoint.
        if (!g_srv.eng || !post) { srv_send_error(c, 404, "not found"); return; }
        if (!check_auth(r, c)) return;
        char err[128];
        jval *req = json_parse(r->body, r->body_len, err, sizeof(err));
        jw result;
        jw_init(&result);
        pthread_mutex_lock(&g_srv.mu);
        const char *error = explore_local(g_srv.eng, req, &result);
        srv_publish_diag(true);
        pthread_mutex_unlock(&g_srv.mu);
        if (error) srv_send_error(c, 400, error);
        else http_send_json(c, 200, result.buf);
        jw_free(&result);
        json_free(req);
        return;
    }
    if (!g_srv.eng && !strcmp(run_engine(), INTERNAL_ENGINE)) {
        // Only expose inference routes on the private worker. Preserve query
        // strings for tracing, and SSE boundaries for both chat protocols.
        if (post && (!strcmp(r->path, "/v1/completions") || !strcmp(r->path, "/v1/chat/completions") ||
                     !strcmp(r->path, "/v1/messages"))) {
            if (check_auth(r, c)) srv_external_completion(r, c, entry);
            return;
        }
        if (post && (!strcmp(r->path, "/v1/read_ahead") || !strcmp(r->path, "/v1/messages/count_tokens")) &&
            !check_auth(r, c)) return;
        char url[3300];
        const char *base = run_model_url();
        snprintf(url, sizeof(url), "%.*s%s%s%s", (int)strlen(base)-3, base, r->path, *r->query ? "?" : "", r->query);
        hc_result res;
        char auth[300] = "";
        if (*run_model_key()) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", run_model_key());
        char *data = hc_fetch(r->method, url, auth, post ? r->body : NULL, &res);
        if (!data) srv_send_error(c, 503, res.err);
        else if (!strcmp(r->path, "/metrics")) http_send(c, res.status, "text/plain; version=0.0.4", data, strlen(data));
        else http_send_json(c, res.status, data);
        free(data);
        return;
    }
    if (get && !strcmp(r->path, "/v1/models") && *model) {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "object", "list");
        jw_key(&w, "data");
        jw_arr(&w);
        jw_obj(&w);
        jw_kstr(&w, "id", model);
        jw_kstr(&w, "object", "model");
        jw_kint(&w, "created", 1761177600);
        jw_kstr(&w, "owned_by", "asterism");
        jw_kbool(&w, "vision", g_srv.eng && engine_has_vision(g_srv.eng));   // reads image_url parts (PNG, JPEG)
        jw_obj_end(&w);
        jw_arr_end(&w);
        jw_obj_end(&w);
        http_send_json(c, 200, w.buf);
        jw_free(&w);
        return;
    }
    if (!g_srv.eng && (!strncmp(r->path, "/v1/", 4) || !strcmp(r->path, "/metrics") || !strcmp(r->path, "/tokenize"))) {
        if (post && (!strcmp(run_engine(), "vllm") || !strcmp(run_engine(), "ollama")) &&
            (!strcmp(r->path, "/v1/chat/completions") || !strcmp(r->path, "/v1/completions"))) {
            if (check_auth(r, c)) srv_external_completion(r, c, entry);
        } else srv_send_error(c, 503, "this endpoint needs the local engine");
        return;
    }
    if (get && !strcmp(r->path, "/v1/diag")) {
        pthread_mutex_lock(&g_srv.diag_mu);
        char *p = asterism_strdup(g_srv.diag_json);
        pthread_mutex_unlock(&g_srv.diag_mu);
        p = monitor_add_gpus(p, false);
        http_send_json(c, 200, p);
        free(p);
        return;
    }
    if (get && !strcmp(r->path, "/metrics")) {
        pthread_mutex_lock(&g_srv.diag_mu);
        char *p = asterism_strdup(g_srv.metrics);
        pthread_mutex_unlock(&g_srv.diag_mu);
        p = monitor_add_gpus(p, true);
        http_send(c, 200, "text/plain; version=0.0.4", p, strlen(p));
        free(p);
        return;
    }
    if (!strcmp(r->path, "/v1/diag/trace")) {
        if (post) {
            int n = 16;
            const char *q = strstr(r->query, "tokens=");
            if (q) n = atoi(q + 7);
            trace_arm(n);
            http_send_json(c, 200, "{\"armed\":true}");
        } else {
            size_t len = 0;
            char *t = trace_json(&len);
            if (!t) srv_send_error(c, 404, "no trace captured yet: POST /v1/diag/trace?tokens=16 first");
            else { http_send(c, 200, "application/json", t, len); free(t); }
        }
        return;
    }
    if (post && !strcmp(r->path, "/v1/chat/completions")) { if (check_auth(r, c)) srv_handle_completion(r, c, true, false); return; }
    if (post && !strcmp(r->path, "/v1/completions")) { if (check_auth(r, c)) srv_handle_completion(r, c, false, false); return; }
    if (post && !strcmp(r->path, "/v1/messages")) { if (check_auth(r, c)) srv_handle_completion(r, c, true, true); return; }
    if (post && !strcmp(r->path, "/v1/messages/count_tokens")) { if (check_auth(r, c)) srv_handle_count_tokens(r, c); return; }
    if (post && !strcmp(r->path, "/v1/read_ahead")) { if (check_auth(r, c)) srv_handle_read_ahead(r, c); return; }
    if (post && !strcmp(r->path, "/tokenize")) {
        char err[128];
        jval *req = json_parse(r->body, r->body_len, err, sizeof(err));
        const char *text = json_str(json_get(req, "content"), "");
        size_t tl = strlen(text);
        int32_t *ids = asterism_malloc(sizeof(int32_t) * (tl + 16));
        int n = tok_encode(engine_tokenizer(g_srv.eng), text, tl, true, ids, (int)tl + 16);
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_key(&w, "tokens");
        jw_arr(&w);
        for (int i = 0; i < n; i++) jw_int(&w, ids[i]);
        jw_arr_end(&w);
        jw_obj_end(&w);
        http_send_json(c, 200, w.buf);
        jw_free(&w);
        free(ids);
        json_free(req);
        return;
    }
    srv_send_error(c, 404, "not found");
}
