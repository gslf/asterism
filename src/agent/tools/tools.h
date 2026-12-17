// The tools the model can call. Each tool is one entry in the table of registry.c: a name, a description and a
// JSON schema for the model, a risk for the permission check, and the function that runs it.
// To add a tool: write its run function (and risk function if it depends on the arguments), then add a line to
// the table in registry.c.
#ifndef ASTERISM_AGENT_TOOLS_H
#define ASTERISM_AGENT_TOOLS_H

#include <stdbool.h>
#include <stddef.h>

#include "../../json.h"

// What a call can do, from the least to the most dangerous. The session's permission mode decides which risks
// need the user's OK: manual asks for all of them but RISK_NONE, auto only for RISK_EXEC, full for none.
typedef enum {
    RISK_NONE,    // changes nothing but the assistant's own data: the plan, memory, skills
    RISK_READ,    // only reads, or talks to the user
    RISK_WRITE,   // creates or changes files inside the work folder
    RISK_EXEC,    // runs programs, deletes, uses the network, schedules work, or writes outside the work folder
} tool_risk;

typedef struct {
    const char *workdir;     // absolute; relative paths start here and writes inside it are RISK_WRITE
    const char *files_dir;   // the session's files folder
    const char *session;     // session id
    const char *project;     // project id
    volatile int *cancel;    // nonzero when the user stopped the turn
    bool *inspection;        // test_ui only reported the current screen
    char **picture;          // a tool that makes or reads a picture sets *picture (malloc'ed path): the model sees it
} tool_ctx;

typedef struct {
    const char *name;
    const char *description;
    const char *params;                                           // JSON schema of the arguments
    tool_risk risk;                                               // when risk_of is NULL
    tool_risk (*risk_of)(const tool_ctx *c, const jval *args);    // risk that depends on the arguments
    char *(*run)(const tool_ctx *c, const jval *args, bool *ok);  // malloc'ed result for the model
} tool;

const tool *tool_find(const char *name);
char *tools_json(bool local);   // the OpenAI "tools" array of every tool, with the skills there are now (malloc'ed)
tool_risk tool_risk_of(const tool *t, const tool_ctx *c, const jval *args);
// A one-line description of a call for approval prompts, e.g. "run_command: make test" (malloc'ed).
char *tool_summary(const char *name, const jval *args);
// Run a call. Unknown tools and bad arguments become an error text for the model; *ok says which.
char *tool_run(const char *name, const char *args_json, const tool_ctx *c, bool *ok);

// Permission check: does a call of this risk need the user's OK in this mode ("manual", "auto", "full")?
bool tool_needs_ok(const char *mode, tool_risk r);

// Helpers shared by the tools
#define TOOL_OUT_MAX (16 * 1024)   // longest result given to the model
char *tool_path(const tool_ctx *c, const char *path);   // absolute path (malloc'ed); relative to the work folder
bool tool_inside(const tool_ctx *c, const char *abs);   // inside the work folder or the session's files folder
bool tool_secret(const char *abs);                      // a place of keys or passwords, which no tool uses
char **tool_secret_places(int *n);                      // those places, absolute (free with os_free_list)
// The command judge (judge.c): true when a shell command only reads files inside the work or files folder.
bool judge_reads_only(const tool_ctx *c, const char *cmd);
const char *tool_picture_kind(const char *abs);         // "PNG" or "JPEG" for a picture the model can see, else NULL
void tool_set_picture(const tool_ctx *c, const char *abs);
char *tool_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
const char *arg_str(const jval *args, const char *key, const char *def);
long long arg_int(const jval *args, const char *key, long long def);
bool arg_bool(const jval *args, const char *key, bool def);

// The tools, by file
char *tool_read_file(const tool_ctx *c, const jval *a, bool *ok);
char *tool_write_file(const tool_ctx *c, const jval *a, bool *ok);
char *tool_edit_file(const tool_ctx *c, const jval *a, bool *ok);
char *tool_move_path(const tool_ctx *c, const jval *a, bool *ok);
char *tool_delete_path(const tool_ctx *c, const jval *a, bool *ok);
tool_risk risk_write_path(const tool_ctx *c, const jval *a);
tool_risk risk_move_path(const tool_ctx *c, const jval *a);
char *tool_list_files(const tool_ctx *c, const jval *a, bool *ok);
char *tool_search_text(const tool_ctx *c, const jval *a, bool *ok);
bool glob_match(const char *pattern, const char *path);   // *, ? and ** (any folders)
bool test_ui_available(const char *kind);
char *tool_test_ui(const tool_ctx *c, const jval *a, bool *ok);
char *tool_test_terminal(const tool_ctx *c, const jval *a, bool *ok);
tool_risk risk_test_terminal(const tool_ctx *c, const jval *a);
char *tool_run_command(const tool_ctx *c, const jval *a, bool *ok);
tool_risk risk_run_command(const tool_ctx *c, const jval *a);
char *tool_jobs(const tool_ctx *c, const jval *a, bool *ok);
char *tool_goal(const tool_ctx *c, const jval *a, bool *ok);
char *tool_mcp(const tool_ctx *c, const jval *a, bool *ok);
tool_risk risk_mcp(const tool_ctx *c, const jval *a);
char *tool_web(const tool_ctx *c, const jval *a, bool *ok);
tool_risk risk_web(const tool_ctx *c, const jval *a);
// Documents (docs.c): PDF, Word, Excel, PowerPoint, OpenDocument
typedef enum { DOC_NONE, DOC_PDF, DOC_TEXT, DOC_SHEET, DOC_SLIDES } doc_kind;
doc_kind doc_kind_of(const char *path);                                 // by its extension
char *doc_text(const tool_ctx *c, const char *abs, char **err);         // its text (malloc'ed), or NULL and *err
bool doc_make(const tool_ctx *c, const char *abs, const char *content, char **err);   // from HTML, or CSV for sheets
char *html_to_text(const char *html);                     // tags removed, entities decoded, blank runs squeezed
char *tool_notify(const tool_ctx *c, const jval *a, bool *ok);
char *tool_asters(const tool_ctx *c, const jval *a, bool *ok);
tool_risk risk_asters(const tool_ctx *c, const jval *a);
char *tool_plan(const tool_ctx *c, const jval *a, bool *ok);
char *tool_ask_user(const tool_ctx *c, const jval *a, bool *ok);   // the turn asks (run.c); here only an error
char *tool_memory(const tool_ctx *c, const jval *a, bool *ok);
char *tool_skill(const tool_ctx *c, const jval *a, bool *ok);

// The plan (plan.c). A plan is a JSON array of {step, status}; status is pending, in_progress or completed.
char *plan_json(const jval *args, char *err, size_t errlen);   // a plan call's steps, checked (malloc'ed); NULL + err
int plan_left(const jval *plan, const char **next);   // steps not completed; *next: the one in progress, or the first
const jval *plan_latest(const jval *msgs, int from, int *at);   // the last plan saved in msgs[from..], at index *at
char *plan_note(const jval *plan);       // what the model is told when it stops with steps left; NULL when done
char *plan_summary(const jval *args);    // "plan: 2/5 · Add the tests" (malloc'ed)

#endif
