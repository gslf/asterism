// Discover and invoke tools on configured MCP servers.
#define _GNU_SOURCE
#include "mcp/internal.h"

mcp_registry registry = { .mu = PTHREAD_MUTEX_INITIALIZER };

// The caller owns the connection lock on success.
static server *open_server(const char *name, volatile int *cancel, char *err, size_t errlen) {
    jval *root;
    const jval *conf = json_get(rpc_servers_conf(&root), name);
    if (!conf) {
        snprintf(err, errlen, "there is no MCP server %s", name);
        json_free(root);
        return NULL;
    }
    pthread_mutex_lock(&registry.mu);
    server *s = NULL;
    for (int i = 0; i < registry.count && !s; i++) if (!strcmp(registry.servers[i]->name, name)) s = registry.servers[i];
    if (!s && registry.count < MAX_SERVERS) {
        s = calloc(1, sizeof(server));
        snprintf(s->name, sizeof(s->name), "%s", name);
        pthread_mutex_init(&s->mu, NULL);
        registry.servers[registry.count++] = s;
    }
    if (s) pthread_mutex_lock(&s->mu);
    pthread_mutex_unlock(&registry.mu);
    if (!s) snprintf(err, errlen, "too many MCP servers");
    else if (!s->pid && !rpc_start(s, conf, cancel)) {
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
    const jval *conf = rpc_servers_conf(&root);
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
    jval *res = rpc_request(s, "tools/call", p.buf, CALL_SECS, cancel, err, sizeof(err));
    jw_free(&p);
    if (!res && (!strcmp(err, "the server stopped") || (cancel && *cancel) || strstr(err, "in time")))
        rpc_stop(s);   // it starts again next time, from a clean state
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
    const jval *conf = rpc_servers_conf(&root);
    jw_arr(w);
    for (const jval *x = conf ? conf->child : NULL; x; x = x->next) {
        jw_obj(w);
        jw_kstr(w, "name", x->key);
        const char *state = "off", *error = "";
        int tools = 0;
        pthread_mutex_lock(&registry.mu);
        for (int i = 0; i < registry.count; i++) {
            if (strcmp(registry.servers[i]->name, x->key)) continue;
            if (!pthread_mutex_trylock(&registry.servers[i]->mu)) {   // a server busy with a call is up
                state = registry.servers[i]->pid ? "up" : registry.servers[i]->err[0] ? "failed" : "off";
                tools = registry.servers[i]->tools ? (int)registry.servers[i]->tools->len : 0;
                jw_kstr(w, "error", registry.servers[i]->pid ? "" : registry.servers[i]->err);
                pthread_mutex_unlock(&registry.servers[i]->mu);
                error = NULL;
            } else state = "up";
        }
        pthread_mutex_unlock(&registry.mu);
        if (error) jw_kstr(w, "error", error);
        jw_kstr(w, "state", state);
        jw_kint(w, "tools", tools);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    json_free(root);
}
