// Starting and stopping the agent, and the door of its API: only this machine, only pages served from here.
#define _GNU_SOURCE
#include "agent.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "api.h"
#include "asters.h"
#include "os.h"
#include "run.h"
#include "store.h"
#include "telegram.h"

static bool g_engine, g_on;

bool agent_start(const agent_opts *o, char *err, size_t errlen) {
    char *dir = o->data_dir ? strdup(o->data_dir) : os_data_dir();
    bool ok = store_open(dir, err, errlen);
    free(dir);
    if (!ok) return false;
    g_engine = o->engine;
    run_init(o->model_url, o->api_key);
    asters_start();
    tg_start();
    g_on = true;
    fprintf(stderr, "asterism: agent data in %s, model at %s\n", store_root(), o->model_url);
    return true;
}

void agent_stop(void) {
    if (!g_on) return;
    run_shutdown();
    asters_stop();
    tg_stop();
    g_on = false;
}

// "localhost", "127.0.0.1" or "[::1]", with or without a port. A web page under another name that resolves to
// this machine (DNS rebinding) is refused, since its Host header carries that name.
static bool local_host(const char *h) {
    const char *names[] = {"localhost", "127.0.0.1", "[::1]"};
    for (int i = 0; i < 3; i++) {
        size_t n = strlen(names[i]);
        if (!strncasecmp(h, names[i], n) && (h[n] == 0 || h[n] == ':')) return true;
    }
    return false;
}

bool agent_http(http_req *r, http_conn *c) {
    if (strncmp(r->path, "/api/", 5)) return false;
    http_conn_private(c);
    char host[256], origin[300], want[300];
    const bool from_here = !strncmp(r->remote, "127.", 4);
    const bool host_ok = http_header(r, "Host", host, sizeof(host)) && local_host(host);
    snprintf(want, sizeof(want), "http://%s", host_ok ? host : "");
    const bool origin_ok = !http_header(r, "Origin", origin, sizeof(origin)) || !strcmp(origin, want);
    if (!g_on) http_send_json(c, 503, "{\"error\":\"the agent is not running\"}");
    else if (!from_here || !host_ok || !origin_ok)
        http_send_json(c, 403, "{\"error\":\"the agent API answers only to this machine and to pages it serves\"}");
    else api_handle(r, c, g_engine);
    return true;
}
