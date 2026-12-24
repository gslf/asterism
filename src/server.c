// Serve the embedded UI, dispatch HTTP routes and own the server lifetime.
#define _GNU_SOURCE
#include "server/internal.h"

// Embed fragments in source order so the browser still fetches one stylesheet and one script.
static const char web_index[] = {
#embed "../web/index.html"
    , 0};
static const char web_css[] = {
#embed "../web/styles/workspace.css" suffix(,)
#embed "../web/styles/conversation.css" suffix(,)
#embed "../web/styles/controls.css" suffix(,)
#embed "../web/styles/monitor.css" suffix(,)
#embed "../web/styles/explorer.css" suffix(,)
#embed "../web/styles/endpoints.css" suffix(,)
#embed "../web/styles/responsive.css" suffix(,)
    0};
static const char web_js[] = {
#embed "../web/bridge/browser.js" suffix(,)
#embed "../web/bridge/render.js" suffix(,)
#embed "../web/bridge/imports.js" suffix(,)
#embed "../web/bridge/layers.js" suffix(,)
#embed "../web/bridge/events.js" suffix(,)
#embed "../web/bridge/files.js" suffix(,)
#embed "../web/bridge/start.js" suffix(,)
    0};
static const unsigned char web_wasm[] = {
#embed "app.wasm"
};

srv g_srv;
const char *server_listen_host(void) { return g_srv.listen_host; }
int server_listen_port(void) { return g_srv.listen_port; }

void server_request_exit(bool restart) {
    g_srv.stop = restart ? RESTART_RELEASE : 1;
}

static void handle(http_req *r, http_conn *c, void *ud) {
    const bool get = !strcmp(r->method, "GET");
    const char *route = openai_path(r->path);
    if (ud && !route) { srv_send_error(c, 404, "not found"); return; }
    if (!g_srv.eng && route) {
        api_entry entry;
        if (!openai_begin(&entry, r, (int)(intptr_t)ud, route)) {
            srv_send_error(c, 404, "OpenAI API unavailable on this port");
            return;
        }
        if (runtime_enter()) {
            srv_inference(r, c, &entry);
            runtime_leave();
        } else srv_send_error(c, 503, "the inference engine is changing");
        openai_end(&entry, c);
        return;
    }
    if (!g_srv.eng && agent_http(r, c)) return;
    if (get && (!strcmp(r->path, "/") || !strcmp(r->path, "/index.html"))) {
        http_send(c, 200, "text/html; charset=utf-8", web_index, sizeof(web_index) - 1);
        return;
    }
    if (get && !strcmp(r->path, "/style.css")) { http_send(c, 200, "text/css; charset=utf-8", web_css, sizeof(web_css) - 1); return; }
    if (get && !strcmp(r->path, "/app.js")) { http_send(c, 200, "text/javascript; charset=utf-8", web_js, sizeof(web_js) - 1); return; }
    if (get && !strcmp(r->path, "/app.wasm")) { http_send(c, 200, "application/wasm", web_wasm, sizeof(web_wasm)); return; }
    if (get && !strcmp(r->path, "/health")) {
        char msg[160];
        snprintf(msg, sizeof(msg), "{\"status\":\"ok\",\"app\":\"asterism\",\"pid\":%lu,\"version\":\"%s\"}",
                 (unsigned long)getpid(), ASTERISM_VERSION);
        http_send_json(c, 200, msg);
        return;
    }
    if (get && !g_srv.eng && (!strcmp(r->path, "/v1/diag") || !strcmp(r->path, "/metrics"))) {
        bool prometheus = !strcmp(r->path, "/metrics");
        char *data = monitor_add_gpus(runtime_monitor(prometheus), prometheus);
        if (data) {
            if (prometheus) http_send(c, 200, "text/plain; version=0.0.4", data, strlen(data));
            else http_send_json(c, 200, data);
            free(data);
            return;
        }
    }
    if (!strncmp(r->path, "/v1/", 4) || !strcmp(r->path, "/metrics") || !strcmp(r->path, "/tokenize")) {
        if (g_srv.eng) srv_inference(r, c, NULL);
        else if (runtime_enter()) {
            srv_inference(r, c, NULL);
            runtime_leave();
        } else srv_send_error(c, 503, "the inference engine is changing");
        return;
    }
    srv_send_error(c, 404, "not found");
}

static void on_sigint(int s) { (void)s; g_srv.stop = 1; }

int server_run(asterism_engine *e, const char *host, int port, const char *api_key, const char *effort,
               const agent_opts *agent) {
    memset(&g_srv, 0, sizeof(g_srv));
    g_srv.eng = e;
    g_srv.listen_host = host;
    g_srv.listen_port = port;
    g_srv.api_key = api_key;
    g_srv.effort = effort;
    pthread_mutex_init(&g_srv.mu, NULL);
    pthread_mutex_init(&g_srv.diag_mu, NULL);
    srv_publish_diag(true);
    snprintf(g_srv.model_id, sizeof(g_srv.model_id), "%s", agent ? agent->model_id : engine_model_name(e));
    signal(SIGINT, on_sigint);
    signal(SIGTERM, on_sigint);
    char err[512];
    if (agent && !agent_start(agent, err, sizeof(err))) { fprintf(stderr, "asterism: %s\n", err); return 1; }
    fprintf(stderr, "asterism: serving on http://%s:%d  (web UI, /api, /v1/chat/completions, /v1/diag, /metrics)\n", host, port);
    if (agent) {
        runtime_start();
        openai_start(port, host, api_key && *api_key, handle);
    }
    int rc = http_serve(host, port, handle, NULL, &g_srv.stop);
    if (agent) { openai_stop(); runtime_stop(); agent_stop(); }
    chat_prefix_free(&g_srv.prefix);
    return g_srv.stop == RESTART_RELEASE ? RESTART_RELEASE : rc;
}
