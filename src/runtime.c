// One serialized installation/download/benchmark. The HTTP listener and agent
// stay up while managed model servers are replaced on private loopback ports.
#define _GNU_SOURCE
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#undef EV_RING
typedef struct { HANDLE process, job; } child;
#else
#include <errno.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
typedef struct { int pid; } child;
#endif
#include <pthread.h>
#include <stdatomic.h>
#include "runtime.h"
#include "monitor.h"
#include "fetch.h"
#include "hardware.h"
#include "util.h"
#include "agent/agent.h"
#include "agent/events.h"
#include "agent/hclient.h"
#include "agent/night.h"
#include "agent/os.h"
#include "agent/run.h"
#include "agent/store.h"

typedef struct {
    const char *engine, *custom;
    const jval *model;
    footprint cost;
    int64_t before_ram, before_vram;
    char port[16], url[80];
} selection;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t done = PTHREAD_COND_INITIALIZER;
static atomic_bool stopping;
static bool busy, switching;
static int clients, nargs;
static char **args, exe[4096], status[512];
static const char *worker_key;
static selection initial, current;
// Readiness describes the requested pair during a switch. The inference
// route can still point at the previous pair while downloads are running.
static selection target;
static enum { IDLE, PREPARING, INSTALLING, STARTING, WARMING, FAILED } stage;
static char weight_meter[4096];
static bool engine_up, model_up;
static unsigned generation;
static const char *installing;
static char progress[4200];
static child server;
static speeds measured;
static hardware available;
static double checked;

static bool spawn(child *c, char **av) {
#ifdef _WIN32
    // A job owns the entire process tree, including any installer children.
    char cmd[32768];
    int n = 0;
    for (int i = 0; av[i]; i++) {
        if (strchr(av[i], '"') || n + strlen(av[i]) * 2 + 4 >= sizeof(cmd)) return false;
        n += sprintf(cmd + n, "\"%s", av[i]);
        for (size_t j = strlen(av[i]); j && av[i][--j] == '\\';) cmd[n++] = '\\';
        cmd[n++] = '"'; cmd[n++] = ' '; cmd[n] = 0;
    }
    STARTUPINFOA si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {0};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    HANDLE job = CreateJobObjectA(NULL, NULL);
    if (!job) return false;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim)) ||
        !CreateProcessA(exe, cmd, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NEW_PROCESS_GROUP, NULL, NULL, &si, &pi)) {
        CloseHandle(job);
        return false;
    }
    bool ok = AssignProcessToJobObject(job, pi.hProcess) && ResumeThread(pi.hThread) != (DWORD)-1;
    CloseHandle(pi.hThread);
    if (!ok) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        CloseHandle(job);
        return false;
    }
    *c = (child){pi.hProcess, job};
    return true;
#else
    c->pid = os_spawn_group(av);
    return c->pid > 0;
#endif
}

static void terminate(child *c) {
#ifdef _WIN32
    if (c->job) {
        CloseHandle(c->job);
        WaitForSingleObject(c->process, 5000);
        CloseHandle(c->process);
    }
#else
    if (c->pid > 0) os_stop(c->pid);
#endif
    *c = (child){0};
}

// -1 while running. Reap an exited helper exactly once.
static int poll_child(child *c) {
#ifdef _WIN32
    if (!c->process) return 1;
    if (WaitForSingleObject(c->process, 0) == WAIT_TIMEOUT) return -1;
    DWORD code = 1;
    GetExitCodeProcess(c->process, &code);
    terminate(c);
    return code ? 1 : 0;
#else
    if (c->pid <= 0) return 1;
    int st;
    int rc = waitpid(c->pid, &st, WNOHANG);
    if (!rc || (rc < 0 && errno == EINTR)) return -1;
    if (rc > 0) kill(-c->pid, SIGKILL);
    c->pid = 0;
    return rc > 0 && WIFEXITED(st) && !WEXITSTATUS(st) ? 0 : 1;
#endif
}

static int private_port(void) {
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 0;
    SOCKET fd = socket(AF_INET, SOCK_STREAM, 0);
    int len = sizeof(struct sockaddr_in);
#else
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    socklen_t len = sizeof(struct sockaddr_in);
#endif
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int port = 0;
    if (!bind(fd, (struct sockaddr *)&addr, len) && !getsockname(fd, (struct sockaddr *)&addr, &len))
        port = ntohs(addr.sin_port);
#ifdef _WIN32
    closesocket(fd);
    WSACleanup();
#else
    close(fd);
#endif
    return port;
}

