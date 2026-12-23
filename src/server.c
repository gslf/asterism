// HTTP front-end: OpenAI-compatible API, web UI, diagnostics endpoints and the agent's API (src/agent).
#define _GNU_SOURCE
#include "server.h"
#include "release.h"
#include <unistd.h>

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "agent/hclient.h"
#include "agent/run.h"
#include "chat.h"
#include "diag.h"
#include "http.h"
#include "runtime.h"
#include "gpu_metrics.h"
#include "openai.h"
#include "explore.h"
#include "util.h"

// The web UI: a page, its style, the JavaScript bridge and the UI itself, C compiled to WebAssembly (web/ui).
static const char web_index[] = {
#embed "../web/index.html"
    , 0};
static const char web_css[] = {
#embed "../web/style.css"
    , 0};
static const char web_js[] = {
#embed "../web/app.js"
    , 0};
static const unsigned char web_wasm[] = {
#embed "app.wasm"
};

typedef struct {
    asterism_engine *eng;
    pthread_mutex_t mu;
    pthread_mutex_t diag_mu;
    chat_prefix prefix;   // protected by mu
    char *diag_json, *metrics;
    double diag_time;
    const char *api_key;
    const char *effort;     // default reasoning effort (asterism serve --effort)
    bool keeps_reasoning;   // the client sends the reasoning back: learned from its last request with an assistant message
    char model_id[256];
    volatile int stop;
} srv;

static srv g_srv;

void server_request_exit(bool restart) {
    g_srv.stop = restart ? RESTART_RELEASE : 1;
}

static void publish_diag(bool force) {
    if (!g_srv.eng) return;
    double now = asterism_now();
    if (!force && now - g_srv.diag_time < 0.5) return;
    jw w;
    jw_init(&w);
    engine_diag_json(g_srv.eng, &w);
    char *metrics = diag_prometheus();
    pthread_mutex_lock(&g_srv.diag_mu);
    free(g_srv.diag_json);
    free(g_srv.metrics);
    g_srv.diag_json = w.buf;
    g_srv.metrics = metrics;
    pthread_mutex_unlock(&g_srv.diag_mu);
    g_srv.diag_time = now;
}

static void send_error(http_conn *c, int status, const char *msg) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "error");
    jw_obj(&w);
    jw_kstr(&w, "message", msg);
    jw_kstr(&w, "type", status == 400 ? "invalid_request_error" : "server_error");
    jw_obj_end(&w);
    jw_obj_end(&w);
    http_send_json(c, status, w.buf);
    jw_free(&w);
}

static bool check_auth(http_req *r, http_conn *c) {
    if (!g_srv.api_key || !*g_srv.api_key) return true;
    char tmp[512];
    const char *h = http_header(r, "Authorization", tmp, sizeof(tmp));
    if (h && !strncasecmp(h, "Bearer ", 7) && !strcmp(h + 7, g_srv.api_key)) return true;
    h = http_header(r, "x-api-key", tmp, sizeof(tmp));   // Anthropic clients
    if (h && !strcmp(h, g_srv.api_key)) return true;
    send_error(c, 401, "invalid api key");
    return false;
}

/* ---------------- generation plumbing ---------------- */

#define TOOL_STREAM_MAX 32

typedef struct {
    http_conn *c;
    tokenizer *tok;
    tok_stream ts;
    chat_parser cp;
    bool stream, chat, include_usage;
    char id[48];
    long created;
    // non-streaming accumulation
    char *text; size_t text_len, text_cap;
    // stop strings
    const char *stops[8];
    int n_stops;
    bool stopped_by_string;
    bool client_gone;
    size_t emitted_content;   // bytes of content already sent (for stop-string holdback)
    int ntok;
    double t_start;           // when the request came, for the progress of the prompt's reading
    // tool calls already streamed: which were announced, and how much of each one's arguments was sent
    bool call_sent[TOOL_STREAM_MAX];
    size_t args_sent[TOOL_STREAM_MAX];
    // Anthropic Messages: the content block being streamed (B_NONE, thinking, text, or tool_use + its call) and its
    // index among the blocks
    bool anthropic;
    int block, blocks;
} gen_ctx;

enum { B_NONE = -3, B_THINKING = -2, B_TEXT = -1 };   // >= 0: the tool call of that index

static void append(char **b, size_t *n, size_t *cap, const char *p, size_t k);

/* ---------------- Anthropic Messages (/v1/messages) ---------------- */

// an Anthropic picture block as an OpenAI image part
static void a_image(jw *w, const jval *b) {
    const jval *src = json_get(b, "source");
    jw_obj(w);
    jw_kstr(w, "type", "image_url");
    jw_key(w, "image_url");
    jw_obj(w);
    jw_key(w, "url");
    if (!strcmp(json_str(json_get(src, "type"), ""), "base64")) {
        char *u = NULL;
        size_t n = 0, cap = 0;
        const char *mt = json_str(json_get(src, "media_type"), "image/png"), *d = json_str(json_get(src, "data"), "");
        append(&u, &n, &cap, "data:", 5);
        append(&u, &n, &cap, mt, strlen(mt));
        append(&u, &n, &cap, ";base64,", 8);
        append(&u, &n, &cap, d, strlen(d));
        jw_strn(w, u, n);
        free(u);
    } else jw_str(w, json_str(json_get(src, "url"), ""));
    jw_obj_end(w);
    jw_obj_end(w);
}

static bool has_image(const jval *blocks) {
    for (const jval *b = blocks && blocks->type == JARR ? blocks->child : NULL; b; b = b->next)
        if (!strcmp(json_str(json_get(b, "type"), ""), "image")) return true;
    return false;
}

// text and picture blocks as OpenAI content parts, in their order
static void a_parts(jw *w, const jval *blocks, const char *prefix) {
    jw_arr(w);
    if (prefix) { jw_obj(w); jw_kstr(w, "type", "text"); jw_kstr(w, "text", prefix); jw_obj_end(w); }
    for (const jval *b = blocks->child; b; b = b->next) {
        const char *type = json_str(json_get(b, "type"), "");
        if (!strcmp(type, "image")) a_image(w, b);
        else if (!strcmp(type, "text")) { jw_obj(w); jw_kstr(w, "type", "text"); jw_kstr(w, "text", json_str(json_get(b, "text"), "")); jw_obj_end(w); }
    }
    jw_arr_end(w);
}

