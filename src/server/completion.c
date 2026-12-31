// Run local completion and format the final response.
#define _GNU_SOURCE
#include "internal.h"

static bool disconnected(void *ud) {
    gen_ctx *g = ud;
    return g->client_gone || !http_conn_alive(g->c);
}

void srv_handle_completion(http_req *r, http_conn *c, bool chat, bool anthropic) {
    char err[256];
    jval *req = json_parse(r->body, r->body_len, err, sizeof(err));
    if (!req) { if (anthropic) srv_a_error(c, 400, err); else srv_send_error(c, 400, err); return; }
    if (anthropic) {   // read as the chat request it is
        char *o = srv_messages_as_chat(req);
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
        if (!msgs || msgs->type != JARR) { srv_send_error(c, 400, "messages must be an array"); json_free(req); return; }
        for (const jval *m = msgs->child; m; m = m->next) {
            if (strcmp(json_str(json_get(m, "role"), ""), "assistant")) continue;
            const jval *rcn = json_get(m, "reasoning_content");
            if (sends_reasoning < 1) sends_reasoning = rcn && rcn->type == JSTR && rcn->len;
        }
        effort = json_str(json_get(req, "reasoning_effort"), NULL);
        if (!effort) effort = json_str(json_path(req, "reasoning.effort"), NULL);
        if (!effort) effort = g_srv.effort;
        tools = json_get(req, "tools");
        ids = srv_chat_tokens(msgs, tools, effort, true, &n, err, sizeof(err));
        if (!ids) { if (anthropic) srv_a_error(c, 400, err); else srv_send_error(c, 400, err); json_free(req); return; }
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
    srv_parse_sampling(req, &go);
    // The built-in agent keeps complete assistant messages, including reasoning.
    const jval *budget = json_get(req, "asterism_thinking_tokens");
    const bool agent = chat && budget && budget->type == JNUM;
#ifdef ASTERISM_NANO
    if (agent) {
        const double limit = json_num(budget, 0);
        go.thinking_end = tok_find(tok, "[/THINK]");
        if (go.thinking_end >= 0 && limit >= 1 && limit < go.max_tokens) go.thinking_limit = (int)limit;
    }
#else
    if (agent && chat_thinking_enabled(effort)) {
        const double limit = json_num(budget, 0);
        go.thinking_end = tok_find(tok, "</think>");
        go.thinking_nl = tok_find(tok, "\n");
        if (go.thinking_end >= 0 && limit >= 1 && limit < go.max_tokens) go.thinking_limit = (int)limit;
    }
#endif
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
    if (g.stream && chat && !anthropic) go.on_prefill = srv_on_prefill;
    // In local agent requests the tool signatures are in the system text.
    // Keep the full schema for argument typing and tool/parameter name repair.
    if (agent && !tools) tools = json_get(req, "asterism_tool_schemas");
    chat_parser_init(&g.cp, chat && chat_thinking_enabled(effort), chat ? tools : NULL);
    const jval *stop = json_get(req, "stop");
    if (stop && stop->type == JSTR && stop->len) g.stops[g.n_stops++] = stop->str;
    else if (stop && stop->type == JARR)
        for (jval *s = stop->child; s && g.n_stops < 8; s = s->next)
            if (s->type == JSTR && s->len) g.stops[g.n_stops++] = s->str;

    if (g.stream) srv_begin_stream(&g, n);

    gen_result res;
    memset(&res, 0, sizeof(res));
    pthread_mutex_lock(&g_srv.mu);
    if (!agent && sends_reasoning >= 0) g_srv.keeps_reasoning = sends_reasoning;
    const bool keeps_reasoning = agent || g_srv.keeps_reasoning;
    go.background = json_bool(json_get(req, "asterism_background"), false);
    if (g.stream) go.cancelled = disconnected;
    int actual = n;
    int32_t *continued = agent ? chat_continue(&g_srv.prefix, ids, &actual) : NULL;
    int rc = engine_generate(g_srv.eng, continued ? continued : ids, actual, &go, srv_on_token, &g, &res);
    free(continued);
    srv_publish_diag(true);

    char *tool_calls = NULL;
    const char *dr = "", *dc = "";
    size_t nr = 0, nc = 0;
    if (chat && !g.stopped_by_string) {
        tool_calls = chat_parser_finish(&g.cp, &dr, &nr, &dc, &nc);
    }
    srv_content_delta(&g, true, &dc, &nc);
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
        int32_t *rid = srv_reply_ids(&g, tool_calls, true, &rn);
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
        else if (anthropic) srv_a_error(c, 500, "generation failed");
        else srv_send_error(c, 500, "generation failed");
    } else {
        if (g.stream) {
            if (nr || nc) srv_sse_chunk(&g, dr, nr, dc, nc, NULL, NULL);
            srv_stream_calls(&g, tool_calls);
        }
        srv_send_reply(&g, &res, finish, tool_calls);
    }
    // While the client runs its tools or the user reads, read what comes back: this reply as an assistant message,
    // with its reasoning when the client sent some back last time (most clients do not). The first step of a
    // conversation has no assistant message to tell, so the habit is kept from the client's earlier requests.
    if (!agent && !go.background && chat && rc == 0 && !g.client_gone && !g.stopped_by_string && strcmp(finish, "length") &&
        (g.cp.content_len || tool_calls)) {
        int rn = 0;
        int32_t *rid = srv_reply_ids(&g, tool_calls, keeps_reasoning, &rn);
        const int im_start = tok_find(tok, "<|im_start|>");
        if (rn > 0 && im_start >= 0) {
            rid[rn++] = im_start;
            pthread_mutex_lock(&g_srv.mu);
            engine_realign(g_srv.eng, res.seq, rid, rn);
            srv_publish_diag(true);
            pthread_mutex_unlock(&g_srv.mu);
        }
        free(rid);
    }
    free(tool_calls);
    free(g.text);
    chat_parser_free(&g.cp);
    json_free(req);
}
