// Estimate token usage and choose the history to retain after compaction.
#define _GNU_SOURCE
#include "internal.h"

static size_t msg_size(const jval *m, bool reasoning) {
    const jval *pics = json_get(m, "pictures");
    size_t n = 64 + (pics && pics->type == JARR ? pics->len : 0) * PICTURE_TOKENS * BYTES_PER_TOKEN;
    const char *keys[] = {"content", "reasoning_content"};
    for (int i = 0; i < (reasoning ? 2 : 1); i++) n += strlen(json_str(json_get(m, keys[i]), ""));
    const jval *tc = json_get(m, "tool_calls");
    for (const jval *c = tc ? tc->child : NULL; c; c = c->next) n += 64 + strlen(json_str(json_path(c, "function.arguments"), ""));
    return n;
}

const char *ctx_role_of(const jval *m) { return json_str(json_get(m, "role"), ""); }
bool ctx_is_compact(const jval *m) { return json_bool(json_get(m, "compact"), false); }

// The latest compaction: its message (NULL: none) at index *at, and *kept, the first message the prompt keeps.
const jval *ctx_latest_compact(const jval *msgs, int *kept, int *at) {
    const jval *c = NULL;
    int k = 0;
    *kept = 0;
    *at = -1;
    for (const jval *m = msgs->child; m; m = m->next, k++)
        if (ctx_is_compact(m)) {
            c = m;
            *kept = (int)json_num(json_get(m, "kept"), 0);
            *at = k;
        }
    return c;
}

const char *prompt_last_summary(const jval *msgs) {
    int kept, at;
    return json_str(json_get(ctx_latest_compact(msgs, &kept, &at), "summary"), "");
}

// In the prompt: from the first kept message on, without the compaction messages.
bool ctx_in_prompt(const jval *m, int k, int kept) { return k >= kept && !ctx_is_compact(m); }

int prompt_tokens(const jval *msgs, size_t fixed) {
    int kept, at, k = 0;
    const jval *c = ctx_latest_compact(msgs, &kept, &at);
    size_t all = fixed * BYTES_PER_TOKEN / FIXED_BYTES_PER_TOKEN + (c ? strlen(json_str(json_get(c, "content"), "")) : 0),
           after = 0;
    long counted = -1;   // the prompt and the reply of the latest model call, as the engine counted them
    for (const jval *m = msgs->child; m; m = m->next, k++) {
        if (!ctx_in_prompt(m, k, kept)) continue;
        const size_t n = msg_size(m, k > at);
        all += n;
        const jval *st = json_get(m, "stats");
        const long p = (long)json_num(json_get(st, "prompt"), 0);
        if (k > at && !strcmp(ctx_role_of(m), "assistant") && p > 0) {   // older stats counted an older prompt
            counted = p + (long)json_num(json_get(st, "generated"), 0);
            after = 0;
        } else after += n;
    }
    return (int)(counted >= 0 ? counted + (long)(after / BYTES_PER_TOKEN) : (long)(all / BYTES_PER_TOKEN));
}

int prompt_summary_tokens(int context) {
    const int t = context / 8;
    return t < 1024 ? 1024 : t > 1536 ? 1536 : t;
}

bool prompt_full(const jval *msgs, size_t fixed, int context) {
    const jval *last = NULL;
    for (const jval *m = msgs->child; m; m = m->next) last = m;
    if (last && ctx_is_compact(last)) return false;   // just compacted: the model goes on first
    int reserve = context / 4 < REPLY_RESERVE ? context / 4 : REPLY_RESERVE;
    const int summary = prompt_summary_tokens(context) + 512;   // the summary is written at the end of this prompt
    if (reserve < summary) reserve = summary;
    return prompt_tokens(msgs, fixed) > context - reserve;
}

// The newest messages that fit an eighth of the context, starting where a user message or a model reply starts, so
// a call is never apart from its result. When even the latest reply with its results does not fit, none is kept:
// the summary was written after reading them.
int prompt_tail(const jval *msgs, int context) {
    int kept, at, n = 0;
    ctx_latest_compact(msgs, &kept, &at);
    for (const jval *m = msgs->child; m; m = m->next) n++;
    const jval **arr = malloc(sizeof(*arr) * (size_t)(n ? n : 1));
    int k = 0;
    for (const jval *m = msgs->child; m; m = m->next) arr[k++] = m;
    const size_t budget = (size_t)context / 8 * BYTES_PER_TOKEN;
    size_t size = 0;
    int cut = n;
    for (k = n - 1; k >= kept; k--) {
        if (!ctx_in_prompt(arr[k], k, kept)) continue;
        size += msg_size(arr[k], false);
        if (size > budget) break;
        if (strcmp(ctx_role_of(arr[k]), "tool")) cut = k;
    }
    free(arr);
    return cut;
}

char *prompt_compact_ask(int context) {
    int words = context / 50;
    words = words < 200 ? 200 : words > 300 ? 300 : words;
    return tool_printf(
        "[Note from the harness: the context is nearly full. The conversation before the latest messages will be "
        "replaced by a summary that you write now. The user's messages, the files changed, the commands run and the "
        "plan are kept as they are: do not repeat them. Write the summary without calling tools, under these "
        "headings:\n## Goal\nwhat the user wants, and what they asked you to do or not to do.\n## Done\nwhat is "
        "finished, and how it was checked.\n## Facts\nwhat you found that is still needed, exactly: names, paths, "
        "numbers, values, error messages, line numbers.\n## Failed\nwhat was tried and did not work, and why.\n"
        "## Next\nthe next steps, the first one precise enough to start on.\nAt most %d words.]",
        words);
}