// The request as an OpenAI chat request, the form the rest of the server reads. Thinking: disabled is effort "none",
// a budget picks low, medium or high.
static char *messages_as_chat(const jval *a) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    static const char *const same[] = {"model", "max_tokens", "temperature", "top_p", "top_k", "stream"};
    for (size_t i = 0; i < sizeof(same) / sizeof(same[0]); i++) {
        const jval *v = json_get(a, same[i]);
        if (v) { jw_key(&w, same[i]); jw_val(&w, v); }
    }
    const jval *stops = json_get(a, "stop_sequences");
    if (stops) { jw_key(&w, "stop"); jw_val(&w, stops); }
    const jval *th = json_get(a, "thinking");
    const char *tt = json_str(json_get(th, "type"), "");
    if (!strcmp(tt, "disabled")) jw_kstr(&w, "reasoning_effort", "none");
    else if (!strcmp(tt, "enabled")) {
        const double b = json_num(json_get(th, "budget_tokens"), 8192);
        jw_kstr(&w, "reasoning_effort", b < 4096 ? "low" : b < 16384 ? "medium" : "high");
    }
    const jval *tools = json_get(a, "tools");
    if (tools && tools->type == JARR && tools->len) {
        jw_key(&w, "tools");
        jw_arr(&w);
        for (const jval *t = tools->child; t; t = t->next) {
            const jval *schema = json_get(t, "input_schema");
            if (!schema) continue;   // a tool of Anthropic's own servers
            jw_obj(&w);
            jw_kstr(&w, "type", "function");
            jw_key(&w, "function");
            jw_obj(&w);
            jw_kstr(&w, "name", json_str(json_get(t, "name"), ""));
            jw_kstr(&w, "description", json_str(json_get(t, "description"), ""));
            jw_key(&w, "parameters");
            jw_val(&w, schema);
            jw_obj_end(&w);
            jw_obj_end(&w);
        }
        jw_arr_end(&w);
    }
    jw_key(&w, "messages");
    jw_arr(&w);
    const jval *sys = json_get(a, "system");
    if (sys && (sys->type == JSTR || sys->type == JARR)) {
        jw_obj(&w);
        jw_kstr(&w, "role", "system");
        jw_key(&w, "content");
        if (sys->type == JSTR) jw_str(&w, sys->str);
        else {
            char *t = NULL;
            size_t n = 0, cap = 0;
            for (const jval *b = sys->child; b; b = b->next) {
                const char *x = json_str(json_get(b, "text"), "");
                if (n) append(&t, &n, &cap, "\n\n", 2);
                append(&t, &n, &cap, x, strlen(x));
            }
            jw_strn(&w, t ? t : "", n);
            free(t);
        }
        jw_obj_end(&w);
    }
    const jval *msgs = json_get(a, "messages");
    for (const jval *m = msgs && msgs->type == JARR ? msgs->child : NULL; m; m = m->next) {
        const char *role = json_str(json_get(m, "role"), "user");
        const jval *content = json_get(m, "content");
        if (!content || content->type != JARR) {
            jw_obj(&w);
            jw_kstr(&w, "role", role);
            jw_kstr(&w, "content", json_str(content, ""));
            jw_obj_end(&w);
            continue;
        }
        char *text = NULL, *thinking = NULL;
        size_t tn = 0, tc = 0, hn = 0, hc = 0;
        const bool assistant = !strcmp(role, "assistant");
        int calls = 0;
        for (const jval *b = content->child; b; b = b->next) {
            const char *type = json_str(json_get(b, "type"), "");
            if (!strcmp(type, "text")) {
                const char *x = json_str(json_get(b, "text"), "");
                append(&text, &tn, &tc, x, strlen(x));
            } else if (!strcmp(type, "thinking")) {
                const char *x = json_str(json_get(b, "thinking"), "");
                append(&thinking, &hn, &hc, x, strlen(x));
            } else if (!strcmp(type, "tool_use")) calls++;
            else if (!strcmp(type, "tool_result")) {   // a tool message of its own, before the user's text
                const jval *rc = json_get(b, "content");
                const bool error = json_bool(json_get(b, "is_error"), false);
                jw_obj(&w);
                jw_kstr(&w, "role", "tool");
                jw_kstr(&w, "tool_call_id", json_str(json_get(b, "tool_use_id"), ""));
                jw_key(&w, "content");
                if (has_image(rc)) a_parts(&w, rc, error ? "error: " : NULL);
                else {
                    char *out = NULL;
                    size_t on = 0, oc = 0;
                    if (error) append(&out, &on, &oc, "error: ", 7);
                    if (rc && rc->type == JARR)
                        for (const jval *x = rc->child; x; x = x->next) {
                            const char *s2 = json_str(json_get(x, "text"), "");
                            if (x != rc->child) append(&out, &on, &oc, "\n", 1);
                            append(&out, &on, &oc, s2, strlen(s2));
                        }
                    else append(&out, &on, &oc, json_str(rc, ""), strlen(json_str(rc, "")));
                    jw_strn(&w, out ? out : "", on);
                    free(out);
                }
                jw_obj_end(&w);
            }
        }
        const bool pictures = has_image(content);
        if (tn || hn || calls || assistant || pictures) {
            jw_obj(&w);
            jw_kstr(&w, "role", role);
            jw_key(&w, "content");
            if (pictures) a_parts(&w, content, NULL);
            else jw_strn(&w, text ? text : "", tn);
            if (hn) { jw_key(&w, "reasoning_content"); jw_strn(&w, thinking, hn); }
            if (calls) {
                jw_key(&w, "tool_calls");
                jw_arr(&w);
                for (const jval *b = content->child; b; b = b->next) {
                    if (strcmp(json_str(json_get(b, "type"), ""), "tool_use")) continue;
                    jw_obj(&w);
                    jw_kstr(&w, "id", json_str(json_get(b, "id"), ""));
                    jw_kstr(&w, "type", "function");
                    jw_key(&w, "function");
                    jw_obj(&w);
                    jw_kstr(&w, "name", json_str(json_get(b, "name"), ""));
                    jw args;
                    jw_init(&args);
                    const jval *in = json_get(b, "input");
                    if (in) jw_val(&args, in);
                    else jw_raw(&args, "{}");
                    jw_kstr(&w, "arguments", args.buf);
                    jw_free(&args);
                    jw_obj_end(&w);
                    jw_obj_end(&w);
                }
                jw_arr_end(&w);
            }
            jw_obj_end(&w);
        }
        free(text);
        free(thinking);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    return w.buf;
}

static void a_event(gen_ctx *g, const char *type, jw *w) {   // w: the event's object, its "type" first
    if (!http_sse_event(g->c, type, w->buf)) g->client_gone = true;
    jw_free(w);
}

static void a_block_stop(gen_ctx *g) {
    if (g->block == B_NONE) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "content_block_stop");
    jw_kint(&w, "index", g->blocks - 1);
    jw_obj_end(&w);
    a_event(g, "content_block_stop", &w);
    g->block = B_NONE;
}

// open block `kind` unless it is the one being streamed (a tool call: its id and name)
static void a_block(gen_ctx *g, int kind, const char *id, const char *name) {
    if (g->block == kind) return;
    a_block_stop(g);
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
    a_event(g, "content_block_start", &w);
    g->block = kind;
}

static void a_delta(gen_ctx *g, const char *type, const char *key, const char *text, size_t n) {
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
    a_event(g, "content_block_delta", &w);
}

static const char *stop_reason(const char *finish, bool by_string) {
    return by_string ? "stop_sequence" : !strcmp(finish, "tool_calls") ? "tool_use" : !strcmp(finish, "length") ? "max_tokens"
                                                                                                                  : "end_turn";
}

static void a_usage(jw *w, const gen_result *r) {
    jw_key(w, "usage");
    jw_obj(w);
    jw_kint(w, "input_tokens", r->prompt_tokens - r->cached_tokens);
    jw_kint(w, "cache_read_input_tokens", r->cached_tokens);
    jw_kint(w, "output_tokens", r->gen_tokens);
    jw_obj_end(w);
}

