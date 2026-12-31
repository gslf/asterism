// Render conversation history, tools and reasoning into a model prompt.
#include "chat/internal.h"

bool chat_is_image(const jval *part) {
    return part && part->type == JOBJ && (json_get(part, "image") || json_get(part, "image_url") ||
                                          !strcmp(json_str(json_get(part, "type"), ""), "image"));
}

// render_content(): strings as is, content parts concatenated; a picture is its placeholder, which the server
// replaces with the picture's tokens
static void render_content(sbuf *s, const jval *content) {
    if (!content || content->type == JNULL) return;
    if (content->type == JSTR) { chat_sb_put(s, content->str, content->len); return; }
    if (content->type == JARR) {
        for (jval *it = content->child; it; it = it->next) {
            if (it->type == JSTR) { chat_sb_put(s, it->str, it->len); continue; }
            if (chat_is_image(it)) { chat_sb_puts(s, "<|vision_start|><|image_pad|><|vision_end|>"); continue; }
            const jval *t = json_get(it, "text");
            if (t) chat_sb_puts(s, json_str(t, ""));
        }
    }
}

void chat_prefix_free(chat_prefix *p) {
    free(p->rendered);
    free(p->generated);
    *p = (chat_prefix){0};
}

void chat_prefix_save(chat_prefix *p, const int32_t *prompt, int before_reply, const int32_t *reply, int rn,
                      const int32_t *history, int hn, int capacity) {
    chat_prefix_free(p);
    if (rn < 2 || before_reply <= 0 || hn <= 0 || hn >= capacity - 2 || rn >= capacity - before_reply) return;
    p->capacity = capacity;
    p->rendered_n = before_reply + rn;
    p->generated_n = hn + 2;  // include the template closing delimiter and newline
    p->rendered = asterism_malloc((size_t)p->rendered_n * sizeof(*prompt));
    memcpy(p->rendered, prompt, (size_t)before_reply * sizeof(*prompt));
    memcpy(p->rendered + before_reply, reply, (size_t)rn * sizeof(*reply));
    p->generated = asterism_malloc((size_t)p->generated_n * sizeof(*history));
    memcpy(p->generated, history, (size_t)hn * sizeof(*history));
    memcpy(p->generated + hn, reply + rn - 2, 2 * sizeof(*reply));
}

int32_t *chat_continue(const chat_prefix *p, const int32_t *ids, int *n) {
    if (!p->rendered || *n <= p->rendered_n || *n >= p->capacity ||
        memcmp(p->rendered, ids, (size_t)p->rendered_n * sizeof(*ids))) return NULL;
    int extra = *n - p->rendered_n;
    if (extra >= p->capacity - p->generated_n) return NULL;
    int32_t *out = asterism_malloc((size_t)(p->generated_n + extra) * sizeof(*out));
    memcpy(out, p->generated, (size_t)p->generated_n * sizeof(*out));
    memcpy(out + p->generated_n, ids + p->rendered_n, (size_t)extra * sizeof(*out));
    *n = p->generated_n + extra;
    return out;
}

#ifndef ASTERISM_NANO
static bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

// Jinja's `trim` (Python str.strip())
static char *trimmed(const jval *content, size_t *len) {
    sbuf s = {0};
    render_content(&s, content);
    const char *p = s.b ? s.b : "";
    size_t n = s.n;
    size_t a = 0;
    while (a < n && is_ws(p[a])) a++;
    while (n > a && is_ws(p[n - 1])) n--;
    char *r = asterism_malloc(n - a + 1);
    memcpy(r, p + a, n - a);
    r[n - a] = 0;
    *len = n - a;
    free(s.b);
    return r;
}

static const char *resolve_effort(const char *effort, bool *thinking) {
    *thinking = true;
    if (!effort || !*effort) return "xhigh";
    if (!strcmp(effort, "none") || !strcmp(effort, "minimal") || !strcmp(effort, "off")) { *thinking = false; return NULL; }
    if (!strcmp(effort, "low")) return "low";
    if (!strcmp(effort, "medium")) return "medium";
    return "xhigh";  // "high", "xhigh", "max" and anything else
}

bool chat_thinking_enabled(const char *effort) {
    bool t;
    resolve_effort(effort, &t);
    return t;
}

#ifndef ASTERISM_QWEN4
static const char *reasoning_text(const char *eff) {
    if (!eff) return "";
    if (!strcmp(eff, "xhigh"))
        return "Reasoning effort is set to xhigh. Please think carefully through the task, validate key assumptions, "
               "consider plausible alternatives, and prioritize correctness, consistency, and clarity in the final answer.";
    if (!strcmp(eff, "low"))
        return "Reasoning effort is set to low. Keep your thinking brief and focused, moving directly to the conclusion "
               "without unnecessary elaboration.";
    return "";  // medium: no instructions
}

#endif

static const char *role_of(const jval *m) { return json_str(json_get(m, "role"), ""); }

// OpenAI's developer role carries system instructions; the template knows only "system"
static bool is_system(const char *role) { return !strcmp(role, "system") || !strcmp(role, "developer"); }

