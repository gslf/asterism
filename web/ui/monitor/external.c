// Render external worker metrics and request latency.
#include "internal.h"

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

void monitor_external_cards(buf *b, const jval *d) {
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
    monitor_gpu_cards(b, d);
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
