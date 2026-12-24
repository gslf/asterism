// Apply permission rules and guard sensitive paths before executing a tool.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../os.h"
#include "../store.h"
#include "tools.h"

tool_risk tool_risk_of(const tool *t, const tool_ctx *c, const jval *args) {
    return t->risk_of ? t->risk_of(c, args) : t->risk;
}

bool tool_needs_ok(const char *mode, tool_risk r) {
    if (r == RISK_NONE || (mode && !strcmp(mode, "full"))) return false;
    if (mode && !strcmp(mode, "auto")) return r == RISK_EXEC;
    return true;   // manual, or anything unknown
}

char *tool_summary(const char *name, const jval *args) {
    if (!strcmp(name, "plan")) return plan_summary(args);
    if (!strcmp(name, "mcp") && !strcmp(arg_str(args, "action", ""), "call")) {
        jw w;
        jw_init(&w);
        jw_val(&w, json_get(args, "arguments"));
        char *s = tool_printf("mcp: %.60s/%.60s %.250s", arg_str(args, "server", ""), arg_str(args, "tool", ""), w.buf);
        jw_free(&w);
        return s;
    }
    if (!strcmp(name, "test_terminal") || !strcmp(name, "test_ui")) {
        jw w;
        jw_init(&w);
        jw_val(&w, args);
        char *summary = tool_printf("%s: %s", name, w.buf);
        jw_free(&w);
        return summary;
    }
    static const char *keys[] = {"command", "path", "from", "url", "text", "pattern", "action"};
    const char *v = NULL;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]) && !v; i++) v = json_str(json_get(args, keys[i]), NULL);
    char line[400];
    const char *to = json_str(json_get(args, "to"), NULL);
    if (!strcmp(name, "run_command") && arg_bool(args, "outside_sandbox", false)) name = "run_command outside the sandbox";
    if (v && to) snprintf(line, sizeof(line), "%s: %.150s → %.150s", name, v, to);
    else if (v) snprintf(line, sizeof(line), "%s: %.300s", name, v);
    else snprintf(line, sizeof(line), "%s", name);
    for (char *p = line; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    return strdup(line);
}

// Places no tool reads or changes, in any mode: keys, passwords, cloud and browser logins, and the bot's token.
// Commands are not checked: in manual and auto mode the user sees each one.
static const char *const SECRETS[] = {
    ".ssh", ".gnupg", ".aws", ".azure", ".kube", ".docker", ".netrc", ".git-credentials", ".password-store",
    ".local/share/keyrings", ".mozilla", ".config/google-chrome", ".config/chromium", ".config/BraveSoftware",
    ".config/gh", ".config/gcloud",
};

char **tool_secret_places(int *n) {
    const size_t k = sizeof(SECRETS) / sizeof(SECRETS[0]);
    char **out = calloc(k + 2, sizeof(char *));
    *n = 0;
    const char *home = os_home();
    for (size_t i = 0; home && i < k; i++) out[(*n)++] = tool_printf("%s/%s", home, SECRETS[i]);
    if (store_root() && *store_root()) {
        char *settings = tool_printf("%s/settings.json", store_root());
        out[(*n)++] = os_abspath(settings, NULL);
        free(settings);
    }
    return out;
}

bool tool_secret(const char *abs) {
    int n;
    char **places = tool_secret_places(&n);
    bool in = false;
    for (int i = 0; i < n && !in; i++) in = os_inside(abs, places[i]);
    os_free_list(places, n);
    return in;
}

char *tool_run(const char *name, const char *args_json, const tool_ctx *c, bool *ok) {
    *ok = false;
    const tool *t = tool_find(name);
    if (!t) return tool_printf("error: there is no tool called %s", name);
    char err[128] = "";
    jval *args = args_json && *args_json ? json_parse(args_json, strlen(args_json), err, sizeof(err)) : NULL;
    if (args_json && *args_json && (!args || args->type != JOBJ)) {
        json_free(args);
        return tool_printf("error: the arguments are not a JSON object (%s)", err);
    }
    const char *const PATH_KEYS[] = {"path", "from", "to"};
    for (int i = 0; i < 3; i++) {
        const char *p = json_str(json_get(args, PATH_KEYS[i]), NULL);
        if (!p || !*p) continue;
        char *abs = tool_path(c, p);
        const bool secret = tool_secret(abs);
        if (secret) {
            char *e = tool_printf("error: %s holds keys or passwords: no tool reads or changes it", abs);
            free(abs);
            json_free(args);
            return e;
        }
        free(abs);
    }
    char *out = t->run(c, args, ok);
    json_free(args);
    return out;
}
