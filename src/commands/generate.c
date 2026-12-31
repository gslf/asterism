// Run text generation and benchmarks from the terminal.
#define _GNU_SOURCE
#include "internal.h"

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

asterism_engine *cmd_open_local(cli *c) {
    char err[512];
    if (c->entry && !os_exists(c->eo.model_path)) cmd_fetch_model(c);
    asterism_engine *e = engine_open(&c->eo, err, sizeof(err));
    if (!e) asterism_die("%s", err);
    return e;
}

int cmd_run(int argc, char **argv, bool bench) {
    cli c = {0};
    cmd_parse_common(argc, argv, &c);
    bool remote = c.model_url != NULL;
    cmd_select_model(&c, argv[0]);
    cmd_dispatch_worker(&c, argc, argv);
    hardware_options(c.eo.cache_bytes, c.eo.ram_reserve_gb);
    if (!remote && c.model_url) {
        runtime_configure(argc, argv, c.engine, c.model, NULL, NULL);
        c.model_url = runtime_cli();
        c.api_key = NULL;
    } else if (!remote && c.entry) {
        footprint cost;
        if (!hardware_fit(hardware_get(), c.engine, c.entry, &cost)) asterism_die("incompatible hardware or disk space");
    }
    asterism_engine *e = c.model_url ? NULL : cmd_open_local(&c);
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
        go.max_tokens = c.ntok;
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
