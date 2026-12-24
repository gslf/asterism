// Combine local phase and per-layer charts with the selected backend metrics.
#include "../monitor/internal.h"

static void phases(buf *b, const jval *g) {
    static const char *NAMES[] = {"decode", "verify", "draft", "prefill"};
    static const char *TITLES[] = {"Decode", "Verify", "Draft", "Prefill"};
    for (int p = 0; p < 4; p++) {
        const jval *ph = json_get(json_get(g, "phases"), NAMES[p]);
        if (!ph) continue;
        buf_f(b, "<div class=\"sec\">%s · %d tokens · ", TITLES[p], (int)num(ph, "tokens"));
        fmt_secs(b, num(ph, "seconds"), true);
        buf_s(b, "</div><div class=\"wide\"><table class=\"st\"><tr><th>Stage</th><th>Share</th><th></th><th>ms/token</th>"
                 "<th>Calls</th><th>RAM GB</th><th>SSD GB</th><th>GB/s</th><th>Roofline</th><th>GFLOP/s</th></tr>");
        for (const jval *s = json_get(ph, "stages") ? json_get(ph, "stages")->child : NULL; s; s = s->next) {
            const double share = num(s, "share");
            buf_s(b, "<tr><td>");
            buf_esc(b, json_str(json_get(s, "name"), ""));
            buf_f(b, "</td><td>%.1f%%</td><td><div class=\"barbg\"><div class=\"bar\" style=\"width:%.1f%%\"></div>"
                     "</div></td><td>%.2f</td><td>%d</td><td>%.2f</td><td>%.2f</td><td>%.1f</td><td>%.1f%%</td>"
                     "<td>%.1f</td></tr>",
                  share * 100, share * 100, num(s, "ms_per_token"), (int)num(s, "calls"), num(s, "gb"),
                  num(s, "ssd_gb"), num(s, "gbs"), num(s, "roofline") * 100, num(s, "gflops"));
        }
        buf_s(b, "</table></div>");
    }
}

static void layers(buf *b, const jval *g) {
    const jval *L = json_get(g, "layers");
    if (!L || !L->len) return;
    double mx = 1e-9;
    for (const jval *l = L->child; l; l = l->next) {
        double t = num(l, "attn") + num(l, "experts") + num(l, "wait") + num(l, "other");
        if (t > mx) mx = t;
    }
    buf_s(b, "<div class=\"sec\">Per layer</div><div class=\"legend\"><span style=\"--c:var(--acc)\">attention</span>"
             "<span style=\"--c:#4c8bf5\">experts</span><span style=\"--c:var(--bad)\">SSD wait</span>"
             "<span style=\"--c:var(--fg2)\">other</span></div><div class=\"heat\">");
    for (const jval *l = L->child; l; l = l->next) {
        buf_f(b, "<div title=\"attn %.2fs experts %.2fs wait %.2fs overlap %.1f%%\"><i style=\"height:%.1f%%;"
                 "background:var(--fg2)\"></i><i style=\"height:%.1f%%;background:var(--acc)\"></i><i style=\"height:"
                 "%.1f%%;background:#4c8bf5\"></i><i style=\"height:%.1f%%;background:var(--bad)\"></i></div>",
              num(l, "attn"), num(l, "experts"), num(l, "wait"), num(l, "adj_overlap") * 100, num(l, "other") / mx * 100,
              num(l, "attn") / mx * 100, num(l, "experts") / mx * 100, num(l, "wait") / mx * 100);
    }
    buf_s(b, "</div>");
}

void view_monitor(buf *b) {
    buf_s(b, "<div class=\"mon\">");
    if (!has_monitor() || S.diag_down || !S.diag) {
        const jval *r = S.readiness ? S.readiness : json_get(S.st, "readiness");
        buf_s(b, "<div class=\"none\">");
        if (json_bool(json_get(r, "activating"), false)) buf_s(b, "Preparing the engine and model…");
        else if (!has_monitor()) buf_s(b, "No active model. Choose one in Settings.");
        else buf_s(b, S.diag_down ? "Diagnostics unavailable. Retrying…" : "Loading…");
        buf_s(b, "</div></div>");
        return;
    }
    bool internal = json_bool(json_get(S.st, "engine"), false);
    if (internal) {
        buf_s(b, "<div class=\"cards\">");
        monitor_cards(b, S.diag);
        buf_s(b, "</div>");
        const jval *g = json_get(S.diag, "diag");
        monitor_gpu_cards(b, S.diag);
        phases(b, g);
        layers(b, g);
    } else monitor_external_cards(b, S.diag);
    buf_s(b, "<div class=\"sec\">Tools</div><div class=\"abtn\">");
    if (internal) buf_s(b, "<button class=\"btn\" data-a=\"trace\">Record a trace "
                           "(16 tokens)</button><a class=\"btn\" href=\"/v1/diag/trace\" download=\"asterism-trace.json\">"
                           "Download the last trace</a>");
    buf_s(b, "<a class=\"btn\" href=\"/metrics\" target=\"_blank\">Prometheus metrics</a>"
             "<a class=\"btn\" href=\"/v1/diag\" target=\"_blank\">Raw JSON</a></div></div>");
}
