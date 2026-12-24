// The assistant’s shared key and Telegram pairing are independent of API keys.
#include <string.h>

#include "sections.h"

static void telegram(buf *b) {
    const jval *tg = json_get(S.st, "telegram");
    const bool on = json_bool(json_get(tg, "enabled"), false), paired = json_bool(json_get(tg, "paired"), false);
    const char *bot = json_str(json_get(tg, "bot"), ""), *code = json_str(json_get(tg, "pair_code"), "");
    const char *error = json_str(json_get(tg, "error"), "");
    buf_s(b, "<section data-form=\"tg\">");
    help_heading(b, "telegram");
    buf_s(b, "<p class=\"state\">");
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

// The shared key and the network interface are independent. In particular,
// saving a key while the desktop launcher is running leaves it local.
static void remote(buf *b) {
    const jval *settings = json_get(S.st, "settings");
    const bool key = json_bool(json_get(settings, "remote"), false);
    const char *host = json_str(json_get(settings, "listen_host"), "");
    const int port = (int)json_int(json_get(settings, "listen_port"), 0);
    const bool local = !strncmp(host, "127.", 4);
    buf_s(b, "<section class=\"remote\" data-form=\"remote\"><div class=\"remote-head\">");
    help_heading(b, "remote");
    const char *status = !key ? "Off" : !*host ? "Key saved" : local ? "Key saved · local only" : "Enabled";
    buf_f(b, "<span class=\"badge\">%s</span></div>", status);
    buf_s(b, "<p>Open your chats from another device using a browser or <code>asterism chat</code>. "
             "Anyone with the remote key can access files and run tools within the session’s permissions. "
             "The OpenAI-compatible API uses separate keys.</p>");
    if (*host) {
        buf_s(b, "<div class=\"listen\"><strong>");
        buf_s(b, local ? "This computer only" : !strcmp(host, "0.0.0.0") ? "All network interfaces" : "Network interface");
        buf_s(b, "</strong><code>");
        buf_esc(b, host);
        buf_f(b, ":%d</code></div>", port);
    }
    if (local)
        buf_s(b, "<p>The desktop launcher listens locally. Saving a key does not open a network port.</p>");
    else if (*host)
        buf_s(b, key ? "<p>Other devices that can reach this server need the key to use the assistant.</p>" :
                       "<p>The server is listening on the network. Requests to the assistant from other devices are blocked.</p>");
    buf_f(b, "<label>%s<input name=\"key\" type=\"password\" autocomplete=\"new-password\" "
             "minlength=\"12\" maxlength=\"159\" aria-describedby=\"remote-rules\" placeholder=\"%s\">"
             "<small id=\"remote-rules\">12–159 characters. Use A–Z, a–z, digits, hyphens, underscores or periods.</small></label>",
          key ? "New remote key" : "Remote key", key ? "Replace the saved key" : "Choose a shared key");
    buf_f(b, "<div class=\"abtn\"><button class=\"btn primary\" data-a=\"remote-save\" data-submit>%s</button>",
          key ? "Replace key" : "Save key");
    if (key) buf_s(b, "<button class=\"btn\" data-a=\"remote-off\">Turn off remote access</button>");
    buf_s(b, "</div></section>");
}

void settings_access(buf *b) {
    remote(b);
    telegram(b);
}
