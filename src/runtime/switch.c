// Coordinate active requests and replace the inference worker.
#define _GNU_SOURCE
#include "internal.h"

bool rt_fits(selection *s, hardware h) {
    s->before_ram = h.ram;
    s->before_vram = h.vram;
    if (s->custom) h.disk = INT64_MAX;
    return hardware_fit_path(h, s->engine, s->model, &s->cost, s->custom);
}

// A request owns the current route until its last streamed byte. A switch
// can only take place between turns, after stopping background inference.
bool runtime_enter(void) {
    pthread_mutex_lock(&manager.mu);
    bool ok = !manager.stopping && !manager.switching;
    if (ok) manager.clients++;
    pthread_mutex_unlock(&manager.mu);
    return ok;
}

void runtime_leave(void) {
    pthread_mutex_lock(&manager.mu);
    --manager.clients;
    pthread_mutex_unlock(&manager.mu);
}

const char *rt_activate(selection next, bool save) {
    pthread_mutex_lock(&manager.mu);
    if (manager.clients || !run_pause()) {
        pthread_mutex_unlock(&manager.mu);
        return "Inference is busy. Wait for the current request to finish and try again.";
    }
    manager.switching = true;
    manager.stage = STARTING;
    selection previous = manager.current;
    pthread_mutex_unlock(&manager.mu);
    night_stop();
    rt_phase("Starting the inference engine and checking the model…");
    rt_terminate(&manager.server);
    const char *error = NULL;
    bool prepared_cuda = next.cost.vram > 0;
    if (!rt_fits(&next, hardware_get())) error = "Insufficient resources after releasing the previous model.";
    else if (!strcmp(next.engine, "vllm") && prepared_cuda != (next.cost.vram > 0) && !rt_helper(&next, "prepare", NULL))
        error = "Device availability changed and runtime installation failed.";
    else if (!rt_launch(&next)) error = "Model failed to start. Check the server log.";
    else if (save && !settings_select(next.engine, next.model->key)) error = "Could not save this selection.";
    if (error) {
        rt_terminate(&manager.server);
        if (previous.model && !manager.stopping) {
            pthread_mutex_lock(&manager.mu);
            manager.target = previous;
            manager.stage = STARTING;
            pthread_mutex_unlock(&manager.mu);
            rt_phase("Restoring the previous model…");
            if (!rt_fits(&previous, hardware_get()) || !rt_launch(&previous)) {
                rt_terminate(&manager.server);
                previous = (selection){0};
                error = "Neither model could start. Choose another model or check the server log.";
            }
        }
        next = previous;
    }
    pthread_mutex_lock(&manager.mu);
    if (next.model) {
        bool internal = !strcmp(next.engine, INTERNAL_ENGINE);
        run_init(next.url, internal ? manager.worker_key : NULL, internal, next.engine, next.model->key);
    } else if (manager.current.model) run_init("", NULL, false, "setup", "");
    manager.current = next;
    manager.engine_up = manager.model_up = next.model != NULL;
    manager.generation++;
    manager.stage = next.model ? IDLE : FAILED;
    manager.checked = 0;
    manager.switching = false;
    bool local = !strcmp(run_engine(), INTERNAL_ENGINE);
    run_resume();
    pthread_mutex_unlock(&manager.mu);
    if (!manager.stopping && run_ready()) agent_services(local);
    return error;
}
