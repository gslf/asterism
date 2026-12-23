// asterism: command line entry point.
//   asterism serve   -m model.gguf [--host 127.0.0.1] [--port 8080]  web UI + agent + OpenAI API + diagnostics
//   asterism chat    [--project NAME] [message]                       the agent in the terminal (needs serve)
//   asterism run     -m model.gguf [-p prompt]                        plain chat with the engine in the terminal
//   asterism bench   -m model.gguf [--tokens N]                       decode/prefill benchmark with breakdown
//   asterism convert --src DIR --out FILE [--experts q3l] ...          official checkpoint -> ⁂ asterism GGUF
//   asterism probe   [--ssd FILE]                                     measure RAM / SSD / VNNI limits
//   asterism info    -m model.gguf                                    print GGUF metadata and tensor sizes
//   asterism download                                                 the converted model, from Hugging Face
#define _GNU_SOURCE
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "agent/cli.h"
#include "agent/model.h"
#include "agent/os.h"
#include "agent/store.h"
#include "chat.h"
#include "convert.h"
#include "diag.h"
#include "engine.h"
#include "fetch.h"
#include "release.h"
#ifdef _WIN32
#include <io.h>
#include <process.h>
#endif
#include "gguf.h"
#include "quant.h"
#include "server.h"
#include "backend.h"
#include "runtime.h"
#include "hardware.h"
#include "util.h"

static uint64_t parse_size(const char *s) {
    char *e;
    double v = strtod(s, &e);
    if (*e == 'G' || *e == 'g') v *= 1024.0 * 1024 * 1024;
    else if (*e == 'M' || *e == 'm') v *= 1024.0 * 1024;
    return (uint64_t)v;
}

static void usage(void) {
    fprintf(stderr,
            "⁂ asterism %s - local inference and assistant\n\n"
            "usage: asterism <command> [options]\n\n"
            "commands:\n"
            "  launch   start the desktop launcher and open the web UI\n"
            "  serve    web UI, assistant (projects, tools, Telegram, asters), OpenAI-compatible API, diagnostics\n"
            "  chat     the assistant in the terminal (asterism chat --help)\n"
            "  run      plain chat with the engine in the terminal, no tools\n"
            "  bench    speed benchmark with per-stage breakdown\n"
            "  models   list supported engines and models as JSON (optional --engine NAME)\n"
            "  download download the selected files from Hugging Face\n"
            "  backend  download and start vLLM or import into a running Ollama\n"
            "  convert  official safetensors checkpoint -> ⁂ asterism GGUF\n"
            "  dump     teacher-forced logits for validation\n"
            "  info     show GGUF metadata and tensors\n\n"
            "common options:\n"
            "      --engine NAME       asterism-inferenz, vllm or ollama\n"
            "  -m, --model ID          catalog ID, or a local custom Asterism GGUF path for the internal engine\n"
            "  -t, --threads N         compute threads (default: P+E cores)\n"
            "  -c, --ctx N             context length (default 32768)\n"
            "      --cache SIZE        expert cache budget, e.g. 40G (default: free RAM minus the reserve)\n"
            "      --ram-reserve GB    RAM left to the rest of the system when sizing the cache (default: max(10, 30%%))\n"
            "      --effort E          reasoning effort: none, low, medium, high (default high);\n"
            "                          for serve, the default of API requests that set none\n"
            "      --temp T            sampling temperature for run (default 1.0, the model's own)\n"
            "      --no-spec           disable MTP speculative decoding\n"
            "      --spec-k N          fix drafts per step (1-3, default automatic)\n"
            "      --exact-head        full exact LM head in RAM instead of screen + exact candidates (validation)\n"
            "      --lookahead N       decode: prefetch the experts the next layer's router predicts (1 on, 0 off)\n"
            "      --sqpoll CPU        io_uring submission thread on CPU (default: a low-power core; -1 off)\n"
            "      --cache-decay D     expert cache LRFU decay per token (default 0.01; 0 = LFU, 0.2 ~ LRU)\n"
            "      --hotlist F         expert warm-start scores: file, auto or off (default auto)\n"
            "      --prefix-cache N    prompt openings (system block, tools) kept for later requests (default 2, 0 off)\n"
            "      --state-dir DIR     keep prompt states on disk across restarts and conversations (default auto:\n"
            "                          per-user asterism cache; off disables)\n"
            "      --state-space GB    disk space for those states (default 16)\n"
            "      --no-read-ahead     do not read the reply back into the prompt state while idle\n"
            "      --route-trace FILE  record routing decisions for offline cache simulation\n"
            "serve options:\n"
            "      --setup             open settings without loading a model\n"
            "      --data DIR          where the assistant keeps projects and sessions (default ~/.local/share/asterism)\n"
            "      --model-url URL     use a model served elsewhere (OpenAI-compatible, http://.../v1) instead of\n"
            "                          loading the engine\n"
            "  -v                      verbose\n",
            ASTERISM_VERSION);
}

