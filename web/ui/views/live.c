// The turn in progress: the reply as it is written, the call the user must allow, the messages waiting for the
// next step, the working line, errors, and the plan above the message box.
#include <stdio.h>
#include <string.h>

#include "../text/fmt.h"
#include "../text/md.h"
#include "views.h"

static const char *risk_text(const char *risk) {
    if (!strcmp(risk, "exec")) return "runs a program or reaches outside the work folder";
    if (!strcmp(risk, "write")) return "changes files in the work folder";
    if (!strcmp(risk, "read")) return "reads";
    return "";
}

static void approval(buf *b) {
    buf_s(b, "<div class=\"approval\"><div class=\"ahead\">Allow <b>");
    buf_esc(b, S.approval_tool[0] ? S.approval_tool : "this call");
    buf_s(b, "</b>?");
    if (S.approval_risk[0]) {
        buf_f(b, " <span class=\"risk %s\">", strcmp(S.approval_risk, "exec") ? "low" : "high");
        buf_esc(b, risk_text(S.approval_risk));
        buf_s(b, "</span>");
    }
    buf_s(b, "</div><pre>");
    buf_esc(b, buf_str(&S.approval_summary));
    buf_s(b, "</pre><div class=\"abtn\"><button class=\"btn primary\" data-a=\"approve\" data-v=\"1\">Allow</button>"
             "<button class=\"btn\" data-a=\"approve\" data-v=\"2\">Always</button>"
             "<button class=\"btn\" data-a=\"approve\" data-v=\"0\">Deny</button></div></div>");
}

// the file a call being written is about: its "path" argument as far as it came, without folders
static bool call_path(const char *args, char *out, size_t n) {
    const char *k = strstr(args, "\"path\"");
    if (!k) return false;
    k = strchr(k + 6, '"');
    if (!k) return false;
    size_t j = 0;
    const char *p = k + 1;
    for (; *p && *p != '"'; p++) {
        if (*p == '\\' && p[1]) p++;
        if (*p == '/') j = 0;
        else if (j + 1 < n) out[j++] = *p;
    }
    out[j] = 0;
    return *p == '"' && j > 0;   // the whole path came
}

static void question(buf *b) {
    buf_s(b, "<div class=\"approval question\"><div class=\"ahead\">");
    buf_esc(b, buf_str(&S.question_text));
    buf_s(b, "</div><div class=\"abtn\">");
    int k = 0;
    for (const jval *o = S.question_options ? S.question_options->child : NULL; o; o = o->next, k++) {
        buf_f(b, "<button class=\"btn%s\" data-a=\"answer\" data-v=\"%d\">", k ? "" : " primary", k);
        buf_esc(b, json_str(o, ""));
        buf_s(b, "</button>");
    }
    buf_s(b, "</div></div>");
}

void view_status(buf *b) {
    if (!S.busy || S.approval[0] || S.question[0]) return;
    buf_s(b, "<span class=\"spin\"></span>");
    const bool text = !S.saved && (S.reasoning.n || S.content.n || S.ncalls);
    if (S.read_total > 0 && !text) {   // the engine reads the prompt
        const int pct = (int)(100.0 * S.read_done / S.read_total);
        buf_f(b, "Reading the prompt %d%%", pct);
        if (S.read_done > 0) {
            const double left = S.read_secs * (S.read_total - S.read_done) / S.read_done - (now_s() - S.read_at);
            buf_s(b, " · ");
            fmt_secs(b, left > 1 ? left : 1, false);
            buf_s(b, " left");
        }
        return;
    }
    const live_call *w = NULL;
    const char *doing = "Working";
    if (!S.saved && S.reasoning.n) doing = "Thinking";
    if (!S.saved && (S.content.n || S.ncalls)) doing = "Writing";
    for (int i = 0; i < S.ncalls; i++) {
        if (!strcmp(S.calls[i].state, "running")) doing = "Running a tool";
        if (!S.saved && !strcmp(S.calls[i].state, "writing")) w = &S.calls[i];
    }
    if (S.compacting) doing = "Compacting the context";
    char name[160];
    if (w && !strcmp(doing, "Writing") && call_path(buf_str(&w->args), name, sizeof(name))) {
        buf_s(b, "Writing ");
        buf_esc(b, name);
        buf_s(b, " · ");
        fmt_size(b, (double)w->args.n);
        return;
    }
    buf_f(b, "%s · ", doing);
    fmt_secs(b, now_s() - S.started, false);
}

