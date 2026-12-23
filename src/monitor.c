#include "monitor.h"
#include "agent/activity.h"
#include "agent/hclient.h"
#include "util.h"
#include <math.h>
#include <pthread.h>
#ifdef _WIN32
#include <windows.h>
#endif

// Missing series are different from a measured zero. Names are fixed for
// both JSON and Prometheus and never derived from an upstream response.
typedef struct {
    jw json;
    bool prometheus;
    char text[4096];
    size_t len;
} snapshot;

static void metric(snapshot *s, const char *name, double value) {
    if (!isfinite(value) || value < 0) return;
    if (!s->prometheus) jw_knum(&s->json, name, value);
    else {
        size_t left = sizeof(s->text) - s->len;
        int n = snprintf(s->text + s->len, left, "asterism_%s %.12g\n", name, value);
        if (n > 0 && (size_t)n < left) s->len += n;
    }
}

// Machine-wide counters, independent of the model's scheduler. Cache a
// sample briefly so concurrent dashboard clients see the same CPU interval.
static void host_metrics(snapshot *s) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint64_t prev_total, prev_idle;
    static double sampled, load = -1;
    pthread_mutex_lock(&lock);
    double now = asterism_now();
    if (!sampled || now - sampled > .4) {
        uint64_t total = 0, idle = 0;
#ifdef _WIN32
        FILETIME i, k, u;
        if (GetSystemTimes(&i, &k, &u)) {
            idle = ((uint64_t)i.dwHighDateTime << 32) + i.dwLowDateTime;
            total = ((uint64_t)k.dwHighDateTime << 32) + k.dwLowDateTime +
                    ((uint64_t)u.dwHighDateTime << 32) + u.dwLowDateTime;
        }
#else
        FILE *f = fopen("/proc/stat", "r");
        if (f) {
            unsigned long long user, nice, kernel, rest, wait, irq, softirq, steal;
            if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                       &user, &nice, &kernel, &rest, &wait, &irq, &softirq, &steal) == 8) {
                idle = rest + wait;
                total = user + nice + kernel + idle + irq + softirq + steal;
            }
            fclose(f);
        }
#endif
        load = -1;
        if (prev_total && total > prev_total && idle >= prev_idle && idle - prev_idle <= total - prev_total)
            load = 1 - (double)(idle - prev_idle) / (total - prev_total);
        prev_total = total;
        prev_idle = idle;
        sampled = now;
    }
    metric(s, "host_cpu_fraction", load);
    pthread_mutex_unlock(&lock);
    uint64_t total = asterism_mem_total(), avail = asterism_mem_available();
    if (total && avail && total >= avail) {
        metric(s, "host_ram_bytes", total);
        metric(s, "host_ram_available_bytes", avail);
        metric(s, "host_ram_fraction", 1 - (double)avail / total);
    }
}

static bool ollama_metrics(snapshot *s, const char *data, const char *id) {
    jval *root = json_parse(data, strlen(data), NULL, 0);
    const jval *models = json_get(root, "models");
    bool valid = models && models->type == JARR;
    const jval *m = valid ? models->child : NULL;
    for (; m; m = m->next) {
        const char *name = json_str(json_get(m, "name"), json_str(json_get(m, "model"), ""));
        if (!strcmp(name, id) || (!strncmp(name, id, strlen(id)) && !strcmp(name + strlen(id), ":latest"))) break;
    }
    if (valid) metric(s, "model_loaded", m != NULL);
    if (m) {
        metric(s, "model_bytes", json_num(json_get(m, "size"), -1));
        metric(s, "vram_bytes", json_num(json_get(m, "size_vram"), -1));
        metric(s, "context_length", json_num(json_get(m, "context_length"), -1));
    }
    json_free(root);
    return valid;
}

