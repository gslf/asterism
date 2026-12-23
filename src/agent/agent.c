// Starting and stopping the agent, and the door of its API: only this machine, only pages served from here.
#define _GNU_SOURCE
#include "agent.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "api.h"
#include "asters.h"
#include "goal.h"
#include "mcp.h"
#include "jobs.h"
#include "night.h"
#include "os.h"
#include "run.h"
#include "store.h"
#include "telegram.h"

static bool g_services, g_on;

void agent_services(bool local) {
    night_start(local);
    if (g_services) return;
    g_services = true;
    asters_start();
    goal_resume_all();
    tg_start();
}

bool agent_start(const agent_opts *o, char *err, size_t errlen) {
    char *dir = o->data_dir ? strdup(o->data_dir) : os_data_dir();
    bool ok = store_open(dir, err, errlen);
    free(dir);
    if (!ok) return false;
    run_init(o->model_url, o->api_key, o->engine, o->inference_engine, o->model_id);
    if (*o->model_url) agent_services(o->engine);
    g_on = true;
    fprintf(stderr, "asterism: agent data in %s\n", store_root());
    return true;
}

void agent_stop(void) {
    if (!g_on) return;
    jobs_shutdown();   // first: an ending job would start a turn
    night_stop();
    run_shutdown();
    mcp_shutdown();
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

// a[0, n) is the key, compared in a time that does not tell how much of it matched
static bool same_key(const char *a, const char *key, size_t n) {
    const size_t k = strlen(key);
    unsigned diff = n != k;
    for (size_t i = 0; i < n && i < k; i++) diff |= (unsigned char)(a[i] ^ key[i]);
    return k && !diff;
}

// The key of another computer: "Authorization: Bearer KEY" (asterism chat --key), or the cookie /api/login set
static bool has_key(const http_req *r, const char *key) {
    char buf[1024];
    const char *auth = http_header(r, "Authorization", buf, sizeof(buf));
    if (auth && !strncasecmp(auth, "Bearer ", 7)) return same_key(auth + 7, key, strlen(auth + 7));
    const char *cookie = http_header(r, "Cookie", buf, sizeof(buf));
    for (const char *p = cookie; p && (p = strstr(p, "asterism_key=")); p += 13)
        if (p == cookie || p[-1] == ' ' || p[-1] == ';') return same_key(p + 13, key, strcspn(p + 13, "; "));
    return false;
}

static void login(http_req *r, http_conn *c, const char *key) {
    char err[64];
    jval *b = json_parse(r->body, r->body_len, err, sizeof(err));
    const char *k = json_str(json_get(b, "key"), "");
    if (same_key(k, key, strlen(k))) {
        char line[300];
        snprintf(line, sizeof(line), "Set-Cookie: asterism_key=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=31536000", key);
        http_conn_header(c, line);
        http_send_json(c, 200, "{\"ok\":true}");
    } else {
        os_sleep_ms(1000);   // a guess a second
        http_send_json(c, 401, "{\"error\":\"wrong key\"}");
    }
    json_free(b);
}

// This machine, from pages it serves; another computer only with the remote key (Settings), and from pages served
// under the name it used (Origin), so another web site cannot act with the cookie.
bool agent_http(http_req *r, http_conn *c) {
    if (strncmp(r->path, "/api/", 5)) return false;
    http_conn_private(c);
    char host[256] = "", origin[300], want[300];
    const bool from_here = !strncmp(r->remote, "127.", 4);
    const bool has_host = http_header(r, "Host", host, sizeof(host)) != NULL, host_ok = has_host && local_host(host);
    snprintf(want, sizeof(want), "http://%s", host);
    const bool origin_ok = !http_header(r, "Origin", origin, sizeof(origin)) || !strcmp(origin, want);
    settings st;
    if (!from_here) settings_get(&st);
    if (!g_on) http_send_json(c, 503, "{\"error\":\"the agent is not running\"}");
    else if (from_here && host_ok && origin_ok) api_handle(r, c);
    else if (from_here || !has_host || !origin_ok || !st.remote_key[0])
        http_send_json(c, 403, "{\"error\":\"the agent API answers only to this machine and to pages it serves\"}");
    else if (!strcmp(r->path, "/api/login") && !strcmp(r->method, "POST")) login(r, c, st.remote_key);
    else if (!has_key(r, st.remote_key)) http_send_json(c, 401, "{\"error\":\"the key is needed\"}");
    else api_handle(r, c);
    return true;
}