static const struct option common_opts[] = {
    {"model", required_argument, 0, 'm'}, {"threads", required_argument, 0, 't'}, {"ctx", required_argument, 0, 'c'},
    {"cache", required_argument, 0, 1001}, {"no-spec", no_argument, 0, 1002}, {"effort", required_argument, 0, 1003},
    {"route-trace", required_argument, 0, 1006}, {"host", required_argument, 0, 1007}, {"port", required_argument, 0, 1008},
    {"prompt", required_argument, 0, 'p'}, {"tokens", required_argument, 0, 'n'}, {"api-key", required_argument, 0, 1009},
    {"hotlist", required_argument, 0, 1010}, {"mlock", no_argument, 0, 1011}, {"temp", required_argument, 0, 1013},
    {"cache-decay", required_argument, 0, 1015}, {"sqpoll", required_argument, 0, 1018}, {"spec-k", required_argument, 0, 1021}, {"exact-head", no_argument, 0, 1022}, {"lookahead", required_argument, 0, 1023}, {"ram-reserve", required_argument, 0, 1024},
    {"prefix-cache", required_argument, 0, 1025}, {"data", required_argument, 0, 1031}, {"model-url", required_argument, 0, 1032},
    {"no-read-ahead", no_argument, 0, 1030}, {"state-dir", required_argument, 0, 1028}, {"state-space", required_argument, 0, 1029},
    {"engine", required_argument, 0, 1033}, {"setup", no_argument, 0, 1034},
    {0, 0, 0, 0}};

typedef struct {
    asterism_opts eo;
    const char *host, *prompt, *api_key, *effort, *data_dir, *model_url;
    const char *engine, *model;
    const jval *entry;
    char dir[4096], path[4200];
    bool setup;
    settings saved;
    int port, ntok;
    float temp;
} cli;

