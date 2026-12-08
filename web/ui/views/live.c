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
             "<button class=\"btn\" data-a=\"approve\" data-v=\"0\">Deny</button></div></div>");
}

void view_status(buf *b) {
    if (!S.busy || S.approval[0]) return;
    const char *doing = "Working";
    if (!S.saved && S.reasoning.n) doing = "Thinking";
    if (!S.saved && (S.content.n || S.ncalls)) doing = "Writing";
    for (int i = 0; i < S.ncalls; i++)
        if (!strcmp(S.calls[i].state, "running")) doing = "Running a tool";
    buf_f(b, "<span class=\"spin\"></span>%s · ", doing);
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
        if (!strcmp(role, "user") && !json_bool(json_get(m, "steer"), false) && !json_bool(json_get(m, "note"), false))
            plan = NULL;
        else if (!strcmp(role, "tool") && p && p->type == JARR) plan = p;
    }
    return plan;
}

// shown while the turn runs, and after it while steps are left
void view_plan(buf *b) {
    if (S.view != V_CHAT || S.loading) return;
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