static bool vllm_metrics(snapshot *s, char *data, const char *id) {
    enum { RUNNING, WAITING, KV, PROMPT, GENERATED, HITS, QUERIES, FIRST_N, FIRST_S, TOKEN_N, TOKEN_S,
           E2E_N, E2E_S, QUEUE_N, QUEUE_S, PREFILL_N, PREFILL_S, DECODE_N, DECODE_S,
           CACHED, SUCCESS, PREEMPT, REJECT, N };
    static const char *const series[N] = {
        "num_requests_running", "num_requests_waiting", "kv_cache_usage_perc",
        "prompt_tokens_total", "generation_tokens_total", "prefix_cache_hits_total", "prefix_cache_queries_total",
        "time_to_first_token_seconds_count", "time_to_first_token_seconds_sum",
        "inter_token_latency_seconds_count", "inter_token_latency_seconds_sum",
        "e2e_request_latency_seconds_count", "e2e_request_latency_seconds_sum",
        "request_queue_time_seconds_count", "request_queue_time_seconds_sum",
        "request_prefill_time_seconds_count", "request_prefill_time_seconds_sum",
        "request_decode_time_seconds_count", "request_decode_time_seconds_sum",
        "prompt_tokens_cached_total", "request_success_total", "num_preemptions_total", "admission_rejections_total"
    };
    double sum[N] = {0};
    int count[N] = {0};
    bool found = false;
    char *save;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (strncmp(line, "vllm:", 5)) continue;
        char *name = line + 5, *p = name + strcspn(name, "{ \t");
        size_t len = p - name;
        if (*p == '{') {
            char *end = strchr(p, '}');
            if (!end) continue;
            *end = 0;
            const char *label = strstr(p, "model_name=\"");
            if (label) {
                label += strlen("model_name=\"");
                if (strncmp(label, id, strlen(id)) || label[strlen(id)] != '"') continue;
            }
            p = end + 1;
        }
        if (*p != ' ' && *p != '\t') continue;
        for (int i = 0; i < N; i++) {
            if (strlen(series[i]) != len || strncmp(name, series[i], len)) continue;
            char *end;
            double v = strtod(p, &end);
            if (end == p || !isfinite(v) || v < 0) break;
            sum[i] += v;
            count[i]++;
            found = true;
            break;
        }
    }
    if (count[RUNNING]) metric(s, "running", sum[RUNNING]);
    if (count[WAITING]) metric(s, "waiting", sum[WAITING]);
    if (count[KV]) metric(s, "kv_fraction", sum[KV] / count[KV]);
    if (count[PROMPT]) metric(s, "prompt_tokens_total", sum[PROMPT]);
    if (count[GENERATED]) metric(s, "generation_tokens_total", sum[GENERATED]);
    if (count[HITS] && sum[QUERIES]) metric(s, "prefix_hit_fraction", sum[HITS] / sum[QUERIES]);
    if (sum[FIRST_N] && count[FIRST_S]) metric(s, "first_token_seconds", sum[FIRST_S] / sum[FIRST_N]);
    if (sum[TOKEN_N] && sum[TOKEN_S]) metric(s, "decode_tps", sum[TOKEN_N] / sum[TOKEN_S]);
    if (sum[TOKEN_N] && count[TOKEN_S]) metric(s, "inter_token_ms", 1000 * sum[TOKEN_S] / sum[TOKEN_N]);
    if (sum[E2E_N] && count[E2E_S]) metric(s, "request_seconds", sum[E2E_S] / sum[E2E_N]);
    if (sum[QUEUE_N] && count[QUEUE_S]) metric(s, "queue_seconds", sum[QUEUE_S] / sum[QUEUE_N]);
    if (sum[PREFILL_N] && count[PREFILL_S]) metric(s, "prefill_seconds", sum[PREFILL_S] / sum[PREFILL_N]);
    if (sum[DECODE_N] && count[DECODE_S]) metric(s, "decode_seconds", sum[DECODE_S] / sum[DECODE_N]);
    if (count[CACHED]) metric(s, "cached_tokens_total", sum[CACHED]);
    if (count[HITS]) metric(s, "prefix_hits", sum[HITS]);
    if (count[QUERIES]) metric(s, "prefix_queries", sum[QUERIES]);
    if (count[SUCCESS]) metric(s, "completed_requests", sum[SUCCESS]);
    if (count[PREEMPT]) metric(s, "preemptions", sum[PREEMPT]);
    if (count[REJECT]) metric(s, "rejections", sum[REJECT]);
    return found;
}

char *monitor_external(const char *engine, const char *model, const char *base, const char *key,
                       run_usage usage, bool prometheus) {
    snapshot s = {.prometheus = prometheus};
    if (!prometheus) {
        jw_init(&s.json);
        jw_obj(&s.json);
        jw_kstr(&s.json, "engine", engine);
        jw_kstr(&s.json, "model", model);
    }
    if (!strcmp(engine, "vllm")) host_metrics(&s);
    int active;
    activity a = activity_snapshot(&active);
    metric(&s, "active_calls", active);
    if (a.start) {
        metric(&s, "call_api", a.api);
        metric(&s, "call_seconds", a.elapsed);
        metric(&s, "call_chunks", a.chunks);
        if (a.input) metric(&s, "call_prompt", a.input);
        if (a.output) metric(&s, "call_output", a.output);
        if (a.first) metric(&s, "call_ttft", a.first - a.start);
        if (a.first && a.first_count && a.last > a.first && a.output > a.first_count)
            metric(&s, "call_tps", (a.output - a.first_count) / (a.last - a.first));
    }
    metric(&s, "agent_running", usage.running);
    metric(&s, "agent_completed", usage.completed);
    if (usage.completed) {
        metric(&s, "agent_last_seconds", usage.seconds);
        if (usage.output > 0) {
            metric(&s, "agent_last_output", usage.output);
            metric(&s, "agent_last_input", usage.input);
            if (usage.seconds > 0) metric(&s, "agent_last_tps", usage.output / usage.seconds);
        }
    }
    bool ollama = !strcmp(engine, "ollama");
    if (ollama || !strcmp(engine, "vllm")) {
        size_t n = strlen(base);
        if (n >= 3 && !strcmp(base + n - 3, "/v1")) n -= 3;
        char url[1100], auth[300] = "";
        snprintf(url, sizeof(url), "%.*s/%s", (int)n, base, ollama ? "api/ps" : "metrics");
        if (*key) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", key);
        hc_result res;
        char *data = hc_probe(url, *auth ? auth : NULL, NULL, 2, NULL, &res);
        bool ok = data && res.status == 200 &&
                  (ollama ? ollama_metrics(&s, data, model) : vllm_metrics(&s, data, model));
        metric(&s, "telemetry_available", ok);
        free(data);
    }
    if (prometheus) return asterism_strdup(s.text);
    jw_obj_end(&s.json);
    return s.json.buf;
}