static void parse_common(int argc, char **argv, cli *c) {
    asterism_opts_default(&c->eo);
    c->host = "127.0.0.1";
    c->port = 8080;
    c->ntok = 128;
    c->temp = 1.0f;   // the model's generation_config.json: temperature 1.0, top_p 0.95, top_k 20
    int ch;
    optind = 1;
    while ((ch = getopt_long(argc, argv, "m:t:c:p:n:v", common_opts, NULL)) != -1) {
        switch (ch) {
        case 'm': c->model = c->eo.model_path = optarg; break;
        case 't': c->eo.threads = atoi(optarg); break;
        case 'c': c->eo.ctx = atoi(optarg); break;
        case 'p': c->prompt = optarg; break;
        case 'n': c->ntok = atoi(optarg); break;
        case 'v': c->eo.verbose++; asterism_log_level++; break;
        case 1001: c->eo.cache_bytes = parse_size(optarg); break;
        case 1002: c->eo.spec = false; break;
        case 1003: c->effort = optarg; break;
        case 1006: c->eo.route_trace = optarg; break;
        case 1007: c->host = optarg; break;
        case 1008: c->port = atoi(optarg); break;
        case 1009: c->api_key = optarg; break;
        case 1010: c->eo.hotlist = optarg; break;  // file, "auto" or "off"
        case 1011: c->eo.mlock = true; break;
        case 1013: c->temp = (float)atof(optarg); break;
        case 1015: c->eo.cache_decay = (float)atof(optarg); break;
        case 1018: c->eo.sqpoll_cpu = atoi(optarg); break;
        case 1021:
            if (optarg[0] < '1' || optarg[0] > '3' || optarg[1]) {
                fprintf(stderr, "--spec-k expects 1, 2 or 3\n");
                exit(1);
            }
            c->eo.spec_k = optarg[0] - '0';
            break;
        case 1022: c->eo.exact_head = true; break;
        case 1023: c->eo.lookahead = atoi(optarg); break;
        case 1024: c->eo.ram_reserve_gb = atof(optarg); break;
        case 1025: c->eo.prefix_cache = atoi(optarg); break;
        case 1030: c->eo.read_ahead = false; break;
        case 1028: c->eo.state_dir = optarg; break;  // directory, "auto" or "off"
        case 1029: c->eo.state_space_gb = atof(optarg); break;
        case 1031: c->data_dir = optarg; break;
        case 1032: {
            size_t n = strlen(optarg);
            while (n > 7 && optarg[n-1] == '/') optarg[--n] = 0;
            if (n <= 7) asterism_die("missing model URL host");
            c->model_url = optarg;
            break;
        }
        case 1033: c->engine = optarg; break;
        case 1034: c->setup = true; break;
        default: usage(); exit(1);
        }
    }
    if (optind < argc) asterism_die("unexpected argument: %s", argv[optind]);
    if (c->setup && (strcmp(argv[0], "serve") || c->model_url || c->engine || c->model))
        asterism_die("--setup is for serve without a model selection");
    if (c->engine && (!strcmp(argv[0], "info") || !strcmp(argv[0], "dump")))
        asterism_die("%s reads a local GGUF path", argv[0]);
    if (c->engine && !json_get(catalog(), c->engine)) asterism_die("unknown engine: %s", c->engine);
    if (c->model_url && (strncmp(c->model_url, "http://", 7) || strlen(c->model_url) >= 1024 ||
                        strpbrk(c->model_url, " \r\n\t"))) asterism_die("expected an http:// model URL");
    if (c->model_url && strcmp(argv[0], "serve") && strcmp(argv[0], "run"))
        asterism_die("--model-url is for serve and run");
}

typedef struct { tokenizer *tok; tok_stream ts; chat_parser cp; bool in_think; } run_ctx;

static bool run_cb(void *ud, int token) {
    run_ctx *r = ud;
    char buf[1024];
    size_t n = tok_stream_push(r->tok, &r->ts, token, buf, sizeof(buf));
    if (!n) return true;
    const char *dr, *dc;
    size_t nr, nc;
    chat_parser_feed(&r->cp, buf, n, &dr, &nr, &dc, &nc);
    if (nr) { if (!r->in_think) { fputs("\x1b[2m", stdout); r->in_think = true; } fwrite(dr, 1, nr, stdout); }
    if (nc) { if (r->in_think) { fputs("\x1b[0m\n", stdout); r->in_think = false; } fwrite(dc, 1, nc, stdout); }
    fflush(stdout);
    return true;
}

// A command line selection overrides the saved pair. An unqualified URL
// retains the generic OpenAI client used by earlier releases.
static void select_model(cli *c, const char *cmd) {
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
            c->model = catalog_find(INTERNAL_ENGINE, NULL)->key;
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

static void download(const cli *c) {
    char err[512];
    if (c->entry && !asterism_fetch_model(c->entry, c->dir, err, sizeof(err))) asterism_die("%s", err);
}

static int cmd_download(int argc, char **argv) {
    cli c = {0};
    parse_common(argc, argv, &c);
    hardware_options(c.eo.cache_bytes, c.eo.ram_reserve_gb);
    if (!strcmp(argv[0], "models")) {
        jw w;
        jw_init(&w);
        catalog_list(&w, c.engine);
        puts(w.buf);
        jw_free(&w);
        return 0;
    }
    select_model(&c, argv[0]);
    footprint cost;
    if (!hardware_fit(hardware_get(), c.engine, c.entry, &cost)) asterism_die("incompatible hardware or disk space");
    download(&c);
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

static void remote_text(void *ud, const char *r, size_t nr, const char *text, size_t n) {
    if (nr) fwrite(r, 1, nr, stdout);
    if (n) fwrite(text, 1, n, stdout);
    fflush(stdout);
}

static int remote_turn(const cli *c, jval *msgs) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "model", c->model);
    jw_kbool(&w, "stream", true);
    jw_knum(&w, "temperature", c->temp);
    jw_key(&w, "messages");
    jw_val(&w, msgs);
    jw_obj_end(&w);
    model_reply rep;
    model_cb cb = {.on_text = remote_text};
    int rc = model_chat(c->model_url, c->api_key, w.buf, &cb, &rep);
    jw_free(&w);
    puts("");
    if (rc) fprintf(stderr, "asterism: %s\n", rep.err);
    else {
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "role", "assistant");
        jw_kstr(&w, "content", rep.content);
        jw_obj_end(&w);
        char err[64];
        jval **tail = &msgs->child;
        while (*tail) tail = &(*tail)->next;
        *tail = json_parse(w.buf, w.len, err, sizeof(err));
        msgs->len++;
        jw_free(&w);
    }
    model_reply_free(&rep);
    return rc;
}

