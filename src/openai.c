// Public OpenAI routes and a local-only control plane. The ring contains
// metadata only, never headers, query strings, request bodies or responses.
#include "openai.h"
#include "agent/os.h"
#include "agent/store.h"
#include "runtime.h"
#include "util.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "openai/keys.h"

enum { CAP = 100 };
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static http_listener *listener;
static http_handler dispatch;
static int web, port;
static char file[4352], address[64];
static bool enabled = true, logging = true, cli_keyed, failed;
static api_entry ring[CAP];
static int next, used, active;
static unsigned epoch;
static long long requests, errors;
static double started;

bool openai_authorized(const char *bearer, const char *header, const char *cli_key) {
    pthread_mutex_lock(&mu);
    bool ok = (!api_keys_managed() && (!cli_key || !*cli_key)) || api_keys_match(bearer, cli_key) || api_keys_match(header, cli_key);
    pthread_mutex_unlock(&mu);
    return ok;
}

static bool save_config(int p, bool on, bool log) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kint(&w, "port", p);
    jw_kbool(&w, "enabled", on);
    jw_kbool(&w, "logging", log);
    if (api_keys_managed()) api_keys_write(&w, true);
    jw_obj_end(&w);
    bool ok = os_write_file(file, w.buf, w.len);
    jw_free(&w);
    return ok;
}

static bool save_current_config(void) {
    return save_config(port, enabled, logging);
}

const char *openai_path(const char *path) {
    static const char *const paths[] = {"/v1/models", "/v1/chat/completions", "/v1/completions"};
    for (size_t i = 0; i < sizeof(paths)/sizeof(*paths); i++) if (!strcmp(path, paths[i])) return paths[i];
    return NULL;
}

bool openai_begin(api_entry *e, http_req *r, int dedicated, const char *path) {
    pthread_mutex_lock(&mu);
    bool ok = enabled && !failed && port == dedicated;
    if (ok) {
        *e = (api_entry){.path = path, .method = !strcmp(r->method,"GET") ? "GET" :
                            !strcmp(r->method,"POST") ? "POST" : "OTHER",
                         .port = port ? port : web, .when = os_time(), .start = asterism_now(), .epoch = epoch};
        active++;
        requests++;
    }
    pthread_mutex_unlock(&mu);
    return ok;
}

void openai_end(api_entry *e, http_conn *c) {
    e->duration = asterism_now() - e->start;
    e->status = http_response_status(c);
    pthread_mutex_lock(&mu);
    active--;
    if (e->status >= 400) errors++;
    if (logging && e->epoch == epoch) {
        ring[next] = *e;
        next = (next + 1) % CAP;
        if (used < CAP) used++;
    }
    pthread_mutex_unlock(&mu);
}

static bool valid(const jval *v) {
    const jval *p = json_get(v, "port"), *on = json_get(v, "enabled"), *log = json_get(v, "logging");
    return p && p->type == JNUM && p->num >= 0 && p->num <= 65535 && (int)p->num == p->num &&
           on && on->type == JBOOL && log && log->type == JBOOL;
}

void openai_start(int web_port, const char *host, bool auth, http_handler handler) {
    web = web_port;
    cli_keyed = auth;
    dispatch = handler;
    started = asterism_now();
    snprintf(address, sizeof(address), "%s", !strcmp(host, "0.0.0.0") ? "127.0.0.1" : host);
    snprintf(file, sizeof(file), "%s/openai.json", store_root());
    size_t n;
    char *data = os_read_file(file, &n);
    if (!data && !os_exists(file)) return;
    jval *v = data ? json_parse(data, n, NULL, 0) : NULL;
    free(data);
    if (valid(v) && api_keys_load(json_get(v, "keys"))) {
        port = (int)json_int(json_get(v, "port"), 0);
        enabled = json_bool(json_get(v, "enabled"), false);
        logging = json_bool(json_get(v, "logging"), false);
        if (enabled && port) {
            if (port != web) listener = http_listen_local(port, dispatch);
            failed = !listener;
        }
    } else {
        failed = true;
        api_keys_lock_out();
    }
    if (failed) fprintf(stderr, "asterism: OpenAI API offline. Check the API settings and port.\n");
    json_free(v);
}

