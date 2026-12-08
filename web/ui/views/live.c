// The turn in progress: the reply as it is written, the call the user must allow, the working line and errors.
#include <stdio.h>
#include <string.h>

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
             "<button class=\"btn\" data-a=\"approve\" data-v=\"0\">Deny</button><span class=\"mu\">Permissions: ");
    buf_esc(b, mode_label(cur_value("mode")));
    buf_s(b, " (change them below the message box)</span></div></div>");
}

void view_status(buf *b) {
    if (!S.busy || S.approval[0]) return;
    const char *doing = "Working";
    for (int i = 0; i < S.ncalls; i++)
        if (!strcmp(S.calls[i].state, "running")) doing = "Running a tool";
    if (!S.saved && S.content.n) doing = "Writing";
    else if (!S.saved && S.reasoning.n) doing = "Thinking";
    int secs = (int)(now_s() - S.started);
    buf_f(b, "<span class=\"spin\"></span>%s · %d s", doing, secs < 0 ? 0 : secs);
}

void view_live(buf *b) {
    const bool text = !S.saved && (S.reasoning.n || S.content.n || S.ncalls);
    if (S.busy && text) {
        buf_s(b, "<div class=\"msg ai\">");
        if (S.reasoning.n) {
            buf_f(b, "<details class=\"think\" data-k=\"lr\"%s><summary>%s</summary><div class=\"tbody\">",
                  S.content.n || S.ncalls ? "" : " open", S.content.n || S.ncalls ? "Reasoning" : "Thinking…");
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
    buf_s(b, "<div id=\"lstat\" class=\"lstat\">");
    view_status(b);
    buf_s(b, "</div>");
    if (S.err[0]) {
        buf_s(b, "<div class=\"merr\">");
        buf_esc(b, S.err);
        buf_s(b, "</div>");
    }
}