static void a_error(http_conn *c, int status, const char *msg) {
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

static void append(char **b, size_t *n, size_t *cap, const char *p, size_t k) {
    if (*n + k + 1 > *cap) {
        size_t nc = *cap ? *cap * 2 : 1024;
        while (nc < *n + k + 1) nc *= 2;
        *b = realloc(*b, nc);
        *cap = nc;
    }
    memcpy(*b + *n, p, k);
    *n += k;
    (*b)[*n] = 0;
}

static void sse_chunk(gen_ctx *g, const char *reasoning, size_t nr, const char *content, size_t nc, const char *tool_calls,
                      const char *finish) {
    if (g->anthropic) {
        if (nr) { a_block(g, B_THINKING, NULL, NULL); a_delta(g, "thinking_delta", "thinking", reasoning, nr); }
        if (nc) { a_block(g, B_TEXT, NULL, NULL); a_delta(g, "text_delta", "text", content, nc); }
        return;
    }
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "id", g->id);
    jw_kstr(&w, "object", g->chat ? "chat.completion.chunk" : "text_completion");
    jw_kint(&w, "created", g->created);
    jw_kstr(&w, "model", g_srv.model_id);
    jw_key(&w, "choices");
    jw_arr(&w);
    jw_obj(&w);
    jw_kint(&w, "index", 0);
    if (g->chat) {
        jw_key(&w, "delta");
        jw_obj(&w);
        if (nr) { jw_key(&w, "reasoning_content"); jw_strn(&w, reasoning, nr); }
        if (nc) { jw_key(&w, "content"); jw_strn(&w, content, nc); }
        if (tool_calls) { jw_key(&w, "tool_calls"); jw_raw(&w, tool_calls); }
        jw_obj_end(&w);
    } else {
        jw_key(&w, "text");
        jw_strn(&w, content, nc);
    }
    jw_key(&w, "finish_reason");
    if (finish) jw_str(&w, finish); else jw_null(&w);
    jw_obj_end(&w);
    jw_arr_end(&w);
    jw_obj_end(&w);
    if (!http_sse_data(g->c, w.buf)) g->client_gone = true;
    jw_free(&w);
}

// Send what is new of the tool calls: a call's id and name when it starts, then its arguments as they grow, the way
// OpenAI streams them. `calls` is the array from chat_parser_calls_so_far, or the finished one; each time it holds
// what was sent before and more, so a client that joins the pieces gets the finished call.
static void stream_calls(gen_ctx *g, const char *calls) {
    char err[64];
    jval *arr = calls ? json_parse(calls, strlen(calls), err, sizeof(err)) : NULL;
    int i = 0;
    for (const jval *c = arr && arr->type == JARR ? arr->child : NULL; c && i < TOOL_STREAM_MAX; c = c->next, i++) {
        const char *args = json_str(json_path(c, "function.arguments"), "");
        const size_t n = strlen(args);
        if (g->call_sent[i] && n <= g->args_sent[i]) continue;
        if (g->anthropic) {
            a_block(g, i, json_str(json_get(c, "id"), ""), json_str(json_path(c, "function.name"), ""));
            if (n > g->args_sent[i]) a_delta(g, "input_json_delta", "partial_json", args + g->args_sent[i], n - g->args_sent[i]);
            g->call_sent[i] = true;
            g->args_sent[i] = n;
            continue;
        }
        jw w;
        jw_init(&w);
        jw_arr(&w);
        jw_obj(&w);
        jw_kint(&w, "index", i);
        if (!g->call_sent[i]) {
            jw_kstr(&w, "id", json_str(json_get(c, "id"), ""));
            jw_kstr(&w, "type", "function");
        }
        jw_key(&w, "function");
        jw_obj(&w);
        if (!g->call_sent[i]) jw_kstr(&w, "name", json_str(json_path(c, "function.name"), ""));
        jw_kstr(&w, "arguments", n > g->args_sent[i] ? args + g->args_sent[i] : "");
        jw_obj_end(&w);
        jw_obj_end(&w);
        jw_arr_end(&w);
        sse_chunk(g, NULL, 0, NULL, 0, w.buf, NULL);
        jw_free(&w);
        g->call_sent[i] = true;
        if (n > g->args_sent[i]) g->args_sent[i] = n;
    }
    json_free(arr);
}

static void content_delta(gen_ctx *g, bool final, const char **delta, size_t *n) {
    char *text = g->chat ? g->cp.content : g->text;
    size_t *len = g->chat ? &g->cp.content_len : &g->text_len;
    size_t end = *len;
    for (int i = 0; i < g->n_stops && text; i++) {
        const char *stop = g->stops[i];
        if (!*stop) continue;
        const char *hit = strstr(text + g->emitted_content, stop);
        if (hit && (size_t)(hit - text) < end) end = (size_t)(hit - text);
    }
    if (end < *len) {
        *len = end;
        text[end] = 0;
        g->stopped_by_string = true;
    } else if (!final) {
        for (int i = 0; i < g->n_stops; i++) {
            size_t k = strlen(g->stops[i]);
            if (!k) continue;
            k--;
            if (k > *len - g->emitted_content) k = *len - g->emitted_content;
            for (; k; k--) if (!memcmp(text + *len - k, g->stops[i], k)) {
                if (*len - k < end) end = *len - k;
                break;
            }
        }
    }
    *delta = text ? text + g->emitted_content : "";
    *n = end - g->emitted_content;
    g->emitted_content = end;
}

// A streamed chat request is told how far the reading of its prompt is: a chunk with no choices and
// "progress": {"done", "total" (tokens to read), "secs" (since the request came)}.
static void on_prefill(void *ud, int done, int total) {
    gen_ctx *g = ud;
    if (g->client_gone) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "id", g->id);
    jw_kstr(&w, "object", "chat.completion.chunk");
    jw_kint(&w, "created", g->created);
    jw_kstr(&w, "model", g_srv.model_id);
    jw_key(&w, "choices");
    jw_arr(&w);
    jw_arr_end(&w);
    jw_key(&w, "progress");
    jw_obj(&w);
    jw_kint(&w, "done", done);
    jw_kint(&w, "total", total);
    jw_key(&w, "secs");
    jw_num(&w, asterism_now() - g->t_start);
    jw_obj_end(&w);
    jw_obj_end(&w);
    if (!http_sse_data(g->c, w.buf)) g->client_gone = true;
    jw_free(&w);
}

static bool on_token(void *ud, int token) {
    publish_diag(false);
    gen_ctx *g = ud;
    g->ntok++;
    char buf[1024];
    size_t n = tok_stream_push(g->tok, &g->ts, token, buf, sizeof(buf));
    if (!n) return !g->client_gone;
    if (g->chat) {
        const char *dr, *dc;
        size_t nr, nc;
        chat_parser_feed(&g->cp, buf, n, &dr, &nr, &dc, &nc);
        content_delta(g, false, &dc, &nc);
        if (g->stream && (nr || nc)) sse_chunk(g, dr, nr, dc, nc, NULL, NULL);
        if (g->stream && g->cp.phase == CP_TOOL) {   // a call is being written: show it growing
            char *calls = chat_parser_calls_so_far(&g->cp);
            stream_calls(g, calls);
            free(calls);
        }
    } else {
        append(&g->text, &g->text_len, &g->text_cap, buf, n);
        const char *dc;
        size_t nc;
        content_delta(g, false, &dc, &nc);
        if (g->stream && nc) sse_chunk(g, NULL, 0, dc, nc, NULL, NULL);
    }
    if (g->stream && !http_conn_alive(g->c)) g->client_gone = true;
    return !g->client_gone && !g->stopped_by_string;
}

static void write_usage(jw *w, const gen_result *r) {
    jw_key(w, "usage");
    jw_obj(w);
    jw_kint(w, "prompt_tokens", r->prompt_tokens);
    jw_kint(w, "completion_tokens", r->gen_tokens);
    jw_kint(w, "total_tokens", r->prompt_tokens + r->gen_tokens);
    jw_key(w, "prompt_tokens_details");
    jw_obj(w);
    jw_kint(w, "cached_tokens", r->cached_tokens);
    jw_obj_end(w);
    jw_obj_end(w);
}

