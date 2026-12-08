// The messages of the open session. Each message is a block with id "m<index>", so one can be drawn again alone.
// Tool results are not blocks of their own: they are drawn in the card of the call they answer.
#include <stdio.h>
#include <string.h>

#include "../text/fmt.h"
#include "../text/md.h"
#include "views.h"

static const char *role_of(const jval *m) { return json_str(json_get(m, "role"), ""); }

/* ---------------- tool cards ---------------- */

static const char *const BRIEF_KEYS[] = {"path", "command", "url", "pattern", "query", "from", "text", "action", "name"};

// the argument that says the most, on one short line: a path, a command...
static void brief(buf *b, const jval *a) {
    for (size_t i = 0; i < sizeof(BRIEF_KEYS) / sizeof(BRIEF_KEYS[0]); i++) {
        const char *v = json_str(json_get(a, BRIEF_KEYS[i]), NULL);
        if (!v) continue;
        size_t n = strcspn(v, "\n");
        buf_escn(b, v, n > 90 ? 90 : n);
        if (n > 90 || v[n]) buf_s(b, "…");
        return;
    }
}

// the arguments, one per line; text with several lines below its name
static void pretty_args(buf *b, const jval *a, const char *raw) {
    if (!a || a->type != JOBJ) { buf_esc(b, raw); return; }
    for (const jval *x = a->child; x; x = x->next) {
        buf_esc(b, x->key);
        if (x->type == JSTR) {
            buf_s(b, strchr(x->str, '\n') ? ":\n" : ": ");
            buf_esc(b, x->str);
        } else if (x->type == JNUM) buf_f(b, ": %g", x->num);
        else if (x->type == JBOOL) buf_s(b, x->b ? ": true" : ": false");
        else buf_s(b, ": …");
        if (x->next) buf_s(b, "\n");
    }
}

static const char *state_text(const char *state) {
    if (!strcmp(state, "waiting")) return "waiting for you";
    if (!strcmp(state, "running")) return "running…";
    if (!strcmp(state, "writing")) return "writing…";
    if (!strcmp(state, "fail")) return "failed";
    if (!strcmp(state, "stopped")) return "not run";
    return "";
}

// a saved plan: how far it is, and its steps below
static void plan_card(buf *b, const char *key, const jval *plan) {
    int done = 0;
    const char *now = NULL;
    for (const jval *s = plan->child; s; s = s->next) {
        const char *st = json_str(json_get(s, "status"), "");
        if (!strcmp(st, "completed")) done++;
        else if (!now || !strcmp(st, "in_progress")) now = json_str(json_get(s, "step"), "");
    }
    buf_f(b, "<div class=\"tool done plan\"><details data-k=\"%s\"><summary><span class=\"ico\"></span><b>Plan</b> "
             "<span class=\"brief\">%d/%d", key, done, (int)plan->len);
    if (now) {
        buf_s(b, " · ");
        buf_esc(b, now);
    }
    buf_s(b, "</span></summary><div class=\"tdet\">");
    plan_steps(b, plan);
    buf_s(b, "</div></details></div>");
}

void tool_card(buf *b, const char *key, const char *name, const char *args, const char *state, const jval *result) {
    const jval *plan = json_get(result, "plan");
    if (plan && plan->type == JARR) { plan_card(b, key, plan); return; }
    char err[32];
    jval *a = *args ? json_parse(args, strlen(args), err, sizeof(err)) : NULL;
    buf_f(b, "<div class=\"tool %s\"><details data-k=\"%s\"><summary><span class=\"ico\"></span><b>", state, key);
    buf_esc(b, name);
    buf_s(b, "</b> <span class=\"brief\">");
    brief(b, a);
    buf_f(b, "</span><span class=\"st\">%s</span></summary><div class=\"tdet\"><pre class=\"targs\">", state_text(state));
    pretty_args(b, a, args);
    buf_s(b, "</pre>");
    if (result) {
        buf_s(b, "<pre class=\"tout\">");
        buf_esc(b, json_str(json_get(result, "content"), ""));
        buf_s(b, "</pre>");
    }
    buf_s(b, "</div></details></div>");
    json_free(a);
}

/* ---------------- messages ---------------- */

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
            buf_s(b, "<a class=\"chip\" download href=\"/api/sessions/");
            buf_url(b, S.cur);
            buf_s(b, "/files/");
            buf_url(b, json_str(f, ""));
            buf_s(b, "\">📄 ");
            buf_esc(b, json_str(f, ""));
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
        for (const jval *r = m->next; r && !strcmp(role_of(r), "tool") && !result; r = r->next)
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
}

static bool is_last_assistant(const jval *m) {
    for (const jval *r = m->next; r; r = r->next)
        if (!strcmp(role_of(r), "assistant")) return false;
    return true;
}

// the harness told the model that its plan is not finished
static bool is_note(const jval *m) { return json_bool(json_get(m, "note"), false); }

static void message(buf *b, int k, const jval *m) {
    const char *role = role_of(m);
    if (is_note(m)) buf_s(b, "<div class=\"pnote\">↻ Plan not finished: going on</div>");
    else if (!strcmp(role, "user")) view_user(b, m);
    else if (!strcmp(role, "assistant")) assistant_message(b, k, m, is_last_assistant(m));
}

static void block(buf *b, int k, const jval *m) {
    const char *role = role_of(m);
    buf_f(b, "<div id=\"m%d\" class=\"msg %s\">", k, is_note(m) ? "note" : !strcmp(role, "user") ? "user"
                                                    : !strcmp(role, "assistant") ? "ai" : "tool");
    message(b, k, m);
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
        if (!S.loading) buf_s(b, "<div class=\"empty\">⁂</div>");
        return;
    }
    int k = 0;
    for (const jval *m = S.msgs->child; m; m = m->next, k++) block(b, k, m);
}
