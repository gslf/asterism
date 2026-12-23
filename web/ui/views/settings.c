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

static void speed(buf *b, const jval *bench, const char *key, const char *name, const char *unit) {
    double value = json_num(json_get(bench, key), 0);
    buf_f(b, "<div><dt>%s</dt><dd>", name);
    if (value > 0) buf_f(b, "%.1f %s", value, unit);
    else buf_s(b, "Unavailable");
    buf_s(b, "</dd></div>");
}

void view_downloads(buf *b) {
    const jval *rows = S.downloads ? S.downloads : json_get(S.st, "downloads");
    if (!rows || !rows->child) return;
    buf_s(b, "<div class=\"transfers\"><strong>Downloads</strong>");
    for (const jval *r = rows->child; r; r = r->next) {
        const char *name = json_str(json_get(r, "name"), "");
        const char *model = json_str(json_get(r, "model"), "");
        const char *engine = json_str(json_get(r, "engine"), "");
        double pct = json_num(json_get(r, "percent"), -1);
        double total = json_num(json_get(r, "total"), 0);
        buf_s(b, "<div class=\"transfer\"><div><span>");
        buf_esc(b, *model ? model : engine);
        buf_s(b, "</span><b>");
        if (pct >= 0) buf_f(b, "%.1f%%", pct);
        else buf_s(b, "Downloading…");
        buf_s(b, "</b></div><progress max=\"100\" aria-label=\"");
        buf_esc(b, name);
        buf_s(b, "\"");
        if (pct >= 0) buf_f(b, " value=\"%.4f\"", pct);
        buf_s(b, "></progress><div><span title=\"");
        buf_esc(b, name);
        buf_s(b, "\">");
        buf_esc(b, name);
        buf_s(b, "</span>");
        if (total > 0) {
            double unit = total >= 1e9 ? 1e9 : total >= 1e6 ? 1e6 : total >= 1e3 ? 1e3 : 1;
            buf_f(b, "<small>%.2f / %.2f %s</small>", json_num(json_get(r, "received"), 0)/unit,
                  total/unit, unit == 1e9 ? "GB" : unit == 1e6 ? "MB" : unit == 1e3 ? "KB" : "B");
        }
        buf_s(b, "</div></div>");
    }
    buf_s(b, "</div>");
}

// Use the same fallback in the dropdown and in the sidebar when hardware
// filters remove an item, or the user has just selected a different engine.
const jval *inference_choice(const char **engine) {
    const jval *catalog = json_get(S.st, "catalog");
    if (!catalog || !catalog->child) return NULL;
    const jval *r = json_get(S.st, "readiness");
    bool loading = json_bool(json_get(r, "activating"), false);
    const char *active = json_str(json_get(S.st, "inference_engine"), "");
    const char *name = loading ? json_str(json_get(r, "engine"), "") : *S.inference_engine ? S.inference_engine : active;
    const jval *group = json_get(catalog, name);
    if (!group && loading) return NULL;
    if (!group) group = catalog->child;
    *engine = group->key;
    const char *id = *S.model_id ? S.model_id : !strcmp(*engine, active) ? json_str(json_get(S.st, "model_id"), "") : "";
    if (loading) id = json_str(json_get(r, "model"), "");
    for (const jval *m = group->child; m; m = m->next)
        if (!strcmp(json_str(json_get(m, "id"), ""), id)) return m;
    return loading ? NULL : group->child;
}

