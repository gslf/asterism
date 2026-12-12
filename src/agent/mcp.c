// MCP servers. Each one is a program that talks JSON-RPC on its standard input and output, a message per line.
// A server starts the first time it is needed (initialize, then the list of its tools) and stays up until the
// configuration changes or the agent stops. The model reaches the servers only through the mcp tool, which lists
// their tools and calls one: their descriptions and schemas cost nothing in the prompt until they are used.
#define _GNU_SOURCE
#include "mcp.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../util.h"
#include "os.h"
#include "store.h"
#include "tools/tools.h"

#define MAX_SERVERS 16
#define START_SECS 60     // to start and answer initialize (npx may download the server first)
#define CALL_SECS 300
#define LINE_MAX_BYTES (32 << 20)

typedef struct {
    char name[64];
    int pid, to, from;   // pid 0: not running
    char err[300];       // why it failed, "" when it did not
    jval *tools;         // its tools (array), once listed
    char *rb;            // what was read and is not yet a whole line
    size_t rn, rcap;
    int next_id;
    pthread_mutex_t mu;  // one request at a time
} server;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // the table
static server *g_srv[MAX_SERVERS];
static int g_n;

static char *config_path(void) { return tool_printf("%s/mcp.json", store_root()); }

char *mcp_config_text(void) {
    char *path = config_path();
    char *t = os_read_file(path, NULL);
    free(path);
    return t ? t : strdup("");
}

// the "mcpServers" object of the configuration, in *root (json_free it); NULL when there is none
static const jval *servers_conf(jval **root) {
    char *t = mcp_config_text();
    *root = *t ? json_parse(t, strlen(t), NULL, 0) : NULL;
    free(t);
    const jval *s = json_get(*root, "mcpServers");
    return s && s->type == JOBJ && s->len ? s : NULL;
}

bool mcp_configured(void) {
    jval *root;
    const bool yes = servers_conf(&root) != NULL;
    json_free(root);
    return yes;
}

static bool name_ok(const char *n) {
    if (!*n || strlen(n) >= 64) return false;
    for (const char *p = n; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_'))
            return false;
    return true;
}

static void stop(server *s) {
    if (s->pid > 0) {
        close(s->to);
        close(s->from);
        os_stop(s->pid);
    }
    s->pid = 0;
    s->rn = 0;
    json_free(s->tools);
    s->tools = NULL;
}

void mcp_shutdown(void) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_n; i++) {
        pthread_mutex_lock(&g_srv[i]->mu);
        stop(g_srv[i]);
        pthread_mutex_unlock(&g_srv[i]->mu);
        pthread_mutex_destroy(&g_srv[i]->mu);
        free(g_srv[i]->rb);
        free(g_srv[i]);
    }
    g_n = 0;
    pthread_mutex_unlock(&g_mu);
}

bool mcp_config_set(const char *text, char *err, size_t errlen) {
    while (*text == ' ' || *text == '\n' || *text == '\t') text++;
    char *path = config_path();
    bool ok = true;
    if (!*text) remove(path);
    else {
        char perr[128];
        jval *v = json_parse(text, strlen(text), perr, sizeof(perr));
        const jval *s = json_get(v, "mcpServers");
        if (!v) { snprintf(err, errlen, "not JSON: %s", perr); ok = false; }
        else if (!s || s->type != JOBJ) { snprintf(err, errlen, "it needs an object mcpServers"); ok = false; }
        for (const jval *x = ok ? s->child : NULL; x && ok; x = x->next) {
            const jval *cmd = json_get(x, "command"), *args = json_get(x, "args"), *env = json_get(x, "env");
            if (!name_ok(x->key)) { snprintf(err, errlen, "%.64s: a name has only letters, digits, - and _", x->key); ok = false; }
            else if (!cmd || cmd->type != JSTR || !*cmd->str) { snprintf(err, errlen, "%s: command is missing", x->key); ok = false; }
            else if (args && args->type != JARR) { snprintf(err, errlen, "%s: args must be a list", x->key); ok = false; }
            else if (env && env->type != JOBJ) { snprintf(err, errlen, "%s: env must be an object", x->key); ok = false; }
        }
        json_free(v);
        if (ok && !os_write_file(path, text, strlen(text))) { snprintf(err, errlen, "cannot save %s", path); ok = false; }
    }
    free(path);
    if (ok) mcp_shutdown();   // they start again, as configured now, when needed
    return ok;
}