static void phase(const char *text) {
    pthread_mutex_lock(&mu);
    snprintf(status, sizeof(status), "%s", text);
    pthread_mutex_unlock(&mu);
    ev_changed("settings");
}

static bool helper(selection *s, char *action, child *background) {
    char *av[] = {exe, "__backend", action, (char *)s->engine, s->model->key, *s->port ? s->port : "0", s->cost.vram ? "cuda" : "cpu", (char *)store_root(), NULL};
    if (background) return spawn(background, av);
    child c = {0};
    if (stopping || !spawn(&c, av)) return false;
    bool prepare = !strcmp(action, "prepare");
    if (prepare) {
        char dir[4096];
        catalog_dir(dir, sizeof(dir), s->engine, s->model);
#ifdef _WIN32
        unsigned long pid = GetProcessId(c.process);
#else
        unsigned long pid = c.pid;
#endif
        pthread_mutex_lock(&mu);
        installing = s->engine;
        snprintf(progress, sizeof(progress), "%s/.ast-progress-%lu", dir, pid);
        pthread_mutex_unlock(&mu);
    }
    int rc = -1;
    while (!stopping) {
        rc = poll_child(&c);
        if (rc >= 0) break;
        os_sleep_ms(100);
    }
    if (rc < 0) terminate(&c);
    if (prepare) {
        pthread_mutex_lock(&mu);
        installing = NULL;
        char meter[4220];
        snprintf(meter, sizeof(meter), "%s.curl", progress);
        remove(meter);
        remove(progress);
        pthread_mutex_unlock(&mu);
    }
    return rc == 0;
}

// Ollama's OpenAI API ignores min_p and top_k. Refresh the managed
// template without stopping the server or touching an external registry.
bool runtime_retune(void) {
    pthread_mutex_lock(&mu);
    bool managed = current.model && !strcmp(current.engine, "ollama");
    bool ok = !managed || (!busy && !stopping);
    selection target = current;
    if (managed && ok) clients++;
    pthread_mutex_unlock(&mu);
    if (managed && ok) {
        ok = helper(&target, "import", NULL);
        runtime_leave();
    }
    return ok;
}

static bool listed(const char *data, const char *id, bool ollama) {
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
    while (!stopping && asterism_now() < until && poll_child(&server) < 0) {
        hc_result res;
        char *data = hc_probe(url, NULL, NULL, 3, &stopping, &res);
        bool ok = data && res.status == 200;
        if (ok && !ollama) ok = listed(data, s->model->key, false);
        free(data);
        if (ok) return true;
        os_sleep_ms(200);
    }
    return false;
}

static bool launch(selection *s) {
    int port = private_port();
    if (!port || stopping) return false;
    snprintf(s->port, sizeof(s->port), "%d", port);
    snprintf(s->url, sizeof(s->url), "http://127.0.0.1:%d/v1", port);
    bool ollama = !strcmp(s->engine, "ollama");
    pthread_mutex_lock(&mu);
    target = *s;
    stage = STARTING;
    if (!strcmp(s->engine, INTERNAL_ENGINE)) {
        snprintf(weight_meter, sizeof(weight_meter), "%s/.load-%d", store_root(), port);
        remove(weight_meter);
    }
    pthread_mutex_unlock(&mu);
    if (!strcmp(s->engine, INTERNAL_ENGINE)) {
        // Keep serve's cache/context/tuning options, never its public listener.
        char cache[32];
        snprintf(cache, sizeof(cache), "%lld", (long long)s->cost.cache);
        char **av = calloc(nargs + 7, sizeof(*av));
        av[0] = exe; av[1] = "__worker"; av[2] = s->port;
        av[3] = (char *)(s->custom ? s->custom : s->model->key);
        av[4] = cache;
        av[5] = weight_meter;
        memcpy(av + 6, args, nargs * sizeof(*av));
        bool ok = spawn(&server, av);
        free(av);
        if (!ok) return false;
    } else if (!helper(s, "serve", &server)) return false;
    bool live = ready(s, ollama);
    pthread_mutex_lock(&mu);
    if (*weight_meter) { remove(weight_meter); weight_meter[0] = 0; }
    if (live && ollama) stage = WARMING;
    pthread_mutex_unlock(&mu);
    if (!live) return false;
    if (!ollama) return true;
    phase("Importing and loading the model in Ollama…");
    if (!helper(s, "import", NULL)) return false;
    char url[128], body[200];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/api/generate", port);
    snprintf(body, sizeof(body), "{\"model\":\"%s\",\"keep_alive\":-1,\"stream\":false}", s->model->key);
    hc_result res;
    char *data = hc_probe(url, NULL, body, 180, &stopping, &res);
    char err[128];
    jval *v = data ? json_parse(data, strlen(data), err, sizeof(err)) : NULL;
    bool ok = !stopping && res.status == 200 && json_bool(json_get(v, "done"), false) && !json_get(v, "error");
    json_free(v);
    free(data);
    return ok;
}

