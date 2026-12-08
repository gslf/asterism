// The table of tools, their JSON schemas for the model, the permission check, and helpers shared by the tools.
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../os.h"
#include "tools.h"

#define STR(desc) "{\"type\":\"string\",\"description\":\"" desc "\"}"
#define INT(desc) "{\"type\":\"integer\",\"description\":\"" desc "\"}"
#define BOOL(desc) "{\"type\":\"boolean\",\"description\":\"" desc "\"}"
#define PATH STR("relative to the work folder, or absolute")

static const tool TOOLS[] = {
    {"plan",
     "Make the plan of a task that takes several steps, and keep it current: one step in_progress at a time, "
     "completed as soon as it is done. Give the whole list each time. The user sees the plan, and the turn goes on "
     "until every step is completed.",
     "{\"type\":\"object\",\"properties\":{\"steps\":{\"type\":\"array\",\"items\":{\"type\":\"object\","
     "\"properties\":{\"step\":" STR("what to do, in a few words") ",\"status\":{\"type\":\"string\",\"enum\":"
     "[\"pending\",\"in_progress\",\"completed\"]}},\"required\":[\"step\",\"status\"]}}},\"required\":[\"steps\"]}",
     RISK_NONE, NULL, tool_plan},
    {"read_file", "Read a text file. Lines come numbered; use offset and limit for long files.",
     "{\"type\":\"object\",\"properties\":{\"path\":" PATH ",\"offset\":" INT("first line, from 1")
     ",\"limit\":" INT("how many lines (default 400)") "},\"required\":[\"path\"]}",
     RISK_READ, NULL, tool_read_file},
    {"write_file", "Create or overwrite a file with the given content. Missing folders are created.",
     "{\"type\":\"object\",\"properties\":{\"path\":" PATH ",\"content\":" STR("the whole new content")
     "},\"required\":[\"path\",\"content\"]}",
     RISK_WRITE, risk_write_path, tool_write_file},
    {"edit_file",
     "Replace an exact piece of text in a file. old_text must occur exactly once unless replace_all is true: "
     "include enough surrounding lines to make it unique.",
     "{\"type\":\"object\",\"properties\":{\"path\":" PATH ",\"old_text\":" STR("text to replace, exactly as in the file")
     ",\"new_text\":" STR("replacement") ",\"replace_all\":" BOOL("replace every occurrence")
     "},\"required\":[\"path\",\"old_text\",\"new_text\"]}",
     RISK_WRITE, risk_write_path, tool_edit_file},
    {"list_files",
     "List a folder. With pattern, find the files under it whose path matches a glob (* and ? within a name, ** "
     "for any folders), e.g. **/*.c.",
     "{\"type\":\"object\",\"properties\":{\"path\":" STR("folder (default: the work folder)")
     ",\"pattern\":" STR("glob to find files") ",\"depth\":" INT("folder levels to list (default 2)") "}}",
     RISK_READ, NULL, tool_list_files},
    {"search_text", "Search the files under a folder for a regular expression (POSIX extended). Returns file:line: text.",
     "{\"type\":\"object\",\"properties\":{\"pattern\":" STR("regular expression") ",\"path\":" STR("file or folder (default: the work folder)")
     ",\"glob\":" STR("only files whose path matches, e.g. **/*.h") ",\"ignore_case\":" BOOL("ignore upper/lower case")
     "},\"required\":[\"pattern\"]}",
     RISK_READ, NULL, tool_search_text},
    {"move_path", "Move or rename a file or folder.",
     "{\"type\":\"object\",\"properties\":{\"from\":" PATH ",\"to\":" PATH "},\"required\":[\"from\",\"to\"]}",
     RISK_WRITE, risk_move_path, tool_move_path},
    {"delete_path", "Delete a file, or a folder with everything in it.",
     "{\"type\":\"object\",\"properties\":{\"path\":" PATH "},\"required\":[\"path\"]}",
     RISK_EXEC, NULL, tool_delete_path},
    {"run_command",
     "Run a shell command (bash -c) in the work folder; returns its output and exit code. It is not interactive: "
     "standard input is empty.",
     "{\"type\":\"object\",\"properties\":{\"command\":" STR("the command line")
     ",\"timeout\":" INT("seconds before it is stopped (default 120, at most 1800)") "},\"required\":[\"command\"]}",
     RISK_EXEC, NULL, tool_run_command},
    {"fetch_url", "Download a web page or file and return its text (HTML becomes plain text).",
     "{\"type\":\"object\",\"properties\":{\"url\":" STR("http or https address") "},\"required\":[\"url\"]}",
     RISK_EXEC, NULL, tool_fetch_url},
    {"notify", "Send a short message to the user's phone (Telegram) and screen, e.g. to report what a scheduled run found.",
     "{\"type\":\"object\",\"properties\":{\"text\":" STR("the message") "},\"required\":[\"text\"]}",
     RISK_READ, NULL, tool_notify},
    {"asters",
     "Manage asters, agents that run on a schedule. action list shows them; create needs name, schedule and "
     "prompt; delete needs id. Schedules: 'every 30m', 'every 2h', 'every day at 08:00', 'every mon,fri at 09:30', "
     "'every weekday at 18:00'. An optional check command runs first; with when set to fails, succeeds or changes, "
     "the aster wakes only on that result of the check.",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"create\",\"delete\"]}"
     ",\"id\":" STR("aster id, for delete") ",\"name\":" STR("short name") ",\"schedule\":" STR("when it runs")
     ",\"prompt\":" STR("what the aster does on each run") ",\"check\":" STR("shell command run before waking the model")
     ",\"when\":{\"type\":\"string\",\"enum\":[\"always\",\"fails\",\"succeeds\",\"changes\"]}},\"required\":[\"action\"]}",
     RISK_EXEC, risk_asters, tool_asters},
};