/* ---------------- talking to a server ---------------- */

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
        struct pollfd pf = {.fd = s->from, .events = POLLIN};
        if (poll(&pf, 1, 200) <= 0) continue;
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
static jval *request(server *s, const char *method, const char *params, double secs, volatile int *cancel, char *err,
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

static bool start(server *s, const jval *conf, volatile int *cancel) {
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
    jval *init = request(s, "initialize", params, START_SECS, cancel, s->err, sizeof(s->err));
    json_free(init);
    if (init) send_line(s, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}");
    // its tools, page by page
    jval *all = init ? json_parse("[]", 2, NULL, 0) : NULL;
    char *cursor = NULL;
    for (int page = 0; all && page < 50; page++) {
        char *p = cursor ? tool_printf("{\"cursor\":\"%s\"}", cursor) : strdup("{}");
        jval *res = request(s, "tools/list", p, START_SECS, cancel, s->err, sizeof(s->err));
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
        stop(s);
        free(log);
        return false;
    }
    free(log);
    s->tools = all;
    return true;
}

// The server named, running, with its lock held (release with pthread_mutex_unlock(&s->mu)); NULL and err when it
// is not set up or cannot start.
static server *open_server(const char *name, volatile int *cancel, char *err, size_t errlen) {
    jval *root;
    const jval *conf = json_get(servers_conf(&root), name);
    if (!conf) {
        snprintf(err, errlen, "there is no MCP server %s", name);
        json_free(root);
        return NULL;
    }
    pthread_mutex_lock(&g_mu);
    server *s = NULL;
    for (int i = 0; i < g_n && !s; i++) if (!strcmp(g_srv[i]->name, name)) s = g_srv[i];
    if (!s && g_n < MAX_SERVERS) {
        s = calloc(1, sizeof(server));
        snprintf(s->name, sizeof(s->name), "%s", name);
        pthread_mutex_init(&s->mu, NULL);
        g_srv[g_n++] = s;
    }
    if (s) pthread_mutex_lock(&s->mu);
    pthread_mutex_unlock(&g_mu);
    if (!s) snprintf(err, errlen, "too many MCP servers");
    else if (!s->pid && !start(s, conf, cancel)) {
        snprintf(err, errlen, "%s: %s", name, s->err);
        pthread_mutex_unlock(&s->mu);
        s = NULL;
    }
    json_free(root);
    return s;
}

static const jval *find_tool(const server *s, const char *tool) {
    for (const jval *t = s->tools ? s->tools->child : NULL; t; t = t->next)
        if (!strcmp(json_str(json_get(t, "name"), ""), tool)) return t;
    return NULL;
}

/* ---------------- the mcp tool ---------------- */

char *mcp_list(volatile int *cancel, bool *ok) {
    jval *root;
    const jval *conf = servers_conf(&root);
    char *out = strdup("");
    for (const jval *x = conf ? conf->child : NULL; x; x = x->next) {
        char err[400];
        server *s = open_server(x->key, cancel, err, sizeof(err));
        char *more;
        if (!s) more = tool_printf("%s%s: not available: %s\n", out, x->key, err);
        else {
            more = tool_printf("%s%s:\n", out, x->key);
            for (const jval *t = s->tools->child; t; t = t->next) {
                const char *d = json_str(json_get(t, "description"), "");
                const size_t n = strcspn(d, "\n");
                char *line = tool_printf("%s- %s: %.*s\n", more, json_str(json_get(t, "name"), ""), (int)(n > 200 ? 200 : n), d);
                free(more);
                more = line;
            }
            pthread_mutex_unlock(&s->mu);
        }
        free(out);
        out = more;
    }
    json_free(root);
    if (!*out) {
        free(out);
        return tool_printf("error: no MCP server is set up");
    }
    *ok = true;
    char *res = tool_printf("%sCall one with action call, server, tool and arguments; action schema gives its arguments.", out);
    free(out);
    return res;
}

char *mcp_schema(const char *server_name, const char *tool, volatile int *cancel, bool *ok) {
    char err[400];
    server *s = open_server(server_name, cancel, err, sizeof(err));
    if (!s) return tool_printf("error: %s", err);
    const jval *t = find_tool(s, tool);
    char *out;
    if (!t) out = tool_printf("error: %s has no tool %s", server_name, tool);
    else {
        jw w;
        jw_init(&w);
        const jval *schema = json_get(t, "inputSchema");
        if (schema) jw_val(&w, schema);
        else jw_raw(&w, "{}");
        out = tool_printf("%s/%s: %s\nArguments (JSON schema): %s", server_name, tool,
                          json_str(json_get(t, "description"), ""), w.buf);
        jw_free(&w);
        *ok = true;
    }
    pthread_mutex_unlock(&s->mu);
    return out;
}

static const char *extension(const char *mime) {
    if (strstr(mime, "png")) return "png";
    if (strstr(mime, "jpeg") || strstr(mime, "jpg")) return "jpg";
    if (strstr(mime, "gif")) return "gif";
    if (strstr(mime, "webp")) return "webp";
    if (strstr(mime, "wav")) return "wav";
    if (strstr(mime, "mpeg")) return "mp3";
    return "bin";
}

char *mcp_call(const char *server_name, const char *tool, const char *arguments, const char *files_dir,
               volatile int *cancel, char **picture, bool *ok) {
    char err[400];
    server *s = open_server(server_name, cancel, err, sizeof(err));
    if (!s) return tool_printf("error: %s", err);
    if (!find_tool(s, tool)) {
        pthread_mutex_unlock(&s->mu);
        return tool_printf("error: %s has no tool %s; action list shows them", server_name, tool);
    }
    jw p;
    jw_init(&p);
    jw_obj(&p);
    jw_kstr(&p, "name", tool);
    jw_key(&p, "arguments");
    jw_raw(&p, arguments && *arguments ? arguments : "{}");
    jw_obj_end(&p);
    jval *res = request(s, "tools/call", p.buf, CALL_SECS, cancel, err, sizeof(err));
    jw_free(&p);
    if (!res && (!strcmp(err, "the server stopped") || (cancel && *cancel) || strstr(err, "in time")))
        stop(s);   // it starts again next time, from a clean state
    pthread_mutex_unlock(&s->mu);
    if (!res) return tool_printf("error: %s", err);
    // its content: text as it is, pictures and sounds saved as files
    char *out = strdup("");
    int k = 0;
    for (const jval *c = json_get(res, "content") ? json_get(res, "content")->child : NULL; c; c = c->next, k++) {
        const char *type = json_str(json_get(c, "type"), "");
        char *more = NULL;
        if (!strcmp(type, "text")) more = tool_printf("%s%s%s", out, *out ? "\n" : "", json_str(json_get(c, "text"), ""));
        else if (!strcmp(type, "image") || !strcmp(type, "audio")) {
            size_t n = 0;
            void *data = asterism_unbase64(json_str(json_get(c, "data"), ""), &n);
            char *path = tool_printf("%s/mcp-%s-%lld-%d.%s", files_dir, tool, (long long)os_time(), k,
                                     extension(json_str(json_get(c, "mimeType"), "")));
            os_mkdirs(files_dir);
            const bool saved = data && os_write_file(path, data, n);
            if (saved && picture && !*picture && tool_picture_kind(path)) *picture = strdup(path);
            more = saved ? tool_printf("%s%s[%s saved as %s, %zu bytes]", out, *out ? "\n" : "", type, path, n)
                         : tool_printf("%s%s[%s that could not be saved]", out, *out ? "\n" : "", type);
            free(path);
            free(data);
        } else if (!strcmp(type, "resource")) {
            const jval *r = json_get(c, "resource");
            more = tool_printf("%s%s[%s]\n%s", out, *out ? "\n" : "", json_str(json_get(r, "uri"), ""),
                               json_str(json_get(r, "text"), "(not text)"));
        } else if (!strcmp(type, "resource_link"))
            more = tool_printf("%s%s[link: %s]", out, *out ? "\n" : "", json_str(json_get(c, "uri"), ""));
        if (more) { free(out); out = more; }
    }
    const jval *structured = json_get(res, "structuredContent");
    if (!*out && structured) {
        jw w;
        jw_init(&w);
        jw_val(&w, structured);
        free(out);
        out = strdup(w.buf);
        jw_free(&w);
    }
    const bool failed = json_bool(json_get(res, "isError"), false);
    json_free(res);
    const size_t n = strlen(out);
    char *r = n > TOOL_OUT_MAX ? tool_printf("%s%.*s\n[... %zu more bytes not shown]", failed ? "error: " : "", TOOL_OUT_MAX,
                                             out, n - TOOL_OUT_MAX)
                               : tool_printf("%s%s", failed ? "error: " : "", *out ? out : "(no output)");
    free(out);
    *ok = !failed;
    return r;
}

void mcp_status_json(jw *w) {
    jval *root;
    const jval *conf = servers_conf(&root);
    jw_arr(w);
    for (const jval *x = conf ? conf->child : NULL; x; x = x->next) {
        jw_obj(w);
        jw_kstr(w, "name", x->key);
        const char *state = "off", *error = "";
        int tools = 0;
        pthread_mutex_lock(&g_mu);
        for (int i = 0; i < g_n; i++) {
            if (strcmp(g_srv[i]->name, x->key)) continue;
            if (!pthread_mutex_trylock(&g_srv[i]->mu)) {   // a server busy with a call is up
                state = g_srv[i]->pid ? "up" : g_srv[i]->err[0] ? "failed" : "off";
                tools = g_srv[i]->tools ? (int)g_srv[i]->tools->len : 0;
                jw_kstr(w, "error", g_srv[i]->pid ? "" : g_srv[i]->err);
                pthread_mutex_unlock(&g_srv[i]->mu);
                error = NULL;
            } else state = "up";
        }
        pthread_mutex_unlock(&g_mu);
        if (error) jw_kstr(w, "error", error);
        jw_kstr(w, "state", state);
        jw_kint(w, "tools", tools);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    json_free(root);
}
