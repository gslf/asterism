// The settings view: defaults for new sessions, Telegram, appearance, and where things are.
#include <string.h>

#include "views.h"

static void telegram(buf *b) {
    const jval *tg = json_get(S.st, "telegram");
    const bool on = json_bool(json_get(tg, "enabled"), false), paired = json_bool(json_get(tg, "paired"), false);
    const char *bot = json_str(json_get(tg, "bot"), ""), *code = json_str(json_get(tg, "pair_code"), "");
    const char *error = json_str(json_get(tg, "error"), "");
    buf_s(b, "<section data-form=\"tg\"><h3>Telegram</h3><p class=\"state\">");
    if (!on) buf_s(b, "Off");
    else if (*error) {
        buf_s(b, "<span class=\"warn\">⚠ ");
        buf_esc(b, error);
        buf_s(b, "</span>");
    } else if (!*bot) buf_s(b, "Connecting…");
    else if (!paired) {
        buf_s(b, "Send to <b>@");
        buf_esc(b, bot);
        buf_s(b, "</b>:</p><p class=\"code\"><code>/pair ");
        buf_esc(b, code);
        buf_s(b, "</code>");
    } else {
        buf_s(b, "Paired with <b>@");
        buf_esc(b, bot);
        buf_s(b, "</b>");
    }
    buf_s(b, "</p><label>Bot token<input name=\"token\" type=\"password\" autocomplete=\"off\" placeholder=\"");
    buf_s(b, on ? "••••••••" : "123456789:AA…");
    buf_s(b, "\"></label><div class=\"abtn\"><button class=\"btn primary\" data-a=\"tg-save\" data-submit>Save "
             "token</button>");
    if (paired) buf_s(b, "<button class=\"btn\" data-a=\"tg-unpair\">Unpair</button>");
    buf_s(b, "</div></section>");
}

// other computers: the key they use the agent with (asterism serve --host 0.0.0.0)
static void remote(buf *b) {
    const bool on = json_bool(json_get(json_get(S.st, "settings"), "remote"), false);
    buf_f(b, "<section data-form=\"remote\"><h3>Remote access</h3><p class=\"state\">%s</p>", on ? "On" : "Off");
    buf_f(b, "<label>Key<input name=\"key\" type=\"password\" autocomplete=\"new-password\" placeholder=\"%s\"></label>",
          on ? "••••••••" : "");
    buf_s(b, "<div class=\"abtn\"><button class=\"btn primary\" data-a=\"remote-save\" data-submit>Save key</button>");
    if (on) buf_s(b, "<button class=\"btn\" data-a=\"remote-off\">Turn off</button>");
    buf_s(b, "</div></section>");
}

static void text_input(buf *b, const char *label, const char *name, const char *placeholder) {
    buf_f(b, "<label>%s<input name=\"%s\" value=\"", label, name);
    buf_esc(b, setting(name));
    buf_s(b, "\" placeholder=\"");
    buf_esc(b, placeholder);
    buf_s(b, "\"></label>");
}

// web search, the transcriber of voice notes, the MCP servers and their state
static void tools(buf *b) {
    buf_s(b, "<section data-form=\"tools\"><h3>Tools</h3>");
    text_input(b, "Search server (SearXNG)", "search_url", "Wikipedia");
    text_input(b, "Transcriber (whisper-cli)", "whisper", "/usr/bin/whisper-cli");
    text_input(b, "Transcriber model", "whisper_model", "ggml-base.bin");
    buf_s(b, "<label>MCP servers<textarea name=\"mcp\" rows=\"6\" spellcheck=\"false\" class=\"mono\" placeholder=\"");
    buf_esc(b, "{\"mcpServers\": {\"name\": {\"command\": \"npx\", \"args\": [\"-y\", \"package\"]}}}");
    buf_s(b, "\">");
    buf_esc(b, setting("mcp"));
    buf_s(b, "</textarea></label>");
    const jval *mcp = json_get(S.st, "mcp");
    if (mcp && mcp->len) {
        buf_s(b, "<table class=\"kv\">");
        for (const jval *m = mcp->child; m; m = m->next) {
            const char *state = json_str(json_get(m, "state"), "off"), *err = json_str(json_get(m, "error"), "");
            buf_s(b, "<tr><td><code>");
            buf_esc(b, json_str(json_get(m, "name"), ""));
            buf_s(b, "</code></td><td>");
            if (!strcmp(state, "up")) buf_f(b, "<span class=\"dot ok\"></span>%d tools", (int)json_num(json_get(m, "tools"), 0));
            else if (!strcmp(state, "failed")) {
                buf_s(b, "<span class=\"warn\">⚠ ");
                buf_esc(b, err);
                buf_s(b, "</span>");
            } else buf_s(b, "<span class=\"dot\"></span>starts when used");
            buf_s(b, "</td></tr>");
        }
        buf_s(b, "</table>");
    }
    buf_s(b, "<div class=\"abtn\"><button class=\"btn primary\" data-a=\"tools-save\" data-submit>Save</button></div></section>");
}

