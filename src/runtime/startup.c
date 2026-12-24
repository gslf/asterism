// Run model helpers and wait for a worker on its private port.
#define _GNU_SOURCE
#include "internal.h"

void rt_phase(const char *text) {
    pthread_mutex_lock(&manager.mu);
    snprintf(manager.status, sizeof(manager.status), "%s", text);
    pthread_mutex_unlock(&manager.mu);
    ev_changed("settings");
}

bool rt_helper(selection *s, char *action, child *background) {
    char *av[] = {manager.exe, "__backend", action, (char *)s->engine, s->model->key, *s->port ? s->port : "0", s->cost.vram ? "cuda" : "cpu", (char *)store_root(), NULL};
    if (background) return rt_spawn(background, av);
    child c = {0};
    if (manager.stopping || !rt_spawn(&c, av)) return false;
    bool prepare = !strcmp(action, "prepare");
    if (prepare) {
        char dir[4096];
        catalog_dir(dir, sizeof(dir), s->engine, s->model);
#ifdef _WIN32
        unsigned long pid = GetProcessId(c.process);
#else
        unsigned long pid = c.pid;
#endif
        pthread_mutex_lock(&manager.mu);
        manager.installing = s->engine;
        snprintf(manager.progress, sizeof(manager.progress), "%s/.ast-progress-%lu", dir, pid);
        pthread_mutex_unlock(&manager.mu);
    }
    int rc = -1;
    while (!manager.stopping) {
        rc = rt_poll_child(&c);
        if (rc >= 0) break;
        os_sleep_ms(100);
    }
    if (rc < 0) rt_terminate(&c);
    if (prepare) {
        pthread_mutex_lock(&manager.mu);
        manager.installing = NULL;
        char meter[4220];
        snprintf(meter, sizeof(meter), "%s.curl", manager.progress);
        remove(meter);
        remove(manager.progress);
        pthread_mutex_unlock(&manager.mu);
    }
    return rc == 0;
}

// Ollama's OpenAI API ignores min_p and top_k. Refresh the managed
// template without stopping the server or touching an external registry.
bool runtime_retune(void) {
    pthread_mutex_lock(&manager.mu);
    bool managed = manager.current.model && !strcmp(manager.current.engine, "ollama");
    bool ok = !managed || (!manager.busy && !manager.stopping);
    selection retuned = manager.current;
    if (managed && ok) manager.clients++;
    pthread_mutex_unlock(&manager.mu);
    if (managed && ok) {
        ok = rt_helper(&retuned, "import", NULL);
        runtime_leave();
    }
    return ok;
}

bool rt_listed(const char *data, const char *id, bool ollama) {
    char err[128];
    jval *v = json_parse(data, strlen(data), err, sizeof(err));
    const jval *models = json_get(v, ollama ? "models" : "data");
    bool found = false;
    for (const jval *m = models ? models->child : NULL; m; m = m->next) {
        const char *name = json_str(json_get(m, ollama ? "name" : "id"), "");
        if (!strcmp(name, id) || (ollama && !strncmp(name, id, strlen(id)) && !strcmp(name + strlen(id), ":latest"))) {
            found = true;
            break;
        }
    }
    json_free(v);
    return found;
}

static bool ready(selection *s, bool ollama) {
    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%s/%s", s->port, ollama ? "api/version" : "v1/models");
    double until = asterism_now() + (ollama ? 60 : 600);
    while (!manager.stopping && asterism_now() < until && rt_poll_child(&manager.server) < 0) {
        hc_result res;
        char *data = hc_probe(url, NULL, NULL, 3, &manager.stopping, &res);
        bool ok = data && res.status == 200;
        if (ok && !ollama) ok = rt_listed(data, s->model->key, false);
        free(data);
        if (ok) return true;
        os_sleep_ms(200);
    }
    return false;
}

bool rt_launch(selection *s) {
    int port = rt_private_port();
    if (!port || manager.stopping) return false;
    snprintf(s->port, sizeof(s->port), "%d", port);
    snprintf(s->url, sizeof(s->url), "http://127.0.0.1:%d/v1", port);
    bool ollama = !strcmp(s->engine, "ollama");
    pthread_mutex_lock(&manager.mu);
    manager.target = *s;
    manager.stage = STARTING;
    if (!strcmp(s->engine, INTERNAL_ENGINE)) {
        snprintf(manager.weight_meter, sizeof(manager.weight_meter), "%s/.load-%d", store_root(), port);
        remove(manager.weight_meter);
    }
    pthread_mutex_unlock(&manager.mu);
    if (!strcmp(s->engine, INTERNAL_ENGINE)) {
        // Keep serve's cache/context/tuning options, never its public listener.
        char cache[32];
        snprintf(cache, sizeof(cache), "%lld", (long long)s->cost.cache);
        char **av = calloc(manager.nargs + 7, sizeof(*av));
        av[0] = manager.exe; av[1] = "__worker"; av[2] = s->port;
        av[3] = (char *)(s->custom ? s->custom : s->model->key);
        av[4] = cache;
        av[5] = manager.weight_meter;
        memcpy(av + 6, manager.args, manager.nargs * sizeof(*av));
        bool ok = rt_spawn(&manager.server, av);
        free(av);
        if (!ok) return false;
    } else if (!rt_helper(s, "serve", &manager.server)) return false;
    bool live = ready(s, ollama);
    pthread_mutex_lock(&manager.mu);
    if (*manager.weight_meter) { remove(manager.weight_meter); manager.weight_meter[0] = 0; }
    if (live && ollama) manager.stage = WARMING;
    pthread_mutex_unlock(&manager.mu);
    if (!live) return false;
    if (!ollama) return true;
    rt_phase("Importing and loading the model in Ollama…");
    if (!rt_helper(s, "import", NULL)) return false;
    char url[128], body[200];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/api/generate", port);
    snprintf(body, sizeof(body), "{\"model\":\"%s\",\"keep_alive\":-1,\"stream\":false}", s->model->key);
    hc_result res;
    char *data = hc_probe(url, NULL, body, 180, &manager.stopping, &res);
    char err[128];
    jval *v = data ? json_parse(data, strlen(data), err, sizeof(err)) : NULL;
    bool ok = !manager.stopping && res.status == 200 && json_bool(json_get(v, "done"), false) && !json_get(v, "error");
    json_free(v);
    free(data);
    return ok;
}
