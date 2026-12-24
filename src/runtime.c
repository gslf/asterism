// Serialize model installation and switching while the HTTP listener stays available.
#define _GNU_SOURCE
#include "runtime/internal.h"

runtime_manager manager = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .done = PTHREAD_COND_INITIALIZER,
};

static const char *prepare(selection *s, bool download_only) {
    if (!s->custom && !rt_helper(s, "fetch", NULL)) return "Download failed. Check disk space and the server log.";
    if (download_only) return "Downloaded the model from Hugging Face.";
    if (strcmp(s->engine, INTERNAL_ENGINE)) {
        pthread_mutex_lock(&manager.mu);
        manager.stage = INSTALLING;
        pthread_mutex_unlock(&manager.mu);
        rt_phase("Checking the runtime and installing it if needed…");
        if (!rt_helper(s, "prepare", NULL)) return "Runtime installation failed. Check dependencies and the server log.";
    }
    return NULL;
}

const char *runtime_cli(void) {
    if (!manager.initial.model || !rt_fits(&manager.initial, hardware_get())) asterism_die("incompatible hardware or disk space");
    atexit(runtime_stop);
    const char *error = prepare(&manager.initial, false);
    if (error) asterism_die("%s", error);
    if (!rt_fits(&manager.initial, hardware_get()) || !rt_launch(&manager.initial)) asterism_die("model failed to start");
    return manager.initial.url;
}

static void *worker(void *data) {
    task job = *(task *)data;
    free(data);
    selection *s = &job.target;
    const char *msg = NULL;
    if (job.action == MEASURE) {
        speeds result = hardware_measure();
        pthread_mutex_lock(&manager.mu);
        manager.measured = result;
        pthread_mutex_unlock(&manager.mu);
        msg = "Benchmark complete. Estimates are for single-stream generation.";
    } else {
        msg = prepare(s, job.action == DOWNLOAD);
        if (!msg && !manager.stopping) msg = rt_activate(*s, job.save);
    }
    pthread_mutex_lock(&manager.mu);
    if (job.action == ACTIVATE && msg) manager.stage = run_ready() ? IDLE : FAILED;
    snprintf(manager.status, sizeof(manager.status), "%s", msg ? msg : "Model ready.");
    fprintf(stderr, "asterism: %s\n", manager.status);
    manager.busy = false;
    manager.checked = 0;
    pthread_cond_broadcast(&manager.done);
    pthread_mutex_unlock(&manager.mu);
    ev_changed("settings");
    return NULL;
}

hardware rt_capacity(bool refresh) {
    if (refresh || !manager.checked || asterism_now() - manager.checked > 10) {
        manager.available = hardware_get();
        manager.checked = asterism_now();
    }
    hardware h = manager.available;
    if (!manager.switching && manager.current.model) {
        // Reclaim at most the observed decrease since this child started.
        int64_t host = manager.current.cost.ram + (h.shared ? manager.current.cost.vram : 0);
        h.ram += ASTERISM_MIN(host, ASTERISM_MAX(0, manager.current.before_ram - h.ram));
        h.vram += ASTERISM_MIN(manager.current.cost.vram, ASTERISM_MAX(0, manager.current.before_vram - h.vram));
    }
    return h;
}

static const char *submit(runtime_action action, selection s, bool save) {
    pthread_mutex_lock(&manager.mu);
    const char *error = NULL;
    if (manager.stopping || manager.busy) error = "Another operation is in progress.";
    else if (action != MEASURE && !rt_fits(&s, rt_capacity(true))) error = "Model incompatible with available hardware or disk space.";
    else if (action == ACTIVATE && (manager.clients || run_any())) error = "Wait for the current request to finish.";
    else {
        pthread_t thread;
        task *t = malloc(sizeof(*t));
        *t = (task){action, s, save};
        manager.busy = true;
        snprintf(manager.status, sizeof(manager.status), "%s", action == MEASURE ? "Measuring hardware…" : "Checking and downloading model files…");
        if (pthread_create(&thread, NULL, worker, t)) {
            free(t);
            manager.busy = false;
            error = "Cannot start the operation.";
        } else {
            if (action == ACTIVATE) {
                manager.target = s;
                manager.stage = PREPARING;
                manager.generation++;
            }
            pthread_detach(thread);
        }
    }
    pthread_mutex_unlock(&manager.mu);
    if (!error) ev_changed("settings");
    return error;
}

const char *runtime_submit(runtime_action action, const char *engine, const char *id) {
    selection s = {0};
    if (action != MEASURE) {
        const jval *e = json_get(catalog(), engine);
        if (!e || !(s.model = json_get(e, id))) return "Unknown engine or model.";
        s.engine = e->key;
    }
    return submit(action, s, true);
}

void runtime_configure(int argc, char **argv, const char *engine, const char *id, const char *custom, const char *key) {
    manager.worker_key = key;
    manager.args = argv;
    manager.nargs = argc;
#ifdef _WIN32
    GetModuleFileNameA(NULL, manager.exe, sizeof(manager.exe));
#else
    strcpy(manager.exe, "/proc/self/exe");
#endif
    catalog();
    asterism_exe_dir();
    if (engine) manager.initial = (selection){.engine = engine, .model = catalog_find(engine, id), .custom = custom};
}

void runtime_start(void) {
    if (!manager.initial.model) return;
    const char *err = submit(ACTIVATE, manager.initial, false);
    if (err) {
        pthread_mutex_lock(&manager.mu);
        manager.target = manager.initial;
        manager.stage = FAILED;
        pthread_mutex_unlock(&manager.mu);
        rt_phase(err);
    }
}

bool runtime_begin_exit(void) {
    pthread_mutex_lock(&manager.mu);
    bool ok = !manager.stopping && !manager.busy && !manager.switching && !manager.clients && run_pause();
    if (ok) manager.stopping = true;
    pthread_mutex_unlock(&manager.mu);
    return ok;
}

void runtime_stop(void) {
    pthread_mutex_lock(&manager.mu);
    manager.stopping = true;
    while (manager.busy) pthread_cond_wait(&manager.done, &manager.mu);
    pthread_mutex_unlock(&manager.mu);
    rt_terminate(&manager.server);
}
