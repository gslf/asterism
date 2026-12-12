// The table of tools, their JSON schemas for the model, the permission check, and helpers shared by the tools.
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../mcp.h"
#include "../os.h"
#include "../sandbox.h"
#include "../skills.h"
#include "../store.h"
#include "tools.h"

#define STR(desc) "{\"type\":\"string\",\"description\":\"" desc "\"}"
#define INT(desc) "{\"type\":\"integer\",\"description\":\"" desc "\"}"
#define BOOL(desc) "{\"type\":\"boolean\",\"description\":\"" desc "\"}"
#define PATH STR("relative to the work folder, or absolute")

#define RUN_DESC                                                                                                   \
    "Run a shell command (bash -c) in the work folder; returns its output and exit code. It is not interactive: "  \
    "standard input is empty."
#define RUN_PARAMS(more)                                                                                           \
    "{\"type\":\"object\",\"properties\":{\"command\":" STR("the command line")                                    \
    ",\"timeout\":" INT("seconds before it is stopped (default 120, at most 1800; in the background 3600 and 86400)") \
    ",\"background\":" BOOL("run it in the background and go on: you are told when it ends, also after this turn. "      \
                         "For servers and long builds")                                                              \
    more ",\"required\":[\"command\"]}"
// With the sandbox (sandbox.c) the command learns where it runs, and how to leave it.
#define RUN_SANDBOXED                                                                                              \
    RUN_DESC " It runs in a sandbox: it can change files only in the work folder and the files folder, /tmp is its "  \
    "own, and the network is off unless the user turned it on. With outside_sandbox it runs on the system as it is, " \
    "after the user's OK: only for what the sandbox prevents."

#define SKILL_DESC                                                                                                 \
    "Skills are instructions for one kind of task, written down before. action use: name gives its instructions "   \
    "(and its files, which you can read). action create: name, description and instructions save a new one, when "  \
    "the user asks for it. "

