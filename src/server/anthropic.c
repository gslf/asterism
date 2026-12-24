// Translate Anthropic message blocks to the common chat format.
#define _GNU_SOURCE
#include "internal.h"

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
        srv_append(&u, &n, &cap, "data:", 5);
        srv_append(&u, &n, &cap, mt, strlen(mt));
        srv_append(&u, &n, &cap, ";base64,", 8);
        srv_append(&u, &n, &cap, d, strlen(d));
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
char *srv_messages_as_chat(const jval *a) {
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
                if (n) srv_append(&t, &n, &cap, "\n\n", 2);
                srv_append(&t, &n, &cap, x, strlen(x));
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
                srv_append(&text, &tn, &tc, x, strlen(x));
            } else if (!strcmp(type, "thinking")) {
                const char *x = json_str(json_get(b, "thinking"), "");
                srv_append(&thinking, &hn, &hc, x, strlen(x));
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
                    if (error) srv_append(&out, &on, &oc, "error: ", 7);
                    if (rc && rc->type == JARR)
                        for (const jval *x = rc->child; x; x = x->next) {
                            const char *s2 = json_str(json_get(x, "text"), "");
                            if (x != rc->child) srv_append(&out, &on, &oc, "\n", 1);
                            srv_append(&out, &on, &oc, s2, strlen(s2));
                        }
                    else srv_append(&out, &on, &oc, json_str(rc, ""), strlen(json_str(rc, "")));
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
