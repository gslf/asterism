// Draw conversation blocks. Each message can be refreshed independently.
#include "../thread/internal.h"

const char *thread_role_of(const jval *m) { return json_str(json_get(m, "role"), ""); }

void view_user(buf *b, const jval *m) {
    const char *text = json_str(json_get(m, "content"), "");
    const jval *files = json_get(m, "files");
    size_t n = strlen(text);
    if (files) {   // the server added where the files are, for the model: the files are shown below instead
        const char *note = strstr(text, "[Attached, in ");
        if (note) n = (size_t)(note - text);
        while (n && (text[n - 1] == '\n' || text[n - 1] == ' ')) n--;
    }
    if (n) {
        buf_s(b, "<div class=\"bubble\">");
        buf_escn(b, text, n);
        buf_s(b, "</div>");
    }
    if (files && files->len) {
        buf_s(b, "<div class=\"chips mine\">");
        for (const jval *f = files->child; f; f = f->next) {
            const char *name = json_str(f, "");
            if (thread_is_image(name)) {
                buf_s(b, "<a class=\"timg\" target=\"_blank\" href=\"");
                thread_files_url(b, name);
                buf_s(b, "\"><img alt=\"\" src=\"");
                thread_files_url(b, name);
                buf_s(b, "\"></a>");
                continue;
            }
            buf_s(b, "<a class=\"chip\" download href=\"");
            thread_files_url(b, name);
            buf_s(b, "\"><svg class=\"ico\" aria-hidden=\"true\"><use href=\"#i-file\"/></svg>");
            buf_esc(b, name);
            buf_s(b, "</a>");
        }
        buf_s(b, "</div>");
    }
}

static void stats(buf *b, const jval *st) {
    const long long gen = json_int(json_get(st, "generated"), 0), prompt = json_int(json_get(st, "prompt"), 0);
    const long long cached = json_int(json_get(st, "cached"), 0);
    const double tps = json_num(json_get(st, "tps"), 0), ttft = json_num(json_get(st, "ttft"), 0);
    if (!gen && !prompt) return;
    buf_s(b, "<div class=\"stats\">");
    fmt_count(b, gen);
    buf_f(b, " tokens · %.1f tok/s · prompt ", tps);
    fmt_count(b, prompt);
    if (cached) {
        buf_s(b, " (");
        fmt_count(b, cached);
        buf_s(b, " cached)");
    }
    if (ttft > 0) {
        buf_s(b, " · first token ");
        fmt_secs(b, ttft, true);
    }
    buf_s(b, "</div>");
}

// m is message k; the messages after it hold its calls' results
static void assistant_message(buf *b, int k, const jval *m, bool last) {
    const char *reasoning = json_str(json_get(m, "reasoning_content"), "");
    const char *content = json_str(json_get(m, "content"), "");
    if (*reasoning) {
        buf_f(b, "<details class=\"think\" data-k=\"r%d\"><summary>Reasoning</summary><div class=\"tbody\" data-s=\"r%d\">",
              k, k);
        buf_esc(b, reasoning);
        buf_s(b, "</div></details>");
    }
    if (*content) {
        buf_s(b, "<div class=\"bubble md\">");
        md_render(b, content);
        buf_s(b, "</div>");
    }
    int i = 0;
    for (const jval *c = json_get(m, "tool_calls") ? json_get(m, "tool_calls")->child : NULL; c; c = c->next, i++) {
        const char *id = json_str(json_get(c, "id"), "");
        const jval *result = NULL;
        for (const jval *r = m->next; r && !strcmp(thread_role_of(r), "tool") && !result; r = r->next)
            if (!strcmp(json_str(json_get(r, "tool_call_id"), ""), id)) result = r;
        const char *state = result ? (json_bool(json_get(result, "ok"), true) ? "done" : "fail")
                          : last && S.busy && i < S.ncalls && S.calls[i].state[0] ? S.calls[i].state : "stopped";
        char key[24];
        snprintf(key, sizeof(key), "c%d.%d", k, i);
        tool_card(b, key, json_str(json_path(c, "function.name"), ""), json_str(json_path(c, "function.arguments"), ""),
                  state, result);
    }
    const char *error = json_str(json_get(m, "error"), "");
    if (*error) {
        buf_s(b, "<div class=\"merr\">");
        buf_esc(b, error);
        buf_s(b, "</div>");
    }
    if (json_bool(json_get(m, "interrupted"), false)) buf_s(b, "<div class=\"stats\">Interrupted by your message</div>");
    else stats(b, json_get(m, "stats"));
    thread_changes_at(b, k, last);
}

