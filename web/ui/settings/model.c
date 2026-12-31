// Model selection, local resource estimates, downloads and sampling.
#include <string.h>

#include "sections.h"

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
    buf_s(b, "<section data-form=\"inference\">");
    help_heading(b, "inference");
    buf_s(b, "<p class=\"state\">");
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
        if (!strcmp(name, "asterism-inferenz") && !strcmp(json_str(json_get(choice, "format"), ""), "gguf"))
            buf_s(b, "Weights are memory mapped. Allow extra RAM for the file cache. ");
        else if (!strcmp(name, "asterism-inferenz")) buf_s(b, "RAM includes the expert cache. ");
        buf_s(b, "Activation downloads missing files from Hugging Face");
        double install = json_num(json_get(choice, "install"), 0);
        if (install > 0) buf_f(b, " and installs the runtime (allow %.1f GB extra during setup)", install / 1e9);
        else if (strcmp(name, "asterism-inferenz")) buf_s(b, " and starts the installed runtime");
        buf_s(b, ".</p>");
    } else if (!busy) buf_s(b, "<p>No models fit the available memory, disk space and runtime requirements.</p>");
    if (!busy) {
        buf_s(b, "<div class=\"abtn\">");
        if (catalog->child)
            buf_s(b, "<button class=\"btn primary\" data-a=\"model-save\">Activate</button>");
        if (catalog->child) buf_s(b, "<button class=\"btn\" data-a=\"model-download\">Download only</button>");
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

void settings_model(buf *b) {
    inference(b);
    const jval *settings = json_get(S.st, "settings");
    buf_s(b, "<section data-form=\"sampling\">");
    help_heading(b, "sampling");
    buf_s(b, "<div class=\"sampling-grid\">");
    buf_f(b, "<label>Temperature<input name=\"temperature\" type=\"number\" min=\"0\" max=\"2\" step=\"any\" value=\"%.3f\"><small>0 picks the most likely token.</small></label>",
          json_num(json_get(settings, "temperature"), .5));
    buf_f(b, "<label>Min P<input name=\"min_p\" type=\"number\" min=\"0\" max=\"1\" step=\"any\" value=\"%.3f\"><small>Relative cutoff. 0 disables it.</small></label>",
          json_num(json_get(settings, "min_p"), 0));
    buf_f(b, "<label>Top P<input name=\"top_p\" type=\"number\" min=\"0.0001\" max=\"1\" step=\"any\" value=\"%.3f\"><small>Probability mass to retain.</small></label>",
          json_num(json_get(settings, "top_p"), .95));
    buf_f(b, "<label>Top K<input name=\"top_k\" type=\"number\" min=\"0\" max=\"1024\" step=\"1\" value=\"%d\"><small>Candidate limit. 0 disables it.</small></label>",
          (int)json_int(json_get(settings, "top_k"), 20));
    buf_s(b, "</div><button class=\"btn primary\" data-a=\"sampling-save\" data-submit>Save sampling</button></section>");
}
