// Start a local or externally backed inference server.
#define _GNU_SOURCE
#include "internal.h"

int cmd_serve(int argc, char **argv) {
#ifdef _WIN32
    // The desktop launcher starts the server without a console.
    if (getenv("ASTERISM_INSTALL_ROOT")) freopen("launcher.log", "a", stderr);
#endif
    cli c;
    memset(&c, 0, sizeof(c));
    cmd_parse_common(argc, argv, &c);
    bool remote = c.model_url != NULL;
    cmd_select_model(&c, "serve");
    hardware_options(c.eo.cache_bytes, c.eo.ram_reserve_gb);
    runtime_configure(argc, argv, remote || c.setup ? NULL : c.engine, c.model, c.entry ? NULL : c.eo.model_path, c.api_key);
    agent_opts ao = {.data_dir = c.data_dir, .model_url = remote ? c.model_url : "", .api_key = remote ? c.api_key : NULL,
                     .inference_engine = remote ? c.engine : "setup", .model_id = remote ? c.model : ""};
    return server_run(NULL, c.host, c.port, c.api_key, c.effort, &ao);
}

static const char *meter;
static void report_weights(uint64_t loaded, uint64_t total) {
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%d", total ? (int)(100 * loaded / total) : 0);
    os_write_file(meter, buf, n);
}

int cmd_worker(int argc, char **argv) {
    cli c = {0};
    cmd_parse_common(argc - 5, argv + 5, &c);
    meter = argv[4];
    c.eo.weight_progress = report_weights;
    c.eo.cache_bytes = cmd_parse_size(argv[3]);
    c.engine = INTERNAL_ENGINE;
    c.model = c.eo.model_path = argv[2];
    c.model_url = NULL;
    c.setup = false;
    cmd_select_model(&c, "worker");
    cmd_dispatch_worker(&c, argc, argv);
    asterism_engine *e = cmd_open_local(&c);
    int rc = server_run(e, "127.0.0.1", atoi(argv[1]), c.api_key, c.effort, NULL);
    engine_close(e);
    return rc;
}
