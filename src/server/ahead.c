// Read a draft ahead of submission or count input tokens.
#define _GNU_SOURCE
#include "internal.h"

static bool ahead_cancelled(void *ud) { return !http_conn_alive(ud); }

// A message being typed: the conversation with it, as the request that sends it will start, read now so the reply
// starts at once. The body is a chat request; nothing is generated. The end of the message is left out (its last
// tokens change as more is typed). A busy engine skips it (409): the real request follows anyway. With "save": true
// the state read is also kept on disk, as an opening.
void srv_handle_read_ahead(http_req *r, http_conn *c) {
    char err[256];
    jval *req = json_parse(r->body, r->body_len, err, sizeof(err));
    if (!req) { srv_send_error(c, 400, err); return; }
    const jval *msgs = json_get(req, "messages");
    if (!msgs || msgs->type != JARR) { srv_send_error(c, 400, "messages must be an array"); json_free(req); return; }
    const char *effort = json_str(json_get(req, "reasoning_effort"), g_srv.effort);
    const bool save = json_bool(json_get(req, "save"), false);
    const bool agent = json_get(req, "asterism_thinking_tokens") != NULL;
    int n;
    int32_t *ids = srv_chat_tokens(msgs, json_get(req, "tools"), effort, false, &n, err, sizeof(err));
    json_free(req);
    if (!ids) { srv_send_error(c, 400, err); return; }
    const int all = n;
    tokenizer *tok = engine_tokenizer(g_srv.eng);
#ifdef ASTERISM_NANO
    const int im_start = tok_find(tok, "[INST]"), im_end = tok_find(tok, "[/INST]");
#else
    const int im_start = tok_find(tok, "<|im_start|>"), im_end = tok_find(tok, "<|im_end|>");
#endif
    int open = n - 1;
    while (open >= 0 && ids[open] != im_start) open--;
    int end = n;
    while (end > open && ids[end - 1] != im_end) end--;
    n = end - 1 - 2;   // without its <|im_end|> and the last two tokens
    gen_result res;
    memset(&res, 0, sizeof(res));
    if (open < 0 || n <= open + 3) {   // nothing of the message yet
        engine_images_done(g_srv.eng, ids, all);
        free(ids);
        http_send_json(c, 200, "{\"object\":\"read_ahead\",\"read\":0}");
        return;
    }
    if (pthread_mutex_trylock(&g_srv.mu) != 0) {
        engine_images_done(g_srv.eng, ids, all);
        free(ids);
        srv_send_error(c, 409, "the engine is busy");
        return;
    }
    gen_opts go;
    memset(&go, 0, sizeof(go));
    go.read_only = true;
    go.background = true;
    go.cancelled = ahead_cancelled;
    int32_t *continued = !save && agent ? chat_continue(&g_srv.prefix, ids, &n) : NULL;
    const int rc = engine_generate(g_srv.eng, continued ? continued : ids, n, &go, NULL, c, &res);
    free(continued);
    if (rc == 0 && save) engine_save_state(g_srv.eng);
    srv_publish_diag(true);
    pthread_mutex_unlock(&g_srv.mu);
    engine_images_done(g_srv.eng, ids, all);
    free(ids);
    if (rc != 0) { srv_send_error(c, 400, "the conversation does not fit the context"); return; }
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "object", "read_ahead");
    jw_kint(&w, "prompt_tokens", n);
    jw_kint(&w, "cached_tokens", res.cached_tokens);
    jw_kint(&w, "read", n - 1 > res.cached_tokens ? n - 1 - res.cached_tokens : 0);
    jw_knum(&w, "seconds", res.t_prefill);
    jw_obj_end(&w);
    http_send_json(c, 200, w.buf);
    jw_free(&w);
}

// Anthropic's token count: the request as the engine would read it
void srv_handle_count_tokens(http_req *r, http_conn *c) {
    char err[256];
    jval *a = json_parse(r->body, r->body_len, err, sizeof(err));
    if (!a) { srv_a_error(c, 400, err); return; }
    char *o = srv_messages_as_chat(a);
    json_free(a);
    jval *req = json_parse(o, strlen(o), err, sizeof(err));
    free(o);
    const jval *msgs = json_get(req, "messages");
    int n;
    int32_t *ids = srv_chat_tokens(msgs, json_get(req, "tools"), json_str(json_get(req, "reasoning_effort"), g_srv.effort), true, &n,
                               err, sizeof(err));
    json_free(req);
    if (!ids) { srv_a_error(c, 400, err); return; }
    engine_images_done(g_srv.eng, ids, n);
    free(ids);
    char out[64];
    snprintf(out, sizeof(out), "{\"input_tokens\":%d}", n);
    http_send_json(c, 200, out);
}