static asterism_engine *open_local(cli *c) {
    char err[512];
    if (c->entry && !os_exists(c->eo.model_path)) download(c);
    asterism_engine *e = engine_open(&c->eo, err, sizeof(err));
    if (!e) asterism_die("%s", err);
    return e;
}

static int cmd_run(int argc, char **argv, bool bench) {
    cli c = {0};
    parse_common(argc, argv, &c);
    bool remote = c.model_url != NULL;
    select_model(&c, argv[0]);
    hardware_options(c.eo.cache_bytes, c.eo.ram_reserve_gb);
    if (!remote && c.model_url) {
        runtime_configure(argc, argv, c.engine, c.model, NULL, NULL);
        c.model_url = runtime_cli();
        c.api_key = NULL;
    } else if (!remote && c.entry) {
        footprint cost;
        if (!hardware_fit(hardware_get(), c.engine, c.entry, &cost)) asterism_die("incompatible hardware or disk space");
    }
    asterism_engine *e = c.model_url ? NULL : open_local(&c);
    tokenizer *tok = e ? engine_tokenizer(e) : NULL;
    char err2[64];
    jval *msgs = json_parse("[]", 2, err2, sizeof(err2));
    char line[65536];
    int turn = 0;
    for (;;) {
        const char *user = NULL;
        if (c.prompt && turn == 0) user = c.prompt;
        else if (bench && turn > 0) break;
        else {
            printf("\n\x1b[1m> \x1b[0m");
            fflush(stdout);
            if (!fgets(line, sizeof(line), stdin)) break;
            line[strcspn(line, "\n")] = 0;
            if (!strcmp(line, "/quit") || !strcmp(line, "/exit")) break;
            if (!*line) continue;
            user = line;
        }
        if (!user) user = "Write a short poem about the sea.";
        // append user message
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "role", "user");
        jw_kstr(&w, "content", user);
        jw_obj_end(&w);
        jval *m = json_parse(w.buf, w.len, err2, sizeof(err2));
        jw_free(&w);
        jval **tail = &msgs->child;
        while (*tail) tail = &(*tail)->next;
        *tail = m;
        msgs->len++;
        if (!e) {
            if (remote_turn(&c, msgs)) { json_free(msgs); return 1; }
            turn++;
            continue;
        }
        char *prompt = chat_render(msgs, NULL, c.effort, true);
        size_t pl = strlen(prompt);
        int32_t *ids = asterism_malloc(sizeof(int32_t) * (pl + 16));
        int n = tok_encode(tok, prompt, pl, true, ids, (int)pl + 16);
        free(prompt);
        gen_opts go;
        memset(&go, 0, sizeof(go));
        sampler_default(&go.sp);
        go.sp.temperature = bench ? 0.0f : c.temp;
        go.sp.top_p = 0.95f;
        go.sp.top_k = 20;
        go.max_tokens = bench ? c.ntok : 32768;
        const int32_t stops[2] = {engine_eos(e), engine_eot(e)};
        go.stop_ids = stops;
        go.n_stop = 2;
        go.spec = c.eo.spec;
        run_ctx rc;
        memset(&rc, 0, sizeof(rc));
        rc.tok = tok;
        chat_parser_init(&rc.cp, chat_thinking_enabled(c.effort), NULL);
        gen_result res;
        engine_generate(e, ids, n, &go, run_cb, &rc, &res);
        free(ids);
        if (rc.in_think) fputs("\x1b[0m", stdout);
        printf("\n\x1b[2m[%d prompt (%d cached) @ %.1f tok/s, %d generated @ %.2f tok/s, ttft %.2fs",
               res.prompt_tokens, res.cached_tokens,
               res.t_prefill > 0 ? (res.prompt_tokens - res.cached_tokens) / res.t_prefill : 0, res.gen_tokens,
               res.t_decode > 0 ? res.gen_tokens / res.t_decode : 0, res.ttft);
        if (res.drafted) printf(", spec %d/%d accepted", res.accepted, res.drafted);
        printf("]\x1b[0m\n");
        // append assistant reply to history
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "role", "assistant");
        jw_key(&w, "content");
        jw_strn(&w, rc.cp.content ? rc.cp.content : "", rc.cp.content_len);
        jw_obj_end(&w);
        jval *a = json_parse(w.buf, w.len, err2, sizeof(err2));
        jw_free(&w);
        tail = &msgs->child;
        while (*tail) tail = &(*tail)->next;
        *tail = a;
        msgs->len++;
        chat_parser_free(&rc.cp);
        turn++;
    }
    if (bench) {
        jw w;
        jw_init(&w);
        engine_diag_json(e, &w);
        printf("%s\n", w.buf);
        jw_free(&w);
    }
    json_free(msgs);
    if (e) engine_close(e);
    return 0;
}

