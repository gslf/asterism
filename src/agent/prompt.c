// Serialize the bounded conversation and its images for the model.
#define _GNU_SOURCE
#include "prompt/internal.h"

static void put_picture(jw *w, const char *path) {
    size_t n = 0;
    char *data = os_read_file(path, &n);
    const char *kind = data ? tool_picture_kind(path) : NULL;
    if (kind) {
        char *b64 = asterism_base64(data, n);
        char *url = tool_printf("data:image/%s;base64,%s", !strcmp(kind, "PNG") ? "png" : "jpeg", b64);
        jw_obj(w);
        jw_kstr(w, "type", "image_url");
        jw_key(w, "image_url");
        jw_obj(w);
        jw_kstr(w, "url", url);
        jw_obj_end(w);
        jw_obj_end(w);
        free(url);
        free(b64);
    }
    free(data);
}

// only what the API knows: no times or stats. skip: pictures of the message left out (older than the newest kept)
static void put_message(jw *w, const jval *m, const char *content, bool pictures, int *skip, bool reasoning) {
    const char *role = ctx_role_of(m);
    const jval *pics = pictures ? json_get(m, "pictures") : NULL;
    jw_obj(w);
    jw_kstr(w, "role", role);
    if (pics && pics->type == JARR && pics->len > (size_t)*skip) {
        jw_key(w, "content");
        jw_arr(w);
        jw_obj(w);
        jw_kstr(w, "type", "text");
        jw_kstr(w, "text", content);
        jw_obj_end(w);
        for (const jval *p = pics->child; p; p = p->next)
            if ((*skip)-- <= 0) put_picture(w, json_str(p, ""));
        *skip = 0;
        jw_arr_end(w);
    } else {
        if (pics && pics->type == JARR) *skip -= (int)pics->len;
        jw_kstr(w, "content", content);
    }
    if (!strcmp(role, "assistant")) {
        // the reasoning goes back too: the prompt then matches what the engine generated, and it reuses it
        const char *rc = json_str(json_get(m, "reasoning_content"), "");
        if (reasoning && *rc) jw_kstr(w, "reasoning_content", rc);
        const jval *tc = json_get(m, "tool_calls");
        if (tc && tc->type == JARR && tc->len) {
            jw_key(w, "tool_calls");
            jw_arr(w);
            for (const jval *c = tc->child; c; c = c->next) {
                jw_obj(w);
                jw_kstr(w, "id", json_str(json_get(c, "id"), ""));
                jw_kstr(w, "type", "function");
                jw_key(w, "function");
                jw_obj(w);
                jw_kstr(w, "name", json_str(json_path(c, "function.name"), ""));
                jw_kstr(w, "arguments", json_str(json_path(c, "function.arguments"), "{}"));
                jw_obj_end(w);
                jw_obj_end(w);
            }
            jw_arr_end(w);
        }
    } else if (!strcmp(role, "tool")) jw_kstr(w, "tool_call_id", json_str(json_get(m, "tool_call_id"), ""));
    jw_obj_end(w);
}

char *prompt_request(const char *system, const char *session, const jval *msgs, const char *effort, const char *tools,
                     const char *ask, int max_tokens, bool pictures) {
    return prompt_bounded(system, session, msgs, effort, tools, ask, max_tokens, pictures, -1);
}

char *prompt_bounded(const char *system, const char *session, const jval *msgs, const char *effort, const char *tools,
                     const char *ask, int max_tokens, bool pictures, int thinking) {
    // Drop old reasoning only across a compaction, when the prefix must be rebuilt anyway.
    int kept, at, k = 0;
    const jval *c = ctx_latest_compact(msgs, &kept, &at);
    int skip = 0;   // pictures in the prompt beyond the newest PROMPT_PICTURES
    if (pictures) {
        for (const jval *m = msgs->child; m; m = m->next, k++) {
            const jval *pics = json_get(m, "pictures");
            if (ctx_in_prompt(m, k, kept) && pics && pics->type == JARR) skip += (int)pics->len;
        }
        skip = skip > PROMPT_PICTURES ? skip - PROMPT_PICTURES : 0;
        k = 0;
    }
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "model", run_model_id());
    jw_kbool(&w, "stream", true);
    jw_key(&w, "stream_options");
    jw_obj(&w);
    jw_kbool(&w, "include_usage", true);
    if (!strcmp(run_engine(), "vllm")) jw_kbool(&w, "continuous_usage_stats", true);
    jw_obj_end(&w);
    if (strcmp(run_engine(), "ollama") && strcmp(run_engine(), "vllm")) jw_kstr(&w, "reasoning_effort", effort);
    settings st;
    settings_get(&st);
    sampling_fields(&w, &st, NULL, run_engine());
    if (thinking >= 0) jw_kint(&w, "asterism_thinking_tokens", thinking);
    if (max_tokens > 0) jw_kint(&w, "max_tokens", max_tokens);
    // For the local model the system message already contains signatures.
    // These schemas serve only to parse the generated tool arguments.
    jw_key(&w, thinking >= 0 && strcmp(run_model_id(), NANO_ID) ? "asterism_tool_schemas" : "tools");
    jw_raw(&w, tools);
    jw_key(&w, "messages");
    jw_arr(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "system");
    jw_kstr(&w, "content", system);
    jw_obj_end(&w);
    // A repeat still runs, so external edits and failed checks remain visible.
    // Compare complete output only within retained history. Rebuilding after
    // compaction restores the full text if the original result was dropped.
    const jval *recent[16] = {0};
    unsigned cursor = 0;
    bool first = true;   // the session's context goes first
    if (c) {
        char *s = tool_printf("%s\n\n%s", session, json_str(json_get(c, "content"), ""));
        put_message(&w, c, s, false, &skip, false);
        free(s);
        first = false;
    }
    for (const jval *m = msgs->child; m; m = m->next, k++) {
        if (!ctx_in_prompt(m, k, kept)) continue;
        if (first) {
            char *s = tool_printf("%s\n\n%s", session, json_str(json_get(m, "content"), ""));
            put_message(&w, m, s, pictures, &skip, k > at);
            free(s);
            first = false;
        } else {
            const char *content = json_str(json_get(m, "content"), "");
            const char *name = json_str(json_get(m, "name"), "");
            if (!strcmp(ctx_role_of(m), "tool") && json_bool(json_get(m, "ok"), false) &&
                (!strcmp(name, "read_file") || !strcmp(name, "search_text") || !strcmp(name, "list_files") ||
                 !strcmp(name, "run_command")) && !json_get(m, "pictures") && strlen(content) > 512 &&
                !strstr(content, "[Note from the harness")) {
                for (int i = 0; i < 16; i++) {
                    if (recent[i] && !strcmp(name, json_str(json_get(recent[i], "name"), "")) &&
                        !strcmp(content, json_str(json_get(recent[i], "content"), ""))) {
                        content = "Success. Output identical to the earlier result in context. Reuse it.";
                        break;
                    }
                }
                recent[cursor++ % 16] = m;
            }
            put_message(&w, m, content, pictures, &skip, k > at);
        }
    }
    if (ask) {
        jw_obj(&w);
        jw_kstr(&w, "role", "user");
        jw_kstr(&w, "content", ask);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    return w.buf;
}
