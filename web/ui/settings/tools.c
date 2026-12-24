// Tool configuration, command isolation and the assistant’s saved instructions.
#include <string.h>

#include "sections.h"

static void text_input(buf *b, const char *label, const char *name, const char *placeholder) {
    buf_f(b, "<label>%s<input name=\"%s\" value=\"", label, name);
    buf_esc(b, setting(name));
    buf_s(b, "\" placeholder=\"");
    buf_esc(b, placeholder);
    buf_s(b, "\"></label>");
}

// web search, the transcriber of voice notes, the MCP servers and their state
static void tools(buf *b) {
    buf_s(b, "<section data-form=\"tools\">");
    help_heading(b, "tools");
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
    buf_s(b, "<section>");
    help_heading(b, "memory");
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
    buf_s(b, "<section>");
    help_heading(b, "skills");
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

void settings_tools(buf *b) {
    const jval *settings = json_get(S.st, "settings");
    buf_s(b, "<section data-form=\"net\">");
    help_heading(b, "sandbox");
    if (json_bool(json_get(S.st, "sandbox"), false))
        buf_f(b, "<label class=\"check\"><input type=\"checkbox\" name=\"sandbox_net\"%s data-a=\"sandbox-net\"> "
                 "Network for commands</label>",
              json_bool(json_get(settings, "sandbox_net"), false) ? " checked" : "");
    else buf_s(b, "<p class=\"state\">Off</p>");
    buf_s(b, "</section>");
    tools(b);
    memory(b);
    skills(b);
}
