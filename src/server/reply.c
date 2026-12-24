// Serialize the initial streaming event and final reply for each API.
#define _GNU_SOURCE
#include "internal.h"

void srv_begin_stream(gen_ctx *g, int n) {
    http_sse_begin(g->c);
    if (g->anthropic) {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "type", "message_start");
        jw_key(&w, "message");
        jw_obj(&w);
        jw_kstr(&w, "id", g->id);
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
        srv_a_event(g, "message_start", &w);
    } else if (g->chat) {  // role chunk
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "id", g->id);
        jw_kstr(&w, "object", "chat.completion.chunk");
        jw_kint(&w, "created", g->created);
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
        http_sse_data(g->c, w.buf);
        jw_free(&w);
    }
}

static void anthropic_reply(gen_ctx *g, const gen_result *res, const char *finish, const char *tool_calls) {
    const char *why = srv_stop_reason(finish, g->stopped_by_string);
    if (g->stream) {
        srv_a_block_stop(g);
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
        srv_a_usage(&w, res);
        jw_obj_end(&w);
        srv_a_event(g, "message_delta", &w);
        http_sse_event(g->c, "message_stop", "{\"type\":\"message_stop\"}");
    } else {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "id", g->id);
        jw_kstr(&w, "type", "message");
        jw_kstr(&w, "role", "assistant");
        jw_kstr(&w, "model", g_srv.model_id);
        jw_key(&w, "content");
        jw_arr(&w);
        if (g->cp.reasoning_len) {
            jw_obj(&w);
            jw_kstr(&w, "type", "thinking");
            jw_key(&w, "thinking");
            jw_strn(&w, g->cp.reasoning, g->cp.reasoning_len);
            jw_kstr(&w, "signature", "");
            jw_obj_end(&w);
        }
        if (g->cp.content_len) {
            jw_obj(&w);
            jw_kstr(&w, "type", "text");
            jw_key(&w, "text");
            jw_strn(&w, g->cp.content, g->cp.content_len);
            jw_obj_end(&w);
        }
        char err[256];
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
        srv_a_usage(&w, res);
        jw_obj_end(&w);
        http_send_json(g->c, 200, w.buf);
        jw_free(&w);
    }
}

void srv_send_reply(gen_ctx *g, const gen_result *res, const char *finish, const char *tool_calls) {
    if (g->anthropic) {
        anthropic_reply(g, res, finish, tool_calls);
        return;
    }
    if (g->stream) {
        // final chunk with finish reason, usage and timings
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
        if (g->chat) { jw_key(&w, "delta"); jw_obj(&w); jw_obj_end(&w); }
        else jw_kstr(&w, "text", "");
        jw_kstr(&w, "finish_reason", finish);
        jw_obj_end(&w);
        jw_arr_end(&w);
        if (g->include_usage) srv_write_usage(&w, res);
        srv_write_timings(&w, res);
        jw_obj_end(&w);
        http_sse_data(g->c, w.buf);
        http_sse_data(g->c, "[DONE]");
        jw_free(&w);
    } else {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "id", g->id);
        jw_kstr(&w, "object", g->chat ? "chat.completion" : "text_completion");
        jw_kint(&w, "created", g->created);
        jw_kstr(&w, "model", g_srv.model_id);
        jw_key(&w, "choices");
        jw_arr(&w);
        jw_obj(&w);
        jw_kint(&w, "index", 0);
        if (g->chat) {
            jw_key(&w, "message");
            jw_obj(&w);
            jw_kstr(&w, "role", "assistant");
            jw_key(&w, "content");
            jw_strn(&w, g->cp.content ? g->cp.content : "", g->cp.content_len);
            if (g->cp.reasoning_len) { jw_key(&w, "reasoning_content"); jw_strn(&w, g->cp.reasoning, g->cp.reasoning_len); }
            if (tool_calls) { jw_key(&w, "tool_calls"); jw_raw(&w, tool_calls); }
            jw_obj_end(&w);
        } else {
            jw_key(&w, "text");
            jw_strn(&w, g->text ? g->text : "", g->text_len);
        }
        jw_kstr(&w, "finish_reason", finish);
        jw_obj_end(&w);
        jw_arr_end(&w);
        srv_write_usage(&w, res);
        srv_write_timings(&w, res);
        jw_obj_end(&w);
        http_send_json(g->c, 200, w.buf);
        jw_free(&w);
    }
}