static void write_timings(jw *w, const gen_result *r) {
    jw_key(w, "timings");
    jw_obj(w);
    jw_kint(w, "prompt_n", r->prompt_tokens);
    jw_kint(w, "prompt_cached", r->cached_tokens);
    jw_knum(w, "prompt_ms", r->t_prefill * 1e3);
    int pn = r->prompt_tokens - r->cached_tokens;
    jw_knum(w, "prompt_per_second", r->t_prefill > 0 ? pn / r->t_prefill : 0);
    jw_kint(w, "predicted_n", r->gen_tokens);
    jw_knum(w, "predicted_ms", r->t_decode * 1e3);
    jw_knum(w, "predicted_per_second", r->t_decode > 0 ? r->gen_tokens / r->t_decode : 0);
    jw_knum(w, "ttft_ms", r->ttft * 1e3);
    jw_kint(w, "drafted", r->drafted);
    jw_kint(w, "accepted", r->accepted);
    jw_obj_end(w);
}

static void parse_sampling(const jval *req, gen_opts *go) {
    sampler_default(&go->sp);
    go->sp.temperature = (float)json_num(json_get(req, "temperature"), 1.0);
    go->sp.top_p = (float)json_num(json_get(req, "top_p"), 0.95);
    go->sp.top_k = (int)json_num(json_get(req, "top_k"), 20);  // defaults from the model's generation_config.json
    go->sp.min_p = (float)json_num(json_get(req, "min_p"), 0.0);
    go->sp.presence_penalty = (float)json_num(json_get(req, "presence_penalty"), 0);
    go->sp.frequency_penalty = (float)json_num(json_get(req, "frequency_penalty"), 0);
    go->sp.repeat_penalty = (float)json_num(json_get(req, "repeat_penalty"), 1.0);
    const jval *seed = json_get(req, "seed");
    go->sp.seed = seed ? (uint64_t)json_int(seed, 0) : (uint64_t)asterism_now_ns();
    // thinking at high effort can take tens of thousands of tokens before the answer
    int mt = (int)json_num(json_get(req, "max_completion_tokens"), json_num(json_get(req, "max_tokens"), 32768));
    go->max_tokens = mt > 0 ? mt : 32768;
    go->spec = json_bool(json_get(req, "speculative"), true);
}

/* ---------------- prompts with pictures ---------------- */

// the bytes of a picture part: a data: URL with base64 ({"image_url": {"url": ...}}, {"image_url": ...} or
// {"image": ...}); the engine fetches nothing from the network
static uint8_t *picture_bytes(const jval *part, size_t *n, char *err, size_t errlen) {
    const jval *u = json_get(part, "image_url");
    const char *url = u && u->type == JOBJ ? json_str(json_get(u, "url"), "") : u ? json_str(u, "") : json_str(json_get(part, "image"), "");
    const char *b64 = !strncmp(url, "data:", 5) ? strstr(url, ";base64,") : NULL;
    if (!b64) { snprintf(err, errlen, "pictures must come as data: URLs with base64 (the engine fetches nothing)"); return NULL; }
    uint8_t *d = asterism_unbase64(b64 + 8, n);
    if (!d) snprintf(err, errlen, "a picture's base64 is not valid");
    return d;
}

// A chat request as the engine reads it: the template's text as tokens, each picture's placeholder replaced by the
// picture's run of tokens. The pictures stay held until engine_images_done(ids). NULL with err: a bad request.
static int32_t *chat_tokens(const jval *msgs, const jval *tools, const char *effort, bool gen, int *n_out, char *err,
                            size_t errlen) {
    char *prompt = chat_render(msgs, tools, effort, gen);
    tokenizer *tok = engine_tokenizer(g_srv.eng);
    const size_t plen = strlen(prompt);
    int32_t *ids = asterism_malloc(sizeof(int32_t) * (plen + 16));
    int n = tok_encode(tok, prompt, plen, true, ids, (int)plen + 16);
    free(prompt);
    const int pad = tok_find(tok, "<|image_pad|>");
    int np = 0;
    for (int i = 0; i < n; i++) np += ids[i] == pad;
    *n_out = n;
    if (!np) return ids;
    // the picture parts, in the order the template writes them
    const jval *parts[256];
    int nparts = 0;
    for (const jval *m = msgs->child; m; m = m->next) {
        const jval *c = json_get(m, "content");
        for (const jval *p = c && c->type == JARR ? c->child : NULL; p; p = p->next)
            if (chat_is_image(p) && nparts < 256) parts[nparts++] = p;
    }
    if (nparts != np) {
        snprintf(err, errlen, nparts > 255 ? "too many pictures" : "the text holds picture placeholders of its own");
        free(ids);
        return NULL;
    }
    enum { RUN = 64 * 64 };
    int32_t *runs = asterism_malloc(sizeof(int32_t) * RUN * (size_t)np);
    int len[256], total = n - np;
    for (int k = 0; k < np; k++) {
        size_t bn;
        uint8_t *b = picture_bytes(parts[k], &bn, err, errlen);
        len[k] = b ? engine_image(g_srv.eng, b, bn, runs + (size_t)k * RUN, RUN, err, errlen) : -1;
        free(b);
        if (len[k] < 0) {
            for (int j = 0; j < k; j++) engine_images_done(g_srv.eng, runs + (size_t)j * RUN, len[j]);
            free(runs);
            free(ids);
            return NULL;
        }
        total += len[k];
    }
    int32_t *out = asterism_malloc(sizeof(int32_t) * (size_t)total);
    int o = 0, k = 0;
    for (int i = 0; i < n; i++) {
        if (ids[i] != pad) { out[o++] = ids[i]; continue; }
        memcpy(out + o, runs + (size_t)k * RUN, sizeof(int32_t) * (size_t)len[k]);
        o += len[k++];
    }
    free(runs);
    free(ids);
    *n_out = total;
    return out;
}

static int32_t *reply_ids(gen_ctx *g, const char *tool_calls, bool keeps_reasoning, int *n) {
    jw w;
    jw_init(&w);
    jw_arr(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "assistant");
    jw_key(&w, "content");
    jw_strn(&w, g->cp.content ? g->cp.content : "", g->cp.content_len);
    if (keeps_reasoning && g->cp.reasoning_len) { jw_key(&w, "reasoning_content"); jw_strn(&w, g->cp.reasoning, g->cp.reasoning_len); }
    if (tool_calls) { jw_key(&w, "tool_calls"); jw_raw(&w, tool_calls); }
    jw_obj_end(&w);
    jw_arr_end(&w);
    char perr[64];
    jval *one = json_parse(w.buf, strlen(w.buf), perr, sizeof(perr));
    jw_free(&w);
    char *text = one ? chat_render(one, NULL, "none", false) : NULL;
    json_free(one);
    if (!text || !*text) { free(text); return NULL; }
    size_t len = strlen(text);
    int32_t *ids = asterism_malloc((len + 16) * sizeof(*ids));
    *n = tok_encode(g->tok, text, len, true, ids, (int)len + 15);
    free(text);
    return ids;
}

static bool disconnected(void *ud) {
    gen_ctx *g = ud;
    return g->client_gone || !http_conn_alive(g->c);
}

static bool ahead_cancelled(void *ud) { return !http_conn_alive(ud); }