void openai_stop(void) {
    pthread_mutex_lock(&mu);
    enabled = false;
    http_unlisten(listener);
    listener = NULL;
    pthread_mutex_unlock(&mu);
}

static void clear_log(void) {
    used = next = 0;
    epoch++;
    memset(ring, 0, sizeof(ring));
}

static const char *configure(const jval *v, char secret[72]) {
    const jval *create = json_get(v, "create_key"), *revoke = json_get(v, "revoke_key");
    if (create || revoke) return api_keys_change(create, revoke, secret, save_current_config);
    if (json_bool(json_get(v, "clear"), false)) { clear_log(); return NULL; }
    if (!valid(v)) return "Choose a whole port number from 1 to 65535 or use the web port.";
    int p = (int)json_int(json_get(v, "port"), 0);
    bool on = json_get(v, "enabled")->b, log = json_get(v, "logging")->b;
    if (p == web) return "Choose another port or select the shared web port.";
    // Bind before publishing the settings. A busy port must not stop the old API.
    http_listener *replacement = NULL;
    if (p && on) {
        replacement = p == port && listener ? listener : http_listen_local(p, dispatch);
        if (!replacement) return "Cannot bind that port. Check permissions or choose another port.";
    }
    if (!save_config(p, on, log)) {
        if (replacement != listener) http_unlisten(replacement);
        return "Cannot save OpenAI API settings.";
    }
    if (replacement != listener) http_unlisten(listener);
    listener = replacement;
    enabled = on;
    port = p;
    logging = log;
    failed = false;
    if (!logging) clear_log();
    return NULL;
}

void openai_control(http_req *r, http_conn *c) {
    if (strncmp(r->remote, "127.", 4)) {
        http_send_json(c, 403, "{\"error\":\"API management is local only.\"}");
        return;
    }
    bool post = !strcmp(r->method, "POST");
    char mime[128];
    if (post && (!http_header(r, "Content-Type", mime, sizeof(mime)) ||
                 strncmp(mime, "application/json", 16) || (mime[16] && mime[16] != ';'))) {
        http_send_json(c, 403, "{\"error\":\"Use application/json to change API settings.\"}");
        return;
    }
    jval *v = post ? json_parse(r->body, r->body_len, NULL, 0) : NULL;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    pthread_mutex_lock(&mu);
    char secret[72] = "";
    const char *err = post ? configure(v, secret) : NULL;
    if (err) jw_kstr(&w, "error", err);
    else {
        jw_kint(&w, "web_port", web);
        jw_kint(&w, "port", port);
        jw_kstr(&w, "host", port ? "127.0.0.1" : address);
        jw_kbool(&w, "enabled", enabled);
        jw_kbool(&w, "failed", failed);
        jw_kbool(&w, "keyed", cli_keyed || api_keys_managed());
        jw_kbool(&w, "cli_keyed", cli_keyed);
        api_keys_write(&w, false);
        if (*secret) jw_kstr(&w, "secret", secret);
        jw_kbool(&w, "logging", logging);
        jw_kint(&w, "active", active);
        jw_kint(&w, "requests", requests);
        jw_kint(&w, "errors", errors);
        jw_knum(&w, "uptime", asterism_now() - started);
        jw_key(&w, "log");
        jw_arr(&w);
        for (int i = 0; i < used; i++) {
            const api_entry *e = &ring[(next + CAP - 1 - i) % CAP];
            jw_obj(&w);
            jw_kstr(&w, "path", e->path);
            jw_kstr(&w, "method", e->method);
            jw_kint(&w, "status", e->status);
            jw_kint(&w, "port", e->port);
            jw_kint(&w, "time", (long long)e->when);
            jw_knum(&w, "ms", e->duration * 1000);
            jw_kbool(&w, "stream", e->stream);
            if (e->input) jw_kint(&w, "input", e->input);
            if (e->output) jw_kint(&w, "output", e->output);
            jw_obj_end(&w);
        }
        jw_arr_end(&w);
    }
    pthread_mutex_unlock(&mu);
    if (!err) {
        jw_key(&w, "readiness");
        runtime_readiness(&w);
    }
    jw_obj_end(&w);
    http_conn_header(c, "Cache-Control: no-store");
    http_send_json(c, err ? (valid(v) ? 409 : 400) : 200, w.buf);
    jw_free(&w);
    json_free(v);
}