#define NTOOLS (sizeof(TOOLS) / sizeof(TOOLS[0]))

const tool *tool_find(const char *name) {
    for (size_t i = 0; i < NTOOLS; i++)
        if (!strcmp(TOOLS[i].name, name)) return &TOOLS[i];
    return NULL;
}

char *tools_json(void) {
    jw w;
    jw_init(&w);
    jw_arr(&w);
    for (size_t i = 0; i < NTOOLS; i++) {
        jw_obj(&w);
        jw_kstr(&w, "type", "function");
        jw_key(&w, "function");
        jw_obj(&w);
        jw_kstr(&w, "name", TOOLS[i].name);
        jw_kstr(&w, "description", TOOLS[i].description);
        jw_key(&w, "parameters");
        jw_raw(&w, TOOLS[i].params);
        jw_obj_end(&w);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    return w.buf;
}

tool_risk tool_risk_of(const tool *t, const tool_ctx *c, const jval *args) {
    return t->risk_of ? t->risk_of(c, args) : t->risk;
}

bool tool_needs_ok(const char *mode, tool_risk r) {
    if (r == RISK_NONE || (mode && !strcmp(mode, "full"))) return false;
    if (mode && !strcmp(mode, "auto")) return r == RISK_EXEC;
    return true;   // manual, or anything unknown
}

char *tool_summary(const char *name, const jval *args) {
    if (!strcmp(name, "plan")) return plan_summary(args);
    static const char *keys[] = {"command", "path", "from", "url", "text", "pattern", "action"};
    const char *v = NULL;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]) && !v; i++) v = json_str(json_get(args, keys[i]), NULL);
    char line[400];
    const char *to = json_str(json_get(args, "to"), NULL);
    if (v && to) snprintf(line, sizeof(line), "%s: %.150s → %.150s", name, v, to);
    else if (v) snprintf(line, sizeof(line), "%s: %.300s", name, v);
    else snprintf(line, sizeof(line), "%s", name);
    for (char *p = line; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    return strdup(line);
}

char *tool_run(const char *name, const char *args_json, const tool_ctx *c, bool *ok) {
    *ok = false;
    const tool *t = tool_find(name);
    if (!t) return tool_printf("error: there is no tool called %s", name);
    char err[128] = "";
    jval *args = args_json && *args_json ? json_parse(args_json, strlen(args_json), err, sizeof(err)) : NULL;
    if (args_json && *args_json && (!args || args->type != JOBJ)) {
        json_free(args);
        return tool_printf("error: the arguments are not a JSON object (%s)", err);
    }
    char *out = t->run(c, args, ok);
    json_free(args);
    return out;
}

/* ---------------- helpers ---------------- */

char *tool_path(const tool_ctx *c, const char *path) { return os_abspath(path && *path ? path : ".", c->workdir); }

bool tool_inside(const tool_ctx *c, const char *abs) {
    return os_inside(abs, c->workdir) || (c->files_dir && os_inside(abs, c->files_dir));
}

char *tool_printf(const char *fmt, ...) {
    va_list ap, aq;
    va_start(ap, fmt);
    va_copy(aq, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *s = malloc(n > 0 ? (size_t)n + 1 : 1);
    vsnprintf(s, n > 0 ? (size_t)n + 1 : 1, fmt, aq);
    va_end(aq);
    return s;
}

const char *arg_str(const jval *args, const char *key, const char *def) {
    const jval *v = json_get(args, key);
    return v && v->type == JSTR ? v->str : def;
}

long long arg_int(const jval *args, const char *key, long long def) {
    const jval *v = json_get(args, key);
    if (v && v->type == JSTR) return atoll(v->str);   // small models sometimes quote numbers
    return v && v->type == JNUM ? (long long)v->num : def;
}

bool arg_bool(const jval *args, const char *key, bool def) {
    const jval *v = json_get(args, key);
    if (v && v->type == JSTR) return !strcmp(v->str, "true");
    return v && v->type == JBOOL ? v->b : def;
}
