// Report download, engine and model progress independently of the active route.
#define _GNU_SOURCE
#include "internal.h"

static void package(jw *w, const char *name, double pct) {
    jw_obj(w);
    jw_kstr(w, "kind", "runtime");
    jw_kstr(w, "engine", manager.installing);
    jw_kstr(w, "name", name);
    if (pct >= 0 && pct <= 100) jw_knum(w, "percent", pct);
    jw_obj_end(w);
}

static void installer_progress(jw *w) {
    if (!manager.installing) return;
    char path[4220];
    snprintf(path, sizeof(path), "%s.curl", manager.progress);
    FILE *f = fopen(path, "rb");
    if (f) {
        // curl rewrites the meter with carriage returns. Only read its tail.
        char tail[1025] = {0};
        if (fseek(f, -1024, SEEK_END)) rewind(f);
        size_t n = fread(tail, 1, sizeof(tail)-1, f);
        fclose(f);
        double pct = -1;
        char *end = strrchr(tail, '%');
        if (n && end) {
            char *p = end;
            while (p > tail && ((p[-1] >= '0' && p[-1] <= '9') || p[-1] == '.')) p--;
            if (p < end) pct = strtod(p, NULL);
        }
        package(w, !strcmp(manager.installing, "ollama") ? "Ollama" : "uv", pct);
    }
    f = fopen(manager.progress, "rb");
    if (!f) return;
    char line[256], name[128];
    double pct;
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "%127[a-zA-Z0-9._+-] %lf", name, &pct) == 2) package(w, name, pct);
    fclose(f);
}

void runtime_downloads(jw *w) {
    jw_arr(w);
    fetch_progress(w);
    pthread_mutex_lock(&manager.mu);
    installer_progress(w);
    pthread_mutex_unlock(&manager.mu);
    jw_arr_end(w);
}

// Called with mu held. A download-only task or benchmark never changes the
// pair being monitored. Only successful activation publishes a new route.
static void readiness(jw *w) {
    const char *engine = manager.stage == IDLE ? run_engine() : manager.target.engine;
    const char *model = manager.stage == IDLE ? run_model_id() : manager.target.model->key;
    const char *es = "unloaded", *ms = "unloaded";
    if (manager.stage == IDLE) {
        if (manager.engine_up) es = "ready";
        if (manager.model_up) ms = "ready";
    } else if (manager.stage == INSTALLING) es = "installing";
    else if (manager.stage == STARTING) es = ms = "loading";
    else if (manager.stage == WARMING) { es = "ready"; ms = "loading"; }
    else if (manager.stage == FAILED) es = ms = "failed";
    else if (manager.engine_up && !strcmp(engine, run_engine())) es = "ready";
    jw_obj(w);
    jw_kstr(w, "engine", strcmp(engine, "setup") ? engine : "");
    jw_kstr(w, "model", model);
    jw_kbool(w, "activating", manager.stage != IDLE && manager.stage != FAILED);
    if (manager.stage == STARTING && *manager.weight_meter) {
        FILE *f = fopen(manager.weight_meter, "rb");
        int pct;
        if (f && fscanf(f, "%d", &pct) == 1 && pct >= 0 && pct <= 100) {
            if (pct < 100) jw_kint(w, "weights_percent", pct);
            else ms = "initializing";
        }
        if (f) fclose(f);
    }
    jw_kstr(w, "engine_state", es);
    jw_kstr(w, "model_state", ms);
    jw_obj_end(w);
}

void runtime_readiness(jw *w) {
    pthread_mutex_lock(&manager.mu);
    // Probe the upstream directly. The public listener and its /health can
    // stay healthy even when the inference process has terminated.
    if (!manager.stopping && manager.stage == IDLE && *run_model_url()) {
        unsigned epoch = manager.generation;
        char url[1100], auth[300] = "";
        const char *id = run_model_id();
        bool ollama = !strcmp(run_engine(), "ollama");
        const char *base = run_model_url();
        size_t n = strlen(base);
        if (ollama && n >= 3 && !strcmp(base + n - 3, "/v1"))
            snprintf(url, sizeof(url), "%.*s/api/ps", (int)n - 3, base);
        else snprintf(url, sizeof(url), "%s/models", base);
        if (*run_model_key()) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", run_model_key());
        pthread_mutex_unlock(&manager.mu);
        hc_result res;
        char *data = hc_probe(url, *auth ? auth : NULL, NULL, 2, &manager.stopping, &res);
        bool up = data && res.status == 200;
        bool loaded = up && rt_listed(data, id, ollama);
        free(data);
        pthread_mutex_lock(&manager.mu);
        if (manager.generation == epoch) {
            manager.engine_up = up;
            manager.model_up = loaded;
        }
    }
    readiness(w);
    pthread_mutex_unlock(&manager.mu);
}

// Do not hold an inference slot during diagnostics. A slow metrics endpoint
// must not prevent an engine switch. Discard samples from a replaced route.
char *runtime_monitor(bool prometheus) {
    char base[1024], key[256];
    pthread_mutex_lock(&manager.mu);
    const char *engine = run_engine(), *model = run_model_id();
    if (manager.switching || manager.stopping || !*run_model_url() || !strcmp(engine, INTERNAL_ENGINE)) {
        pthread_mutex_unlock(&manager.mu);
        return NULL;
    }
    unsigned epoch = manager.generation;
    snprintf(base, sizeof(base), "%s", run_model_url());
    snprintf(key, sizeof(key), "%s", run_model_key());
    run_usage usage = run_last_usage();
    pthread_mutex_unlock(&manager.mu);
    char *data = monitor_external(engine, model, base, key, usage, prometheus);
    pthread_mutex_lock(&manager.mu);
    if (manager.generation != epoch || manager.switching) { free(data); data = NULL; }
    pthread_mutex_unlock(&manager.mu);
    return data;
}

void runtime_state(jw *w) {
    pthread_mutex_lock(&manager.mu);
    jw_key(w, "readiness");
    readiness(w);
    jw_kstr(w, "model_url", run_model_url());
    jw_kbool(w, "engine", !strcmp(run_engine(), INTERNAL_ENGINE));
    jw_kbool(w, "diagnostics", *run_model_url() != 0);
    jw_kstr(w, "inference_engine", run_engine());
    jw_kstr(w, "model_id", run_model_id());
    jw_kstr(w, "device", manager.current.model ? (manager.current.cost.vram ? "CUDA" : "CPU") : "");
    jw_kbool(w, "downloading", manager.busy);
    jw_kstr(w, "download_status", manager.status);
    jw_key(w, "downloads");
    jw_arr(w);
    fetch_progress(w);
    installer_progress(w);
    jw_arr_end(w);
    jw_key(w, "benchmark");
    hardware_report(w, manager.measured);
    jw_key(w, "catalog");
    hardware_catalog(w, NULL, rt_capacity(false), manager.measured);
    pthread_mutex_unlock(&manager.mu);
}