// A message being typed: the conversation with it, as the request that sends it will start, read now so the reply
// starts at once. The body is a chat request; nothing is generated. The end of the message is left out (its last
// tokens change as more is typed). A busy engine skips it (409): the real request follows anyway. With "save": true
// the state read is also kept on disk, as an opening.
static void handle_read_ahead(http_req *r, http_conn *c) {
    char err[256];
    jval *req = json_parse(r->body, r->body_len, err, sizeof(err));
    if (!req) { send_error(c, 400, err); return; }
    const jval *msgs = json_get(req, "messages");
    if (!msgs || msgs->type != JARR) { send_error(c, 400, "messages must be an array"); json_free(req); return; }
    const char *effort = json_str(json_get(req, "reasoning_effort"), g_srv.effort);
    const bool save = json_bool(json_get(req, "save"), false);
    const bool agent = json_get(req, "asterism_thinking_tokens") != NULL;
    int n;
    int32_t *ids = chat_tokens(msgs, json_get(req, "tools"), effort, false, &n, err, sizeof(err));
    json_free(req);
    if (!ids) { send_error(c, 400, err); return; }
    const int all = n;
    tokenizer *tok = engine_tokenizer(g_srv.eng);
    const int im_start = tok_find(tok, "<|im_start|>"), im_end = tok_find(tok, "<|im_end|>");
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
        send_error(c, 409, "the engine is busy");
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
    publish_diag(true);
    pthread_mutex_unlock(&g_srv.mu);
    engine_images_done(g_srv.eng, ids, all);
    free(ids);
    if (rc != 0) { send_error(c, 400, "the conversation does not fit the context"); return; }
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
static void handle_count_tokens(http_req *r, http_conn *c) {
    char err[256];
    jval *a = json_parse(r->body, r->body_len, err, sizeof(err));
    if (!a) { a_error(c, 400, err); return; }
    char *o = messages_as_chat(a);
    json_free(a);
    jval *req = json_parse(o, strlen(o), err, sizeof(err));
    free(o);
    const jval *msgs = json_get(req, "messages");
    int n;
    int32_t *ids = chat_tokens(msgs, json_get(req, "tools"), json_str(json_get(req, "reasoning_effort"), g_srv.effort), true, &n,
                               err, sizeof(err));
    json_free(req);
    if (!ids) { a_error(c, 400, err); return; }
    engine_images_done(g_srv.eng, ids, n);
    free(ids);
    char out[64];
    snprintf(out, sizeof(out), "{\"input_tokens\":%d}", n);
    http_send_json(c, 200, out);
}

static void handle_completion(http_req *r, http_conn *c, bool chat, bool anthropic) {
    char err[256];
    jval *req = json_parse(r->body, r->body_len, err, sizeof(err));
    if (!req) { if (anthropic) a_error(c, 400, err); else send_error(c, 400, err); return; }
    if (anthropic) {   // read as the chat request it is
        char *o = messages_as_chat(req);
        json_free(req);
        req = json_parse(o, strlen(o), err, sizeof(err));
        free(o);
    }
    tokenizer *tok = engine_tokenizer(g_srv.eng);
    int32_t *ids = NULL;
    int n = 0;
    const char *effort = NULL;
    const jval *tools = NULL;
    int sends_reasoning = -1;   // -1: no assistant message to tell
    if (chat) {
        const jval *msgs = json_get(req, "messages");
        if (!msgs || msgs->type != JARR) { send_error(c, 400, "messages must be an array"); json_free(req); return; }
        for (const jval *m = msgs->child; m; m = m->next) {
            if (strcmp(json_str(json_get(m, "role"), ""), "assistant")) continue;
            const jval *rcn = json_get(m, "reasoning_content");
            if (sends_reasoning < 1) sends_reasoning = rcn && rcn->type == JSTR && rcn->len;
        }
        effort = json_str(json_get(req, "reasoning_effort"), NULL);
        if (!effort) effort = json_str(json_path(req, "reasoning.effort"), NULL);
        if (!effort) effort = g_srv.effort;
        tools = json_get(req, "tools");
        ids = chat_tokens(msgs, tools, effort, true, &n, err, sizeof(err));
        if (!ids) { if (anthropic) a_error(c, 400, err); else send_error(c, 400, err); json_free(req); return; }
    } else {
        const jval *p = json_get(req, "prompt");
        if (p && p->type == JARR) p = json_at(p, 0);
        const char *prompt = json_str(p, "");
        const size_t plen = strlen(prompt);
        ids = asterism_malloc(sizeof(int32_t) * (plen + 16));
        n = tok_encode(tok, prompt, plen, true, ids, (int)plen + 16);
    }

    gen_opts go;
    memset(&go, 0, sizeof(go));
    parse_sampling(req, &go);
    // The built-in agent keeps complete assistant messages, including reasoning.
    const jval *budget = json_get(req, "asterism_thinking_tokens");
    const bool agent = chat && budget && budget->type == JNUM;
    if (agent && chat_thinking_enabled(effort)) {
        const double limit = json_num(budget, 0);
        go.thinking_end = tok_find(tok, "</think>");
        go.thinking_nl = tok_find(tok, "\n");
        if (go.thinking_end >= 0 && limit >= 1 && limit < go.max_tokens) go.thinking_limit = (int)limit;
    }
    const int32_t stop_ids[2] = {engine_eos(g_srv.eng), engine_eot(g_srv.eng)};
    go.stop_ids = stop_ids;
    go.n_stop = 2;

    gen_ctx g;
    memset(&g, 0, sizeof(g));
    g.c = c;
    g.tok = tok;
    g.chat = chat;
    g.anthropic = anthropic;
    g.block = B_NONE;
    g.stream = json_bool(json_get(req, "stream"), false);
    g.include_usage = json_bool(json_path(req, "stream_options.include_usage"), false);
    snprintf(g.id, sizeof(g.id), "%s%llx", anthropic ? "msg_" : chat ? "chatcmpl-" : "cmpl-", (unsigned long long)asterism_now_ns());
    g.created = (long)time(NULL);
    g.t_start = asterism_now();
    if (g.stream && chat && !anthropic) go.on_prefill = on_prefill;
    // In local agent requests the tool signatures are in the system text.
    // Keep the full schema for argument typing and tool/parameter name repair.
    if (agent && !tools) tools = json_get(req, "asterism_tool_schemas");
    chat_parser_init(&g.cp, chat && chat_thinking_enabled(effort), chat ? tools : NULL);
    const jval *stop = json_get(req, "stop");
    if (stop && stop->type == JSTR && stop->len) g.stops[g.n_stops++] = stop->str;
    else if (stop && stop->type == JARR)
        for (jval *s = stop->child; s && g.n_stops < 8; s = s->next)
            if (s->type == JSTR && s->len) g.stops[g.n_stops++] = s->str;

    if (g.stream) {
        http_sse_begin(c);
        if (anthropic) {
            jw w;
            jw_init(&w);
            jw_obj(&w);
            jw_kstr(&w, "type", "message_start");
            jw_key(&w, "message");
            jw_obj(&w);
            jw_kstr(&w, "id", g.id);
            jw_kstr(&w, "type", "message");
            jw_kstr(&w, "role", "assistant");
            jw_kstr(&w, "model", g_srv.model_id);
            jw_key(&w, "content");
            jw_arr(&w);
            jw_arr_end(&w);
            jw_key(&w, "stop_reason");
            jw_null(&w);
            jw_key(&w, "stop_sequence");
            jw_null(&w);
            jw_key(&w, "usage");
            jw_obj(&w);
            jw_kint(&w, "input_tokens", n);
            jw_kint(&w, "output_tokens", 0);
            jw_obj_end(&w);
            jw_obj_end(&w);
            jw_obj_end(&w);
            a_event(&g, "message_start", &w);
        } else if (chat) {  // role chunk
            jw w;
            jw_init(&w);
            jw_obj(&w);
            jw_kstr(&w, "id", g.id);
            jw_kstr(&w, "object", "chat.completion.chunk");
            jw_kint(&w, "created", g.created);
            jw_kstr(&w, "model", g_srv.model_id);
            jw_key(&w, "choices");
            jw_arr(&w);
            jw_obj(&w);
            jw_kint(&w, "index", 0);
            jw_key(&w, "delta");
            jw_obj(&w);
            jw_kstr(&w, "role", "assistant");
            jw_kstr(&w, "content", "");
            jw_obj_end(&w);
            jw_key(&w, "finish_reason");
            jw_null(&w);
            jw_obj_end(&w);
            jw_arr_end(&w);
            jw_obj_end(&w);
            http_sse_data(c, w.buf);
            jw_free(&w);
        }
    }

    gen_result res;
    memset(&res, 0, sizeof(res));
    pthread_mutex_lock(&g_srv.mu);
    if (!agent && sends_reasoning >= 0) g_srv.keeps_reasoning = sends_reasoning;
    const bool keeps_reasoning = agent || g_srv.keeps_reasoning;
    go.background = json_bool(json_get(req, "asterism_background"), false);
    if (g.stream) go.cancelled = disconnected;
    int actual = n;
    int32_t *continued = agent ? chat_continue(&g_srv.prefix, ids, &actual) : NULL;
    int rc = engine_generate(g_srv.eng, continued ? continued : ids, actual, &go, on_token, &g, &res);
    free(continued);
    publish_diag(true);

    char *tool_calls = NULL;
    const char *dr = "", *dc = "";
    size_t nr = 0, nc = 0;
    if (chat && !g.stopped_by_string) {
        tool_calls = chat_parser_finish(&g.cp, &dr, &nr, &dc, &nc);
    }
    content_delta(&g, true, &dc, &nc);
    if (g.stopped_by_string) { free(tool_calls); tool_calls = NULL; }
    // A call that ran into max_tokens stops in the middle of its arguments. It is not a call to run: the reply
    // ends as "length", like any other reply cut there.
    if (tool_calls && res.finish_reason && !strcmp(res.finish_reason, "length")) { free(tool_calls); tool_calls = NULL; }
    const char *finish = g.stopped_by_string ? "stop" : tool_calls ? "tool_calls" : res.finish_reason ? res.finish_reason : "stop";
    // Match the exact next serialization, but keep the tokens the model actually
    // generated (including noncanonical BPE splits, spacing and tool syntax).
    // Only the delimiter and the new message need a forward pass. Publish this
    // before DONE so even a very fast next tool cannot race the cache update.
    if (agent && !rc && !g.client_gone && !g.stopped_by_string && strcmp(finish, "length") &&
        (g.cp.content_len || tool_calls)) {
        int hn, cap, rn = 0;
        const int32_t *history = engine_history(g_srv.eng, &hn, &cap);
        int32_t *rid = reply_ids(&g, tool_calls, true, &rn);
        const int start = tok_find(tok, "<|im_start|>");
        int at = n - 1;
        while (at > 0 && ids[at] != start) at--;
        // The stop token is sampled but is not forwarded into the model.
        if (hn == actual + res.gen_tokens && rn >= 2 && rid[rn - 2] == stop_ids[0])
            chat_prefix_save(&g_srv.prefix, ids, at, rid, rn, history, hn, cap);
        free(rid);
    }
    pthread_mutex_unlock(&g_srv.mu);
    engine_images_done(g_srv.eng, ids, n);
    free(ids);
    if (rc != 0 && !g.client_gone) {
        if (g.stream && anthropic)
            http_sse_event(c, "error", "{\"type\":\"error\",\"error\":{\"type\":\"api_error\",\"message\":\"generation failed\"}}");
        else if (g.stream) http_sse_data(c, "{\"error\":{\"message\":\"generation failed\"}}");
        else if (anthropic) a_error(c, 500, "generation failed");
        else send_error(c, 500, "generation failed");
    } else if (anthropic) {
        const char *why = stop_reason(finish, g.stopped_by_string);
        if (g.stream) {
            if (nr || nc) sse_chunk(&g, dr, nr, dc, nc, NULL, NULL);
            stream_calls(&g, tool_calls);
            a_block_stop(&g);
            jw w;
            jw_init(&w);
            jw_obj(&w);
            jw_kstr(&w, "type", "message_delta");
            jw_key(&w, "delta");
            jw_obj(&w);
            jw_kstr(&w, "stop_reason", why);
            jw_key(&w, "stop_sequence");
            jw_null(&w);
            jw_obj_end(&w);
            a_usage(&w, &res);
            jw_obj_end(&w);
            a_event(&g, "message_delta", &w);
            http_sse_event(c, "message_stop", "{\"type\":\"message_stop\"}");
        } else {
            jw w;
            jw_init(&w);
            jw_obj(&w);
            jw_kstr(&w, "id", g.id);
            jw_kstr(&w, "type", "message");
            jw_kstr(&w, "role", "assistant");
            jw_kstr(&w, "model", g_srv.model_id);
            jw_key(&w, "content");
            jw_arr(&w);
            if (g.cp.reasoning_len) {
                jw_obj(&w);
                jw_kstr(&w, "type", "thinking");
                jw_key(&w, "thinking");
                jw_strn(&w, g.cp.reasoning, g.cp.reasoning_len);
                jw_kstr(&w, "signature", "");
                jw_obj_end(&w);
            }
            if (g.cp.content_len) {
                jw_obj(&w);
                jw_kstr(&w, "type", "text");
                jw_key(&w, "text");
                jw_strn(&w, g.cp.content, g.cp.content_len);
                jw_obj_end(&w);
            }
            jval *calls = tool_calls ? json_parse(tool_calls, strlen(tool_calls), err, sizeof(err)) : NULL;
            for (const jval *tc = calls ? calls->child : NULL; tc; tc = tc->next) {
                const char *args = json_str(json_path(tc, "function.arguments"), "{}");
                jval *in = json_parse(args, strlen(args), err, sizeof(err));
                jw_obj(&w);
                jw_kstr(&w, "type", "tool_use");
                jw_kstr(&w, "id", json_str(json_get(tc, "id"), ""));
                jw_kstr(&w, "name", json_str(json_path(tc, "function.name"), ""));
                jw_key(&w, "input");
                if (in && in->type == JOBJ) jw_val(&w, in);
                else jw_raw(&w, "{}");
                jw_obj_end(&w);
                json_free(in);
            }
            json_free(calls);
            jw_arr_end(&w);
            jw_kstr(&w, "stop_reason", why);
            jw_key(&w, "stop_sequence");
            jw_null(&w);
            a_usage(&w, &res);
            jw_obj_end(&w);
            http_send_json(c, 200, w.buf);
            jw_free(&w);
        }
    } else if (g.stream) {
        if (nr || nc) sse_chunk(&g, dr, nr, dc, nc, NULL, NULL);
        stream_calls(&g, tool_calls);   // the rest of the calls already shown, and any not shown yet
        // final chunk with finish reason, usage and timings
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "id", g.id);
        jw_kstr(&w, "object", chat ? "chat.completion.chunk" : "text_completion");
        jw_kint(&w, "created", g.created);
        jw_kstr(&w, "model", g_srv.model_id);
        jw_key(&w, "choices");
        jw_arr(&w);
        jw_obj(&w);
        jw_kint(&w, "index", 0);
        if (chat) { jw_key(&w, "delta"); jw_obj(&w); jw_obj_end(&w); }
        else jw_kstr(&w, "text", "");
        jw_kstr(&w, "finish_reason", finish);
        jw_obj_end(&w);
        jw_arr_end(&w);
        if (g.include_usage) write_usage(&w, &res);
        write_timings(&w, &res);
        jw_obj_end(&w);
        http_sse_data(c, w.buf);
        http_sse_data(c, "[DONE]");
        jw_free(&w);
    } else {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "id", g.id);
        jw_kstr(&w, "object", chat ? "chat.completion" : "text_completion");
        jw_kint(&w, "created", g.created);
        jw_kstr(&w, "model", g_srv.model_id);
        jw_key(&w, "choices");
        jw_arr(&w);
        jw_obj(&w);
        jw_kint(&w, "index", 0);
        if (chat) {
            jw_key(&w, "message");
            jw_obj(&w);
            jw_kstr(&w, "role", "assistant");
            jw_key(&w, "content");
            jw_strn(&w, g.cp.content ? g.cp.content : "", g.cp.content_len);
            if (g.cp.reasoning_len) { jw_key(&w, "reasoning_content"); jw_strn(&w, g.cp.reasoning, g.cp.reasoning_len); }
            if (tool_calls) { jw_key(&w, "tool_calls"); jw_raw(&w, tool_calls); }
            jw_obj_end(&w);
        } else {
            jw_key(&w, "text");
            jw_strn(&w, g.text ? g.text : "", g.text_len);
        }
        jw_kstr(&w, "finish_reason", finish);
        jw_obj_end(&w);
        jw_arr_end(&w);
        write_usage(&w, &res);
        write_timings(&w, &res);
        jw_obj_end(&w);
        http_send_json(c, 200, w.buf);
        jw_free(&w);
    }
    // While the client runs its tools or the user reads, read what comes back: this reply as an assistant message,
    // with its reasoning when the client sent some back last time (most clients do not). The first step of a
    // conversation has no assistant message to tell, so the habit is kept from the client's earlier requests.
    if (!agent && !go.background && chat && rc == 0 && !g.client_gone && !g.stopped_by_string && strcmp(finish, "length") &&
        (g.cp.content_len || tool_calls)) {
        int rn = 0;
        int32_t *rid = reply_ids(&g, tool_calls, keeps_reasoning, &rn);
        const int im_start = tok_find(tok, "<|im_start|>");
        if (rn > 0 && im_start >= 0) {
            rid[rn++] = im_start;
            pthread_mutex_lock(&g_srv.mu);
            engine_realign(g_srv.eng, res.seq, rid, rn);
            publish_diag(true);
            pthread_mutex_unlock(&g_srv.mu);
        }
        free(rid);
    }
    free(tool_calls);
    free(g.text);
    chat_parser_free(&g.cp);
    json_free(req);
}