void view_live(buf *b) {
    const bool text = !S.saved && (S.reasoning.n || S.content.n || S.ncalls);
    if (S.busy && text) {
        buf_s(b, "<div class=\"msg ai\">");
        if (S.reasoning.n) {   // open while it thinks; its end stays in view (data-end) unless the user scrolls up
            buf_f(b, "<details class=\"think\" data-k=\"lr%lld\"%s><summary>%s</summary><div class=\"tbody\" "
                     "data-s=\"lr\" data-end>",
                  (long long)S.started, S.content.n || S.ncalls ? "" : " open", S.content.n || S.ncalls ? "Reasoning" : "Thinking…");
            buf_esc(b, buf_str(&S.reasoning));
            buf_s(b, "</div></details>");
        }
        if (S.content.n) {
            buf_s(b, "<div class=\"bubble md\">");
            md_render(b, buf_str(&S.content));
            buf_s(b, "</div>");
        }
        for (int i = 0; i < S.ncalls; i++) {
            char key[16];
            snprintf(key, sizeof(key), "lc%d", i);
            tool_card(b, key, S.calls[i].name, buf_str(&S.calls[i].args), S.calls[i].state[0] ? S.calls[i].state : "writing", NULL);
        }
        buf_s(b, "</div>");
    }
    if (S.busy && S.approval[0]) approval(b);
    if (S.busy && S.question[0]) question(b);
    for (const jval *m = S.queued ? S.queued->child : NULL; m; m = m->next) {
        buf_s(b, "<div class=\"msg user queued\">");
        view_user(b, m);
        buf_s(b, "<div class=\"qtag\">queued</div></div>");
    }
    buf_s(b, "<div id=\"lstat\" class=\"lstat\">");
    view_status(b);
    buf_s(b, "</div>");
    if (S.err[0]) {
        buf_s(b, "<div class=\"merr\">");
        buf_esc(b, S.err);
        buf_s(b, "</div>");
    }
}

/* ---------------- the plan ---------------- */

void plan_steps(buf *b, const jval *plan) {
    buf_s(b, "<ol class=\"steps\">");
    for (const jval *s = plan->child; s; s = s->next) {
        const char *st = json_str(json_get(s, "status"), "");
        const char *cls = !strcmp(st, "completed") ? "done" : !strcmp(st, "in_progress") ? "now" : "todo";
        buf_f(b, "<li class=\"%s\"><span class=\"mark\"></span>", cls);
        buf_esc(b, json_str(json_get(s, "step"), ""));
        buf_s(b, "</li>");
    }
    buf_s(b, "</ol>");
}

// the last plan saved after the message that started the turn (messages written during it do not start one)
static const jval *turn_plan(void) {
    const jval *plan = NULL;
    for (const jval *m = S.msgs ? S.msgs->child : NULL; m; m = m->next) {
        const char *role = json_str(json_get(m, "role"), "");
        const jval *p = json_get(m, "plan");
        if (!strcmp(role, "user") && !json_bool(json_get(m, "steer"), false) && !json_bool(json_get(m, "note"), false) &&
            (!json_bool(json_get(m, "compact"), false) || json_bool(json_get(m, "goal"), false)))
            plan = NULL;
        else if (!strcmp(role, "tool") && p && p->type == JARR) plan = p;
    }
    return plan;
}

// the session's long goal: its text, step and state, with what can be done to it
static void goal_bar(buf *b) {
    const char *state = json_str(json_get(S.goal, "state"), "");
    const char *why = json_str(json_get(S.goal, "why"), "");
    const bool running = !strcmp(state, "running"), done = !strcmp(state, "done");
    buf_f(b, "<div class=\"goalbar %s\"><span class=\"gi\">◎</span><span class=\"gt\" title=\"", state);
    buf_esc(b, json_str(json_get(S.goal, "text"), ""));
    buf_s(b, "\">");
    buf_esc(b, json_str(json_get(S.goal, "text"), ""));
    buf_f(b, "</span><span class=\"gs\">step %d · %s", (int)json_num(json_get(S.goal, "step"), 0),
          running ? "running" : done ? "reached" : "paused");
    if (!running && !done && *why) {
        buf_s(b, " · ");
        buf_esc(b, why);
    }
    buf_s(b, "</span>");
    if (running) buf_s(b, "<button class=\"btn\" data-a=\"goal\" data-v=\"pause\">Pause</button>");
    else if (!done) buf_s(b, "<button class=\"btn\" data-a=\"goal\" data-v=\"resume\">Resume</button>");
    buf_s(b, "<button class=\"btn\" data-a=\"goal\" data-v=\"drop\" title=\"Drop the goal\">✕</button></div>");
}

// the goal, then the plan: shown while the turn runs, and after it while steps are left
void view_plan(buf *b) {
    if (S.view != V_CHAT || S.loading) return;
    if (S.goal) goal_bar(b);
    const jval *plan = turn_plan();
    if (!plan || !plan->len) return;
    int done = 0;
    for (const jval *s = plan->child; s; s = s->next) done += !strcmp(json_str(json_get(s, "status"), ""), "completed");
    if (!S.busy && done == (int)plan->len) return;
    buf_f(b, "<div class=\"plan%s\"><div class=\"phead\">Plan <span>%d/%d</span></div><div class=\"pbody\" data-s=\"plan\" data-to=\".now\">",
          S.busy ? " busy" : "", done, (int)plan->len);
    plan_steps(b, plan);
    buf_s(b, "</div></div>");
}
