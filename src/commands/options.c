// Parse common model, generation and server options.
#define _GNU_SOURCE
#include "internal.h"

uint64_t cmd_parse_size(const char *s) {
    char *e;
    double v = strtod(s, &e);
    if (*e == 'G' || *e == 'g') v *= 1024.0 * 1024 * 1024;
    else if (*e == 'M' || *e == 'm') v *= 1024.0 * 1024;
    return (uint64_t)v;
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

void cmd_parse_common(int argc, char **argv, cli *c) {
    asterism_opts_default(&c->eo);
    c->host = "127.0.0.1";
    c->port = 8080;
    c->ntok = !strcmp(argv[0], "run") ? 32768 : 128;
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
        case 1001: c->eo.cache_bytes = cmd_parse_size(optarg); break;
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
        default: cmd_usage(); exit(1);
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