// Preserve the upstream event stream, including tool call deltas and usage.
typedef struct {
    http_conn *client;
    hc_result *result;
    bool started, skip;
    sse_parser parser;
    activity *call;
} relay;

static bool observe_event(void *ud, const char *data) {
    if (!strcmp(data, "[DONE]")) return true;
    jval *event = json_parse(data, strlen(data), NULL, 0);
    activity_update(ud, event);
    json_free(event);
    return true;
}

static bool forward_chunk(void *ud, const char *data, size_t n) {
    relay *p = ud;
    if (p->result->status != 200) return false;
    if (!p->started) {
        p->started = true;
        if (!http_sse_begin(p->client)) return false;
    }
    // Observe usage without re-encoding the provider's stream.
    if (p->parser.len + n > (1u << 20)) p->skip = true;
    if (!p->skip) sse_feed(&p->parser, data, n, observe_event, p->call);
    return http_write_raw(p->client, data, n);
}

static void external_completion(http_req *r, http_conn *c, api_entry *entry) {
    char err[256], url[1100], headers[350] = "X-Asterism-Forwarded: 1\r\n";
    if (http_header(r, "X-Asterism-Forwarded", err, sizeof(err))) {
        send_error(c, 503, "model URL loops back to Asterism");
        return;
    }
    jval *req = json_parse(r->body, r->body_len, err, sizeof(err));
    if (!req || req->type != JOBJ) {
        json_free(req);
        send_error(c, 400, "expected a JSON object");
        return;
    }
    bool stream = json_bool(json_get(req, "stream"), false);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "model", run_model_id());
    settings st;
    settings_get(&st);
    sampling_fields(&w, &st, req, run_engine());
    for (const jval *field = req->child; field; field = field->next) {
        if (!strcmp(field->key, "model")) continue;
        jw_key(&w, field->key);
        jw_val(&w, field);
    }
    jw_obj_end(&w);
    json_free(req);
    snprintf(url, sizeof(url), "%s%s", run_model_url(), r->path + 3);
    if (*run_model_key()) snprintf(headers + strlen(headers), sizeof(headers) - strlen(headers),
                                  "Authorization: Bearer %s\r\n", run_model_key());
    hc_result res;
    activity call;
    activity_begin(&call, true);
    if (entry) entry->stream = stream;
    if (stream) {
        relay p = {.client = c, .result = &res, .call = &call};
        hc_request("POST", url, headers, w.buf, w.len, forward_chunk, &p, NULL, &res);
        sse_free(&p.parser);
        if (!p.started) send_error(c, res.status >= 400 ? res.status : 503,
                                   *res.err ? res.err : "model server did not return a stream");
    } else {
        char *data = hc_fetch("POST", url, headers, w.buf, &res);
        if (data && res.status == 200 && strlen(data) < (1u << 20)) observe_event(&call, data);
        if (data) http_send_json(c, res.status, data);
        else send_error(c, 503, res.err);
        free(data);
    }
    activity_end(&call);
    if (entry) { entry->input = call.input; entry->output = call.output; }
    jw_free(&w);
}

