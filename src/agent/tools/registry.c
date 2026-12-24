// Declare model-facing tool names and generate their schemas.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../mcp.h"
#include "../os.h"
#include "../sandbox.h"
#include "../skills.h"
#include "tools.h"

#define STR(desc) "{\"type\":\"string\",\"description\":\"" desc "\"}"
#define INT(desc) "{\"type\":\"integer\",\"description\":\"" desc "\"}"
#define BOOL(desc) "{\"type\":\"boolean\",\"description\":\"" desc "\"}"
#define PATH STR("project-relative or absolute")

#define RUN_DESC "Run noninteractive Bash with pipefail. Returns output and exit status. Prefer test_ui or " \
                 "test_terminal for interactive checks."
#define RUN_PARAMS(more)                                                                                           \
    "{\"type\":\"object\",\"properties\":{\"command\":" STR("command line")                                        \
    ",\"timeout\":" INT("seconds, default/max 120/1800 or 3600/86400 in background")                                \
    ",\"background\":" BOOL("notify on completion, for servers or long builds")                                     \
    more ",\"required\":[\"command\"]}"
#define RUN_SANDBOXED RUN_DESC " Sandbox writes only project and session files, private /tmp, network off by " \
                               "default. Request outside_sandbox only if blocked."
#define UI_PARAMS(kinds) \
     "{\"type\":\"object\",\"properties\":{\"kind\":{\"type\":\"string\",\"enum\":" kinds "}," \
     "\"path\":" STR("web file, default index.html") ",\"command\":" STR("GUI/TUI program and arguments, no shell") \
     ",\"steps\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"inspect, key:Enter, text:abc, " \
     "click:x,y, click:#id, tap:canvas, wait:ms, expect:text, assert:JS, changed, exit:0 (GUI/TUI)\"}," \
     "\"width\":{\"type\":\"integer\"},\"height\":{\"type\":\"integer\"},\"screenshot\":{\"type\":\"boolean\"}}," \
     "\"required\":[\"steps\"]}"
#define SKILL_PARAMS(extra_actions, extra_required) \
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"use\",\"create\"" extra_actions "]}" \
     ",\"name\":" STR("the skill's name: lowercase words joined by -") ",\"description\":" STR("when to use it, in one line") \
     ",\"instructions\":" STR("the steps, commands and files that work, in Markdown") "},\"required\":[\"action\"" extra_required "]}"
#define SKILL_DESC "Use a skill by name when relevant. Create one with description and instructions on request. "

