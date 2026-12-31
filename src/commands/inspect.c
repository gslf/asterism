// Inspect, convert and evaluate model files.
#define _GNU_SOURCE
#include "internal.h"

static int qtype_arg(const char *s) {
    int t = asterism_qtype_from_name(s);
    if (t < 0) asterism_die("unknown storage type %s (use F16, F32, Q8G, Q4L, Q3L, Q2L)", s);
    return t;
}

int cmd_convert(int argc, char **argv) {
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

int cmd_dump(int argc, char **argv) {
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
    cmd_parse_common(na, av, &c);
    cmd_dispatch_worker(&c, argc, argv);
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

int cmd_info(int argc, char **argv) {
    cli c;
    memset(&c, 0, sizeof(c));
    cmd_parse_common(argc, argv, &c);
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