// tool call arguments as an object: OpenAI clients send a JSON string, the template iterates over items
static jval *args_object(const jval *args, jval **owned) {
    *owned = NULL;
    if (!args) return NULL;
    if (args->type == JOBJ) return (jval *)args;
    if (args->type == JSTR) {
        char err[64];
        jval *v = json_parse(args->str, args->len, err, sizeof(err));
        if (v && v->type == JOBJ) { *owned = v; return v; }
        json_free(v);
    }
    return NULL;
}

char *chat_render(const jval *messages, const jval *tools, const char *effort, bool add_generation_prompt) {
    sbuf s = {0};
    bool thinking;
    const char *eff = resolve_effort(effort, &thinking);
    const size_t nmsg = messages && messages->type == JARR ? messages->len : 0;
#ifdef ASTERISM_QWEN4
    // Qwen4 has a separate instruction turn, including when thinking is off.
    const char *level = !thinking ? "off" : !strcmp(eff, "low") ? "low" :
                        effort && (!strcmp(effort, "xhigh") || !strcmp(effort, "max")) ? "xhigh" : "high";
    chat_sb_puts(&s, IM_START "system\nReasoning effort is set to ");
    chat_sb_puts(&s, level);
    chat_sb_puts(&s, ".");
    if (tools && tools->type == JARR && tools->len) {
        chat_sb_puts(&s, "\n\n# Tools\n\nYou may call one or more functions to assist with the user query.\n\n"
                         "You are provided with function signatures within <tools></tools> XML tags:\n<tools>\n");
        for (jval *t = tools->child; t; t = t->next) {
            chat_py_json(&s, t);
            chat_sb_puts(&s, "\n");
        }
        chat_sb_puts(&s, "</tools>\n\nIf you choose to call a function, use exactly this format:\n"
                         "<tool_call>\n<function={function-name}>\n<parameter={parameter-name}>\n"
                         "{parameter-value}\n</parameter>\n</function>\n</tool_call>");
    }
    chat_sb_puts(&s, IM_END "\n");
#else
    const char *ri = thinking ? reasoning_text(eff) : "";
    const jval *first = json_at(messages, 0);
    const bool first_system = first && is_system(role_of(first));

    if (tools && tools->type == JARR && tools->len) {
        chat_sb_puts(&s, IM_START "system\n");
        if (*ri) { chat_sb_puts(&s, ri); chat_sb_puts(&s, "\n\n"); }
        chat_sb_puts(&s, "# Tools\n\nYou have access to the following functions:\n\n<tools>");
        for (jval *t = tools->child; t; t = t->next) { chat_sb_puts(&s, "\n"); chat_py_json(&s, t); }
        chat_sb_puts(&s, "\n</tools>");
        chat_sb_puts(&s, "\n\nIf you choose to call a function ONLY reply in the following format with NO suffix:\n\n<tool_call>\n"
                    "<function=example_function_name>\n<parameter=example_parameter_1>\nvalue_1\n</parameter>\n"
                    "<parameter=example_parameter_2>\nThis is the value for the second parameter\nthat can span\nmultiple "
                    "lines\n</parameter>\n</function>\n</tool_call>\n\n<IMPORTANT>\nReminder:\n- Function calls MUST follow "
                    "the specified format: an inner <function=...></function> block must be nested within "
                    "<tool_call></tool_call> XML tags\n- Required parameters MUST be specified\n- You may provide optional "
                    "reasoning for your function call in natural language BEFORE the function call, but NOT after\n- If "
                    "there is no function call available, answer the question like normal with your current knowledge and "
                    "do not tell the user about function calls\n</IMPORTANT>");
        if (first_system) {
            size_t n;
            char *c = trimmed(json_get(first, "content"), &n);
            if (n) { chat_sb_puts(&s, "\n\n"); chat_sb_put(&s, c, n); }
            free(c);
        }
        chat_sb_puts(&s, IM_END "\n");
    } else if (first_system) {
        size_t n;
        char *c = trimmed(json_get(first, "content"), &n);
        if (n) {
            chat_sb_puts(&s, IM_START "system\n");
            if (*ri) { chat_sb_puts(&s, ri); chat_sb_puts(&s, "\n\n"); }
            chat_sb_put(&s, c, n);
            chat_sb_puts(&s, IM_END "\n");
        } else if (*ri) {
            chat_sb_puts(&s, IM_START "system\n"); chat_sb_puts(&s, ri); chat_sb_puts(&s, IM_END "\n");
        }
        free(c);
    } else if (*ri) {
        chat_sb_puts(&s, IM_START "system\n"); chat_sb_puts(&s, ri); chat_sb_puts(&s, IM_END "\n");
    }

#endif

    // last_query_index: the last user message that is not a pure tool_response wrapper
    long last_query = -1;
    for (long i = (long)nmsg - 1; i >= 0; i--) {
        const jval *m = json_at(messages, (size_t)i);
        if (strcmp(role_of(m), "user")) continue;
        size_t n;
        char *c = trimmed(json_get(m, "content"), &n);
        const bool wrapped = n >= 15 && !strncmp(c, "<tool_response>", 15) && n >= 16 && !strcmp(c + n - 16, "</tool_response>");
        free(c);
        if (!wrapped) { last_query = i; break; }
    }

    for (size_t i = 0; i < nmsg; i++) {
        const jval *m = json_at(messages, i);
        const char *role = role_of(m);
#ifdef ASTERISM_QWEN4
        if (is_system(role) || !strcmp(role, "user") || !strcmp(role, "tool")) {
            chat_sb_puts(&s, IM_START);
            chat_sb_puts(&s, is_system(role) ? "system" : role);
            chat_sb_puts(&s, "\n");
            render_content(&s, json_get(m, "content"));
            chat_sb_puts(&s, !strcmp(role, "tool") ? "\n" IM_END "\n" : IM_END "\n");
            continue;
        }
#endif
        size_t cn;
        char *content = trimmed(json_get(m, "content"), &cn);
        if (is_system(role)) {
            // the first one is rendered above. The template rejects a later one; an agent harness sends them
            // (runtime state, policies), so it gets a system block where it stands
            if (i > 0) { chat_sb_puts(&s, IM_START "system\n"); chat_sb_put(&s, content, cn); chat_sb_puts(&s, IM_END "\n"); }
        } else if (!strcmp(role, "user")) {
            chat_sb_puts(&s, IM_START "user\n"); chat_sb_put(&s, content, cn); chat_sb_puts(&s, IM_END "\n");
        } else if (!strcmp(role, "assistant")) {
            const jval *rc = json_get(m, "reasoning_content");
#ifdef ASTERISM_QWEN4
            if (!rc) rc = json_get(m, "reasoning");
#endif
            size_t rn = 0;
            char *reasoning = rc && rc->type == JSTR ? trimmed(rc, &rn) : asterism_strdup("");
#ifdef ASTERISM_QWEN4
            chat_sb_puts(&s, IM_START "assistant\n" THINK_BEGIN);
            chat_sb_put(&s, reasoning, rn);
            chat_sb_puts(&s, THINK_END);
#else
            // preserve_thinking is undefined (true) here: every assistant turn keeps its <think> block
            chat_sb_puts(&s, IM_START "assistant\n" THINK_BEGIN "\n");
            chat_sb_put(&s, reasoning, rn);
            chat_sb_puts(&s, "\n" THINK_END "\n\n");
#endif
            chat_sb_put(&s, content, cn);
            free(reasoning);
            const jval *tc = json_get(m, "tool_calls");
            if (tc && tc->type == JARR) {
                for (jval *call = tc->child; call; call = call->next) {
                    const jval *fn = json_get(call, "function") ? json_get(call, "function") : call;
                    const char *name = json_str(json_get(fn, "name"), "");
#ifdef ASTERISM_QWEN4
                    chat_sb_puts(&s, TOOLCALL_BEGIN "\n<function=");
#else
                    if (call == tc->child) chat_sb_puts(&s, cn ? "\n\n" TOOLCALL_BEGIN "\n<function=" : TOOLCALL_BEGIN "\n<function=");
                    else chat_sb_puts(&s, "\n" TOOLCALL_BEGIN "\n<function=");
#endif
                    chat_sb_puts(&s, name);
                    chat_sb_puts(&s, ">\n");
                    jval *owned;
                    const jval *args = args_object(json_get(fn, "arguments"), &owned);
                    for (const jval *a = args ? args->child : NULL; a; a = a->next) {
                        chat_sb_puts(&s, "<parameter="); chat_sb_puts(&s, a->key); chat_sb_puts(&s, ">\n");
                        if (a->type == JSTR) chat_sb_put(&s, a->str, a->len);
                        else chat_py_json(&s, a);
                        chat_sb_puts(&s, "\n</parameter>\n");
                    }
                    json_free(owned);
                    chat_sb_puts(&s, "</function>\n" TOOLCALL_END);
                }
            }
            chat_sb_puts(&s, IM_END "\n");
        } else if (!strcmp(role, "tool")) {
            const jval *prev = i ? json_at(messages, i - 1) : NULL;
            const jval *next = i + 1 < nmsg ? json_at(messages, i + 1) : NULL;
            if (prev && strcmp(role_of(prev), "tool")) chat_sb_puts(&s, IM_START "user");
            chat_sb_puts(&s, "\n<tool_response>\n");
            chat_sb_put(&s, content, cn);
            chat_sb_puts(&s, "\n</tool_response>");
            if (!next || strcmp(role_of(next), "tool")) chat_sb_puts(&s, IM_END "\n");
        }
        free(content);
    }
    (void)last_query;  // only affects rendering when preserve_thinking is false
    if (add_generation_prompt) {
        chat_sb_puts(&s, IM_START "assistant\n");
#ifdef ASTERISM_QWEN4
        chat_sb_puts(&s, thinking ? THINK_BEGIN : THINK_BEGIN THINK_END);
#else
        chat_sb_puts(&s, thinking ? THINK_BEGIN "\n" : THINK_BEGIN "\n\n" THINK_END "\n\n");
#endif
    }
    if (!s.b) chat_sb_puts(&s, "");
    return s.b;
}
#else
#include "nano/template.h"
#endif
