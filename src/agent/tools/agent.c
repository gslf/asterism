// Tools about the agent itself: notify the user, and manage asters.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../asters.h"
#include "../events.h"
#include "../goal.h"
#include "../mcp.h"
#include "../os.h"
#include "../telegram.h"
#include "tools.h"

char *tool_notify(const tool_ctx *c, const jval *a, bool *ok) {
    const char *text = arg_str(a, "text", NULL);
    if (!text || !*text) return tool_printf("error: text is missing");
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "notify");
    jw_kstr(&w, "session", c->session);
    jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    ev_emit(NULL, w.buf);   // every screen shows it, whatever session it has open
    jw_free(&w);
    *ok = true;
    return tg_notify(text) ? tool_printf("sent to the user's phone and screen")
                           : tool_printf("shown on the user's screen (Telegram is not set up)");
}

char *tool_ask_user(const tool_ctx *c, const jval *a, bool *ok) {
    (void)c, (void)a, (void)ok;
    return tool_printf("error: a question needs a turn with the user");
}

char *tool_goal(const tool_ctx *c, const jval *a, bool *ok) {
    const char *action = arg_str(a, "action", ""), *note = arg_str(a, "note", "");
    if (strcmp(action, "progress") && strcmp(action, "done")) return tool_printf("error: action must be progress or done");
    if (!*note) return tool_printf("error: note is missing");
    char err[96];
    if (!goal_note(c->session, !strcmp(action, "done"), note, err, sizeof(err))) return tool_printf("error: %s", err);
    *ok = true;
    return tool_printf(!strcmp(action, "done") ? "The goal is marked as reached." : "Noted.");
}

tool_risk risk_mcp(const tool_ctx *c, const jval *a) {
    return !strcmp(arg_str(a, "action", ""), "call") ? RISK_EXEC : RISK_READ;
}

char *tool_mcp(const tool_ctx *c, const jval *a, bool *ok) {
    const char *action = arg_str(a, "action", ""), *server = arg_str(a, "server", ""), *tool = arg_str(a, "tool", "");
    if (!strcmp(action, "list")) return mcp_list(c->cancel, ok);
    if (strcmp(action, "schema") && strcmp(action, "call")) return tool_printf("error: action must be list, schema or call");
    if (!*server || !*tool) return tool_printf("error: server and tool are needed");
    if (!strcmp(action, "schema")) return mcp_schema(server, tool, c->cancel, ok);
    const jval *args = json_get(a, "arguments");
    if (args && args->type != JOBJ) return tool_printf("error: arguments must be an object");
    jw w;
    jw_init(&w);
    jw_val(&w, args);
    char *out = mcp_call(server, tool, args ? w.buf : "{}", c->files_dir, c->cancel, c->picture, ok);
    jw_free(&w);
    return out;
}

tool_risk risk_asters(const tool_ctx *c, const jval *a) {
    return !strcmp(arg_str(a, "action", ""), "list") ? RISK_READ : RISK_EXEC;
}

char *tool_asters(const tool_ctx *c, const jval *a, bool *ok) {
    const char *action = arg_str(a, "action", "");
    char err[300];
    if (!strcmp(action, "list")) {
        aster *all;
        int n = asters_list(&all);
        char *out = tool_printf("%s", n ? "" : "There are no asters.");
        for (int i = 0; i < n; i++) {
            char *line = tool_printf("%s%s \"%s\" (%s, project %s, %s): %.600s%s%.300s%s%.300s\n", out, all[i].id,
                                     all[i].name, all[i].schedule, all[i].project, all[i].enabled ? "on" : "off",
                                     all[i].prompt, all[i].check[0] ? " | check: " : "", all[i].check,
                                     all[i].until[0] ? " | until: " : "", all[i].until);
            free(out);
            out = line;
        }
        asters_free(all, n);
        *ok = true;
        return out;
    }
    if (!strcmp(action, "create")) {
        jw w;   // the same fields as the API; the aster works in this session's project
        jw_init(&w);
        jw_obj(&w);
        const char *keys[] = {"name", "schedule", "prompt", "check", "when", "until"};
        for (int i = 0; i < 6; i++) if (arg_str(a, keys[i], NULL)) jw_kstr(&w, keys[i], arg_str(a, keys[i], ""));
        jw_kstr(&w, "project", c->project);
        jw_obj_end(&w);
        char perr[64], id[32];
        jval *v = json_parse(w.buf, w.len, perr, sizeof(perr));
        jw_free(&w);
        bool good = aster_set(NULL, v, id, err, sizeof(err));
        json_free(v);
        if (!good) return tool_printf("error: %s", err);
        aster x;
        aster_get(id, &x);
        char when[64] = "";
        struct tm tm;
        os_localtime(x.next_run, &tm);
        strftime(when, sizeof(when), "%Y-%m-%d %H:%M", &tm);
        aster_clear(&x);
        *ok = true;
        return tool_printf("created aster %s; first run at %s", id, when);
    }
    if (!strcmp(action, "delete")) {
        const char *id = arg_str(a, "id", "");
        if (!aster_delete(id)) return tool_printf("error: there is no aster %s", id);
        *ok = true;
        return tool_printf("deleted aster %s", id);
    }
    return tool_printf("error: action must be list, create or delete");
}
