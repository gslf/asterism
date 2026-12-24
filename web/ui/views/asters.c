// The asters view: agents that wake on a schedule, each with its last run and the next.
#include <string.h>

#include "../text/fmt.h"
#include "views.h"

static const char *project_name(const char *id) {
    return json_str(json_get(project_get(id), "name"), id);
}

static const char *when_text(const char *when) {
    if (!strcmp(when, "fails")) return "when it fails";
    if (!strcmp(when, "succeeds")) return "when it succeeds";
    if (!strcmp(when, "changes")) return "when its output changes";
    return "after every check";
}

static void aster_card(buf *b, const jval *a, double now) {
    const char *id = json_str(json_get(a, "id"), "");
    const char *check = json_str(json_get(a, "check"), "");
    const char *last = json_str(json_get(a, "last_session"), "");
    const char *prompt = json_str(json_get(a, "prompt"), "");
    const bool on = json_bool(json_get(a, "enabled"), true);
    buf_f(b, "<div class=\"aster%s\"><div class=\"arow\"><b>⁂ ", on ? "" : " off");
    buf_esc(b, json_str(json_get(a, "name"), ""));
    buf_s(b, "</b><span class=\"sched\">");
    buf_esc(b, json_str(json_get(a, "schedule"), ""));
    buf_s(b, "</span></div><div class=\"ameta\">In ");
    buf_esc(b, project_name(json_str(json_get(a, "project"), "")));
    buf_s(b, " · permissions ");
    buf_esc(b, json_str(json_get(a, "mode"), ""));
    buf_s(b, on ? " · next " : " · paused");
    if (on) fmt_when(b, json_num(json_get(a, "next_run"), 0), now);
    buf_s(b, "</div>");
    if (*check) {
        buf_s(b, "<div class=\"ameta\">Check <code>");
        buf_esc(b, check);
        buf_f(b, "</code>, wakes the model %s</div>", when_text(json_str(json_get(a, "when"), "")));
    }
    const char *until = json_str(json_get(a, "until"), "");
    if (*until) {
        buf_s(b, "<div class=\"ameta\">Until <code>");
        buf_esc(b, until);
        buf_s(b, "</code></div>");
    }
    size_t n = strlen(prompt);
    buf_s(b, "<div class=\"aprompt\">");
    buf_escn(b, prompt, n > 280 ? 280 : n);
    if (n > 280) buf_s(b, "…");
    buf_s(b, "</div><div class=\"ameta\">Last run: ");
    fmt_ago(b, json_num(json_get(a, "last_run"), 0), now);
    const char *note = json_str(json_get(a, "last_note"), "");
    if (*note) {
        buf_s(b, " — ");
        buf_esc(b, note);
    }
    buf_s(b, "</div><div class=\"abtn\">");
    buf_s(b, "<button class=\"btn\" data-a=\"aster-run\" data-v=\"");
    buf_esc(b, id);
    buf_f(b, "\"%s>Run now</button>", inference_available() ? "" : " disabled title=\"Waiting for a model\"");
    if (*last && session_get(last)) {
        buf_s(b, "<button class=\"btn\" data-a=\"open\" data-v=\"");
        buf_esc(b, last);
        buf_s(b, "\">Open last run</button>");
    }
    buf_s(b, "<button class=\"btn\" data-a=\"aster-toggle\" data-v=\"");
    buf_esc(b, id);
    buf_s(b, on ? "\">Pause</button>" : "\">Resume</button>");
    buf_s(b, "<button class=\"btn\" data-a=\"aster-edit\" data-v=\"");
    buf_esc(b, id);
    buf_s(b, "\">Edit</button></div></div>");
}

void view_asters(buf *b) {
    buf_s(b, "<div class=\"page\">");
    if (!S.asters || !S.asters->len) {
        buf_s(b, "<div class=\"aster-empty\"><svg class=\"ico\" aria-hidden=\"true\"><use href=\"#i-mark\"/></svg>"
                 "<h3>No scheduled tasks yet</h3><p>Create an aster to run a task on a schedule. "
                 "Each run opens a session in the project you choose.</p></div></div>");
        return;
    }
    const double now = now_s();
    buf_s(b, "<div class=\"asters\">");
    for (const jval *a = S.asters->child; a; a = a->next) aster_card(b, a, now);
    buf_s(b, "</div></div>");
}