static int cmd_serve(int argc, char **argv) {
#ifdef _WIN32
    // The desktop launcher starts the server without a console.
    if (getenv("ASTERISM_INSTALL_ROOT") && _fileno(stderr) < 0)
        freopen("launcher.log", "a", stderr);
#endif
    cli c;
    memset(&c, 0, sizeof(c));
    parse_common(argc, argv, &c);
    bool remote = c.model_url != NULL;
    select_model(&c, "serve");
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

static int cmd_worker(int argc, char **argv) {
    cli c = {0};
    parse_common(argc - 5, argv + 5, &c);
    meter = argv[4];
    c.eo.weight_progress = report_weights;
    c.eo.cache_bytes = parse_size(argv[3]);
    c.engine = INTERNAL_ENGINE;
    c.model = c.eo.model_path = argv[2];
    c.model_url = NULL;
    c.setup = false;
    select_model(&c, "worker");
    asterism_engine *e = open_local(&c);
    int rc = server_run(e, "127.0.0.1", atoi(argv[1]), c.api_key, c.effort, NULL);
    engine_close(e);
    return rc;
}

static int qtype_arg(const char *s) {
    int t = asterism_qtype_from_name(s);
    if (t < 0) asterism_die("unknown storage type %s (use F16, F32, Q8G, Q4L, Q3L, Q2L)", s);
    return t;
}

static int cmd_convert(int argc, char **argv) {
    bool vision = false;
    convert_opts o;
    convert_opts_default(&o);
    static const struct option lo[] = {
        {"src", required_argument, 0, 's'}, {"out", required_argument, 0, 'o'}, {"experts", required_argument, 0, 1},
        {"dense", required_argument, 0, 2}, {"hc", required_argument, 0, 3}, {"shared", required_argument, 0, 4},
        {"router", required_argument, 0, 5}, {"ple", required_argument, 0, 6}, {"head", required_argument, 0, 7},
        {"embed", required_argument, 0, 12}, {"layers", required_argument, 0, 8}, {"rot8", no_argument, 0, 9}, {"no-rot8", no_argument, 0, 10},
        {"no-ngram", no_argument, 0, 11}, {"screen", required_argument, 0, 13}, {"imatrix", required_argument, 0, 14}, {"vision", no_argument, 0, 15}, {"threads", required_argument, 0, 't'}, {"verbose", no_argument, 0, 'v'}, {0, 0, 0, 0}};
    int ch;
    optind = 1;
    while ((ch = getopt_long(argc, argv, "s:o:t:v", lo, NULL)) != -1) {
        switch (ch) {
        case 's': o.src_dir = optarg; break;
        case 'o': o.out_path = optarg; break;
        case 't': o.threads = atoi(optarg); break;
        case 'v': asterism_log_level++; break;
        case 1: o.t_experts = qtype_arg(optarg); break;
        case 2: o.t_dense = qtype_arg(optarg); break;
        case 3: o.t_hc = qtype_arg(optarg); break;
        case 4: o.t_shared = qtype_arg(optarg); break;
        case 5: o.t_router = qtype_arg(optarg); break;
        case 6: o.t_ple = qtype_arg(optarg); break;
        case 7: o.t_head = qtype_arg(optarg); break;
        case 8: o.max_layers = atoi(optarg); break;
        case 9: o.rot8 = true; break;
        case 10: o.rot8 = false; break;
        case 11: o.no_ngram = true; break;
        case 12: o.t_embed = qtype_arg(optarg); break;
        case 13: o.t_head_screen = strcasecmp(optarg, "none") ? qtype_arg(optarg) : 0; break;
        case 14: o.imatrix = optarg; break;
        case 15: vision = true; break;
        default:
            fprintf(stderr, "usage: asterism convert --src DIR --out FILE [--experts T] [--dense T] [--hc T] [--shared T]\n"
                            "                   [--router T] [--ple T] [--head T] [--screen T|none] [--embed T] [--layers N]\n"
                            "                   [--no-rot8] [--no-ngram] [--imatrix FILE]\n"
                            "       asterism convert --src DIR --out FILE --vision   the vision encoder alone\n"
                            "types: F16 (exact for BF16 sources), F32, Q8G, Q4L, Q3L, Q2L\n");
            return 1;
        }
    }
    if (!o.src_dir || !o.out_path) { fprintf(stderr, "asterism convert: --src and --out are required\n"); return 1; }
    if (vision) return convert_vision(o.src_dir, o.out_path);
    return convert_run(&o);
}

static int cmd_dump(int argc, char **argv) {
    // asterism dump -m model --tokens 1,2,3 --out logits.f32 : raw float32 logits [n][vocab] for validation
    const char *toks = NULL, *out = NULL;
    int last = 0;
    bool stepwise = false, snaptest = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--stepwise")) stepwise = true;
        else if (!strcmp(argv[i], "--snaptest")) snaptest = true;
        else if (!strcmp(argv[i], "--tokens") && i + 1 < argc) toks = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "--last") && i + 1 < argc) last = atoi(argv[++i]);
    }
    char *tokbuf = NULL;
    if (toks && toks[0] == '@') { tokbuf = asterism_read_file(toks + 1, NULL); toks = tokbuf; }
    cli c;
    memset(&c, 0, sizeof(c));
    int na = 0;
    char *av[64];
    for (int i = 0; i < argc && na < 63; i++) {
        if ((!strcmp(argv[i], "--tokens") || !strcmp(argv[i], "--out") || !strcmp(argv[i], "--last")) && i + 1 < argc) { i++; continue; }
        if (!strcmp(argv[i], "--stepwise") || !strcmp(argv[i], "--snaptest")) continue;
        av[na++] = argv[i];
    }
    parse_common(na, av, &c);
    if (!toks || !out) { fprintf(stderr, "usage: asterism dump -m MODEL --tokens a,b,c --out FILE\n"); return 1; }
    static int32_t ids[65536];
    int n = 0;
    for (char *p = (char *)toks; *p && n < 65536;) { ids[n++] = (int32_t)strtol(p, &p, 10); if (*p == ',') p++; else if (*p) p++; }
    char err[512];
    asterism_engine *e = engine_open(&c.eo, err, sizeof(err));
    if (!e) { fprintf(stderr, "asterism: %s\n", err); return 1; }
    double t0 = asterism_now();
    float *lg = snaptest ? engine_eval_snapshots(e, ids, n, last) : engine_eval_logits_ex(e, ids, n, last, stepwise);
    fprintf(stderr, "asterism dump: %d tokens in %.2f s\n", n, asterism_now() - t0);
    int from = last > 0 && last < n ? n - last : 0;
    FILE *f = fopen(out, "wb");
    fwrite(lg, sizeof(float), (size_t)(n - from) * engine_vocab(), f);
    fclose(f);
    for (int t = from; t < n; t++) {
        int best = 0;
        const float *r = lg + (size_t)(t - from) * engine_vocab();
        for (int v = 1; v < engine_vocab(); v++) if (r[v] > r[best]) best = v;
        printf("%d%s", best, t + 1 < n ? "," : "\n");
    }
    free(lg);
    if (c.eo.verbose) {
        jw w;
        jw_init(&w);
        engine_diag_json(e, &w);
        fprintf(stderr, "%s\n", w.buf);
        jw_free(&w);
    }
    engine_close(e);
    return 0;
}

