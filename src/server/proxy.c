// Forward external completions and observe the stream for API metrics.
#define _GNU_SOURCE
#include "internal.h"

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

void srv_external_completion(http_req *r, http_conn *c, api_entry *entry) {
    char err[256], url[1100], headers[350] = "X-Asterism-Forwarded: 1\r\n";
    if (http_header(r, "X-Asterism-Forwarded", err, sizeof(err))) {
        srv_send_error(c, 503, "model URL loops back to Asterism");
        return;
    }
    jval *req = json_parse(r->body, r->body_len, err, sizeof(err));
    if (!req || req->type != JOBJ) {
        json_free(req);
        srv_send_error(c, 400, "expected a JSON object");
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
        if (!p.started) srv_send_error(c, res.status >= 400 ? res.status : 503,
                                   *res.err ? res.err : "model server did not return a stream");
    } else {
        char *data = hc_fetch("POST", url, headers, w.buf, &res);
        if (data && res.status == 200 && strlen(data) < (1u << 20)) observe_event(&call, data);
        if (data) http_send_json(c, res.status, data);
        else srv_send_error(c, 503, res.err);
        free(data);
    }
    activity_end(&call);
    if (entry) { entry->input = call.input; entry->output = call.output; }
    jw_free(&w);
}
