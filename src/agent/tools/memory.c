// memory and skill: what the model keeps for later (memory.c) and the instructions it wrote down before (skills.c).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../events.h"
#include "../memory.h"
#include "../skills.h"
#include "tools.h"

#define FILES_MAX 8

char *tool_memory(const tool_ctx *c, const jval *a, bool *ok) {
    const char *action = arg_str(a, "action", "");
    char *out = NULL;
    if (!strcmp(action, "save")) {
        const char *scope = arg_str(a, "scope", "project"), *text = arg_str(a, "text", "");
        char where[48];
        if (!strcmp(scope, "session")) snprintf(where, sizeof(where), "session:%s", c->session);
        else if (!strcmp(scope, "global")) snprintf(where, sizeof(where), "global");
        else if (!strcmp(scope, "project")) snprintf(where, sizeof(where), "%s", c->project);
        else return tool_printf("error: scope is session, project or global");
        if (!*text) return tool_printf("error: text is missing");
        char *files[FILES_MAX];
        int nf = 0;
        const jval *fs = json_get(a, "files");
        for (const jval *f = fs && fs->type == JARR ? fs->child : NULL; f && nf < FILES_MAX; f = f->next)
            if (f->type == JSTR && *f->str) files[nf++] = tool_path(c, f->str);
        char id[16];
        const bool rule = arg_bool(a, "rule", false);
        const bool saved = memory_save(where, text, rule, (const char *const *)files, nf, id);
        for (int i = 0; i < nf; i++) free(files[i]);
        if (!saved) return tool_printf("error: cannot save it");
        ev_changed("settings");   // the settings page lists the memories
        out = tool_printf("saved as %s%s", id, rule ? ": a rule, shown at the start of every session from now on" : "");
    } else if (!strcmp(action, "search")) out = memory_search(c->project, c->session, arg_str(a, "query", ""));
    else if (!strcmp(action, "list")) out = memory_list(c->project, c->session);
    else if (!strcmp(action, "delete")) {
        const char *id = arg_str(a, "id", "");
        char sess[48];
        snprintf(sess, sizeof(sess), "session:%s", c->session);
        if (!memory_delete(sess, id) && !memory_delete(c->project, id) && !memory_delete("global", id))
            return tool_printf("error: there is no memory %s", id);
        out = tool_printf("deleted %s", id);
        ev_changed("settings");
    } else return tool_printf("error: action is save, search, list or delete");
    *ok = true;
    return out;
}

char *tool_skill(const tool_ctx *c, const jval *a, bool *ok) {
    const char *action = arg_str(a, "action", "use"), *name = arg_str(a, "name", "");
    char err[200];
    if (!strcmp(action, "list")) {
        char *lines = skills_lines();
        *ok = true;
        return lines ? lines : tool_printf("No skills installed.");
    }
    if (!strcmp(action, "create")) {
        if (!skill_create(name, arg_str(a, "description", ""), arg_str(a, "instructions", ""), err, sizeof(err)))
            return tool_printf("error: %s", err);
        *ok = true;
        ev_changed("settings");
        return tool_printf("skill %s saved: every new session can use it", name);
    }
    char *text = skill_read(name, err, sizeof(err));
    if (!text) return tool_printf("error: %s", err);
    *ok = true;
    return text;
}