static bool fits(selection *s, hardware h) {
    s->before_ram = h.ram;
    s->before_vram = h.vram;
    if (s->custom) h.disk = INT64_MAX;
    return hardware_fit(h, s->engine, s->model, &s->cost);
}

// A request owns the current route until its last streamed byte. A switch
// can only take place between turns, after stopping background inference.
bool runtime_enter(void) {
    pthread_mutex_lock(&mu);
    bool ok = !stopping && !switching;
    if (ok) clients++;
    pthread_mutex_unlock(&mu);
    return ok;
}

void runtime_leave(void) {
    pthread_mutex_lock(&mu);
    --clients;
    pthread_mutex_unlock(&mu);
}

static const char *activate(selection next, bool save) {
    pthread_mutex_lock(&mu);
    if (clients || !run_pause()) {
        pthread_mutex_unlock(&mu);
        return "Inference is busy. Wait for the current request to finish and try again.";
    }
    switching = true;
    stage = STARTING;
    selection previous = current;
    pthread_mutex_unlock(&mu);
    night_stop();
    phase("Starting the inference engine and checking the model…");
    terminate(&server);
    const char *error = NULL;
    bool prepared_cuda = next.cost.vram > 0;
    if (!fits(&next, hardware_get())) error = "Insufficient resources after releasing the previous model.";
    else if (!strcmp(next.engine, "vllm") && prepared_cuda != (next.cost.vram > 0) && !helper(&next, "prepare", NULL))
        error = "Device availability changed and runtime installation failed.";
    else if (!launch(&next)) error = "Model failed to start. Check the server log.";
    else if (save && !settings_select(next.engine, next.model->key)) error = "Could not save this selection.";
    if (error) {
        terminate(&server);
        if (previous.model && !stopping) {
            pthread_mutex_lock(&mu);
            target = previous;
            stage = STARTING;
            pthread_mutex_unlock(&mu);
            phase("Restoring the previous model…");
            if (!fits(&previous, hardware_get()) || !launch(&previous)) {
                terminate(&server);
                previous = (selection){0};
                error = "Neither model could start. Choose another model or check the server log.";
            }
        }
        next = previous;
    }
    pthread_mutex_lock(&mu);
    if (next.model) {
        bool internal = !strcmp(next.engine, INTERNAL_ENGINE);
        run_init(next.url, internal ? worker_key : NULL, internal, next.engine, next.model->key);
    } else if (current.model) run_init("", NULL, false, "setup", "");
    current = next;
    engine_up = model_up = next.model != NULL;
    generation++;
    stage = next.model ? IDLE : FAILED;
    checked = 0;
    switching = false;
    bool local = !strcmp(run_engine(), INTERNAL_ENGINE);
    run_resume();
    pthread_mutex_unlock(&mu);
    if (!stopping && run_ready()) agent_services(local);
    return error;
}

typedef struct { runtime_action action; selection target; bool save; } task;

static const char *prepare(selection *s, bool download_only) {
    if (!s->custom && !helper(s, "fetch", NULL)) return "Download failed. Check disk space and the server log.";
    if (download_only) return "Downloaded the model from Hugging Face.";
    if (strcmp(s->engine, INTERNAL_ENGINE)) {
        pthread_mutex_lock(&mu);
        stage = INSTALLING;
        pthread_mutex_unlock(&mu);
        phase("Checking the runtime and installing it if needed…");
        if (!helper(s, "prepare", NULL)) return "Runtime installation failed. Check dependencies and the server log.";
    }
    return NULL;
}

const char *runtime_cli(void) {
    if (!initial.model || !fits(&initial, hardware_get())) asterism_die("incompatible hardware or disk space");
    atexit(runtime_stop);
    const char *error = prepare(&initial, false);
    if (error) asterism_die("%s", error);
    if (!fits(&initial, hardware_get()) || !launch(&initial)) asterism_die("model failed to start");
    return initial.url;
}

