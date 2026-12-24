// The form is independent of the live region. Polls must not reset the port
// being typed or overwrite a newer response to Apply.
#include <stdlib.h>
#include <string.h>
#include "../net.h"
#include "../js.h"
#include "../text/fmt.h"
#include "views.h"

static void received(int status, jval **body, intptr_t epoch) {
    if (epoch != S.api_epoch) return;
    bool saving = S.saving_api;
    S.saving_api = S.polling_api = false;
    if (status != 200 || !*body || (*body)->type != JOBJ) {
        if (saving) toast_add(net_error(status, *body), NULL, true);
        else S.api_down = true;
        if (S.view == V_API) S.dirty |= S.api ? R_API : R_VIEW;
        return;
    }
    bool initial = !S.api;
    json_free(S.api);
    S.api = *body;
    *body = NULL;
    S.api_down = false;
    if (S.view == V_API) S.dirty |= initial ? R_VIEW : R_API;
    if (saving && json_get(S.api, "secret")) {
        S.api_secret = jtake(S.api, "secret");
        S.modal = M_API_KEY;
        S.dirty |= R_MODAL;
        js_op("clear", "#key-name");
    } else if (saving) toast_add("API updated.", NULL, false);
}

void api_poll(void) {
    if (S.polling_api || S.saving_api) return;
    S.polling_api = true;
    net_req("GET", "/api/openai", NULL, received, ++S.api_epoch);
}

void api_action(const char *v, const jval *f) {
    if (!strcmp(v, "filter")) {
        S.errors_only = !S.errors_only;
        S.dirty |= R_API;
        return;
    }
    if (!S.api || S.saving_api) return;
    jw w;
    jw_init(&w);
    if (!strcmp(v, "clear")) jw_raw(&w, "{\"clear\":true}");
    else if (!strcmp(v, "generate") || !strncmp(v, "revoke:", 7)) {
        bool create = !strcmp(v, "generate");
        if (!create) {
            const char *q = "Revoke this API key? Clients using it will lose access immediately.";
            if (!js_confirm(q, (int)strlen(q))) { jw_free(&w); return; }
        }
        jw_obj(&w);
        if (create) jw_kstr(&w, "create_key", json_str(json_get(f, "name"), ""));
        else jw_kstr(&w, "revoke_key", v + 7);
        jw_obj_end(&w);
    } else {
        const char *p = json_str(json_get(f, "port"), "");
        int n = 0;
        for (const char *q = p; *q; q++) {
            if (*q < '0' || *q > '9' || (n = n * 10 + *q - '0') > 65535) { n = -1; break; }
        }
        if (*p && n <= 0) {
            jw_free(&w);
            toast_add("Enter a port from 1 to 65535, or leave it empty to share the web port.", NULL, true);
            return;
        }
        jw_obj(&w);
        jw_kint(&w, "port", n);
        jw_kbool(&w, "enabled", json_bool(json_get(f, "enabled"), false));
        jw_kbool(&w, "logging", json_bool(json_get(f, "logging"), false));
        jw_obj_end(&w);
    }
    S.saving_api = true;
    net_req("POST", "/api/openai", w.buf, received, ++S.api_epoch);
    jw_free(&w);
}

static long long count(const jval *v, const char *name) { return json_int(json_get(v, name), 0); }
static bool flag(const char *name) { return json_bool(json_get(S.api, name), false); }

static void summary(buf *b, const char *label, const char *field) {
    buf_f(b, "<div><div class=\"mu\">%s</div><strong>", label);
    fmt_count(b, count(S.api, field));
    buf_s(b, "</strong></div>");
}

static void log_table(buf *b) {
    buf_s(b, "<div class=\"dashboard-line\"><strong>Request log</strong>");
    if (!flag("logging")) {
        buf_s(b, "</div><div class=\"mu\">Logging is off. No request history is retained.</div>");
        return;
    }
    buf_f(b, "<button class=\"btn\" data-a=\"api\" data-v=\"filter\">%s</button>"
          "<button class=\"btn\" data-a=\"api\" data-v=\"clear\">Clear log</button></div>",
          S.errors_only ? "Show all" : "Errors only");
    buf_s(b, "<div class=\"mu\">Last 100 completed requests in memory · No prompts, responses or credentials</div>"
             "<div class=\"wide api-log\" data-s=\"api-log\"><table class=\"st\"><thead><tr>"
             "<th>Local time</th><th>Endpoint</th><th>Port</th><th>Status</th><th>Duration</th>"
             "<th>Input</th><th>Output</th></tr></thead><tbody>");
    const jval *items = json_get(S.api,"log");
    int rows = 0;
    for (const jval *e = items ? items->child : NULL; e; e = e->next) {
        int status = (int)count(e,"status");
        if (S.errors_only && status < 400) continue;
        rows++;
        int t = (int)((count(e,"time") + fmt_tz * 60) % 86400);
        buf_f(b, "<tr><td>%02d:%02d:%02d</td><td><code>", t/3600, t/60%60, t%60);
        buf_esc(b, json_str(json_get(e,"method"), ""));
        buf_s(b, " ");
        buf_esc(b, json_str(json_get(e,"path"), ""));
        buf_s(b, "</code>");
        if (json_bool(json_get(e,"stream"), false)) buf_s(b, " <span class=\"badge\">SSE</span>");
        buf_f(b, "</td><td>%d</td><td class=\"%s\">%d</td><td>%.1f ms</td>",
              (int)count(e,"port"), status >= 400 ? "api-error" : "api-ok", status, json_num(json_get(e,"ms"),0));
        const char *fields[] = {"input","output"};
        for (int i = 0; i < 2; i++) {
            buf_s(b, "<td>");
            if (json_get(e, fields[i])) fmt_count(b, count(e,fields[i]));
            else buf_s(b, "—");
            buf_s(b, "</td>");
        }
        buf_s(b, "</tr>");
    }
    if (!rows) buf_f(b, "<tr><td colspan=\"7\" class=\"mu\">%s</td></tr>",
                     S.errors_only ? "No errors in this log." : "No requests yet. Try GET /v1/models.");
    buf_s(b, "</tbody></table></div>");
}

