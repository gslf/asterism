// Persist preferences, tool access, pairing and permission changes.
#include "internal.h"

static void a_settings_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "mode", field(f, "mode"));
    jw_kstr(&w, "effort", field(f, "effort"));
    jw_kint(&w, "context", atoi(field(f, "context")));
    post_settings(&w, "Settings saved.");
}

static void a_tools_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    static const char *keys[] = {"search_url", "whisper", "whisper_model", "mcp"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) jw_kstr(&w, keys[i], field(f, keys[i]));
    post_settings(&w, "Tools saved.");
}

static void a_sandbox_net(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kbool(&w, "sandbox_net", !strcmp(v, "1"));
    post_settings(&w, !strcmp(v, "1") ? "Commands can use the network." : "Commands have no network.");
}

static void on_rule_removed(int status, jval **body, intptr_t arg) {
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
    refetch(F_STATE);
}

static void a_mem_del(const char *v, const jval *f) {   // "SCOPE:ID"
    const char *colon = strchr(v, ':');
    if (!colon) return;
    char scope[32];
    snprintf(scope, sizeof(scope), "%.*s", (int)(colon - v), v);
    buf u = {0};
    url_id(&u, "/api/memory/", scope, "/");
    buf_url(&u, colon + 1);
    net_req("DELETE", buf_str(&u), NULL, on_rule_removed, 0);
    buf_free(&u);
}

static void a_rule_del(const char *v, const jval *f) {   // "PROJECT:N"
    const char *colon = strchr(v, ':');
    if (!colon) return;
    char project[32];
    snprintf(project, sizeof(project), "%.*s", (int)(colon - v), v);
    buf u = {0};
    url_id(&u, "/api/projects/", project, "/allow/");
    buf_s(&u, colon + 1);
    net_req("DELETE", buf_str(&u), NULL, on_rule_removed, 0);
    buf_free(&u);
}

static void a_tg_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "telegram_token", field(f, "token"));
    post_settings(&w, *field(f, "token") ? "Telegram bot saved. Now pair your account." : "Telegram is off.");
}

static void a_remote_save(const char *v, const jval *f) {
    if (!*field(f, "key")) {
        toast_add("Enter a remote key before saving.", NULL, true);
        return;
    }
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "remote_key", field(f, "key"));
    post_settings(&w, "Remote key saved.");
}

static void a_remote_off(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "remote_key", "");
    post_settings(&w, "Remote access is off.");
}

static void a_tg_unpair(const char *v, const jval *f) {
    if (!confirm("Unpair your Telegram account? You can pair again with a new code.")) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kbool(&w, "telegram_unpair", true);
    post_settings(&w, "Telegram unpaired.");
}

static void a_theme(const char *v, const jval *f) {
    snprintf(S.theme, sizeof(S.theme), "%s", v);
    js_op("theme", v);
    save_pref("theme", v);
}

const action_entry settings_actions[] = {
    {"rule-del", a_rule_del},
    {"mem-del", a_mem_del},
    {"settings-save", a_settings_save},
    {"tg-save", a_tg_save},
    {"tg-unpair", a_tg_unpair},
    {"remote-save", a_remote_save},
    {"remote-off", a_remote_off},
    {"theme", a_theme},
    {"sandbox-net", a_sandbox_net},
    {"tools-save", a_tools_save},
    {NULL, NULL}
};
