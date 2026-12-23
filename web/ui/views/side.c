// The sidebar: the projects with their sessions, the views, and the model card.
#include <string.h>

#include "../text/buf.h"
#include "views.h"

#define SHOWN 6   // sessions shown per project before "Show all"

static const char *LOGO =
    "<svg viewBox=\"0 0 24 24\" aria-hidden=\"true\"><g fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.9\" "
    "stroke-linecap=\"round\"><path id=\"mark\" d=\"M12 3.7v7.2M8.88 5.5l6.24 3.6M8.88 9.1l6.24-3.6\"/>"
    "<use href=\"#mark\" x=\"-5.4\" y=\"9.35\"/><use href=\"#mark\" x=\"5.4\" y=\"9.35\"/></g></svg>";

static void session_row(buf *b, const jval *s) {
    const char *id = json_str(json_get(s, "id"), "");
    const char *title = json_str(json_get(s, "title"), "");
    const bool active = S.view == V_CHAT && !strcmp(id, S.cur);
    buf_f(b, "<div class=\"conv%s\" data-a=\"open\" data-v=\"", active ? " active" : "");
    buf_esc(b, id);
    buf_s(b, "\" title=\"");
    buf_esc(b, title);
    buf_s(b, "\"><span class=\"t\">");
    buf_esc(b, *title ? title : "New session");   // an aster's runs are titled "⁂ name · date"
    buf_s(b, "</span>");
    if (idset_has(&S.waiting, id)) buf_s(b, "<span class=\"need\" title=\"Waiting for you\">!</span>");
    else if (idset_has(&S.running, id)) buf_s(b, "<span class=\"dot busy\" title=\"Working\"></span>");
    buf_s(b, "<button class=\"del\" data-a=\"del-session\" data-v=\"");
    buf_esc(b, id);
    buf_s(b, "\" title=\"Delete\">✕</button></div>");
}

static void project_block(buf *b, const jval *p) {
    const char *pid = json_str(json_get(p, "id"), "");
    const char *name = json_str(json_get(p, "name"), "");
    const char *folder = json_str(json_get(p, "folder"), "");
    const bool folded = idset_has(&S.folded, pid), all = idset_has(&S.unfolded, pid);
    int n = 0;
    for (const jval *s = S.sessions ? S.sessions->child : NULL; s; s = s->next)
        n += !strcmp(json_str(json_get(s, "project"), ""), pid);
    buf_s(b, "<div class=\"proj\"><div class=\"prow\" data-a=\"fold\" data-v=\"");
    buf_esc(b, pid);
    if (*folder) {
        buf_s(b, "\" title=\"");
        buf_esc(b, folder);
    }
    buf_f(b, "\"><span class=\"caret\">%s</span><span class=\"pname\">", folded ? "▸" : "▾");
    buf_esc(b, name);
    buf_s(b, "</span><span class=\"pact\"><button data-a=\"new\" data-v=\"");
    buf_esc(b, pid);
    buf_s(b, "\" title=\"New session\">+</button><button data-a=\"project-edit\" data-v=\"");
    buf_esc(b, pid);
    buf_s(b, "\" title=\"Project settings\">⚙</button></span></div>");
    if (!folded) {
        if (S.view == V_CHAT && !S.cur[0] && !strcmp(S.draft_project, pid))
            buf_s(b, "<div class=\"conv active draft\"><span class=\"t\">New session</span></div>");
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

static void nav(buf *b, const char *v, view_id id, const char *icon, const char *label) {
    buf_f(b, "<button class=\"nav%s\" data-a=\"view\" data-v=\"%s\"><span class=\"ni\">%s</span>%s</button>",
          S.view == id ? " active" : "", v, icon, label);
}

static void navigation(buf *b) {
    buf_s(b, "<button class=\"newchat\" data-a=\"new\" data-v=\"chat\">+ New chat</button><div class=\"tree\">");
    for (const jval *p = json_get(S.st, "projects") ? json_get(S.st, "projects")->child : NULL; p; p = p->next)
        project_block(b, p);
    buf_s(b, "<button class=\"addproj\" data-a=\"project-new\">+ New project</button></div><div class=\"navs\">");
    nav(b, "chat", V_CHAT, "💬", "Chat");
    nav(b, "search", V_SEARCH, "🔍", "Search");
    nav(b, "asters", V_ASTERS, "⁂", "Asters");
    nav(b, "explore", V_EXPLORE, "⑂", "Explorer");
    nav(b, "monitor", V_MONITOR, "📈", "Monitor");
    nav(b, "api", V_API, "⇄", "API");
    nav(b, "settings", V_SETTINGS, "⚙", "Settings");
    buf_s(b, "</div>");
}

void view_side(buf *b) {
    buf_f(b, "<div class=\"brand\">%sasterism</div>", LOGO);
    if (S.setup) {
        buf_s(b, "<div class=\"grow\"></div>");
        nav(b, "api", V_API, "⇄", "API");
        nav(b, "settings", V_SETTINGS, "⚙", "Settings");
    } else navigation(b);
    if (S.view != V_SETTINGS) {
        buf_s(b, "<div id=\"side-downloads\" data-s=\"transfer-list\">");
        view_downloads(b);
        buf_s(b, "</div>");
    }
    buf_s(b, "<div class=\"modelcard\" id=\"card\">");
    view_card(b);
    buf_s(b, "</div>");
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
    buf_s(b, "</span></div><b title=\"");
    buf_esc(b, name);
    buf_s(b, "\">");
    buf_esc(b, *name ? name : "—");
    buf_s(b, "</b>");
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
    if (S.offline || S.readiness_down) es = ms = "offline";
    signal_row(b, "Engine", engine, es, -1);
    signal_row(b, "Model", model, ms, (int)json_int(json_get(r, "weights_percent"), -1));
    if (S.diag && !S.diag_down && !strcmp(ms, "ready") && json_num(json_get(S.diag, "active_calls"),0) > 0) {
        double rate = json_num(json_get(S.diag, "call_tps"), S.live_tps);
        if (rate > 0) buf_f(b, "<div class=\"model-speed\">Generating · %.1f tok/s</div>", rate);
        else buf_f(b, "<div class=\"model-speed\">Active · %.1f s</div>", json_num(json_get(S.diag, "call_seconds"),0));
    }
    if (S.diag && !S.diag_down && !strcmp(ms, "ready") && !strcmp(engine, "asterism-inferenz")) {
        buf_s(b, "<div class=\"model-speed\">");
        buf_esc(b, json_str(json_get(S.diag, "state"), ""));
        buf_f(b, " · %.2f tok/s</div>", json_num(json_path(S.diag, "diag.decode_tps_8"), 0));
    }
}

// the model and the server's state, then the version of the server
void view_card(buf *b) {
    if (S.offline && !S.st) { buf_s(b, "<b>⁂ asterism</b><span class=\"dot bad\"></span>the server does not answer"); return; }
    if (!S.st) { buf_s(b, "<b>⁂ asterism</b><span class=\"dot\"></span>connecting…"); return; }
    status(b);
    buf_s(b, "<div class=\"ver\">⁂ asterism ");
    buf_esc(b, json_str(json_get(S.st, "version"), ""));
    buf_s(b, "</div>");
}