static void key_list(buf *b) {
    const jval *keys = json_get(S.api, "keys");
    if (flag("cli_keyed")) buf_s(b, "<div class=\"mu\">A separate key is configured with --api-key.</div>");
    if (!flag("keyed"))
        buf_s(b, "<div class=\"mu\">Generating your first key will require a key for all completions.</div>");
    else if (!flag("cli_keyed") && (!keys || !keys->len))
        buf_s(b, "<div class=\"mu\">No active keys. Generate one to allow completions.</div>");
    for (const jval *k = keys ? keys->child : NULL; k; k = k->next) {
        const char *name = json_str(json_get(k, "name"), "");
        const char *id = json_str(json_get(k, "id"), "");
        buf_s(b, "<div class=\"manage-row\"><span>");
        buf_esc(b, *name ? name : "API key");
        buf_s(b, "</span><code>…");
        buf_esc(b, id);
        buf_s(b, "</code><button class=\"btn danger\" data-a=\"api\" data-v=\"revoke:");
        buf_esc(b, id);
        buf_s(b, "\">Revoke</button></div>");
    }
}

void view_api_status(buf *b) {
    key_list(b);
    const jval *r = json_get(S.api, "readiness");
    bool ready = !strcmp(json_str(json_get(r,"model_state"),""),"ready") &&
                 !strcmp(json_str(json_get(r,"engine_state"),""),"ready");
    bool online = !S.api_down && flag("enabled") && !flag("failed");
    const char *status = S.api_down ? "Server unavailable" : flag("failed") ? "Listener failed" :
                         !online ? "Disabled" : ready ? "Ready" : "Waiting for model";
    int port = (int)count(S.api, "port");
    buf_s(b, "<div class=\"api-banner\"><div class=\"dashboard-line\"><strong>");
    buf_f(b, "<span class=\"lamp %s\"></span>%s</strong>", !online ? "red" : ready ? "green" : "yellow", status);
    buf_esc(b, json_str(json_get(r, "engine"), ""));
    buf_s(b, " · ");
    buf_esc(b, json_str(json_get(r, "model"), ""));
    buf_s(b, "</div><div class=\"dashboard-line\"><code>http://");
    const char *host = json_str(json_get(S.api,"host"), "127.0.0.1");
    buf_esc(b, host);
    int actual = port ? port : (int)count(S.api,"web_port");
    buf_f(b, ":%d/v1</code><button class=\"btn\" data-a=\"copy\" data-v=\"http://", actual);
    buf_esc(b, host);
    buf_f(b, ":%d/v1\">Copy base URL</button></div><div class=\"mu\">%s · %s</div></div>",
          actual, port ? "Local API port" : "Shared web port",
          flag("keyed") ? "Completions require a bearer key" : "No API key configured");
    buf_s(b, "<div class=\"api-stats\">");
    summary(b, "Requests", "requests");
    summary(b, "In flight", "active");
    summary(b, "Errors", "errors");
    buf_s(b, "<div><div class=\"mu\">Server uptime</div><strong>");
    fmt_secs(b, count(S.api,"uptime"), false);
    buf_s(b, "</strong></div></div><div class=\"api-routes\">"
             "<code>GET /v1/models</code><code>POST /v1/chat/completions</code><code>POST /v1/completions</code></div>");
    log_table(b);
}

void view_api(buf *b) {
    buf_s(b, "<div class=\"mon api-page\">");
    if (!S.api) {
        buf_s(b, S.api_down ? "API management unavailable. Open Asterism locally." : "Loading API status…");
    } else {
        buf_s(b, "<div class=\"api-config\" data-form=\"api\"><label>API port "
                 "<input name=\"port\" inputmode=\"numeric\" maxlength=\"5\" placeholder=\"Shared\" value=\"");
        if (count(S.api, "port")) buf_f(b, "%d", (int)count(S.api,"port"));
        buf_f(b, "\"></label><label><input type=\"checkbox\" name=\"enabled\"%s> Enable API</label>"
                 "<div class=\"help-heading\"><label><input type=\"checkbox\" name=\"logging\"%s> Log requests</label>",
              flag("enabled") ? " checked" : "", flag("logging") ? " checked" : "");
        help_button(b, "logging");
        buf_f(b, "</div><button class=\"btn primary\" data-a=\"api\" data-v=\"save\" data-submit>Apply</button>"
                 "<div class=\"mu\">Apps and scripts can use the model here. Access to your chats is managed separately in Settings → Access. "
                 "Leave the port blank to share web port %d, or choose a separate port for local use only.</div></div>",
              (int)count(S.api,"web_port"));
        buf_s(b, "<div class=\"api-config key-config\" data-form=\"key\">");
        help_heading(b, "keys");
        buf_s(b, "<input id=\"key-name\" name=\"name\" maxlength=\"32\" autocomplete=\"off\" "
                 "aria-label=\"Key name\" placeholder=\"Key name (optional)\">"
                 "<button class=\"btn\" data-a=\"api\" data-v=\"generate\" data-submit>Generate key</button></div>"
                 "<div id=\"api-status\">");
        view_api_status(b);
        buf_s(b, "</div>");
    }
    buf_s(b, "</div>");
}