static const tool TOOLS[] = {
    {"plan",
     "Make the plan of a task that takes several steps, and keep it current: one step in_progress at a time, "
     "completed as soon as it is done. Give the whole list each time. The user sees the plan, and the turn goes on "
     "until every step is completed.",
     "{\"type\":\"object\",\"properties\":{\"steps\":{\"type\":\"array\",\"items\":{\"type\":\"object\","
     "\"properties\":{\"step\":" STR("what to do, in a few words") ",\"status\":{\"type\":\"string\",\"enum\":"
     "[\"pending\",\"in_progress\",\"completed\"]}},\"required\":[\"step\",\"status\"]}}},\"required\":[\"steps\"]}",
     RISK_NONE, NULL, tool_plan},
    {"ask_user",
     "Ask the user a question and wait for the answer, when you need a decision only they can make. Give the likely "
     "answers as options; they can also answer in their own words. Do not ask what the request already says.",
     "{\"type\":\"object\",\"properties\":{\"question\":" STR("the question, short") ",\"options\":{\"type\":\"array\","
     "\"items\":{\"type\":\"string\"},\"description\":\"up to 6 likely answers, each a few words\"}},"
     "\"required\":[\"question\"]}",
     RISK_NONE, NULL, tool_ask_user},
    {"read_file", "Read a text file, or the text of a PDF, Word, Excel or PowerPoint document. Lines come numbered. "
     "Without limit a long file shows its start only: use offset and limit for the rest.",
     "{\"type\":\"object\",\"properties\":{\"path\":" PATH ",\"offset\":" INT("first line, from 1")
     ",\"limit\":" INT("how many lines (default 200)") "},\"required\":[\"path\"]}",
     RISK_READ, NULL, tool_read_file},
    {"write_file", "Create or overwrite a file with the given content. Missing folders are created. A .pdf, .docx or "
     ".odt document is made from HTML content, an .xlsx or .ods spreadsheet from CSV.",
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
    {"run_command", RUN_DESC, RUN_PARAMS("}"), RISK_EXEC, risk_run_command, tool_run_command},
    {"jobs", "The background commands of this session: action list shows them, action stop ends one by its number.",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"stop\"]},\"id\":"
     INT("the number of the command, for stop") "},\"required\":[\"action\"]}",
     RISK_NONE, NULL, tool_jobs},
    {"goal",
     "Record progress on the session's long goal (the user sets it; you work on it step by step): action progress "
     "with a short note of a part you finished; action done, with a note, once the whole goal is reached and checked.",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"progress\",\"done\"]},"
     "\"note\":" STR("what was finished, in one line") "},\"required\":[\"action\",\"note\"]}",
     RISK_NONE, NULL, tool_goal},
    {"mcp",
     "Tools of the MCP servers the user set up. action list: the servers and their tools; schema: the arguments of "
     "one (server, tool); call: run it (server, tool, arguments).",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"schema\",\"call\"]},"
     "\"server\":" STR("the server's name") ",\"tool\":" STR("the tool's name") ",\"arguments\":{\"type\":\"object\","
     "\"description\":\"the tool's arguments\"}},\"required\":[\"action\"]}",
     RISK_EXEC, risk_mcp, tool_mcp},
    {"web",
     "The web. action search: find pages (query). fetch: a page or file as text (url). render: a page as text after "
     "its JavaScript ran, when fetch gives an empty page (url, or a path of a local page). screenshot: a picture of "
     "a page, saved in the files folder and shown to you (url or path, width and height in pixels), to see how it looks.",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"search\",\"fetch\",\"render\","
     "\"screenshot\"]},\"query\":" STR("what to search for") ",\"url\":" STR("http or https address, or a path")
     ",\"width\":" INT("screenshot width, default 1280") ",\"height\":" INT("screenshot height, default 800")
     "},\"required\":[\"action\"]}",
     RISK_EXEC, risk_web, tool_web},
    {"notify", "Send a short message to the user's phone (Telegram) and screen, e.g. to report what a scheduled run found.",
     "{\"type\":\"object\",\"properties\":{\"text\":" STR("the message") "},\"required\":[\"text\"]}",
     RISK_READ, NULL, tool_notify},
    {"asters",
     "Manage asters, agents that run on a schedule. action list shows them; create needs name, schedule and "
     "prompt; delete needs id. Schedules: 'every 30m', 'every 2h', 'every day at 08:00', 'every mon,fri at 09:30', "
     "'every weekday at 18:00'. An optional check command runs first; with when set to fails, succeeds or changes, "
     "the aster wakes only on that result of the check. An optional until command ends it: when it succeeds, before "
     "a run, the aster turns off (e.g. every 10m until the tests pass).",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"create\",\"delete\"]}"
     ",\"id\":" STR("aster id, for delete") ",\"name\":" STR("short name") ",\"schedule\":" STR("when it runs")
     ",\"prompt\":" STR("what the aster does on each run") ",\"check\":" STR("shell command run before waking the model")
     ",\"until\":" STR("shell command; when it succeeds the aster stops")
     ",\"when\":{\"type\":\"string\",\"enum\":[\"always\",\"fails\",\"succeeds\",\"changes\"]}},\"required\":[\"action\"]}",
     RISK_EXEC, risk_asters, tool_asters},
    {"memory",
     "Keep what is worth remembering, and find it again. action save: text; scope session (notes for this session, "
     "kept when it is summarized), project (every session of this project, the default) or global (every session); "
     "rule true for a standing instruction of the user (\"from now on...\", \"always...\", \"never...\"): rules are "
     "shown at the start of every session; files: the files a memory is about, so it can tell when they change. "
     "action search: query (words). action list. action delete: id.",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"save\",\"search\",\"list\",\"delete\"]}"
     ",\"text\":" STR("what to remember") ",\"scope\":{\"type\":\"string\",\"enum\":[\"session\",\"project\",\"global\"]}"
     ",\"rule\":" BOOL("a standing instruction of the user") ",\"files\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}"
     ",\"query\":" STR("words to find") ",\"id\":" STR("memory id, for delete") "},\"required\":[\"action\"]}",
     RISK_NONE, NULL, tool_memory},
    {"skill", SKILL_DESC,
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"use\",\"create\"]}"
     ",\"name\":" STR("the skill's name: lowercase words joined by -") ",\"description\":" STR("when to use it, in one line")
     ",\"instructions\":" STR("the steps, commands and files that work, in Markdown") "},\"required\":[\"action\",\"name\"]}",
     RISK_NONE, NULL, tool_skill},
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
    const bool sandbox = sandbox_ready();
    char *skills = skills_lines();   // the skills there are: their list changes rarely, so the prefix stays the same
    char *skill_desc = tool_printf("%s%s%s", SKILL_DESC, skills ? "The skills: " : "There are no skills yet.",
                                   skills ? skills : "");
    free(skills);
    const bool mcp = mcp_configured();   // without servers the tool is left out
    for (size_t i = 0; i < NTOOLS; i++) {
        if (TOOLS[i].run == tool_mcp && !mcp) continue;
        const bool run = sandbox && TOOLS[i].run == tool_run_command;
        jw_obj(&w);
        jw_kstr(&w, "type", "function");
        jw_key(&w, "function");
        jw_obj(&w);
        jw_kstr(&w, "name", TOOLS[i].name);
        jw_kstr(&w, "description", run ? RUN_SANDBOXED : TOOLS[i].run == tool_skill ? skill_desc : TOOLS[i].description);
        jw_key(&w, "parameters");
        jw_raw(&w, run ? RUN_PARAMS(",\"outside_sandbox\":" BOOL("run on the system as it is (asks the user)") "}")
                       : TOOLS[i].params);
        jw_obj_end(&w);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    free(skill_desc);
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
    if (!strcmp(name, "mcp") && !strcmp(arg_str(args, "action", ""), "call")) {
        jw w;
        jw_init(&w);
        jw_val(&w, json_get(args, "arguments"));
        char *s = tool_printf("mcp: %.60s/%.60s %.250s", arg_str(args, "server", ""), arg_str(args, "tool", ""), w.buf);
        jw_free(&w);
        return s;
    }
    static const char *keys[] = {"command", "path", "from", "url", "text", "pattern", "action"};
    const char *v = NULL;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]) && !v; i++) v = json_str(json_get(args, keys[i]), NULL);
    char line[400];
    const char *to = json_str(json_get(args, "to"), NULL);
    if (!strcmp(name, "run_command") && arg_bool(args, "outside_sandbox", false)) name = "run_command outside the sandbox";
    if (v && to) snprintf(line, sizeof(line), "%s: %.150s → %.150s", name, v, to);
    else if (v) snprintf(line, sizeof(line), "%s: %.300s", name, v);
    else snprintf(line, sizeof(line), "%s", name);
    for (char *p = line; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    return strdup(line);
}

