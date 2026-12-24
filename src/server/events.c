// Serialize Anthropic block, text, usage and error events.
#define _GNU_SOURCE
#include "internal.h"

void srv_a_event(gen_ctx *g, const char *type, jw *w) {   // w: the event's object, its "type" first
    if (!http_sse_event(g->c, type, w->buf)) g->client_gone = true;
    jw_free(w);
}

void srv_a_block_stop(gen_ctx *g) {
    if (g->block == B_NONE) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "content_block_stop");
    jw_kint(&w, "index", g->blocks - 1);
    jw_obj_end(&w);
    srv_a_event(g, "content_block_stop", &w);
    g->block = B_NONE;
}

// open block `kind` unless it is the one being streamed (a tool call: its id and name)
void srv_a_block(gen_ctx *g, int kind, const char *id, const char *name) {
    if (g->block == kind) return;
    srv_a_block_stop(g);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "content_block_start");
    jw_kint(&w, "index", g->blocks++);
    jw_key(&w, "content_block");
    jw_obj(&w);
    if (kind == B_THINKING) { jw_kstr(&w, "type", "thinking"); jw_kstr(&w, "thinking", ""); jw_kstr(&w, "signature", ""); }
    else if (kind == B_TEXT) { jw_kstr(&w, "type", "text"); jw_kstr(&w, "text", ""); }
    else {
        jw_kstr(&w, "type", "tool_use");
        jw_kstr(&w, "id", id);
        jw_kstr(&w, "name", name);
        jw_key(&w, "input");
        jw_raw(&w, "{}");
    }
    jw_obj_end(&w);
    jw_obj_end(&w);
    srv_a_event(g, "content_block_start", &w);
    g->block = kind;
}

void srv_a_delta(gen_ctx *g, const char *type, const char *key, const char *text, size_t n) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "content_block_delta");
    jw_kint(&w, "index", g->blocks - 1);
    jw_key(&w, "delta");
    jw_obj(&w);
    jw_kstr(&w, "type", type);
    jw_key(&w, key);
    jw_strn(&w, text, n);
    jw_obj_end(&w);
    jw_obj_end(&w);
    srv_a_event(g, "content_block_delta", &w);
}

const char *srv_stop_reason(const char *finish, bool by_string) {
    return by_string ? "stop_sequence" : !strcmp(finish, "tool_calls") ? "tool_use" : !strcmp(finish, "length") ? "max_tokens"
                                                                                                                  : "end_turn";
}

void srv_a_usage(jw *w, const gen_result *r) {
    jw_key(w, "usage");
    jw_obj(w);
    jw_kint(w, "input_tokens", r->prompt_tokens - r->cached_tokens);
    jw_kint(w, "cache_read_input_tokens", r->cached_tokens);
    jw_kint(w, "output_tokens", r->gen_tokens);
    jw_obj_end(w);
}

void srv_a_error(http_conn *c, int status, const char *msg) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "error");
    jw_key(&w, "error");
    jw_obj(&w);
    jw_kstr(&w, "type", status == 400 ? "invalid_request_error" : status == 401 ? "authentication_error" : "api_error");
    jw_kstr(&w, "message", msg);
    jw_obj_end(&w);
    jw_obj_end(&w);
    http_send_json(c, status, w.buf);
    jw_free(&w);
}
