// Resolve catalog settings and paths for a selected model.
#define _GNU_SOURCE
#include "internal.h"
#include "../model.h"
#ifndef _WIN32
#include <unistd.h>
#endif

static const char *arch_of(const char *path) {
    char err[256];
    gguf_file *g = gguf_open(path, err, sizeof(err));
    if (!g) return NULL;
    const char *arch = gguf_get_str(g, "general.architecture", "");
    const char *id = !strcmp(arch, Q4_ARCH) ? Q4_ARCH : !strcmp(arch, "nemochonk") ? NANO_ID : NULL;
    gguf_close(g);
    return id;
}

// The parent server can switch models. Only replace the process for a
// single-model command or a private HTTP worker, after resolving settings.
void cmd_dispatch_worker(const cli *c, int argc, char **argv) {
#if !defined(ASTERISM_QWEN4) && !defined(ASTERISM_NANO)
    if (c->model_url) return;
    const char *id = c->entry ? c->model : arch_of(c->eo.model_path);
    const char *worker = catalog_worker(id);
    if (!worker) return;
#ifndef _WIN32
    char path[4200];
    snprintf(path, sizeof(path), "%s/%s", asterism_exe_dir(), worker);
    char **args = asterism_calloc((size_t)argc + 2, sizeof(*args));
    args[0] = path;
    memcpy(args + 1, argv, argc * sizeof(*args));
    execv(path, args);
#endif
    asterism_die("%s requires the %s worker (see docs/MOE.md)", id, worker);
#endif
}

// A command line selection overrides the saved pair. A bare URL uses the OpenAI client.
void cmd_select_model(cli *c, const char *cmd) {
    if (c->setup) { c->engine = "setup"; c->model = c->model_url = ""; return; }
    if (!c->engine && c->model_url) {
        c->engine = "external";
        if (!c->model) c->model = "asterism";
        if (!*c->model || strlen(c->model) >= 256) asterism_die("invalid external model name");
        return;
    }
    bool use_saved = !c->engine && !c->model && strcmp(cmd, "bench");
    if (use_saved) {
        settings_read(c->data_dir, &c->saved);
        if (*c->saved.inference_engine) {
            c->engine = c->saved.inference_engine;
            c->model = c->saved.model_id;
        }
    }
    if (!c->engine) c->engine = INTERNAL_ENGINE;
    bool local = !strcmp(c->engine, INTERNAL_ENGINE);
    if (local && c->model_url) asterism_die("asterism-inferenz requires local custom weights");
    if (!local && !strcmp(cmd, "bench")) asterism_die("bench requires asterism-inferenz");
    if (local && !strcmp(cmd, "backend")) asterism_die("use serve for asterism-inferenz");
    c->entry = catalog_find(c->engine, c->model);
    if (!c->entry) {
        // Preserve the converter and local experiments. engine_open checks the actual GGUF metadata.
        if (local && c->model && !use_saved && strcmp(cmd, "download") && os_exists(c->model)) {
            c->model = arch_of(c->eo.model_path);
            if (!c->model) c->model = catalog_find(INTERNAL_ENGINE, NULL)->key;
            return;
        }
        asterism_die("unsupported model '%s' for %s (see asterism models)", c->model ? c->model : "", c->engine);
    }
    c->model = c->entry->key;
    if (!catalog_dir(c->dir, sizeof(c->dir), c->engine, c->entry)) asterism_die("model folder path too long");
    if (local) {
        snprintf(c->path, sizeof(c->path), "%s/%s", c->dir, json_get(c->entry, "files")->child->key);
        c->eo.model_path = c->path;
        if (use_saved && !*c->saved.inference_engine && !strcmp(cmd, "serve") && !os_exists(c->path)) {
            c->setup = true;
            c->engine = "setup";
            c->model = c->model_url = "";
        }
    } else if (!c->model_url) {
        c->model_url = !strcmp(c->engine, "vllm") ? "http://127.0.0.1:8000/v1" : "http://127.0.0.1:11434/v1";
    }
}

void cmd_fetch_model(const cli *c) {
    char err[512];
    if (c->entry && !asterism_fetch_model(c->entry, c->dir, err, sizeof(err))) asterism_die("%s", err);
}

int cmd_download(int argc, char **argv) {
    cli c = {0};
    cmd_parse_common(argc, argv, &c);
    hardware_options(c.eo.cache_bytes, c.eo.ram_reserve_gb);
    if (!strcmp(argv[0], "models")) {
        jw w;
        jw_init(&w);
        catalog_list(&w, c.engine);
        puts(w.buf);
        jw_free(&w);
        return 0;
    }
    cmd_select_model(&c, argv[0]);
    footprint cost;
    if (!hardware_fit(hardware_get(), c.engine, c.entry, &cost)) asterism_die("incompatible hardware or disk space");
    cmd_fetch_model(&c);
    printf("%s / %s: %s\n", c.engine, c.model, c.dir);
    if (!strcmp(argv[0], "download")) return 0;
    if (!strcmp(c.engine, "ollama")) {
        char file[4200];
        if (!backend_modelfile(c.entry, c.dir, file, sizeof(file), c.data_dir)) asterism_die("cannot write Modelfile");
        char *args[] = {"ollama", "create", (char *)c.model, "-f", file, NULL};
        int rc = run_program(args);
        if (rc) fprintf(stderr, "asterism: import failed; install Ollama and start ollama serve first\n");
        return rc;
    }
    return backend_helper("start", c.engine, c.model, "8000", cost.vram > 0, c.data_dir);
}
