// Load server definitions and stop active connections when configuration changes.
#define _GNU_SOURCE
#include "internal.h"

static char *config_path(void) { return tool_printf("%s/mcp.json", store_root()); }

char *mcp_config_text(void) {
    char *path = config_path();
    char *t = os_read_file(path, NULL);
    free(path);
    return t ? t : strdup("");
}

// the "mcpServers" object of the configuration, in *root (json_free it); NULL when there is none
const jval *rpc_servers_conf(jval **root) {
    char *t = mcp_config_text();
    *root = *t ? json_parse(t, strlen(t), NULL, 0) : NULL;
    free(t);
    const jval *s = json_get(*root, "mcpServers");
    return s && s->type == JOBJ && s->len ? s : NULL;
}

bool mcp_configured(void) {
    jval *root;
    const bool yes = rpc_servers_conf(&root) != NULL;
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

void rpc_stop(server *s) {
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
    pthread_mutex_lock(&registry.mu);
    for (int i = 0; i < registry.count; i++) {
        pthread_mutex_lock(&registry.servers[i]->mu);
        rpc_stop(registry.servers[i]);
        pthread_mutex_unlock(&registry.servers[i]->mu);
        pthread_mutex_destroy(&registry.servers[i]->mu);
        free(registry.servers[i]->rb);
        free(registry.servers[i]);
    }
    registry.count = 0;
    pthread_mutex_unlock(&registry.mu);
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