static void inference(http_req *r, http_conn *c, api_entry *entry) {
    const bool get = !strcmp(r->method, "GET"), post = !strcmp(r->method, "POST");
    const char *model = g_srv.eng ? g_srv.model_id : run_model_id();
    if (!strcmp(r->path, "/v1/inspect")) {
        // Only the child implements the private inspection endpoint.
        if (!g_srv.eng || !post) { send_error(c, 404, "not found"); return; }
        if (!check_auth(r, c)) return;
        char err[128];
        jval *req = json_parse(r->body, r->body_len, err, sizeof(err));
        jw result;
        jw_init(&result);
        pthread_mutex_lock(&g_srv.mu);
        const char *error = explore_local(g_srv.eng, req, &result);
        publish_diag(true);
        pthread_mutex_unlock(&g_srv.mu);
        if (error) send_error(c, 400, error);
        else http_send_json(c, 200, result.buf);
        jw_free(&result);
        json_free(req);
        return;
    }
    if (!g_srv.eng && !strcmp(run_engine(), INTERNAL_ENGINE)) {
        // Only expose inference routes on the private worker. Preserve query
        // strings for tracing, and SSE boundaries for both chat protocols.
        if (post && (!strcmp(r->path, "/v1/completions") || !strcmp(r->path, "/v1/chat/completions") ||
                     !strcmp(r->path, "/v1/messages"))) {
            if (check_auth(r, c)) external_completion(r, c, entry);
            return;
        }
        if (post && (!strcmp(r->path, "/v1/read_ahead") || !strcmp(r->path, "/v1/messages/count_tokens")) &&
            !check_auth(r, c)) return;
        char url[3300];
        const char *base = run_model_url();
        snprintf(url, sizeof(url), "%.*s%s%s%s", (int)strlen(base)-3, base, r->path, *r->query ? "?" : "", r->query);
        hc_result res;
        char auth[300] = "";
        if (*run_model_key()) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", run_model_key());
        char *data = hc_fetch(r->method, url, auth, post ? r->body : NULL, &res);
        if (!data) send_error(c, 503, res.err);
        else if (!strcmp(r->path, "/metrics")) http_send(c, res.status, "text/plain; version=0.0.4", data, strlen(data));
        else http_send_json(c, res.status, data);
        free(data);
        return;
    }
    if (get && !strcmp(r->path, "/v1/models") && *model) {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "object", "list");
        jw_key(&w, "data");
        jw_arr(&w);
        jw_obj(&w);
        jw_kstr(&w, "id", model);
        jw_kstr(&w, "object", "model");
        jw_kint(&w, "created", 1761177600);
        jw_kstr(&w, "owned_by", "asterism");
        jw_kbool(&w, "vision", g_srv.eng && engine_has_vision(g_srv.eng));   // reads image_url parts (PNG, JPEG)
        jw_obj_end(&w);
        jw_arr_end(&w);
        jw_obj_end(&w);
        http_send_json(c, 200, w.buf);
        jw_free(&w);
        return;
    }
    if (!g_srv.eng && (!strncmp(r->path, "/v1/", 4) || !strcmp(r->path, "/metrics") || !strcmp(r->path, "/tokenize"))) {
        if (post && (!strcmp(run_engine(), "vllm") || !strcmp(run_engine(), "ollama")) &&
            (!strcmp(r->path, "/v1/chat/completions") || !strcmp(r->path, "/v1/completions"))) {
            if (check_auth(r, c)) external_completion(r, c, entry);
        } else send_error(c, 503, "this endpoint needs the local engine");
        return;
    }
    if (get && !strcmp(r->path, "/v1/diag")) {
        pthread_mutex_lock(&g_srv.diag_mu);
        char *p = asterism_strdup(g_srv.diag_json);
        pthread_mutex_unlock(&g_srv.diag_mu);
        p = monitor_add_gpus(p, false);
        http_send_json(c, 200, p);
        free(p);
        return;
    }
    if (get && !strcmp(r->path, "/metrics")) {
        pthread_mutex_lock(&g_srv.diag_mu);
        char *p = asterism_strdup(g_srv.metrics);
        pthread_mutex_unlock(&g_srv.diag_mu);
        p = monitor_add_gpus(p, true);
        http_send(c, 200, "text/plain; version=0.0.4", p, strlen(p));
        free(p);
        return;
    }
    if (!strcmp(r->path, "/v1/diag/trace")) {
        if (post) {
            int n = 16;
            const char *q = strstr(r->query, "tokens=");
            if (q) n = atoi(q + 7);
            trace_arm(n);
            http_send_json(c, 200, "{\"armed\":true}");
        } else {
            size_t len = 0;
            char *t = trace_json(&len);
            if (!t) send_error(c, 404, "no trace captured yet: POST /v1/diag/trace?tokens=16 first");
            else { http_send(c, 200, "application/json", t, len); free(t); }
        }
        return;
    }
    if (post && !strcmp(r->path, "/v1/chat/completions")) { if (check_auth(r, c)) handle_completion(r, c, true, false); return; }
    if (post && !strcmp(r->path, "/v1/completions")) { if (check_auth(r, c)) handle_completion(r, c, false, false); return; }
    if (post && !strcmp(r->path, "/v1/messages")) { if (check_auth(r, c)) handle_completion(r, c, true, true); return; }
    if (post && !strcmp(r->path, "/v1/messages/count_tokens")) { if (check_auth(r, c)) handle_count_tokens(r, c); return; }
    if (post && !strcmp(r->path, "/v1/read_ahead")) { if (check_auth(r, c)) handle_read_ahead(r, c); return; }
    if (post && !strcmp(r->path, "/tokenize")) {
        char err[128];
        jval *req = json_parse(r->body, r->body_len, err, sizeof(err));
        const char *text = json_str(json_get(req, "content"), "");
        size_t tl = strlen(text);
        int32_t *ids = asterism_malloc(sizeof(int32_t) * (tl + 16));
        int n = tok_encode(engine_tokenizer(g_srv.eng), text, tl, true, ids, (int)tl + 16);
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_key(&w, "tokens");
        jw_arr(&w);
        for (int i = 0; i < n; i++) jw_int(&w, ids[i]);
        jw_arr_end(&w);
        jw_obj_end(&w);
        http_send_json(c, 200, w.buf);
        jw_free(&w);
        free(ids);
        json_free(req);
        return;
    }
    send_error(c, 404, "not found");
}

