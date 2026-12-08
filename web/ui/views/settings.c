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
    telegram(b);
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
