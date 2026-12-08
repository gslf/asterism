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
    RISK_NONE,    // changes nothing outside the turn: the plan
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
char *tools_json(void);                                  // the OpenAI "tools" array of every tool (malloc'ed)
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
char *tool_run_command(const tool_ctx *c, const jval *a, bool *ok);
char *tool_fetch_url(const tool_ctx *c, const jval *a, bool *ok);
char *html_to_text(const char *html);                     // tags removed, entities decoded, blank runs squeezed
char *tool_notify(const tool_ctx *c, const jval *a, bool *ok);
char *tool_asters(const tool_ctx *c, const jval *a, bool *ok);
tool_risk risk_asters(const tool_ctx *c, const jval *a);
char *tool_plan(const tool_ctx *c, const jval *a, bool *ok);

// The plan (plan.c). A plan is a JSON array of {step, status}; status is pending, in_progress or completed.
char *plan_json(const jval *args, char *err, size_t errlen);   // a plan call's steps, checked (malloc'ed); NULL + err
int plan_left(const jval *plan, const char **next);   // steps not completed; *next: the one in progress, or the first
const jval *plan_latest(const jval *msgs, int from, int *at);   // the last plan saved in msgs[from..], at index *at
char *plan_note(const jval *plan);       // what the model is told when it stops with steps left; NULL when done
char *plan_summary(const jval *args);    // "plan: 2/5 · Add the tests" (malloc'ed)

#endif
