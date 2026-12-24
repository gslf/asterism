// Capture the serialized payloads at the HTTP boundary without starting a model.
#include "server/internal.h"
#include <assert.h>

srv g_srv = {.model_id = "fixture"};
static jval *body;
static int events;
static bool done;

static void capture(const char *data) {
    json_free(body);
    body = json_parse(data, strlen(data), NULL, 0);
    assert(body && body->type == JOBJ);
}

bool http_send_json(http_conn *c, int status, const char *json) {
    assert(status == 200);
    capture(json);
    return true;
}

bool http_sse_begin(http_conn *c) {
    done = false;
    events = 0;
    return true;
}

bool http_sse_data(http_conn *c, const char *data) {
    assert(!done);
    if (!strcmp(data, "[DONE]")) done = true;
    else capture(data);
    events++;
    return true;
}

bool http_sse_event(http_conn *c, const char *event, const char *data) {
    const char *order[] = {"message_start", "message_delta", "message_stop"};
    assert(events < 3 && !strcmp(order[events], event));
    events++;
    capture(data);
    assert(!strcmp(json_str(json_get(body, "type"), ""), event));
    return true;
}

int main(void) {
    gen_ctx g = {.chat = true, .block = B_NONE, .id = "test"};
    g.cp.content = "hello";
    g.cp.content_len = 5;
    const gen_result result = {.prompt_tokens = 8, .cached_tokens = 3, .gen_tokens = 2};
    srv_send_reply(&g, &result, "stop", NULL);
    const jval *choice = json_at(json_get(body, "choices"), 0);
    assert(!strcmp(json_str(json_path(choice, "message.content"), ""), "hello"));
    assert(json_int(json_path(body, "usage.total_tokens"), 0) == 10);

    g.stream = g.include_usage = true;
    srv_begin_stream(&g, 8);
    choice = json_at(json_get(body, "choices"), 0);
    assert(!strcmp(json_str(json_path(choice, "delta.role"), ""), "assistant"));
    srv_send_reply(&g, &result, "length", NULL);
    assert(events == 3 && done);
    assert(json_int(json_path(body, "usage.prompt_tokens_details.cached_tokens"), 0) == 3);

    g.anthropic = true;
    srv_begin_stream(&g, 8);
    srv_send_reply(&g, &result, "length", NULL);
    assert(events == 3);

    g.stream = false;
    const char *calls = "[{\"id\":\"1\",\"function\":{\"name\":\"read\",\"arguments\":\"{\\\"line\\\":4}\"}}]";
    srv_send_reply(&g, &result, "tool_calls", calls);
    const jval *call = json_at(json_get(body, "content"), 1);
    assert(!strcmp(json_str(json_get(body, "stop_reason"), ""), "tool_use"));
    assert(json_int(json_path(call, "input.line"), 0) == 4);
    assert(json_int(json_path(body, "usage.input_tokens"), 0) == 5);
    json_free(body);
    return 0;
}
