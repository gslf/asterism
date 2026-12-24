// The sidebar: the projects with their sessions, and the model state.
#include <string.h>

#include "../text/buf.h"
#include "views.h"

#define SHOWN 6   // sessions shown per project before "Show all"

static void session_row(buf *b, const jval *s) {
    const char *id = json_str(json_get(s, "id"), "");
    const char *title = json_str(json_get(s, "title"), "");
    const bool active = !strcmp(id, S.cur);
    buf_f(b, "<div class=\"conv%s\"><button class=\"session-link\" data-a=\"open\" data-v=\"", active ? " active" : "");
    buf_esc(b, id);
    buf_s(b, "\" title=\"");
    buf_esc(b, title);
    buf_s(b, active ? "\" aria-current=\"true\"><span class=\"t\">" : "\"><span class=\"t\">");
    buf_esc(b, *title ? title : "New session");   // an aster's runs are titled "⁂ name · date"
    buf_s(b, "</span>");
    if (idset_has(&S.waiting, id)) buf_s(b, "<span class=\"need\" title=\"Waiting for you\">!</span>");
    else if (idset_has(&S.running, id)) buf_s(b, "<span class=\"dot busy\" title=\"Working\"></span>");
    buf_s(b, "</button><button class=\"del\" data-a=\"del-session\" data-v=\"");
    buf_esc(b, id);
    buf_s(b, "\" title=\"Delete session\" aria-label=\"Delete session\"><svg class=\"ico\" aria-hidden=\"true\">"
             "<use href=\"#i-trash\"/></svg></button></div>");
}

static void project_block(buf *b, const jval *p) {
    const char *pid = json_str(json_get(p, "id"), "");
    const char *name = json_str(json_get(p, "name"), "");
    const char *folder = json_str(json_get(p, "folder"), "");
    const bool folded = idset_has(&S.folded, pid), all = idset_has(&S.unfolded, pid);
    int n = project_session_count(pid);
    buf_f(b, "<div class=\"proj\"><div class=\"prow\"><button class=\"fold\" aria-expanded=\"%s\" data-a=\"fold\" data-v=\"",
          folded ? "false" : "true");
    buf_esc(b, pid);
    if (*folder) {
        buf_s(b, "\" title=\"");
        buf_esc(b, folder);
    }
    buf_s(b, "\"><svg class=\"ico caret\" viewBox=\"0 0 24 24\"><path d=\"m6 9 6 6 6-6\"/></svg>"
             "<span class=\"pname\">");
    buf_esc(b, name);
    buf_s(b, "</span></button><button class=\"plain\" data-a=\"project-edit\" data-v=\"");
    buf_esc(b, pid);
    buf_s(b, "\" title=\"Project settings\" aria-label=\"Project settings\"><svg class=\"ico\"><use href=\"#i-gear\"/></svg></button>"
             "<button class=\"plain\" data-a=\"new\" data-v=\"");
    buf_esc(b, pid);
    buf_s(b, "\" title=\"New session\" aria-label=\"New session\"><svg class=\"ico\"><use href=\"#i-plus\"/></svg></button></div>");
    if (!folded) {
        if (!S.cur[0] && !strcmp(S.draft_project, pid))
            buf_s(b, "<div class=\"conv active draft\"><button class=\"session-link\" data-a=\"resume\">New session</button></div>");
        int shown = 0;
        for (const jval *s = S.sessions ? S.sessions->child : NULL; s; s = s->next) {
            if (strcmp(json_str(json_get(s, "project"), ""), pid)) continue;
            const bool open = !strcmp(json_str(json_get(s, "id"), ""), S.cur);
            if (shown >= SHOWN && !all && !open) continue;
            session_row(b, s);
            shown++;
        }
        if (n > SHOWN) {
            buf_s(b, "<button class=\"more\" data-a=\"unfold\" data-v=\"");
            buf_esc(b, pid);
            if (all) buf_s(b, "\">Show fewer</button>");
            else buf_f(b, "\">Show all %d</button>", n);
        }
    }
    buf_s(b, "</div>");
}

void view_side(buf *b) {
    for (const jval *p = json_get(S.st, "projects") ? json_get(S.st, "projects")->child : NULL; p; p = p->next)
        project_block(b, p);
    buf_s(b, "<button class=\"addproj\" data-a=\"project-new\"><svg class=\"ico\" viewBox=\"0 0 24 24\"><use href=\"#i-folder\"/>"
             "<path d=\"M9 13.5h6M12 10.5v6\"/></svg>New project</button>");
}

static void signal_row(buf *b, const char *label, const char *name, const char *state, int pct) {
    bool loading = !strcmp(state, "loading") || !strcmp(state, "installing") || !strcmp(state, "initializing");
    bool ready = !strcmp(state, "ready");
    const char *text = ready ? "Ready" : !strcmp(state, "installing") ? "Installing" :
        !strcmp(state, "initializing") ? "Initializing" : loading ? "Loading" :
        !strcmp(state, "offline") ? "Offline" : !strcmp(state, "failed") ? "Failed" : *name ? "Not loaded" : "Not selected";
    buf_f(b, "<div class=\"signal\"><span>%s</span><span class=\"lamp %s\">", label,
          ready ? "green" : loading ? "yellow" : "red");
    if (loading && pct >= 0) buf_f(b, "Weights %d%%", pct);
    else buf_s(b, text);
    buf_s(b, "</span></div>");
}

static void status(buf *b) {
    const jval *r = S.readiness ? S.readiness : json_get(S.st, "readiness");
    const char *engine = json_str(json_get(r, "engine"), json_str(json_get(S.st, "inference_engine"), ""));
    const char *model = json_str(json_get(r, "model"), json_str(json_get(S.st, "model_id"), ""));
    const char *es = json_str(json_get(r, "engine_state"), "unloaded");
    const char *ms = json_str(json_get(r, "model_state"), "unloaded");
    bool activating = json_bool(json_get(r, "activating"), false);
    // In Settings, show a pending selection without claiming it is loaded.
    // Once activation starts, follow the server, including any rollback.
    if (!activating && S.view == V_SETTINGS && (*S.inference_engine || *S.model_id || !*engine || !strcmp(engine, "setup"))) {
        const char *selected = engine;
        const jval *choice = inference_choice(&selected);
        if (choice) {
            const char *id = json_str(json_get(choice, "id"), "");
            if (strcmp(selected, engine)) es = ms = "unloaded";
            else if (strcmp(id, model)) ms = "unloaded";
            engine = selected;
            model = id;
        }
    }
    if (activating && !strcmp(es, "unloaded")) es = "loading";
    if (activating && !strcmp(ms, "unloaded")) ms = "loading";
    if (S.offline || S.readiness_down) es = ms = "offline";
    signal_row(b, "Engine", engine, es, -1);
    signal_row(b, "Model", model, ms, (int)json_int(json_get(r, "weights_percent"), -1));
}

void view_card(buf *b) {
    if (!S.st) {
        const char *state = S.offline ? "offline" : "loading";
        signal_row(b, "Engine", "", state, -1);
        signal_row(b, "Model", "", state, -1);
    } else status(b);
}
