// Exchange line-delimited JSON-RPC requests and initialize each server on demand.
#define _GNU_SOURCE
#include "internal.h"

static bool send_line(server *s, const char *json) {
    const size_t n = strlen(json);
    char *line = malloc(n + 2);
    memcpy(line, json, n);
    line[n] = '\n';
    line[n + 1] = 0;
    size_t off = 0;
    while (off < n + 1) {
        const ssize_t w = write(s->to, line + off, n + 1 - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        off += (size_t)w;
    }
    free(line);
    return off == n + 1;
}

// The next whole line the server wrote (malloc'ed), or NULL: closed, too slow, or cancelled (err says which).
static char *read_line(server *s, double deadline, volatile int *cancel, char *err, size_t errlen) {
    for (;;) {
        char *nl = s->rn ? memchr(s->rb, '\n', s->rn) : NULL;
        if (nl) {
            const size_t len = (size_t)(nl - s->rb);
            char *line = malloc(len + 1);
            memcpy(line, s->rb, len);
            line[len] = 0;
            memmove(s->rb, nl + 1, s->rn - len - 1);
            s->rn -= len + 1;
            return line;
        }
        if (cancel && *cancel) { snprintf(err, errlen, "stopped by the user"); return NULL; }
        if (asterism_now() > deadline) { snprintf(err, errlen, "the server did not answer in time"); return NULL; }
        if (!os_readable(s->from, 200)) continue;
        if (s->rn + 65536 > s->rcap) {
            if (s->rcap >= LINE_MAX_BYTES) { snprintf(err, errlen, "the server wrote a message too large"); return NULL; }
            s->rcap = s->rcap ? s->rcap * 2 : 65536;
            s->rb = realloc(s->rb, s->rcap);
        }
        const ssize_t k = read(s->from, s->rb + s->rn, s->rcap - s->rn);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) { snprintf(err, errlen, "the server stopped"); return NULL; }
        s->rn += (size_t)k;
    }
}

// Send a request and wait for its answer: the result (json_free it), or NULL and err. What the server sends
// meanwhile is skipped; its own requests get "method not found".
jval *rpc_request(server *s, const char *method, const char *params, double secs, volatile int *cancel, char *err,
                     size_t errlen) {
    const int id = ++s->next_id;
    char *msg = tool_printf("{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"%s\",\"params\":%s}", id, method, params);
    const bool sent = send_line(s, msg);
    free(msg);
    if (!sent) { snprintf(err, errlen, "the server stopped"); return NULL; }
    const double deadline = asterism_now() + secs;
    for (;;) {
        char *line = read_line(s, deadline, cancel, err, errlen);
        if (!line) return NULL;
        jval *m = json_parse(line, strlen(line), NULL, 0);
        free(line);
        const jval *mid = json_get(m, "id"), *meth = json_get(m, "method");
        if (mid && meth) {   // a request of the server's own: not supported
            jw w;
            jw_init(&w);
            jw_obj(&w);
            jw_kstr(&w, "jsonrpc", "2.0");
            jw_key(&w, "id");
            if (mid->type == JSTR) jw_str(&w, mid->str);
            else jw_int(&w, json_int(mid, 0));
            jw_key(&w, "error");
            jw_obj(&w);
            jw_kint(&w, "code", -32601);
            jw_kstr(&w, "message", "not supported");
            jw_obj_end(&w);
            jw_obj_end(&w);
            send_line(s, w.buf);
            jw_free(&w);
        } else if (mid && json_int(mid, -1) == id) {
            const jval *e = json_get(m, "error");
            if (e) {
                snprintf(err, errlen, "%s", json_str(json_get(e, "message"), "the server answered with an error"));
                json_free(m);
                return NULL;
            }
            jval *res = NULL;   // the result, taken out of the message
            jval **link = &m->child;
            for (jval *x = m->child; x; link = &x->next, x = x->next)
                if (x->key && !strcmp(x->key, "result")) { *link = x->next; x->next = NULL; res = x; m->len--; break; }
            json_free(m);
            if (!res) snprintf(err, errlen, "the server's answer has no result");
            return res;
        }
        json_free(m);   // a notification, or something else
    }
}

bool rpc_start(server *s, const jval *conf, volatile int *cancel) {
    const jval *args = json_get(conf, "args"), *env = json_get(conf, "env");
    const int nargs = args ? (int)args->len : 0, nenv = env ? (int)env->len : 0;
    char **argv = calloc((size_t)nargs + 2, sizeof(char *)), **envv = calloc((size_t)nenv + 1, sizeof(char *));
    argv[0] = (char *)json_str(json_get(conf, "command"), "");
    int k = 1;
    for (const jval *a = args ? args->child : NULL; a; a = a->next) argv[k++] = (char *)json_str(a, "");
    k = 0;
    for (const jval *e = env ? env->child : NULL; e; e = e->next) envv[k++] = tool_printf("%s=%s", e->key, json_str(e, ""));
    char *dir = tool_printf("%s/mcp", store_root());
    os_mkdirs(dir);
    char *log = tool_printf("%s/%s.log", dir, s->name);
    s->pid = os_start(argv, os_home(), envv, log, &s->to, &s->from);
    for (int i = 0; i < nenv; i++) free(envv[i]);
    free(envv);
    free(argv);
    free(dir);
    s->err[0] = 0;
    if (s->pid <= 0) {
        s->pid = 0;
        snprintf(s->err, sizeof(s->err), "cannot start %s", json_str(json_get(conf, "command"), ""));
        free(log);
        return false;
    }
    char params[256];
    snprintf(params, sizeof(params), "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
                                     "\"clientInfo\":{\"name\":\"asterism\",\"version\":\"%s\"}}", ASTERISM_VERSION);
    jval *init = rpc_request(s, "initialize", params, START_SECS, cancel, s->err, sizeof(s->err));
    json_free(init);
    if (init) send_line(s, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}");
    // its tools, page by page
    jval *all = init ? json_parse("[]", 2, NULL, 0) : NULL;
    char *cursor = NULL;
    for (int page = 0; all && page < 50; page++) {
        char *p = cursor ? tool_printf("{\"cursor\":\"%s\"}", cursor) : strdup("{}");
        jval *res = rpc_request(s, "tools/list", p, START_SECS, cancel, s->err, sizeof(s->err));
        free(p);
        free(cursor);
        cursor = NULL;
        if (!res) { json_free(all); all = NULL; break; }
        jval *tools = json_get(res, "tools");
        while (tools && tools->type == JARR && tools->child) {   // moved over, one by one
            jval *t = tools->child;
            tools->child = t->next;
            tools->len--;
            t->next = NULL;
            jval **end = &all->child;
            while (*end) end = &(*end)->next;
            *end = t;
            all->len++;
        }
        const char *next = json_str(json_get(res, "nextCursor"), NULL);
        if (next && *next) cursor = strdup(next);
        json_free(res);
        if (!cursor) break;
    }
    free(cursor);
    if (!all) {
        char tail[160] = "";   // what the server said about it
        char *t = os_read_file(log, NULL);
        if (t) {
            const size_t n = strlen(t);
            snprintf(tail, sizeof(tail), "%s", t + (n > 150 ? n - 150 : 0));
            for (char *c = tail; *c; c++) if (*c == '\n') *c = ' ';
            free(t);
        }
        if (*tail) snprintf(s->err + strlen(s->err), sizeof(s->err) - strlen(s->err), " (%s)", tail);
        rpc_stop(s);
        free(log);
        return false;
    }
    free(log);
    s->tools = all;
    return true;
}
