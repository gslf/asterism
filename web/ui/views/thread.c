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

static bool is_image(const char *path) {
    const char *dot = strrchr(path, '.');
    char e[8] = "";
    for (int i = 0; dot && dot[i + 1] && i < 7; i++) e[i] = (char)(dot[i + 1] | 0x20);   // lowercase
    static const char *const ext[] = {"png", "jpg", "jpeg", "gif", "webp"};
    for (size_t i = 0; dot && i < sizeof(ext) / sizeof(ext[0]); i++)
        if (!strcmp(e, ext[i])) return true;
    return false;
}

// a file of the session's files folder, by its name
static void files_url(buf *b, const char *name) {
    buf_s(b, "/api/sessions/");
    buf_url(b, S.cur);
    buf_s(b, "/files/");
    buf_url(b, name);
}

// the pictures a call gave the model (a screenshot, a picture it opened), when they are in the files folder
static void tool_pictures(buf *b, const jval *result) {
    const size_t f = strlen(S.files_dir);
    for (const jval *p = json_get(result, "pictures") ? json_get(result, "pictures")->child : NULL; p; p = p->next) {
        const char *path = json_str(p, "");
        if (!f || strncmp(path, S.files_dir, f) || path[f] != '/' || !is_image(path)) continue;
        buf_s(b, "<a class=\"timg\" target=\"_blank\" href=\"");
        files_url(b, path + f + 1);
        buf_s(b, "\"><img alt=\"\" src=\"");
        files_url(b, path + f + 1);
        buf_s(b, "\"></a>");
    }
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
    buf_s(b, "</div></details>");
    tool_pictures(b, result);
    buf_s(b, "</div>");
    json_free(a);
}

/* ---------------- the files a turn changed ---------------- */

// a step of a long goal: it starts a turn with a clean context
static bool is_goal(const jval *m) { return json_bool(json_get(m, "goal"), false); }

// a message that starts a turn: the user's or a goal's step, not one written into a turn or by the harness
static bool starts_turn(const jval *m) {
    return !strcmp(role_of(m), "user") && !json_bool(json_get(m, "steer"), false) && !json_bool(json_get(m, "note"), false) &&
           (!json_bool(json_get(m, "compact"), false) || is_goal(m)) && !json_bool(json_get(m, "undo"), false);
}

#define MAX_ANCHORS 64
static int g_turn[MAX_ANCHORS], g_anchor[MAX_ANCHORS], g_nanchors, g_for_msgs = -1, g_for_ver = -1;

// each turn with changes, and its last reply: found again when the messages or the changes change
static void anchors(void) {
    if (g_for_msgs == S.nmsgs && g_for_ver == S.changes_ver) return;
    g_for_msgs = S.nmsgs;
    g_for_ver = S.changes_ver;
    g_nanchors = 0;
    int k = 0, turn = -1, last = -1;
    for (const jval *m = S.msgs ? S.msgs->child : NULL;; m = m->next, k++) {
        if (!m || starts_turn(m)) {
            char key[16];
            snprintf(key, sizeof(key), "%d", turn);
            if (turn >= 0 && last >= 0 && json_get(S.changes, key) && g_nanchors < MAX_ANCHORS) {
                g_turn[g_nanchors] = turn;
                g_anchor[g_nanchors++] = last;
            }
            if (!m) break;
            turn = k;
            last = -1;
        } else if (!strcmp(role_of(m), "assistant")) last = k;
    }
}

int changes_anchor(int turn) {
    anchors();
    for (int i = 0; i < g_nanchors; i++) if (g_turn[i] == turn) return g_anchor[i];
    return -1;
}

static const char *status_label(const char *s) {
    if (!strcmp(s, "added")) return "new";
    if (!strcmp(s, "deleted")) return "deleted";
    if (!strcmp(s, "written")) return "written";
    return "edited";
}

static void file_url(buf *b, int turn, const char *path) {
    buf_s(b, "/api/sessions/");
    buf_url(b, S.cur);
    buf_f(b, "/changed?turn=%d&amp;path=", turn);
    buf_url(b, path);
}

// a path as the user knows it: inside the work folder without it, in the files folder by its name
static const char *shown_path(const char *path) {
    const size_t w = strlen(S.workdir), f = strlen(S.files_dir);
    if (f && !strncmp(path, S.files_dir, f) && path[f] == '/') return path + f + 1;
    if (w && !strncmp(path, S.workdir, w) && path[w] == '/') return path + w + 1;
    return path;
}

static void diff_text(buf *b) {
    buf_s(b, "<pre class=\"diff\">");
    for (const char *p = buf_str(&S.diff); *p;) {
        const size_t n = strcspn(p, "\n");
        const char *cls = *p == '+' ? "add" : *p == '-' ? "del" : *p == '@' ? "hunk" : NULL;
        if (cls) buf_f(b, "<span class=\"%s\">", cls);
        buf_escn(b, p, n);
        buf_s(b, cls ? "</span>\n" : "\n");
        p += n + (p[n] == '\n');
    }
    buf_s(b, "</pre>");
}