static void *worker(void *data) {
    task job = *(task *)data;
    free(data);
    selection *s = &job.target;
    const char *msg = NULL;
    if (job.action == MEASURE) {
        speeds result = hardware_measure();
        pthread_mutex_lock(&mu);
        measured = result;
        pthread_mutex_unlock(&mu);
        msg = "Benchmark complete. Estimates are for single-stream generation.";
    } else {
        msg = prepare(s, job.action == DOWNLOAD);
        if (!msg && !stopping) msg = activate(*s, job.save);
    }
    pthread_mutex_lock(&mu);
    if (job.action == ACTIVATE && msg) stage = run_ready() ? IDLE : FAILED;
    snprintf(status, sizeof(status), "%s", msg ? msg : "Model ready.");
    fprintf(stderr, "asterism: %s\n", status);
    busy = false;
    checked = 0;
    pthread_cond_broadcast(&done);
    pthread_mutex_unlock(&mu);
    ev_changed("settings");
    return NULL;
}

static hardware capacity(bool refresh) {
    if (refresh || !checked || asterism_now() - checked > 10) {
        available = hardware_get();
        checked = asterism_now();
    }
    hardware h = available;
    if (!switching && current.model) {
        // Reclaim at most the observed decrease since this child started.
        int64_t host = current.cost.ram + (h.shared ? current.cost.vram : 0);
        h.ram += ASTERISM_MIN(host, ASTERISM_MAX(0, current.before_ram - h.ram));
        h.vram += ASTERISM_MIN(current.cost.vram, ASTERISM_MAX(0, current.before_vram - h.vram));
    }
    return h;
}

static const char *submit(runtime_action action, selection s, bool save) {
    pthread_mutex_lock(&mu);
    const char *error = NULL;
    if (stopping || busy) error = "Another operation is in progress.";
    else if (action != MEASURE && !fits(&s, capacity(true))) error = "Model incompatible with available hardware or disk space.";
    else if (action == ACTIVATE && (clients || run_any())) error = "Wait for the current request to finish.";
    else {
        pthread_t thread;
        task *t = malloc(sizeof(*t));
        *t = (task){action, s, save};
        busy = true;
        snprintf(status, sizeof(status), "%s", action == MEASURE ? "Measuring hardware…" : "Checking and downloading model files…");
        if (pthread_create(&thread, NULL, worker, t)) {
            free(t);
            busy = false;
            error = "Cannot start the operation.";
        } else {
            if (action == ACTIVATE) {
                target = s;
                stage = PREPARING;
                generation++;
            }
            pthread_detach(thread);
        }
    }
    pthread_mutex_unlock(&mu);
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

static void package(jw *w, const char *name, double pct) {
    jw_obj(w);
    jw_kstr(w, "kind", "runtime");
    jw_kstr(w, "engine", installing);
    jw_kstr(w, "name", name);
    if (pct >= 0 && pct <= 100) jw_knum(w, "percent", pct);
    jw_obj_end(w);
}

static void installer_progress(jw *w) {
    if (!installing) return;
    char path[4220];
    snprintf(path, sizeof(path), "%s.curl", progress);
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
        package(w, !strcmp(installing, "ollama") ? "Ollama" : "uv", pct);
    }
    f = fopen(progress, "rb");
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
    pthread_mutex_lock(&mu);
    installer_progress(w);
    pthread_mutex_unlock(&mu);
    jw_arr_end(w);
}

