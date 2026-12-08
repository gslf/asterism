// The monitor: the engine's /v1/diag, polled every second while this view is open. Cards with sparklines, where
// the time goes in each phase, and a per-layer chart.
#include <string.h>

#include "../text/fmt.h"
#include "views.h"

static double num(const jval *v, const char *path) { return json_num(json_path(v, path), 0); }

static void spark(buf *b, const float *v, int n, const char *color) {
    if (n < 2) return;
    float mx = 1e-9f;
    for (int i = 0; i < n; i++) if (v[i] > mx) mx = v[i];
    buf_f(b, "<svg class=\"spark\" viewBox=\"0 0 100 30\" preserveAspectRatio=\"none\"><polyline fill=\"none\" "
             "stroke=\"%s\" stroke-width=\"2\" vector-effect=\"non-scaling-stroke\" points=\"", color);
    for (int i = 0; i < n; i++) buf_f(b, "%.1f,%.1f ", 100.0 * i / (n - 1), 29 - v[i] / mx * 27);
    buf_s(b, "\"/></svg>");
}

// a card; the strings are written as they are (callers escape what came from the server)
static void card(buf *b, const char *k, const buf *v, const buf *s, const float *hist, const char *color) {
    buf_f(b, "<div class=\"card\"><div class=\"k\">%s</div><div class=\"v\">%s</div><div class=\"s\">%s</div>", k,
          buf_str(v), buf_str(s));
    if (hist) spark(b, hist, S.nh, color);
    buf_s(b, "</div>");
}

#define CARD(key, hist, color, ...) do { buf_clear(&v); buf_clear(&s); __VA_ARGS__; card(b, key, &v, &s, hist, color); } while (0)

static void cards(buf *b, const jval *d) {
    const jval *g = json_get(d, "diag"), *c = json_get(d, "cache"), *m = json_get(d, "memory");
    buf v = {0}, s = {0};
    const float ssd = S.nh ? S.h_ssd[S.nh - 1] : 0;
    CARD("Decode", S.h_tps, "#16a37b", buf_f(&v, "%.2f tok/s", num(g, "decode_tps_8"));
         buf_f(&s, "64-token avg %.2f · prefill %.1f tok/s", num(g, "decode_tps_64"), num(g, "prefill_tps_last")));
    CARD("Expert cache hit rate", S.h_hit, "#4c8bf5", buf_f(&v, "%.1f%%", num(c, "hit_rate_recent") * 100);
         buf_f(&s, "%d / %d experts resident · lifetime %.1f%%", (int)num(c, "resident"), (int)num(c, "slots"),
               num(c, "hit_rate") * 100));
    CARD("SSD reads", S.h_ssd, "#d9822b", buf_f(&v, "%.1f MB/s", ssd);
         buf_f(&s, "peak %.1f GB/s · avg latency %.1f µs · stalled %.1f s", num(g, "peak_ssd_gbs"),
               num(c, "read_lat_avg_us"), num(c, "stall_s")));
    CARD("Memory", NULL, NULL, buf_f(&v, "%.1f GB RSS", num(m, "rss_gb"));
         buf_f(&s, "cache %.1f GB · dense %.1f GB · KV %.2f GB · free %.1f GB", num(m, "cache_gb"), num(m, "dense_gb"),
               num(m, "kv_gb"), num(m, "available_gb")));
    const double steps = num(g, "verify_steps");
    CARD("Speculative (MTP)", NULL, NULL,
         if (steps) buf_f(&v, "%.2f tok/step", num(g, "tokens_accepted") / steps + 1); else buf_s(&v, "off");
         buf_f(&s, "drafted %d · accepted %d", (int)num(g, "tokens_drafted"), (int)num(g, "tokens_accepted")));
    CARD("Router lookahead", NULL, NULL, buf_f(&v, "%.1f%% precise", num(g, "lookahead.precision") * 100);
         buf_f(&s, "recall %.1f%% of selected experts were prefetched", num(g, "lookahead.recall") * 100));
    CARD("Recurrent state", NULL, NULL, buf_f(&v, "%.2f GB", num(m, "recurrent_state_gb"));
         buf_f(&s, "DeltaNet states · checkpoint at token %d", (int)num(d, "checkpoint")));
    CARD("Recipe", NULL, NULL, buf_s(&v, "Engine");
         buf_esc(&s, json_str(json_get(d, "recipe"), ""));
         buf_s(&s, json_bool(json_path(d, "head.two_stage"), false) ? " · two-stage head" : " · exact head"));
    CARD("RAM bandwidth", NULL, NULL, buf_f(&v, "%.1f GB/s", num(g, "peak_ram_gbs"));
         buf_f(&s, "measured at startup · %d threads · ", (int)num(d, "threads"));
         buf_esc(&s, json_str(json_get(d, "isa"), "")));
    buf_free(&v);
    buf_free(&s);
}

static void phases(buf *b, const jval *g) {
    static const char *NAMES[] = {"decode", "verify", "draft", "prefill"};
    static const char *TITLES[] = {"Decode", "Verify", "Draft", "Prefill"};
    for (int p = 0; p < 4; p++) {
        const jval *ph = json_get(json_get(g, "phases"), NAMES[p]);
        if (!ph) continue;
        buf_f(b, "<div class=\"sec\">%s: where the time goes (%d tokens, %.1f s; roofline = achieved GB/s ÷ measured "
                 "peak %.1f GB/s)</div><div class=\"wide\"><table class=\"st\"><tr><th>Stage</th><th>Share</th><th></th><th>ms/token</th>"
                 "<th>Calls</th><th>RAM GB</th><th>SSD GB</th><th>GB/s</th><th>Roofline</th><th>GFLOP/s</th></tr>",
              TITLES[p], (int)num(ph, "tokens"), num(ph, "seconds"), num(g, "peak_ram_gbs"));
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
    if (!json_bool(json_get(S.st, "engine"), false) || S.diag_down) {
        buf_s(b, "<div class=\"none\">No engine is loaded in this server: the model answers at <code>");
        buf_esc(b, json_str(json_get(S.st, "model_url"), ""));
        buf_s(b, "</code>. Start <code>asterism serve</code> without <code>--model-url</code> to see the engine "
                 "here.</div></div>");
        return;
    }
    if (!S.diag) { buf_s(b, "<div class=\"none\">Loading…</div></div>"); return; }
    buf_s(b, "<div class=\"cards\">");
    cards(b, S.diag);
    buf_s(b, "</div>");
    const jval *g = json_get(S.diag, "diag");
    phases(b, g);
    layers(b, g);
    buf_s(b, "<div class=\"sec\">Tools</div><div class=\"abtn\"><button class=\"btn\" data-a=\"trace\">Record a Perfetto "
             "trace of the next 16 tokens</button><a class=\"btn\" href=\"/v1/diag/trace\" download=\"asterism-trace.json\">"
             "Download the last trace</a><a class=\"btn\" href=\"/metrics\" target=\"_blank\">Prometheus metrics</a>"
             "<a class=\"btn\" href=\"/v1/diag\" target=\"_blank\">Raw JSON</a></div></div>");
}
