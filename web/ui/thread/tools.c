// Render a tool call and its result together, including plans and images.
#include "internal.h"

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

bool thread_is_image(const char *path) {
    const char *dot = strrchr(path, '.');
    char e[8] = "";
    for (int i = 0; dot && dot[i + 1] && i < 7; i++) e[i] = (char)(dot[i + 1] | 0x20);   // lowercase
    static const char *const ext[] = {"png", "jpg", "jpeg", "gif", "webp"};
    for (size_t i = 0; dot && i < sizeof(ext) / sizeof(ext[0]); i++)
        if (!strcmp(e, ext[i])) return true;
    return false;
}

// a file of the session's files folder, by its name
void thread_files_url(buf *b, const char *name) {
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
        if (!f || strncmp(path, S.files_dir, f) || path[f] != '/' || !thread_is_image(path)) continue;
        buf_s(b, "<a class=\"timg\" target=\"_blank\" href=\"");
        thread_files_url(b, path + f + 1);
        buf_s(b, "\"><img alt=\"\" src=\"");
        thread_files_url(b, path + f + 1);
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