static void changes_panel(buf *b, int turn) {
    char key[16];
    snprintf(key, sizeof(key), "%d", turn);
    const jval *files = json_get(S.changes, key);
    if (!files || !files->len) return;
    buf_f(b, "<div class=\"changes\"><div class=\"chead\">Files <span>%d</span></div>", (int)files->len);
    int i = 0;
    for (const jval *f = files->child; f; f = f->next, i++) {
        const char *path = json_str(json_get(f, "path"), ""), *status = json_str(json_get(f, "status"), "");
        const char *kind = json_str(json_get(f, "kind"), "");
        const bool open = S.diff_turn == turn && !strcmp(S.diff_path, path);
        buf_f(b, "<div class=\"chg%s\"><button class=\"cfile\" data-a=\"diff\" data-v=\"%d:%d\"><span class=\"cst %s\">%s</span>",
              open ? " open" : "", turn, i, status, status_label(status));
        buf_esc(b, shown_path(path));
        buf_s(b, "</button><span class=\"cnum\">");
        const long long added = json_int(json_get(f, "added"), 0), removed = json_int(json_get(f, "removed"), 0);
        if (!strcmp(kind, "text")) {
            if (added) buf_f(b, "<span class=\"plus\">+%lld</span>", added);
            if (removed) buf_f(b, "<span class=\"minus\">−%lld</span>", removed);
        } else if (!strcmp(kind, "folder")) buf_s(b, "folder");
        else if (strcmp(status, "deleted")) fmt_size(b, json_num(json_get(f, "size"), 0));
        buf_s(b, "</span>");
        if (strcmp(status, "deleted") && strcmp(kind, "folder")) {
            buf_s(b, "<a class=\"copen\" target=\"_blank\" href=\"");
            file_url(b, turn, path);
            buf_s(b, "\">Open</a>");
        }
        buf_s(b, "</div>");
        if (!open) continue;
        if (is_image(path) && strcmp(status, "deleted")) {
            buf_s(b, "<img class=\"cimg\" alt=\"\" src=\"");
            file_url(b, turn, path);
            buf_s(b, "\">");
        } else if (strcmp(kind, "text")) {
        } else if (S.diff_err[0]) {
            buf_s(b, "<div class=\"cnote\">");
            buf_esc(b, S.diff_err);
            buf_s(b, "</div>");
        } else if (S.diff.n) diff_text(b);
        else buf_s(b, "<div class=\"cnote\"><span class=\"spin\"></span></div>");
    }
    buf_s(b, "</div>");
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
            const char *name = json_str(f, "");
            if (is_image(name)) {
                buf_s(b, "<a class=\"timg\" target=\"_blank\" href=\"");
                files_url(b, name);
                buf_s(b, "\"><img alt=\"\" src=\"");
                files_url(b, name);
                buf_s(b, "\"></a>");
                continue;
            }
            buf_s(b, "<a class=\"chip\" download href=\"");
            files_url(b, name);
            buf_s(b, "\">📄 ");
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
    anchors();
    for (int t = 0; t < g_nanchors; t++)
        if (g_anchor[t] == k && !(S.busy && last)) changes_panel(b, g_turn[t]);
}

static bool is_last_assistant(const jval *m) {
    for (const jval *r = m->next; r; r = r->next)
        if (!strcmp(role_of(r), "assistant")) return false;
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
        const char *role = role_of(m);
        if (starts_turn(m)) break;
        if (!strcmp(role, "assistant")) last = k;
    }
    return last;
}

static void message(buf *b, int k, const jval *m) {
    const char *role = role_of(m);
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
    else if (is_goal(m)) {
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
    const char *role = role_of(m);
    buf_f(b, "<div id=\"m%d\" class=\"msg %s\">", k, is_note(m) || is_compact(m) || is_undo(m) || is_event(m) ? "note"
                                                    : !strcmp(role, "user") ? "user"
                                                    : !strcmp(role, "assistant") ? "ai" : "tool");
    message(b, k, m);
    if (!S.busy && S.edit_at != k && starts_turn(m) && !is_compact(m) && !is_event(m))   // edit it, or branch before it
        buf_f(b, "<div class=\"uact\"><button class=\"ibtn\" data-a=\"edit\" data-v=\"%d\" title=\"Edit\">✎</button>"
                 "<button class=\"ibtn\" data-a=\"branch\" data-v=\"%d\" title=\"Branch\">⑂</button></div>", k, k);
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
        if (!S.loading) buf_s(b, "<div class=\"empty\">⁂</div>");
        return;
    }
    int k = 0;
    for (const jval *m = S.msgs->child; m; m = m->next, k++) block(b, k, m);
}