static void inference(buf *b) {
    const jval *catalog = json_get(S.st, "catalog"), *bench = json_get(S.st, "benchmark");
    if (!catalog) return;
    bool busy = json_bool(json_get(S.st, "downloading"), false);
    const jval *r = json_get(S.st, "readiness");
    bool loading = json_bool(json_get(r, "activating"), false);
    const char *active = json_str(json_get(S.st, "inference_engine"), "");
    const char *id = json_str(json_get(S.st, "model_id"), "");
    buf_s(b, "<section data-form=\"inference\"><h3>Inference</h3><p class=\"state\">");
    if (loading) {
        buf_s(b, "Preparing ");
        buf_esc(b, json_str(json_get(r, "engine"), ""));
        buf_s(b, " · ");
        buf_esc(b, json_str(json_get(r, "model"), ""));
    } else if (!strcmp(active, "setup")) buf_s(b, "Choose a model to get started.");
    else { buf_s(b, "Running "); buf_esc(b, active); buf_s(b, " · "); buf_esc(b, id); }
    buf_s(b, "</p>");
    const char *name = active;
    const jval *choice = inference_choice(&name);
    if (choice) {
        buf_f(b, "<label>Engine<select name=\"inference_engine\" data-a=\"engine\"%s>", loading ? " disabled" : "");
        for (const jval *e = catalog->child; e; e = e->next)
            buf_f(b, "<option%s>%s</option>", !strcmp(e->key, name) ? " selected" : "", e->key);
        buf_f(b, "</select></label><label>Model<select name=\"model_id\" data-a=\"model-choice\"%s>", loading ? " disabled" : "");
        for (const jval *m = json_get(catalog, name)->child; m; m = m->next) {
            const char *key = json_str(json_get(m, "id"), "");
            buf_f(b, "<option value=\"%s\"%s>%s · %.1f GB disk · %.1f GB RAM", key,
                  m == choice ? " selected" : "", key,
                  json_num(json_get(m, "disk"), 0) / 1e9, json_num(json_get(m, "ram"), 0) / 1e9);
            double tok = json_num(json_get(m, "tok_s"), 0);
            if (tok > 0) buf_f(b, " · ~%.1f tok/s", tok);
            buf_s(b, "</option>");
        }
        buf_s(b, "</select></label><dl class=\"resources\"><div><dt>Device</dt><dd>");
        buf_esc(b, json_str(json_get(choice, "device"), "—"));
        buf_s(b, "</dd></div>");
        const char *fields[] = {"bytes", "disk", "ram", "vram"};
        const char *names[] = {"Download", "Disk", "Est. RAM", "Est. VRAM"};
        for (int i = 0; i < 4; i++)
            buf_f(b, "<div><dt>%s</dt><dd>%.1f GB</dd></div>", names[i], json_num(json_get(choice, fields[i]), 0) / 1e9);
        double tok = json_num(json_get(choice, "tok_s"), 0);
        buf_s(b, "<div><dt>Est. speed</dt><dd>");
        if (tok > 0) buf_f(b, "~%.1f tok/s", tok);
        else buf_s(b, json_num(json_get(bench, "cpu"), 0) ? "Unavailable" : "—");
        buf_s(b, "</dd></div></dl><p class=\"state\">");
        if (!strcmp(name, "ollama")) buf_s(b, "Disk includes the imported copy. ");
        if (!strcmp(name, "asterism-inferenz")) buf_s(b, "RAM includes the expert cache. ");
        buf_s(b, "Activation downloads missing files from Hugging Face");
        double install = json_num(json_get(choice, "install"), 0);
        if (install > 0) buf_f(b, " and installs the runtime (allow %.1f GB extra during setup)", install / 1e9);
        else if (strcmp(name, "asterism-inferenz")) buf_s(b, " and starts the installed runtime");
        buf_s(b, ".</p>");
    } else if (!busy) buf_s(b, "<p>No models fit the available memory, disk space and runtime requirements.</p>");
    if (!busy) {
        buf_s(b, "<div class=\"abtn\">");
        if (catalog->child)
            buf_s(b, "<button class=\"btn primary\" data-a=\"model-save\">Activate</button>"
                     "<button class=\"btn\" data-a=\"model-download\">Download only</button>");
        buf_s(b, "<button class=\"btn\" data-a=\"benchmark\">Benchmark hardware</button></div>");
    }
    buf_s(b, "<p class=\"state\" role=\"status\">");
    buf_esc(b, json_str(json_get(S.st, "download_status"), ""));
    buf_s(b, "</p><div id=\"downloads\">");
    view_downloads(b);
    buf_s(b, "</div>");
    if (json_num(json_get(bench, "cpu"), 0) > 0) {
        buf_s(b, "<dl class=\"resources\">");
        speed(b, bench, "cpu", "CPU", "GFLOP/s");
        speed(b, bench, "gpu", "GPU", "GFLOP/s");
        speed(b, bench, "ram", "RAM", "GB/s");
        speed(b, bench, "vram", "VRAM", "GB/s");
        speed(b, bench, "disk", "Disk read", "GB/s");
        buf_s(b, "</dl><p class=\"state\">Estimated generation speed for one chat. Actual speed varies with context and system load.</p>");
    }
    buf_s(b, "</section>");
}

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

void view_settings(buf *b) {
    buf_s(b, "<div class=\"page settings\">");
    inference(b);
    const jval *settings = json_get(S.st, "settings");
    buf_s(b, "<section data-form=\"sampling\"><h3>Sampling</h3><div class=\"sampling-grid\">");
    buf_f(b, "<label>Temperature<input name=\"temperature\" type=\"number\" min=\"0\" max=\"2\" step=\"any\" value=\"%.3f\"><small>0 picks the most likely token.</small></label>",
          json_num(json_get(settings, "temperature"), .5));
    buf_f(b, "<label>Min P<input name=\"min_p\" type=\"number\" min=\"0\" max=\"1\" step=\"any\" value=\"%.3f\"><small>Relative cutoff. 0 disables it.</small></label>",
          json_num(json_get(settings, "min_p"), 0));
    buf_f(b, "<label>Top P<input name=\"top_p\" type=\"number\" min=\"0.0001\" max=\"1\" step=\"any\" value=\"%.3f\"><small>Probability mass to retain.</small></label>",
          json_num(json_get(settings, "top_p"), .95));
    buf_f(b, "<label>Top K<input name=\"top_k\" type=\"number\" min=\"0\" max=\"1024\" step=\"1\" value=\"%d\"><small>Candidate limit. 0 disables it.</small></label>",
          (int)json_int(json_get(settings, "top_k"), 20));
    buf_s(b, "</div><button class=\"btn primary\" data-a=\"sampling-save\" data-submit>Save sampling</button></section>");
    if (json_get(S.st, "updates")) {
        buf_s(b, "<section id=\"updates\" aria-live=\"polite\">");
        view_updates(b);
        buf_s(b, "</section>");
    }
    if (S.setup) { buf_s(b, "</div>"); return; }
    buf_s(b, "<section data-form=\"defaults\"><h3>New sessions</h3><label>Permissions");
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
