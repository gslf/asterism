// Stream token and tool deltas, holding back partial stop sequences.
#define _GNU_SOURCE
#include "internal.h"

void srv_append(char **b, size_t *n, size_t *cap, const char *p, size_t k) {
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

void srv_sse_chunk(gen_ctx *g, const char *reasoning, size_t nr, const char *content, size_t nc, const char *tool_calls,
                      const char *finish) {
    if (g->anthropic) {
        if (nr) { srv_a_block(g, B_THINKING, NULL, NULL); srv_a_delta(g, "thinking_delta", "thinking", reasoning, nr); }
        if (nc) { srv_a_block(g, B_TEXT, NULL, NULL); srv_a_delta(g, "text_delta", "text", content, nc); }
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
void srv_stream_calls(gen_ctx *g, const char *calls) {
    char err[64];
    jval *arr = calls ? json_parse(calls, strlen(calls), err, sizeof(err)) : NULL;
    int i = 0;
    for (const jval *c = arr && arr->type == JARR ? arr->child : NULL; c && i < TOOL_STREAM_MAX; c = c->next, i++) {
        const char *args = json_str(json_path(c, "function.arguments"), "");
        const size_t n = strlen(args);
        if (g->call_sent[i] && n <= g->args_sent[i]) continue;
        if (g->anthropic) {
            srv_a_block(g, i, json_str(json_get(c, "id"), ""), json_str(json_path(c, "function.name"), ""));
            if (n > g->args_sent[i]) srv_a_delta(g, "input_json_delta", "partial_json", args + g->args_sent[i], n - g->args_sent[i]);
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
        srv_sse_chunk(g, NULL, 0, NULL, 0, w.buf, NULL);
        jw_free(&w);
        g->call_sent[i] = true;
        if (n > g->args_sent[i]) g->args_sent[i] = n;
    }
    json_free(arr);
}

void srv_content_delta(gen_ctx *g, bool final, const char **delta, size_t *n) {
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
void srv_on_prefill(void *ud, int done, int total) {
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

bool srv_on_token(void *ud, int token) {
    srv_publish_diag(false);
    gen_ctx *g = ud;
    g->ntok++;
    char buf[1024];
    size_t n = tok_stream_push(g->tok, &g->ts, token, buf, sizeof(buf));
    if (!n) return !g->client_gone;
    if (g->chat) {
        const char *dr, *dc;
        size_t nr, nc;
        chat_parser_feed(&g->cp, buf, n, &dr, &nr, &dc, &nc);
        srv_content_delta(g, false, &dc, &nc);
        if (g->stream && (nr || nc)) srv_sse_chunk(g, dr, nr, dc, nc, NULL, NULL);
        if (g->stream && g->cp.phase == CP_TOOL) {   // a call is being written: show it growing
            char *calls = chat_parser_calls_so_far(&g->cp);
            srv_stream_calls(g, calls);
            free(calls);
        }
    } else {
        srv_append(&g->text, &g->text_len, &g->text_cap, buf, n);
        const char *dc;
        size_t nc;
        srv_content_delta(g, false, &dc, &nc);
        if (g->stream && nc) srv_sse_chunk(g, NULL, 0, dc, nc, NULL, NULL);
    }
    if (g->stream && !http_conn_alive(g->c)) g->client_gone = true;
    return !g->client_gone && !g->stopped_by_string;
}
