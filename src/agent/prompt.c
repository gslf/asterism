// The request to the model: the system text, the session's messages that fit the context, and the tools.
// The engine reuses what it already read when a prompt starts the same way:
// - the system text and the tools are the same for every session, so a new session (an aster's run too) starts
//   after them; what belongs to one session (its folders, its date) goes in front of its first user message;
// - within a session the prompt only grows at the end (messages are appended, the reasoning goes back with each
//   reply); trimming the oldest messages is rare.
#define _GNU_SOURCE
#include "prompt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "os.h"
#include "tools/tools.h"

#define REPLY_RESERVE 8192     // tokens of the context left for the reply

char *prompt_system(void) {
    return tool_printf(
        "You are ⁂ asterism, an assistant that runs on the user's own computer (%s). Your tools read and change "
        "files, run commands, fetch web pages, message the user's phone and schedule asters (agents that run on "
        "their own at set times).\nThe conversation starts with its context: the project, the work folder where "
        "relative paths start, and the session's files folder (attachments, and files you make for the user).\n"
        "Work carefully: read before you change something, check what your commands did, and say plainly what you "
        "did and what is left. If the user does not allow a tool call, do not try to reach the same result another "
        "way; ask instead.\nFor a task that takes several steps, first make a plan with the plan tool, then do every "
        "step in order and mark each one as you go. A question or a small task needs no plan.\nThe user may write "
        "while you work: their new message comes after the results of your calls. Follow it.",
        os_name());
}

char *prompt_context(const session_info *s, const project *p, const char *workdir, const char *files) {
    char when[96];
    struct tm tm;
    os_localtime(s->created, &tm);
    strftime(when, sizeof(when), "%A %d %B %Y, %H:%M", &tm);
    if (p->folder[0])
        return tool_printf("[Session context: project %s, work folder %s. Files folder %s. Started on %s.]", p->name,
                           workdir, files, when);
    return tool_printf("[Session context: no project folder; relative paths start in the files folder %s. Started on %s.]",
                       files, when);
}

static size_t msg_size(const jval *m) {
    size_t n = 64;
    const char *keys[] = {"content", "reasoning_content"};
    for (int i = 0; i < 2; i++) n += strlen(json_str(json_get(m, keys[i]), ""));
    const jval *tc = json_get(m, "tool_calls");
    for (const jval *c = tc ? tc->child : NULL; c; c = c->next) n += 64 + strlen(json_str(json_path(c, "function.arguments"), ""));
    return n;
}

static bool is_user(const jval *m) { return !strcmp(json_str(json_get(m, "role"), ""), "user"); }

// Messages that fit the context: when the session is too long, the oldest go, cut where a user message starts,
// down to 60% of the room, so that the cut (which makes the engine read the prompt again) happens rarely.
static const jval *first_kept(const jval *msgs, int context, bool *cut) {
    size_t total = 0;
    for (const jval *m = msgs->child; m; m = m->next) total += msg_size(m);
    long room = ((long)context - REPLY_RESERVE) * 3;   // about 3 bytes per token
    if (room < 16000) room = 16000;
    *cut = false;
    if ((long)total <= room) return msgs->child;
    const jval *last_user = NULL;
    for (const jval *m = msgs->child; m; m = m->next) {
        if (is_user(m)) {
            last_user = m;
            if ((long)total <= room * 6 / 10) { *cut = true; return m; }
        }
        total -= msg_size(m);
    }
    *cut = last_user != msgs->child;
    return last_user ? last_user : msgs->child;
}

char *prompt_request(const char *system, const char *session, const jval *msgs, const char *effort, int context,
                     const char *tools) {
    bool cut;
    const jval *from = first_kept(msgs, context, &cut);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "model", "asterism");
    jw_kbool(&w, "stream", true);
    jw_key(&w, "stream_options");
    jw_obj(&w);
    jw_kbool(&w, "include_usage", true);
    jw_obj_end(&w);
    jw_kstr(&w, "reasoning_effort", effort);
    jw_key(&w, "tools");
    jw_raw(&w, tools);
    jw_key(&w, "messages");
    jw_arr(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "system");
    jw_kstr(&w, "content", system);
    jw_obj_end(&w);
    for (const jval *m = from; m; m = m->next) {   // only what the API knows: no times, stats or flags
        const char *role = json_str(json_get(m, "role"), "user");
        jw_obj(&w);
        jw_kstr(&w, "role", role);
        if (m == from) {   // the session's context goes first
            char *c = tool_printf("%s%s\n\n%s", session, cut ? "\n[The oldest messages of this session were left out to "
                                  "fit the context.]" : "", json_str(json_get(m, "content"), ""));
            jw_kstr(&w, "content", c);
            free(c);
        } else jw_kstr(&w, "content", json_str(json_get(m, "content"), ""));
        if (!strcmp(role, "assistant")) {
            // the reasoning goes back too: the prompt then matches what the engine generated, and it reuses it
            const char *rc = json_str(json_get(m, "reasoning_content"), "");
            if (*rc) jw_kstr(&w, "reasoning_content", rc);
            const jval *tc = json_get(m, "tool_calls");
            if (tc && tc->type == JARR && tc->len) {
                jw_key(&w, "tool_calls");
                jw_arr(&w);
                for (const jval *c = tc->child; c; c = c->next) {
                    jw_obj(&w);
                    jw_kstr(&w, "id", json_str(json_get(c, "id"), ""));
                    jw_kstr(&w, "type", "function");
                    jw_key(&w, "function");
                    jw_obj(&w);
                    jw_kstr(&w, "name", json_str(json_path(c, "function.name"), ""));
                    jw_kstr(&w, "arguments", json_str(json_path(c, "function.arguments"), "{}"));
                    jw_obj_end(&w);
                    jw_obj_end(&w);
                }
                jw_arr_end(&w);
            }
        } else if (!strcmp(role, "tool")) jw_kstr(&w, "tool_call_id", json_str(json_get(m, "tool_call_id"), ""));
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    return w.buf;
}
