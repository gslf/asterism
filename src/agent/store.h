// Projects, sessions, messages and settings on disk. Everything lives in the data folder:
//   settings.json
//   projects/<id>.json             a project: name, optional work folder, default permission mode
//   sessions/<id>/session.json     a session: its project, title, permission mode, reasoning effort
//   sessions/<id>/messages.jsonl   the conversation, one chat message per line
//   sessions/<id>/files/           files attached to the session and files made for the user
//   sessions/<id>/context.txt      the session context the model sees, kept until the next compaction (run.c)
//   asters/<id>.json               scheduled agents (asters.c)
// The project "chat" always exists: it has no work folder and holds the sessions made outside any project.
#ifndef ASTERISM_AGENT_STORE_H
#define ASTERISM_AGENT_STORE_H

#include <stdbool.h>
#include <stddef.h>

#include "../json.h"

#define CHAT_PROJECT "chat"

typedef struct {
    char id[32];
    char name[128];
    char folder[1024];   // work folder; "" = none (sessions work in their own files folder)
    char mode[8];        // permission mode new sessions start with: manual, auto or full
    double created;
} project;

typedef struct {
    char id[32];
    char project[32];
    char title[160];
    char mode[8];        // permission mode: manual, auto or full
    char effort[8];      // reasoning effort: none, low, medium, high
    char aster[32];      // the aster that started it, "" for the user's own sessions
    char files_of[32];   // a branch works in the files folder of the session it came from; "" = its own
    int copied;          // a branch: its messages before this one came from that session, with what they changed
    double created, updated;
} session_info;

typedef struct {
    char mode[8];         // permission mode of new projects
    char effort[8];       // reasoning effort of new sessions
    char tg_token[128];   // Telegram bot token, "" = Telegram off
    long long tg_owner;   // the Telegram user who controls the agent, 0 = not paired yet
    char tg_api[256];     // Telegram API address (tests use a local fake)
    char tg_session[32];  // the session Telegram messages go to
    char inference_engine[32], model_id[96];  // next launch, empty for automatic setup
    double temperature, min_p, top_p;
    int top_k;
    int context;          // model context in tokens, for trimming long sessions
    bool sandbox_net;     // commands in the sandbox may use the network
    char search_url[512];         // a SearXNG server for web searches, "" = Wikipedia only
    char whisper[1024];           // the whisper-cli program, for voice notes; "" = none
    char whisper_model[1024];     // its model file
    char remote_key[160];         // the key other computers use the agent with, "" = this computer only
} settings;

bool store_open(const char *dir, char *err, size_t errlen);   // makes the folders and the Chat project
const char *store_root(void);
void store_new_id(char kind, char out[32]);                   // unique, sortable by creation time
bool mode_valid(const char *m);
bool effort_valid(const char *e);

int store_projects(project **out);                            // Chat first, then by name; free(*out)
bool store_project_get(const char *id, project *p);
bool store_project_find(const char *name_or_id, project *p);  // by id, or by name ignoring case
bool store_project_put(const project *p);
bool store_project_accepts_new(const char *id);               // reject late writes during or after removal
bool store_project_update(const project *p);                  // refuses to recreate a deleted project
// Used by the project removal service. Always finish after a successful begin.
bool store_project_begin_removal(const char *id);
int store_sessions_for_removal(const char *id, session_info **out);  // -1 for an incomplete inventory
bool store_project_finish_removal(const char *id, bool remove_record);

int store_sessions(const char *project, session_info **out);  // newest first; project NULL = all; free(*out)
bool store_session_get(const char *id, session_info *s);
bool store_session_put(session_info *s);                      // also sets s->updated
bool store_session_new(const char *project, const char *title, session_info *s);
bool store_session_delete(const char *id);
char *store_temp_dir(const char *id);                         // private to this session; os_rmtree and free after use
bool store_save_attachment(const char *id, const char *name, const void *data, size_t len);
char *store_files_dir(const char *id);                        // malloc'ed; a branch's is its origin's
char *store_context_file(const char *id);                     // malloc'ed
char *store_undo_dir(const char *id);                         // the files as they were before each turn (undo.c)
char *store_workdir(const session_info *s);                   // the project's folder, or the session's files folder

jval *store_messages(const char *id);                         // JSON array, never NULL; json_free it
char *store_messages_text(const char *id);                    // the same array as JSON text (malloc'ed)
int store_append(const char *id, const char *message_json);   // one message object; its index, -1 on error
bool store_truncate(const char *id, int n);                    // keep the first n messages
// A new session with the first n messages of id (same project, mode, effort, context), working in its files folder.
bool store_branch(const char *id, int n, session_info *out);

bool sampling_update(settings *s, const jval *v);
void sampling_fields(jw *w, const settings *s, const jval *overrides, const char *engine);
void settings_read(const char *dir, settings *s);  // before the agent starts
void settings_get(settings *s);
bool settings_select(const char *engine, const char *model);
bool settings_put(const settings *s);

// JSON of a project or session for the API
void project_json(jw *w, const project *p);
void session_json(jw *w, const session_info *s);

#endif
