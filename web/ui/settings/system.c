// Desktop updates, theme and installation paths.
#include <string.h>

#include "sections.h"

void view_updates(buf *b) {
    const jval *u = json_get(S.update_check ? S.update_check : S.st, "updates");
    if (!u) return;
    const char *latest = json_str(json_get(u, "latest"), "");
    const char *previous = json_str(json_get(u, "previous"), "");
    const char *failed = json_str(json_get(u, "failed"), "");
    const bool managed = json_bool(json_get(u, "managed"), false);
    const bool available = json_bool(json_get(u, "available"), false);
    buf_s(b, "<h3>Updates</h3><p class=\"state\">Installed version <b>");
    buf_esc(b, json_str(json_get(S.st, "version"), ""));
    buf_s(b, "</b>");
    if (*latest) {
        buf_s(b, available ? " · Available " : " · Up to date · Latest release ");
        buf_esc(b, latest);
        buf_s(b, " · <a target=\"_blank\" rel=\"noopener noreferrer\" href=\"https://github.com/gslf/asterism/releases/tag/v");
        buf_url(b, latest);
        buf_s(b, "\">Release notes</a>");
    }
    buf_s(b, "</p>");
    if (*failed) {
        buf_s(b, "<p class=\"state\"><span class=\"warn\">Could not start version ");
        buf_esc(b, failed);
        buf_s(b, ". The previous version was restored.</span></p>");
    }
    if (!managed) buf_s(b, "<p class=\"state\">Open Asterism from the installed desktop shortcut to apply updates here.</p>");
    if (*S.update_action) {
        buf_s(b, "<p role=\"status\">");
        buf_s(b, !strcmp(S.update_action, "check") ? "Checking GitHub Releases…" :
                 !strcmp(S.update_action, "apply") ? "Downloading and verifying the update…" :
                 !strcmp(S.update_action, "stop") ? "Stopping Asterism…" : "Restoring the previous version…");
        buf_s(b, "</p>");
        return;
    }
    buf_s(b, "<div class=\"abtn\"><button class=\"btn\" data-a=\"update\" data-v=\"check\">Check for updates</button>");
    if (managed && available)
        buf_s(b, "<button class=\"btn primary\" data-a=\"update\" data-v=\"apply\">Update and restart</button>");
    if (managed && *previous) {
        buf_s(b, "<button class=\"btn\" data-a=\"update\" data-v=\"rollback\">Restore ");
        buf_esc(b, previous);
        buf_s(b, "</button>");
    }
    if (json_bool(json_get(u, "launcher"), false))
        buf_s(b, "<button class=\"btn danger\" data-a=\"update\" data-v=\"stop\">Stop Asterism</button>");
    buf_s(b, "</div>");
}

void settings_system(buf *b) {
    if (json_get(S.st, "updates")) {
        buf_s(b, "<section id=\"updates\" aria-live=\"polite\">");
        view_updates(b);
        buf_s(b, "</section>");
    }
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
    buf_s(b, "</code></td></tr></table></section>");
}
