// The monitor: the engine's /v1/diag, polled every second while this view is open. Cards with sparklines, where
// the time goes in each phase, and a per-layer chart.
#include <string.h>

#include "../text/fmt.h"
#include "views.h"

static double num(const jval *v, const char *path) { return json_num(json_path(v, path), 0); }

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
static void card(buf *b, const char *k, const buf *v, const buf *s, const float *hist, const char *color) {
    buf_f(b, "<div class=\"card\"><div class=\"k\">%s</div><div class=\"v\">%s</div><div class=\"s\">%s</div>", k,
          buf_str(v), buf_str(s));
    if (hist) spark(b, hist, S.nh, color);
    buf_s(b, "</div>");
}

#define CARD(key, hist, color, ...) do { buf_clear(&v); buf_clear(&s); __VA_ARGS__; card(b, key, &v, &s, hist, color); } while (0)

static void gpu_cards(buf *b, const jval *d) {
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

static void throughput(buf *b, const jval *d) {
    double active = num(d, "active_calls"), chunks = num(d, "call_chunks");
    bool generating = num(d,"running") || (active && chunks);
    const char *phase = generating ? "Generating" : active ? "Awaiting first token" :
                        num(d, "waiting") ? "Queued" : num(d, "telemetry_available") ? "Idle" : "No signal";
    buf_s(b, "<div class=\"pulse\"><div class=\"dashboard-line\">");
    buf_f(b, "<strong class=\"lamp %s\">%s</strong>", generating ? "green" : active ? "yellow" :
          num(d, "telemetry_available") ? "green" : "red", phase);
    if (active) buf_f(b, "<span>%d in flight · %.1f s</span>", (int)active, num(d, "call_seconds"));
    buf_s(b, "<span class=\"mu\">Engine throughput · sampled every second</span></div>");
    double peak = 0;
    for (int i = 0; i < S.nh; i++) if (S.h_tps[i] > peak) peak = S.h_tps[i];
    if (S.nh > 1 && json_get(d, "generation_tokens_total")) {
        if (active && !chunks && !S.live_tps)
            buf_f(b, "<div class=\"pulse-rate\">%.1f <small>s elapsed</small></div>", num(d,"call_seconds"));
        else buf_f(b, "<div class=\"pulse-rate\">%.1f <small>tok/s</small></div>", S.live_tps);
        buf_s(b, "<svg class=\"pulse-chart\" viewBox=\"0 0 890 96\" preserveAspectRatio=\"none\" aria-hidden=\"true\">"
                 "<path d=\"M0 4H890 M0 48H890 M0 92H890\" stroke=\"var(--line)\" fill=\"none\"/>"
                 "<polyline fill=\"none\" stroke=\"var(--acc)\" stroke-linejoin=\"round\" stroke-width=\"2.5\" "
                 "vector-effect=\"non-scaling-stroke\" points=\"");
        double scale = peak > 0 ? 88 / peak : 0;
        for (int i = 0; i < S.nh; i++) buf_f(b, "%d,%.1f ", 890 * i / (S.nh - 1), 92 - scale * S.h_tps[i]);
        buf_f(b, "\"/></svg><div class=\"dashboard-line mu\"><span>Peak %.1f tok/s · last %d samples</span>"
                 "<span>Now</span></div>", peak, S.nh);
    } else if (active) buf_s(b, "<p class=\"mu\">Collecting throughput samples…</p>");
    buf_s(b, "</div>");
    if (!json_get(d, "call_seconds")) return;
    buf_f(b, "<div class=\"sec\">%s · %s</div><div class=\"cards call-grid\">",
          active ? "Current call" : "Last call", num(d,"call_api") ? "API" : "Asterism chat");
    buf v = {0}, s = {0};
    CARD("Elapsed", NULL, NULL, fmt_secs(&v, num(d,"call_seconds"), true);
         buf_s(&s, active ? "In progress" : "Total duration"));
    CARD("Input", NULL, NULL,
         if (json_get(d,"call_prompt")) fmt_count(&v, num(d,"call_prompt")); else buf_s(&v, "—");
         buf_s(&s, json_get(d,"call_prompt") ? "Prompt tokens" : "No count reported yet"));
    CARD("Output", NULL, NULL,
         if (json_get(d,"call_output")) fmt_count(&v, num(d,"call_output"));
         else if (chunks) fmt_count(&v, chunks); else buf_s(&v, "—");
         buf_s(&s, json_get(d,"call_output") ? "Generated tokens" : chunks ? "Stream events · tokens unavailable" :
                 active ? "Waiting for output" : "No count reported"));
    CARD("First output", NULL, NULL,
         if (num(d,"call_ttft") >= 1) buf_f(&v, "%.2f s", num(d,"call_ttft"));
         else if (json_get(d,"call_ttft")) buf_f(&v, "%.0f ms", num(d,"call_ttft") * 1000);
         else buf_s(&v, "—");
         buf_s(&s, "Time to first stream content"));
    if (json_get(d,"call_tps"))
        CARD("Decode speed", NULL, NULL, buf_f(&v, "%.2f tok/s", num(d,"call_tps"));
             buf_s(&s, "Since first stream content"));
    buf_s(b, "</div>");
    buf_free(&v);
    buf_free(&s);
}

static void timings(buf *b, const jval *d) {
    static const char *fields[] = {"queue_seconds","prefill_seconds","decode_seconds","request_seconds"};
    static const char *labels[] = {"Queue","Prefill","Decode","End to end"};
    double max = 0;
    for (int i = 0; i < 4; i++) if (num(d, fields[i]) > max) max = num(d, fields[i]);
    if (max <= 0) return;
    buf_s(b, "<div class=\"sec\">Request latency · averages since engine start</div><div class=\"phase-list\">");
    for (int i = 0; i < 4; i++) {
        if (!json_get(d, fields[i])) continue;
        double t = num(d, fields[i]);
        buf_f(b, "<div>%s</div><div class=\"barbg\"><div class=\"bar\" style=\"width:%.2f%%\"></div></div>"
                 "<div>", labels[i], 100 * t / max);
        if (t >= 1) buf_f(b, "%.2f s", t);
        else buf_f(b, "%.2f ms", t * 1000);
        buf_s(b, "</div>");
    }
    buf_s(b, "</div>");
}

static void external_cards(buf *b, const jval *d) {
    const char *engine = json_str(json_get(d, "engine"), "");
    bool vllm = !strcmp(engine, "vllm"), ollama = !strcmp(engine, "ollama");
    buf_s(b, "<div class=\"sec\">");
    buf_s(b, vllm ? "vLLM" : ollama ? "Ollama" : "External server");
    buf_s(b, " · ");
    buf_esc(b, json_str(json_get(d, "model"), ""));
    const char *device = json_str(json_get(S.st, "device"), "");
    if (*device) { buf_s(b, " · "); buf_esc(b, device); }
    buf_s(b, "</div>");
    if ((vllm || ollama) && !num(d, "telemetry_available"))
        buf_s(b, "<p class=\"state\">Engine metrics unavailable. Retrying…</p>");
    if (vllm) throughput(b, d);
    gpu_cards(b, d);
    if (vllm) {
        buf_s(b, "<div class=\"sec\">Scheduler and cache</div>");
    }
    buf_s(b, vllm ? "<div class=\"cards scheduler-grid\">" : "<div class=\"cards\">");
    buf v = {0}, s = {0};
    if (json_get(d, "running"))
        CARD("Running", S.h_running, "#16a37b", fmt_count(&v, num(d, "running")); buf_s(&s, "Reported by the scheduler"));
    if (json_get(d, "waiting"))
        CARD("Waiting", S.h_waiting, "#d9822b", fmt_count(&v, num(d, "waiting")); buf_s(&s, "Queued requests"));
    if (json_get(d, "kv_fraction"))
        CARD("KV cache", S.h_kv, "#4c8bf5", if (num(d,"kv_fraction") > 0 && num(d,"kv_fraction") < .001)
                 buf_f(&v, "%.3f%%", 100 * num(d, "kv_fraction"));
             else buf_f(&v, "%.1f%%", 100 * num(d, "kv_fraction"));
             buf_s(&s, "Capacity in use"));
    if (json_get(d, "prefix_hit_fraction"))
        CARD("Prefix cache", NULL, NULL, buf_f(&v, "%.1f%%", 100 * num(d, "prefix_hit_fraction"));
             fmt_count(&s, num(d,"prefix_hits")); buf_s(&s, " hits / "); fmt_count(&s, num(d,"prefix_queries")); buf_s(&s, " tokens"));
    if (json_get(d, "cached_tokens_total"))
        CARD("Cached tokens", NULL, NULL, fmt_count(&v, num(d,"cached_tokens_total")); buf_s(&s,"Reused prompt tokens"));
    if (json_get(d,"completed_requests"))
        CARD("Completed", NULL, NULL, fmt_count(&v, num(d,"completed_requests"));
             if (json_get(d,"preemptions")) buf_f(&s,"%d preemptions", (int)num(d,"preemptions"));
             if (json_get(d,"rejections")) buf_f(&s," · %d rejected", (int)num(d,"rejections")));
    if (vllm) {
        buf_s(b, "</div>");
        if (json_get(d, "host_cpu_fraction") || json_get(d, "host_ram_fraction")) {
            buf_s(b, "<div class=\"sec\">Asterism host · all processes</div><div class=\"cards host-grid\">");
            if (json_get(d, "host_cpu_fraction"))
                CARD("CPU utilization", S.h_cpu, "#16a37b", buf_f(&v, "%.1f%%", num(d,"host_cpu_fraction") * 100);
                     buf_s(&s, "All logical processors"));
            if (json_get(d, "host_ram_fraction"))
                CARD("Memory in use", S.h_ram, "#4c8bf5", buf_f(&v, "%.1f%%", num(d,"host_ram_fraction") * 100);
                     fmt_size(&s, num(d,"host_ram_available_bytes")); buf_s(&s," available of ");
                     fmt_size(&s, num(d,"host_ram_bytes")));
            buf_s(b, "</div>");
        }
        timings(b, d);
        buf_s(b, "<div class=\"sec\">Token statistics · since engine start</div><div class=\"cards call-grid\">");
    }
    if (json_get(d, "inter_token_ms"))
        CARD("Inter-token latency", NULL, NULL, buf_f(&v, "%.1f ms", num(d, "inter_token_ms"));
             buf_s(&s, "Mean gap between output tokens"));
    if (json_get(d, "decode_tps"))
        CARD("Decode", NULL, NULL, buf_f(&v, "%.2f tok/s", num(d, "decode_tps"));
             buf_s(&s, "From mean inter-token latency"));
    if (json_get(d, "first_token_seconds"))
        CARD("Time to first token", NULL, NULL, fmt_secs(&v, num(d, "first_token_seconds"), true);
             buf_s(&s, "Mean since engine start"));
    if (json_get(d, "generation_tokens_total"))
        CARD("Generated tokens", NULL, NULL, fmt_count(&v, num(d, "generation_tokens_total"));
             buf_s(&s, "Since engine start"));
    if (json_get(d, "prompt_tokens_total"))
        CARD("Prompt tokens", NULL, NULL, fmt_count(&v, num(d, "prompt_tokens_total"));
             buf_s(&s, "Since engine start"));
    if (json_get(d, "model_loaded"))
        CARD("Model", NULL, NULL, buf_s(&v, num(d, "model_loaded") ? "Loaded" : "Not loaded");
             buf_s(&s, "Reported by Ollama"));
    if (json_get(d, "model_bytes"))
        CARD("Model memory", NULL, NULL, fmt_size(&v, num(d, "model_bytes"));
             if (json_get(d, "vram_bytes")) { fmt_size(&s, num(d, "vram_bytes")); buf_s(&s, " in VRAM"); });
    if (json_get(d, "context_length"))
        CARD("Context window", NULL, NULL, fmt_count(&v, num(d, "context_length")); buf_s(&s, "Tokens"));
    buf_s(b, "</div><div class=\"sec\">Asterism chat</div><div class=\"cards\">");
    CARD("Model calls", NULL, NULL, buf_f(&v, "%d active", (int)num(d, "agent_running"));
         fmt_count(&s, num(d, "agent_completed")); buf_s(&s, " completed since activation"));
    if (json_get(d, "agent_last_seconds"))
        CARD("Last call", NULL, NULL, fmt_secs(&v, num(d, "agent_last_seconds"), true);
             if (json_get(d, "agent_last_output"))
                 buf_f(&s, "%d input · %d output tokens", (int)num(d, "agent_last_input"), (int)num(d, "agent_last_output"));
             else buf_s(&s, "Token counts unavailable"));
    if (json_get(d, "agent_last_tps"))
        CARD("Last call throughput", NULL, NULL, buf_f(&v, "%.2f tok/s", num(d, "agent_last_tps"));
             buf_s(&s, "Includes prompt processing"));
    buf_s(b, "</div>");
    buf_free(&v);
    buf_free(&s);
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
        cards(b, S.diag);
        buf_s(b, "</div>");
        const jval *g = json_get(S.diag, "diag");
        gpu_cards(b, S.diag);
        phases(b, g);
        layers(b, g);
    } else external_cards(b, S.diag);
    buf_s(b, "<div class=\"sec\">Tools</div><div class=\"abtn\">");
    if (internal) buf_s(b, "<button class=\"btn\" data-a=\"trace\">Record a trace "
                           "(16 tokens)</button><a class=\"btn\" href=\"/v1/diag/trace\" download=\"asterism-trace.json\">"
                           "Download the last trace</a>");
    buf_s(b, "<a class=\"btn\" href=\"/metrics\" target=\"_blank\">Prometheus metrics</a>"
             "<a class=\"btn\" href=\"/v1/diag\" target=\"_blank\">Raw JSON</a></div></div>");
}