static bool is_last_assistant(const jval *m) {
    for (const jval *r = m->next; r; r = r->next)
        if (!strcmp(thread_role_of(r), "assistant")) return false;
    return true;
}

// A plan reminder, a verification request or a budget report from the harness
static bool is_note(const jval *m) { return json_bool(json_get(m, "note"), false); }
// the summary that replaced the older messages in the model's context
static bool is_compact(const jval *m) { return json_bool(json_get(m, "compact"), false); }
static bool is_undo(const jval *m) { return json_bool(json_get(m, "undo"), false); }
// the harness's message about something that happened, e.g. a background command that ended
static bool is_event(const jval *m) { return json_bool(json_get(m, "event"), false); }

// The last reply of the turn whose file changes can be undone: the button goes under it. -1: none.
static int undo_anchor(void) {
    if (S.undo < 0 || S.busy) return -1;
    int k = 0, last = -1;
    for (const jval *m = S.msgs ? S.msgs->child : NULL; m; m = m->next, k++) {
        if (k <= S.undo) continue;
        const char *role = thread_role_of(m);
        if (thread_starts_turn(m)) break;
        if (!strcmp(role, "assistant")) last = k;
    }
    return last;
}

static void message(buf *b, int k, const jval *m) {
    const char *role = thread_role_of(m);
    if (is_note(m)) {
        buf_s(b, "<div class=\"pnote\">");
        buf_esc(b, json_str(json_get(m, "title"), "↻ Plan not finished: going on"));
        buf_s(b, "</div>");
    }
    else if (is_undo(m)) buf_s(b, "<div class=\"pnote\">↶ Changes undone</div>");
    else if (is_event(m)) {
        buf_f(b, "<details class=\"compact event\" data-k=\"e%d\"><summary>⚙ ", k);
        buf_esc(b, json_str(json_get(m, "title"), ""));
        buf_s(b, "</summary><pre class=\"evtext\">");
        buf_esc(b, json_str(json_get(m, "content"), ""));
        buf_s(b, "</pre></details>");
    }
    else if (thread_is_goal(m)) {
        buf_f(b, "<details class=\"compact goal\" data-k=\"c%d\"><summary>◎ Goal · step %d</summary><div class=\"bubble md\">",
              k, (int)json_num(json_get(m, "step"), 0));
        md_render(b, json_str(json_get(m, "content"), ""));
        buf_s(b, "</div></details>");
    }
    else if (is_compact(m)) {
        buf_f(b, "<details class=\"compact\" data-k=\"c%d\"><summary>⁂ Context compacted</summary><div class=\"bubble md\">", k);
        md_render(b, json_str(json_get(m, "content"), ""));
        buf_s(b, "</div></details>");
    }
    else if (!strcmp(role, "user")) view_user(b, m);
    else if (!strcmp(role, "assistant")) assistant_message(b, k, m, is_last_assistant(m));
}

static void block(buf *b, int k, const jval *m) {
    const char *role = thread_role_of(m);
    buf_f(b, "<div id=\"m%d\" class=\"msg %s\">", k, is_note(m) || is_compact(m) || is_undo(m) || is_event(m) ? "note"
                                                    : !strcmp(role, "user") ? "user"
                                                    : !strcmp(role, "assistant") ? "ai" : "tool");
    message(b, k, m);
    if (!S.busy && S.edit_at != k && thread_starts_turn(m) && !is_compact(m) && !is_event(m))   // edit it, or branch before it
        buf_f(b, "<div class=\"uact\"><button class=\"ibtn\" data-a=\"edit\" data-v=\"%d\" title=\"Edit\" aria-label=\"Edit message\"><svg class=\"ico\"><use href=\"#i-edit\"/></svg></button>"
                 "<button class=\"ibtn\" data-a=\"branch\" data-v=\"%d\" title=\"Branch\" aria-label=\"Branch session\"><svg class=\"ico\"><use href=\"#i-branch\"/></svg></button></div>", k, k);
    if (k == undo_anchor()) buf_s(b, "<div class=\"undo\"><button class=\"btn\" data-a=\"undo\">↶ Undo changes</button></div>");
    buf_s(b, "</div>");
}

void view_message(buf *b, int k) {
    const jval *m = json_at(S.msgs, (size_t)k);
    if (m) message(b, k, m);
}

void view_block(buf *b, int k) {
    const jval *m = json_at(S.msgs, (size_t)k);
    if (m) block(b, k, m);
}

void view_hist(buf *b) {
    if (!S.nmsgs) {
        if (!S.loading) buf_s(b, "<div class=\"empty\"></div>");
        return;
    }
    int k = 0;
    for (const jval *m = S.msgs->child; m; m = m->next, k++) block(b, k, m);
}