static void handle(http_req *r, http_conn *c, void *ud) {
    const bool get = !strcmp(r->method, "GET");
    const char *route = openai_path(r->path);
    if (ud && !route) { send_error(c, 404, "not found"); return; }
    if (!g_srv.eng && route) {
        api_entry entry;
        if (!openai_begin(&entry, r, (int)(intptr_t)ud, route)) {
            send_error(c, 404, "OpenAI API unavailable on this port");
            return;
        }
        if (runtime_enter()) {
            inference(r, c, &entry);
            runtime_leave();
        } else send_error(c, 503, "the inference engine is changing");
        openai_end(&entry, c);
        return;
    }
    if (!g_srv.eng && agent_http(r, c)) return;
    if (get && (!strcmp(r->path, "/") || !strcmp(r->path, "/index.html"))) {
        http_send(c, 200, "text/html; charset=utf-8", web_index, sizeof(web_index) - 1);
        return;
    }
    if (get && !strcmp(r->path, "/style.css")) { http_send(c, 200, "text/css; charset=utf-8", web_css, sizeof(web_css) - 1); return; }
    if (get && !strcmp(r->path, "/app.js")) { http_send(c, 200, "text/javascript; charset=utf-8", web_js, sizeof(web_js) - 1); return; }
    if (get && !strcmp(r->path, "/app.wasm")) { http_send(c, 200, "application/wasm", web_wasm, sizeof(web_wasm)); return; }
    if (get && !strcmp(r->path, "/health")) {
        char msg[160];
        snprintf(msg, sizeof(msg), "{\"status\":\"ok\",\"app\":\"asterism\",\"pid\":%lu,\"version\":\"%s\"}",
                 (unsigned long)getpid(), ASTERISM_VERSION);
        http_send_json(c, 200, msg);
        return;
    }
    if (get && !g_srv.eng && (!strcmp(r->path, "/v1/diag") || !strcmp(r->path, "/metrics"))) {
        bool prometheus = !strcmp(r->path, "/metrics");
        char *data = monitor_add_gpus(runtime_monitor(prometheus), prometheus);
        if (data) {
            if (prometheus) http_send(c, 200, "text/plain; version=0.0.4", data, strlen(data));
            else http_send_json(c, 200, data);
            free(data);
            return;
        }
    }
    if (!strncmp(r->path, "/v1/", 4) || !strcmp(r->path, "/metrics") || !strcmp(r->path, "/tokenize")) {
        if (g_srv.eng) inference(r, c, NULL);
        else if (runtime_enter()) {
            inference(r, c, NULL);
            runtime_leave();
        } else send_error(c, 503, "the inference engine is changing");
        return;
    }
    send_error(c, 404, "not found");
}

static void on_sigint(int s) { (void)s; g_srv.stop = 1; }

int server_run(asterism_engine *e, const char *host, int port, const char *api_key, const char *effort,
               const agent_opts *agent) {
    memset(&g_srv, 0, sizeof(g_srv));
    g_srv.eng = e;
    g_srv.api_key = api_key;
    g_srv.effort = effort;
    pthread_mutex_init(&g_srv.mu, NULL);
    pthread_mutex_init(&g_srv.diag_mu, NULL);
    publish_diag(true);
    snprintf(g_srv.model_id, sizeof(g_srv.model_id), "%s", agent ? agent->model_id : engine_model_name(e));
    signal(SIGINT, on_sigint);
    signal(SIGTERM, on_sigint);
    char err[512];
    if (agent && !agent_start(agent, err, sizeof(err))) { fprintf(stderr, "asterism: %s\n", err); return 1; }
    fprintf(stderr, "asterism: serving on http://%s:%d  (web UI, /api, /v1/chat/completions, /v1/diag, /metrics)\n", host, port);
    if (agent) {
        runtime_start();
        openai_start(port, host, api_key && *api_key, handle);
    }
    int rc = http_serve(host, port, handle, NULL, &g_srv.stop);
    if (agent) { openai_stop(); runtime_stop(); agent_stop(); }
    chat_prefix_free(&g_srv.prefix);
    return g_srv.stop == RESTART_RELEASE ? RESTART_RELEASE : rc;
}