static void memory(buf *b) {
    const jval *mem = json_get(S.st, "memory");
    buf_s(b, "<section><h3>Memory</h3>");
    if (!mem || !mem->len) buf_s(b, "<p class=\"state\">Empty</p>");
    for (const jval *sc = mem ? mem->child : NULL; sc; sc = sc->next) {
        const jval *p = strcmp(sc->key, "global") ? project_get(sc->key) : NULL;
        buf_s(b, "<div class=\"rules\"><span class=\"rhead\">");
        buf_esc(b, p ? json_str(json_get(p, "name"), sc->key) : "Every project");
        buf_s(b, "</span>");
        for (const jval *e = sc->child; e; e = e->next) {
            buf_s(b, "<div class=\"rule\"><span class=\"mtext\">");
            if (json_bool(json_get(e, "rule"), false)) buf_s(b, "<span class=\"badge\">rule</span> ");
            buf_esc(b, json_str(json_get(e, "text"), ""));
            buf_s(b, "</span><button class=\"x\" title=\"Forget\" data-a=\"mem-del\" data-v=\"");
            buf_esc(b, sc->key);
            buf_s(b, ":");
            buf_esc(b, json_str(json_get(e, "id"), ""));
            buf_s(b, "\">✕</button></div>");
        }
        buf_s(b, "</div>");
    }
    buf_s(b, "</section>");
}

static void skills(buf *b) {
    const jval *sk = json_get(S.st, "skills");
    buf_s(b, "<section><h3>Skills</h3>");
    if (!sk || !sk->len) buf_s(b, "<p class=\"state\">None</p>");
    else buf_s(b, "<table class=\"kv skills\">");
    for (const jval *s = sk ? sk->child : NULL; s; s = s->next) {
        buf_s(b, "<tr><td><code>");
        buf_esc(b, json_str(json_get(s, "name"), ""));
        buf_s(b, "</code></td><td title=\"");
        buf_esc(b, json_str(json_get(s, "dir"), ""));
        buf_s(b, "\">");
        buf_esc(b, json_str(json_get(s, "description"), ""));
        buf_s(b, "</td></tr>");
    }
    if (sk && sk->len) buf_s(b, "</table>");
    buf_s(b, "</section>");
}

void view_settings(buf *b) {
    buf_s(b, "<div class=\"page settings\"><section data-form=\"defaults\"><h3>New sessions</h3><label>Permissions");
    select_mode(b, "name=\"mode\"", setting("mode"));
    buf_s(b, "</label><label>Thinking");
    select_effort(b, "name=\"effort\"", setting("effort"));
    buf_f(b, "</label><label>Context<input name=\"context\" type=\"number\" min=\"4096\" step=\"1024\" value=\"%lld\">"
             "</label>"
             "<div class=\"abtn\"><button class=\"btn primary\" data-a=\"settings-save\" data-submit>Save</button></div>"
             "</section>",
          (long long)json_int(json_get(json_get(S.st, "settings"), "context"), 32768));
    if (json_bool(json_get(S.st, "sandbox"), false))
        buf_f(b, "<section data-form=\"net\"><h3>Sandbox</h3><label class=\"check\"><input type=\"checkbox\" "
                 "name=\"sandbox_net\"%s data-a=\"sandbox-net\"> Network for commands</label></section>",
              json_bool(json_get(json_get(S.st, "settings"), "sandbox_net"), false) ? " checked" : "");
    else buf_s(b, "<section><h3>Sandbox</h3><p class=\"state\">Off</p></section>");
    telegram(b);
    remote(b);
    tools(b);
    memory(b);
    skills(b);
    static const char *const THEMES[] = {"auto", "light", "dark"};
    static const char *const THEME_LABELS[] = {"Like the system", "Light", "Dark"};
    buf_s(b, "<section><h3>Appearance</h3><label>Theme");
    select_of(b, "data-a=\"theme\"", THEMES, THEME_LABELS, 3, S.theme);
    buf_s(b, "</label></section><section><h3>About</h3><table class=\"kv\"><tr><td>Version</td><td>");
    buf_esc(b, json_str(json_get(S.st, "version"), ""));
    buf_s(b, "</td></tr><tr><td>Data</td><td><code>");
    buf_esc(b, json_str(json_get(S.st, "data"), ""));
    buf_s(b, "</code></td></tr><tr><td>Model</td><td><code>");
    buf_esc(b, json_str(json_get(S.st, "model_url"), ""));
    buf_s(b, "</code></td></tr></table></section></div>");
}