static const tool TOOLS[] = {
    {"plan",
     "Give the complete short plan for complex tasks. Keep one step active. Mark finished steps completed "
     "before concluding.",
     "{\"type\":\"object\",\"properties\":{\"steps\":{\"type\":\"array\",\"items\":{\"type\":\"object\","
     "\"properties\":{\"step\":" STR("what to do, in a few words") ",\"status\":{\"type\":\"string\",\"enum\":"
     "[\"pending\",\"in_progress\",\"completed\"]}},\"required\":[\"step\",\"status\"]}}},\"required\":[\"steps\"]}",
     RISK_NONE, NULL, tool_plan},
    {"ask_user",
     "Ask for a missing decision only the user can make. Wait for their reply.",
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
     "Replace exact text. Include enough context to match once unless replace_all is true.",
     "{\"type\":\"object\",\"properties\":{\"path\":" PATH ",\"old_text\":" STR("text to replace, exactly as in the file")
     ",\"new_text\":" STR("replacement") ",\"replace_all\":" BOOL("replace every occurrence")
     "},\"required\":[\"path\",\"old_text\",\"new_text\"]}",
     RISK_WRITE, risk_write_path, tool_edit_file},
    {"list_files",
     "List a folder or find matching paths with a glob, e.g. **/*.c.",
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
    {"test_ui",
     "Test a local web game/page in Chromium, GUI in a private desktop or TUI in tmux. Offline, read-only project. "
     "Start with [inspect] for visible text and controls or send inputs and end with a check. Checks retry for 3s. Cleanup is automatic, omit quit keys. "
     "expect reads visible text (GUI OCR), assert is a boolean JS expression. For touch use tap, not click (mouse).",
     UI_PARAMS("[\"web\",\"gui\",\"tui\"]"), RISK_WRITE, NULL, tool_test_ui},
    {"test_terminal",
     "Check one console program (command, send, expect) or two peers on loopback. Peer starts first. Send "
     "from command, reply from peer with distinct text. Checks both directions. No shell.",
     "{\"type\":\"object\",\"properties\":{\"command\":" STR("program and arguments")
     ",\"peer\":" STR("optional second program and arguments")
     ",\"send\":" STR("one line to type into command, Enter added")
     ",\"expect\":" STR("text to see in peer (default: send) or in command when alone")
     ",\"reply\":" STR("optional line to type into peer and verify in command")
     "},\"required\":[\"command\",\"send\"]}", RISK_EXEC, risk_test_terminal, tool_test_terminal},
    {"jobs", "The background commands of this session: action list shows them, action stop ends one by its number.",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"stop\"]},\"id\":"
     INT("the number of the command, for stop") "},\"required\":[\"action\"]}",
     RISK_NONE, NULL, tool_jobs},
    {"goal",
     "Report progress on a user-set goal. Use done only when the entire goal is verified.",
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
     "Search by query, fetch text by URL, render JavaScript, or take a screenshot of a URL or file. Use "
     "test_ui to interact with local apps.",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"search\",\"fetch\",\"render\","
     "\"screenshot\"]},\"query\":" STR("what to search for") ",\"url\":" STR("http or https address, or a path")
     ",\"width\":" INT("screenshot width, default 1280") ",\"height\":" INT("screenshot height, default 800")
     "},\"required\":[\"action\"]}",
     RISK_EXEC, risk_web, tool_web},
    {"notify", "Send a short message to the user's phone (Telegram) and screen, e.g. to report what a scheduled run found.",
     "{\"type\":\"object\",\"properties\":{\"text\":" STR("the message") "},\"required\":[\"text\"]}",
     RISK_READ, NULL, tool_notify},
    {"asters",
     "Schedule agents. Create with name, prompt and schedule like 'every 30m', 'every 2h' or 'every "
     "mon,fri at 09:30'. Optional check gates runs via when. Delete by id.",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"create\",\"delete\"]}"
     ",\"id\":" STR("aster id, for delete") ",\"name\":" STR("short name") ",\"schedule\":" STR("when it runs")
     ",\"prompt\":" STR("what the aster does on each run") ",\"check\":" STR("shell command run before waking the model")
     ",\"until\":" STR("shell command; when it succeeds the aster stops")
     ",\"when\":{\"type\":\"string\",\"enum\":[\"always\",\"fails\",\"succeeds\",\"changes\"]}},\"required\":[\"action\"]}",
     RISK_EXEC, risk_asters, tool_asters},
    {"memory",
     "Save text at session, project (default) or global scope. Link relevant files to track changes. Rules "
     "persist across sessions. Search by query or delete by id.",
     "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"save\",\"search\",\"list\",\"delete\"]}"
     ",\"text\":" STR("what to remember") ",\"scope\":{\"type\":\"string\",\"enum\":[\"session\",\"project\",\"global\"]}"
     ",\"rule\":" BOOL("a standing instruction of the user") ",\"files\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}"
     ",\"query\":" STR("words to find") ",\"id\":" STR("memory id, for delete") "},\"required\":[\"action\"]}",
     RISK_NONE, NULL, tool_memory},
    {"skill", SKILL_DESC,
     SKILL_PARAMS("", ",\"name\""),
     RISK_NONE, NULL, tool_skill},
};

#define NTOOLS (sizeof(TOOLS) / sizeof(TOOLS[0]))

const tool *tool_find(const char *name) {
    for (size_t i = 0; i < NTOOLS; i++)
        if (!strcmp(TOOLS[i].name, name)) return &TOOLS[i];
    return NULL;
}

char *tools_json(bool local) {
    jw w;
    jw_init(&w);
    jw_arr(&w);
    const bool sandbox = sandbox_ready();
    char *skills = local ? skills_names() : skills_lines();   // the skills there are: their list changes rarely, so the prefix stays the same
    char *skill_desc = tool_printf("%s%s%s", local ? "List for details. Create only on request. " : SKILL_DESC,
                                   skills ? "The skills: " : "There are no skills yet.",
                                   skills ? skills : "");
    free(skills);
    const bool mcp = mcp_configured();   // without servers the tool is left out
    for (size_t i = 0; i < NTOOLS; i++) {
        if (TOOLS[i].run == tool_test_ui && !test_ui_available(NULL)) continue;
        if (TOOLS[i].run == tool_test_terminal && !os_exists("/usr/bin/python3")) continue;
        if (TOOLS[i].run == tool_mcp && !mcp) continue;
        const bool run = sandbox && TOOLS[i].run == tool_run_command;
        jw_obj(&w);
        jw_kstr(&w, "type", "function");
        jw_key(&w, "function");
        jw_obj(&w);
        jw_kstr(&w, "name", TOOLS[i].name);
        jw_kstr(&w, "description", run ? RUN_SANDBOXED : TOOLS[i].run == tool_skill ? skill_desc : TOOLS[i].description);
        jw_key(&w, "parameters");
        if (local && TOOLS[i].run == tool_skill) {
            jw_raw(&w, SKILL_PARAMS(",\"list\"", ""));
        } else if (TOOLS[i].run == tool_test_ui) {
            // Expose only installed backends, even when just tmux is present.
            const char *kinds[] = {"web", "gui", "tui"};
            jw kinds_json;
            jw_init(&kinds_json);
            jw_arr(&kinds_json);
            for (int j = 0; j < 3; j++) if (test_ui_available(kinds[j])) jw_str(&kinds_json, kinds[j]);
            jw_arr_end(&kinds_json);
            char *params = tool_printf(UI_PARAMS("%s"), kinds_json.buf);
            jw_raw(&w, params);
            free(params);
            jw_free(&kinds_json);
        } else jw_raw(&w, run ? RUN_PARAMS(",\"outside_sandbox\":" BOOL("run on the system as it is (asks the user)") "}")
                       : TOOLS[i].params);
        jw_obj_end(&w);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    free(skill_desc);
    return w.buf;
}