// Places no tool reads or changes, in any mode: keys, passwords, cloud and browser logins, and the bot's token.
// Commands are not checked: in manual and auto mode the user sees each one.
static const char *const SECRETS[] = {
    ".ssh", ".gnupg", ".aws", ".azure", ".kube", ".docker", ".netrc", ".git-credentials", ".password-store",
    ".local/share/keyrings", ".mozilla", ".config/google-chrome", ".config/chromium", ".config/BraveSoftware",
    ".config/gh", ".config/gcloud",
};

char **tool_secret_places(int *n) {
    const size_t k = sizeof(SECRETS) / sizeof(SECRETS[0]);
    char **out = calloc(k + 2, sizeof(char *));
    *n = 0;
    const char *home = os_home();
    for (size_t i = 0; home && i < k; i++) out[(*n)++] = tool_printf("%s/%s", home, SECRETS[i]);
    if (store_root() && *store_root()) {
        char *settings = tool_printf("%s/settings.json", store_root());
        out[(*n)++] = os_abspath(settings, NULL);
        free(settings);
    }
    return out;
}

bool tool_secret(const char *abs) {
    int n;
    char **places = tool_secret_places(&n);
    bool in = false;
    for (int i = 0; i < n && !in; i++) in = os_inside(abs, places[i]);
    os_free_list(places, n);
    return in;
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
    const char *const PATH_KEYS[] = {"path", "from", "to"};
    for (int i = 0; i < 3; i++) {
        const char *p = json_str(json_get(args, PATH_KEYS[i]), NULL);
        if (!p || !*p) continue;
        char *abs = tool_path(c, p);
        const bool secret = tool_secret(abs);
        if (secret) {
            char *e = tool_printf("error: %s holds keys or passwords: no tool reads or changes it", abs);
            free(abs);
            json_free(args);
            return e;
        }
        free(abs);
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

const char *tool_picture_kind(const char *abs) {
    unsigned char head[8] = {0};
    FILE *f = fopen(abs, "rb");
    if (!f) return NULL;
    const size_t n = fread(head, 1, sizeof(head), f);
    fclose(f);
    if (n == 8 && !memcmp(head, "\x89PNG\r\n\x1a\n", 8)) return "PNG";
    if (n >= 3 && !memcmp(head, "\xff\xd8\xff", 3)) return "JPEG";
    return NULL;
}

void tool_set_picture(const tool_ctx *c, const char *abs) {
    if (!c->picture) return;
    free(*c->picture);
    *c->picture = strdup(abs);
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
