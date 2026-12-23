// Streamed chat completion: SSE chunks are parsed as they come and handed to the callbacks.
#define _GNU_SOURCE
#include "model.h"
#include "activity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../json.h"
#include "hclient.h"

#define MAX_CALLS 16

typedef struct { char *p; size_t n, cap; } buf;

static void put(buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        while (b->n + n + 1 > b->cap) b->cap = b->cap ? b->cap * 2 : 1024;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

typedef struct {
    const model_cb *cb;
    model_reply *out;
    buf content, reasoning, raw;   // raw: the body, for an error answer that is not SSE
    buf call_id[MAX_CALLS], call_name[MAX_CALLS], call_args[MAX_CALLS];
    int ncalls;
    bool overflow, done;
    sse_parser sse;
} stream;

static bool on_event(void *ud, const char *data) {
    stream *s = ud;
    // The local server may spend minutes realigning its cache before closing the socket.
    // Once the stream ends, tools can run concurrently with that work.
    if (!strcmp(data, "[DONE]")) { s->done = true; return false; }
    char err[64];
    jval *j = json_parse(data, strlen(data), err, sizeof(err));
    if (!j) return true;
    activity_update(s->cb->activity, j);
    const jval *e = json_get(j, "error");
    if (e) snprintf(s->out->err, sizeof(s->out->err), "model error: %s", json_str(json_get(e, "message"), json_str(e, "?")));
    const jval *t = json_get(j, "timings");
    if (t) {
        s->out->prompt_tokens = (int)json_num(json_get(t, "prompt_n"), 0);
        s->out->cached_tokens = (int)json_num(json_get(t, "prompt_cached"), 0);
        s->out->gen_tokens = (int)json_num(json_get(t, "predicted_n"), 0);
        s->out->gen_tps = json_num(json_get(t, "predicted_per_second"), 0);
        s->out->ttft = json_num(json_get(t, "ttft_ms"), 0) / 1000.0;
    }
    const jval *u = json_get(j, "usage");
    if (u && !t) {
        s->out->prompt_tokens = (int)json_num(json_get(u, "prompt_tokens"), 0);
        s->out->gen_tokens = (int)json_num(json_get(u, "completion_tokens"), 0);
    }
    const jval *pg = json_get(j, "progress");
    if (pg && s->cb->on_progress)
        s->cb->on_progress(s->cb->ud, (int)json_num(json_get(pg, "done"), 0), (int)json_num(json_get(pg, "total"), 0),
                           json_num(json_get(pg, "secs"), 0));
    const jval *ch = json_at(json_get(j, "choices"), 0);
    const jval *d = json_get(ch, "delta");
    const char *r = json_str(json_get(d, "reasoning_content"), NULL);
    if (!r) r = json_str(json_get(d, "reasoning"), NULL);
    const char *c = json_str(json_get(d, "content"), NULL);
    if (r && *r) put(&s->reasoning, r, strlen(r));
    if (c && *c) put(&s->content, c, strlen(c));
    if (((r && *r) || (c && *c)) && s->cb->on_text)
        s->cb->on_text(s->cb->ud, r ? r : "", r ? strlen(r) : 0, c ? c : "", c ? strlen(c) : 0);
    for (const jval *tc = json_get(d, "tool_calls") ? json_get(d, "tool_calls")->child : NULL; tc; tc = tc->next) {
        int i = (int)json_num(json_get(tc, "index"), 0);
        if (i < 0 || i >= MAX_CALLS) { s->overflow = true; continue; }
        if (i >= s->ncalls) s->ncalls = i + 1;
        const char *id = json_str(json_get(tc, "id"), ""), *name = json_str(json_path(tc, "function.name"), "");
        const char *args = json_str(json_path(tc, "function.arguments"), "");
        if (!s->call_id[i].n) put(&s->call_id[i], id, strlen(id));   // sent once, with the call's first piece
        if (!s->call_name[i].n) put(&s->call_name[i], name, strlen(name));
        put(&s->call_args[i], args, strlen(args));
        if (s->cb->on_call) s->cb->on_call(s->cb->ud, i, id, name, args);
    }
    const char *fin = json_str(json_get(ch, "finish_reason"), NULL);
    if (fin) snprintf(s->out->finish, sizeof(s->out->finish), "%s", fin);
    json_free(j);
    return true;
}

static bool on_body(void *ud, const char *data, size_t n) {
    stream *s = ud;
    if (s->raw.n < 4096) put(&s->raw, data, n);
    return sse_feed(&s->sse, data, n, on_event, s) && !(s->cb->cancel && *s->cb->cancel);
}

int model_chat(const char *base_url, const char *api_key, const char *request, const model_cb *cb, model_reply *out) {
    memset(out, 0, sizeof(*out));
    stream s;
    memset(&s, 0, sizeof(s));
    s.cb = cb;
    s.out = out;
    char url[1100], auth[300] = "";
    snprintf(url, sizeof(url), "%s/chat/completions", base_url);
    if (api_key && *api_key) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", api_key);
    hc_result res;
    int rc = hc_request("POST", url, auth, request, strlen(request), on_body, &s, cb->cancel, &res);
    if (!s.done) sse_feed(&s.sse, "\n\n", 2, on_event, &s);   // a last event without its blank line
    if (cb->cancel && *cb->cancel) snprintf(out->err, sizeof(out->err), "stopped by the user");
    else if (rc != 0) snprintf(out->err, sizeof(out->err), "the model at %s is not reachable: %s", base_url, res.err);
    else if (res.status != 200 && !out->err[0]) {
        char err[64];
        jval *j = json_parse(s.raw.p ? s.raw.p : "", s.raw.n, err, sizeof(err));
        snprintf(out->err, sizeof(out->err), "the model answered %d: %.200s", res.status,
                 json_str(json_path(j, "error.message"), s.raw.p ? s.raw.p : ""));
        json_free(j);
    }
    // A disconnected stream can contain valid-looking prefixes of calls. Never execute them.
    if (!out->err[0] && !out->finish[0]) snprintf(out->err, sizeof(out->err), "incomplete model stream");
    if (s.overflow) snprintf(out->err, sizeof(out->err), "too many tool calls in a single reply");
    out->content = s.content.p ? s.content.p : strdup("");
    out->reasoning = s.reasoning.p ? s.reasoning.p : strdup("");
    if (s.ncalls && !out->err[0]) {
        jw w;
        jw_init(&w);
        jw_arr(&w);
        for (int i = 0; i < s.ncalls; i++) {
            if (!s.call_name[i].n) continue;
            jw_obj(&w);
            char id[40];
            if (!s.call_id[i].n) snprintf(id, sizeof(id), "call_%d", i);
            jw_kstr(&w, "id", s.call_id[i].n ? s.call_id[i].p : id);
            jw_kstr(&w, "type", "function");
            jw_key(&w, "function");
            jw_obj(&w);
            jw_kstr(&w, "name", s.call_name[i].p);
            jw_kstr(&w, "arguments", s.call_args[i].n ? s.call_args[i].p : "{}");
            jw_obj_end(&w);
            jw_obj_end(&w);
        }
        jw_arr_end(&w);
        out->tool_calls = w.buf;
    }
    for (int i = 0; i < MAX_CALLS; i++) { free(s.call_id[i].p); free(s.call_name[i].p); free(s.call_args[i].p); }
    free(s.raw.p);
    sse_free(&s.sse);
    return out->err[0] ? -1 : 0;
}

void model_reply_free(model_reply *r) {
    free(r->content);
    free(r->reasoning);
    free(r->tool_calls);
    memset(r, 0, sizeof(*r));
}