// Called with mu held. A download-only task or benchmark never changes the
// pair being monitored. Only successful activation publishes a new route.
static void readiness(jw *w) {
    const char *engine = stage == IDLE ? run_engine() : target.engine;
    const char *model = stage == IDLE ? run_model_id() : target.model->key;
    const char *es = "unloaded", *ms = "unloaded";
    if (stage == IDLE) {
        if (engine_up) es = "ready";
        if (model_up) ms = "ready";
    } else if (stage == INSTALLING) es = "installing";
    else if (stage == STARTING) es = ms = "loading";
    else if (stage == WARMING) { es = "ready"; ms = "loading"; }
    else if (stage == FAILED) es = ms = "failed";
    else if (engine_up && !strcmp(engine, run_engine())) es = "ready";
    jw_obj(w);
    jw_kstr(w, "engine", strcmp(engine, "setup") ? engine : "");
    jw_kstr(w, "model", model);
    jw_kbool(w, "activating", stage != IDLE && stage != FAILED);
    if (stage == STARTING && *weight_meter) {
        FILE *f = fopen(weight_meter, "rb");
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
    pthread_mutex_lock(&mu);
    // Probe the upstream directly. The public listener and its /health can
    // stay healthy even when the inference process has terminated.
    if (!stopping && stage == IDLE && *run_model_url()) {
        unsigned epoch = generation;
        char url[1100], auth[300] = "";
        const char *id = run_model_id();
        bool ollama = !strcmp(run_engine(), "ollama");
        const char *base = run_model_url();
        size_t n = strlen(base);
        if (ollama && n >= 3 && !strcmp(base + n - 3, "/v1"))
            snprintf(url, sizeof(url), "%.*s/api/ps", (int)n - 3, base);
        else snprintf(url, sizeof(url), "%s/models", base);
        if (*run_model_key()) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", run_model_key());
        pthread_mutex_unlock(&mu);
        hc_result res;
        char *data = hc_probe(url, *auth ? auth : NULL, NULL, 2, &stopping, &res);
        bool up = data && res.status == 200;
        bool loaded = up && listed(data, id, ollama);
        free(data);
        pthread_mutex_lock(&mu);
        if (generation == epoch) {
            engine_up = up;
            model_up = loaded;
        }
    }
    readiness(w);
    pthread_mutex_unlock(&mu);
}

// Do not hold an inference slot during diagnostics. A slow metrics endpoint
// must not prevent an engine switch. Discard samples from a replaced route.
char *runtime_monitor(bool prometheus) {
    char base[1024], key[256];
    pthread_mutex_lock(&mu);
    const char *engine = run_engine(), *model = run_model_id();
    if (switching || stopping || !*run_model_url() || !strcmp(engine, INTERNAL_ENGINE)) {
        pthread_mutex_unlock(&mu);
        return NULL;
    }
    unsigned epoch = generation;
    snprintf(base, sizeof(base), "%s", run_model_url());
    snprintf(key, sizeof(key), "%s", run_model_key());
    run_usage usage = run_last_usage();
    pthread_mutex_unlock(&mu);
    char *data = monitor_external(engine, model, base, key, usage, prometheus);
    pthread_mutex_lock(&mu);
    if (generation != epoch || switching) { free(data); data = NULL; }
    pthread_mutex_unlock(&mu);
    return data;
}

void runtime_state(jw *w) {
    pthread_mutex_lock(&mu);
    jw_key(w, "readiness");
    readiness(w);
    jw_kstr(w, "model_url", run_model_url());
    jw_kbool(w, "engine", !strcmp(run_engine(), INTERNAL_ENGINE));
    jw_kbool(w, "diagnostics", *run_model_url() != 0);
    jw_kstr(w, "inference_engine", run_engine());
    jw_kstr(w, "model_id", run_model_id());
    jw_kstr(w, "device", current.model ? (current.cost.vram ? "CUDA" : "CPU") : "");
    jw_kbool(w, "downloading", busy);
    jw_kstr(w, "download_status", status);
    jw_key(w, "downloads");
    jw_arr(w);
    fetch_progress(w);
    installer_progress(w);
    jw_arr_end(w);
    jw_key(w, "benchmark");
    hardware_report(w, measured);
    jw_key(w, "catalog");
    hardware_catalog(w, NULL, capacity(false), measured);
    pthread_mutex_unlock(&mu);
}

void runtime_configure(int argc, char **argv, const char *engine, const char *id, const char *custom, const char *key) {
    worker_key = key;
    args = argv;
    nargs = argc;
#ifdef _WIN32
    GetModuleFileNameA(NULL, exe, sizeof(exe));
#else
    strcpy(exe, "/proc/self/exe");
#endif
    catalog();
    asterism_exe_dir();
    if (engine) initial = (selection){.engine = engine, .model = catalog_find(engine, id), .custom = custom};
}

void runtime_start(void) {
    if (!initial.model) return;
    const char *err = submit(ACTIVATE, initial, false);
    if (err) {
        pthread_mutex_lock(&mu);
        target = initial;
        stage = FAILED;
        pthread_mutex_unlock(&mu);
        phase(err);
    }
}

bool runtime_begin_exit(void) {
    pthread_mutex_lock(&mu);
    bool ok = !stopping && !busy && !switching && !clients && run_pause();
    if (ok) stopping = true;
    pthread_mutex_unlock(&mu);
    return ok;
}

void runtime_stop(void) {
    pthread_mutex_lock(&mu);
    stopping = true;
    while (busy) pthread_cond_wait(&done, &mu);
    pthread_mutex_unlock(&mu);
    terminate(&server);
}