static int cmd_info(int argc, char **argv) {
    cli c;
    memset(&c, 0, sizeof(c));
    parse_common(argc, argv, &c);
    char err[256];
    gguf_file *g = gguf_open(c.eo.model_path, err, sizeof(err));
    if (!g) { fprintf(stderr, "asterism: %s\n", err); return 1; }
    printf("GGUF v%u, %llu tensors, %llu kv, alignment %llu, %.2f GiB\n", g->version, (unsigned long long)g->n_tensors,
           (unsigned long long)g->n_kv, (unsigned long long)g->alignment, g->size / 1073741824.0);
    for (uint64_t i = 0; i < g->n_kv; i++) {
        const gguf_kv *kv = &g->kv[i];
        if (kv->type == GGUF_T_STR) {
            size_t l = strlen(kv->s);
            printf("  %-32s %.*s%s\n", kv->key, (int)(l > 90 ? 90 : l), kv->s, l > 90 ? "..." : "");
        } else if (kv->type == GGUF_T_ARR) printf("  %-32s [array of %llu]\n", kv->key, (unsigned long long)kv->arr_n);
        else printf("  %-32s %lld\n", kv->key, (long long)gguf_get_int(g, kv->key, 0));
    }
    double tot[256] = {0};
    for (uint64_t i = 0; i < g->n_tensors; i++) tot[g->tensors[i].type & 255] += (double)g->tensors[i].nbytes;
    for (int t = 0; t < 256; t++) if (tot[t] > 0) printf("  type %-8s %8.2f GiB\n", asterism_qtype_name(t), tot[t] / 1073741824.0);
    gguf_close(g);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 1; }
    const char *cmd = argv[1];
    argc--;
    argv++;
    if (!strcmp(cmd, "__worker") && argc >= 6) return cmd_worker(argc, argv);
    if (!strcmp(cmd, "__backend") && (argc == 6 || argc == 7))
        return backend_helper(argv[1], argv[2], argv[3], argv[4], !strcmp(argv[5], "cuda"), argv[6]);
    if (!strcmp(cmd, "--version")) { puts(ASTERISM_VERSION); return 0; }
    if (!strcmp(cmd, "launch")) {
        char path[4200];
        snprintf(path, sizeof(path), "%s/asterism-launch" EXE_SUFFIX, asterism_model_root());
#ifdef _WIN32
        return _spawnl(_P_DETACH, path, "asterism-launch", NULL) == -1;
#else
        return run_program((char *[]){path, NULL});
#endif
    }
    if (!strcmp(cmd, "serve")) return cmd_serve(argc, argv);
    if (!strcmp(cmd, "chat")) return cli_main(argc, argv);
    if (!strcmp(cmd, "run")) return cmd_run(argc, argv, false);
    if (!strcmp(cmd, "bench")) return cmd_run(argc, argv, true);
    if (!strcmp(cmd, "download") || !strcmp(cmd, "models") || !strcmp(cmd, "backend")) return cmd_download(argc, argv);
    if (!strcmp(cmd, "convert")) return cmd_convert(argc, argv);
    if (!strcmp(cmd, "info")) return cmd_info(argc, argv);
    if (!strcmp(cmd, "dump")) return cmd_dump(argc, argv);
    usage();
    return 1;
}
