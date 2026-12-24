// Draw the active model, hardware and GPU histories.
#include "internal.h"

static void spark(buf *b, const float *v, int n, const char *color) {
    for (int i = n - 1; i >= 0; i--) {
        if (v[i] < 0) { v += i + 1; n -= i + 1; break; }
    }
    if (n < 2) return;
    float mx = 1e-9f;
    for (int i = 0; i < n; i++) if (v[i] > mx) mx = v[i];
    buf_f(b, "<svg class=\"spark\" viewBox=\"0 0 100 30\" preserveAspectRatio=\"none\"><polyline fill=\"none\" "
             "stroke=\"%s\" stroke-width=\"2\" vector-effect=\"non-scaling-stroke\" points=\"", color);
    for (int i = 0; i < n; i++) buf_f(b, "%.1f,%.1f ", 100.0 * i / (n - 1), 29 - v[i] / mx * 27);
    buf_s(b, "\"/></svg>");
}

// a card; the strings are written as they are (callers escape what came from the server)
void monitor_card(buf *b, const char *k, const buf *v, const buf *s, const float *hist, const char *color) {
    buf_f(b, "<div class=\"card\"><div class=\"k\">%s</div><div class=\"v\">%s</div><div class=\"s\">%s</div>", k,
          buf_str(v), buf_str(s));
    if (hist) spark(b, hist, S.nh, color);
    buf_s(b, "</div>");
}

void monitor_gpu_cards(buf *b, const jval *d) {
    const jval *arr = json_get(d, "host_gpus");
    buf v = {0}, s = {0};
    int i = 0;
    for (const jval *g = arr ? arr->child : NULL; g && i < GPU_HISTORY_N; g = g->next, i++) {
        gpu_history *h = &S.gpus[i];
        buf_s(b, "<div class=\"sec\">Host GPU · ");
        buf_esc(b, json_str(json_get(g, "name"), ""));
        buf_s(b, " · ");
        buf_esc(b, json_str(json_get(g, "id"), ""));
        buf_s(b, " · all processes</div><div class=\"cards call-grid\">");
        if (json_get(g, "utilization_fraction"))
            CARD("GPU utilization", h->load, "#16a37b", buf_f(&v, "%.1f%%", num(g, "utilization_fraction") * 100);
                 buf_s(&s, "GPU busy time"));
        double total = num(g, "vram_total_bytes"), used = num(g, "vram_used_bytes");
        if (total > 0 && json_get(g, "vram_used_bytes"))
            CARD("VRAM in use", h->used, "#4c8bf5", buf_f(&v, "%.1f%%", 100 * used / total);
                 fmt_size(&s, used); buf_s(&s, " of "); fmt_size(&s, total));
        if (json_get(g, "temperature_celsius"))
            CARD("GPU temperature", h->temp, "#e16852", buf_f(&v, "%.1f °C", num(g, "temperature_celsius"));
                 buf_s(&s, "Device sensor"));
        if (json_get(g, "power_watts"))
            CARD("GPU power", h->power, "#d9822b", buf_f(&v, "%.1f W", num(g, "power_watts"));
                 if (num(g, "power_limit_watts") > 0)
                     buf_f(&s, "%.1f W limit", num(g, "power_limit_watts"));
                 else buf_s(&s, "Device draw"));
        if (json_get(g, "energy_joules"))
            CARD("GPU energy", NULL, NULL, buf_f(&v, "%.2f Wh", num(g, "energy_joules") / 3600.);
                 buf_s(&s, "Since counter reset"));
        if (json_get(g, "awake_fraction"))
            CARD("GPU awake", h->awake, "#16a37b", buf_f(&v, "%.1f%%", num(g, "awake_fraction") * 100);
                 buf_s(&s, "GT0 time outside deep sleep"));
        if (json_get(g, "clock_mhz"))
            CARD("Graphics clock", h->clock, "#4c8bf5", buf_f(&v, "%.0f MHz", num(g, "clock_mhz"));
                 buf_s(&s, "Current frequency"));
        buf_s(b, "</div>");
    }
    buf_free(&v);
    buf_free(&s);
}

void monitor_cards(buf *b, const jval *d) {
    const jval *g = json_get(d, "diag"), *c = json_get(d, "cache"), *m = json_get(d, "memory");
    buf v = {0}, s = {0};
    const float ssd = S.nh ? S.h_ssd[S.nh - 1] : 0;
    CARD("Decode", S.h_tps, "#16a37b", buf_f(&v, "%.2f tok/s", num(g, "decode_tps_8"));
         buf_f(&s, "64-token avg %.2f · prefill %.1f tok/s", num(g, "decode_tps_64"), num(g, "prefill_tps_last")));
    CARD("Expert cache hit rate", S.h_hit, "#4c8bf5", buf_f(&v, "%.1f%%", num(c, "hit_rate_recent") * 100);
         buf_f(&s, "%d / %d experts resident · lifetime %.1f%%", (int)num(c, "resident"), (int)num(c, "slots"),
               num(c, "hit_rate") * 100));
    CARD("SSD reads", S.h_ssd, "#d9822b", buf_f(&v, "%.1f MB/s", ssd);
         buf_f(&s, "peak %.1f GB/s · avg latency %.1f µs · stalled ", num(g, "peak_ssd_gbs"), num(c, "read_lat_avg_us"));
         fmt_secs(&s, num(c, "stall_s"), true));
    CARD("Memory", NULL, NULL, buf_f(&v, "%.1f GB RSS", num(m, "rss_gb"));
         buf_f(&s, "cache %.1f GB · dense %.1f GB · KV %.2f GB · free %.1f GB", num(m, "cache_gb"), num(m, "dense_gb"),
               num(m, "kv_gb"), num(m, "available_gb")));
    const double steps = num(g, "verify_steps");
    CARD("Speculative (MTP)", NULL, NULL,
         if (steps) buf_f(&v, "%.2f tok/step", num(g, "tokens_accepted") / steps + 1); else buf_s(&v, "off");
         buf_f(&s, "drafted %d · accepted %d", (int)num(g, "tokens_drafted"), (int)num(g, "tokens_accepted")));
    CARD("Router lookahead", NULL, NULL, buf_f(&v, "%.1f%% precise", num(g, "lookahead.precision") * 100);
         buf_f(&s, "recall %.1f%%", num(g, "lookahead.recall") * 100));
    CARD("Recurrent state", NULL, NULL, buf_f(&v, "%.2f GB", num(m, "recurrent_state_gb"));
         buf_f(&s, "DeltaNet states · checkpoint at token %d", (int)num(d, "checkpoint")));
    CARD("Recipe", NULL, NULL, buf_s(&v, "Engine");
         buf_esc(&s, json_str(json_get(d, "recipe"), ""));
         buf_s(&s, json_bool(json_path(d, "head.two_stage"), false) ? " · two-stage head" : " · exact head"));
    CARD("RAM bandwidth", NULL, NULL, buf_f(&v, "%.1f GB/s", num(g, "peak_ram_gbs"));
         buf_f(&s, "%d threads · ", (int)num(d, "threads"));
         buf_esc(&s, json_str(json_get(d, "isa"), "")));
    buf_free(&v);
    buf_free(&s);
}
