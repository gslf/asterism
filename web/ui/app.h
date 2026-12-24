// ⁂ asterism web UI: the state every module shares, and the functions they call on each other.
// The page runs the UI on one thread, so the state is one global, S. Server data stays as parsed JSON (src/json.h)
// and is read where it is drawn. Modules:
//   main.c      the exports app.js calls; each ends by drawing what changed (render.c)
//   state.c     loading data from the server, the event stream, timers, toasts
//   events.c    applying server events to the state
//   session/    loading sessions, drafts, commands and search (session.c owns current state)
//   actions/    form handlers grouped by feature and routed by actions.c
//   render.c    which regions of the page to draw again
//   views/      HTML for each part of the page;  text/  strings, Markdown, formatting
#ifndef UI_APP_H
#define UI_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../../src/json.h"
#include "text/buf.h"

typedef enum { V_CHAT, V_ASTERS, V_SETTINGS, V_MONITOR, V_API, V_EXPLORE } view_id;
typedef enum { M_NONE, M_PROJECT, M_ASTER, M_API_KEY, M_HELP } modal_id;

// regions of the page to draw again, in S.dirty
enum {
    R_SIDE = 1 << 0,      // the sidebar
    R_HEAD = 1 << 1,      // the header
    R_VIEW = 1 << 2,      // the open tool panel
    R_HIST = 1 << 3,      // the messages of the open session
    R_LIVE = 1 << 4,      // the reply being written, approvals, errors
    R_STATUS = 1 << 5,    // the "working" line only
    R_COMPOSER = 1 << 6,  // the message box, whole (clears what was typed)
    R_CONTROLS = 1 << 7,  // the box's buttons and selectors
    R_ATTACH = 1 << 8,    // the files attached to the next message
    R_MODAL = 1 << 9,
    R_TOASTS = 1 << 10,
    R_CARD = 1 << 11,     // the model card in the sidebar
    R_MERR = 1 << 12,     // the error line of the open dialog
    R_PLAN = 1 << 13,     // the plan above the message box
    R_FOUND = 1 << 14,    // the search results
    R_EXPLORE = 1 << 15,  // next-token distribution, keeping the sliders in place
    R_DOWNLOADS = 1 << 16,
    R_UPDATES = 1 << 17,
    R_API = 1 << 18,
    R_THREAD = 1 << 19,   // chat content, independently of any open panel
    R_ALL = (1 << 20) - 1,
};

// data to load again, in S.refetch
enum { F_STATE = 1, F_SESSIONS = 2, F_ASTERS = 4 };

// timers
enum { T_REFETCH = 1, T_STREAM, T_TICK, T_EXPLORE, T_READINESS };

#define MAX_CALLS 16
#define MAX_PICKS 32
#define MAX_TOASTS 4
#define MAX_IDS 64
#define MAX_REDRAW 8
#define HIST_N 90
#define GPU_HISTORY_N 16
typedef struct {
    char id[32];
    float load[HIST_N], used[HIST_N], temp[HIST_N], power[HIST_N], awake[HIST_N], clock[HIST_N];
} gpu_history;

typedef struct {   // a tool call of the turn in progress
    char id[64], name[64], state[12];   // state: writing, waiting, running, done
    buf args;
} live_call;

typedef enum { P_WAIT, P_UPLOADING, P_READY, P_FAILED } pick_state;

typedef struct {   // a file the user picked for the next message
    int slot;      // app.js keeps the File under this number
    char name[200];
    double size;
    pick_state state;
} pick;

typedef struct {
    int id;
    char text[400], session[32];
    double until;
    bool error;
} toast;

typedef struct {
    char id[MAX_IDS][32];
    int n;
} idset;

typedef struct {
    // what is on screen
    view_id view;
    modal_id modal;
    char modal_id[32];     // help topic, project or aster being edited, "" for a new one
    char modal_err[400];
    unsigned dirty;        // R_*
    int redraw[MAX_REDRAW], nredraw;   // message blocks to draw again
    int append_from;       // the first message to add to the drawn history, -1 = none
    bool setup;  // no active engine yet
    jval *update_check;
    char update_action[16];
    char inference_engine[32], model_id[96];
    char theme[8];         // auto, light, dark
    // server data
    jval *st;              // GET /api/state
    jval *downloads;       // latest transfer-only update since GET /api/state
    jval *readiness;
    bool polling_readiness, readiness_down, readiness_timer;
    bool polling_downloads;
    int state_epoch;
    jval *sessions;        // GET /api/sessions: all of them, newest first
    jval *asters;          // GET /api/asters
    jval *diag;            // GET /v1/diag for the active route
    bool ready;            // the first session list arrived
    idset running, waiting;   // sessions with a turn running, with a call waiting for the user
    idset folded, unfolded;   // projects closed in the sidebar; projects showing all their sessions
    // the open session; cur = "" means a draft: a session that will be made at the first message or file
    char cur[32], draft_project[32], draft_mode[8], draft_effort[8];
    jval *sess, *msgs;     // its record and its messages (array)
    int nmsgs;
    char workdir[1024], files_dir[1024];
    bool loading;
    // the turn in progress in the open session
    bool busy;
    double started;
    buf reasoning, content;
    live_call calls[MAX_CALLS];
    int ncalls;
    bool saved;            // the reply is in the history now: only the states of its calls still change
    bool compacting;       // the model is writing the summary that replaces the older messages
    int read_done, read_total;   // the engine reading the prompt: tokens read of those to read (0 of 0: not told)
    double read_secs, read_at;   // seconds it took so far, as the server said, and when it said it
    int undo;              // the message that started the latest turn whose file changes can be undone, -1: none
    jval *changes;         // the files each turn changed: {"<turn>": [{path, status, kind, added, removed, size}]}
    int changes_ver;       // counts changes to it
    jval *goal;            // the session's long goal: {text, state, step, why, notes}, or NULL
    int diff_turn;         // the file whose diff is open: its turn (-1: none) and path
    char diff_path[1024];
    buf diff;              // that diff, once it came
    char diff_err[200];
    char approval[24], approval_risk[8], approval_tool[64];
    int approval_i;
    buf approval_summary;
    char question[24];     // a question of the model waiting for the answer (ask_user), "" when none
    buf question_text;
    jval *question_options;   // its options (array), or NULL
    jval *queued;          // the user's messages waiting for the turn's next step (array), or NULL
    char err[400];         // the last error of the open session
    // the next message
    pick picks[MAX_PICKS];
    int npicks;
    char *send_text;       // a message waiting for its session to be made
    int edit_at;           // the message being edited in the box, -1: none
    char *fill;            // text for the box once the session's view is drawn (a branch), or NULL
    unsigned draft_sig;    // the message last read ahead (text and files), so it is not sent twice
    // the event stream: the last event applied, to everything and to the open session
    uint64_t glob_seq, cur_seq;
    bool stream_on;
    unsigned refetch;      // F_*
    toast toasts[MAX_TOASTS];
    int ntoasts, toast_ids;
    // search: the words, the results (array; NULL while they come), the message to show once a session opens
    char query[200];
    jval *found;
    int query_n, reveal;
    jval *api, *api_secret;
    int api_epoch;
    bool api_down, polling_api, saving_api, errors_only;
    // the monitor's history
    float h_tps[HIST_N], h_hit[HIST_N], h_ssd[HIST_N];
    gpu_history gpus[GPU_HISTORY_N];
    float h_cpu[HIST_N], h_ram[HIST_N];
    float h_running[HIST_N], h_waiting[HIST_N], h_kv[HIST_N];
    int nh;
    double last_ssd, last_sample, last_generated, live_tps;
    bool diag_down, polling_diag;
    int diag_epoch;
    bool offline;          // the server stopped answering; the stream retries
    bool creating;         // a draft's session is being made
    int then;              // what to do once it is made: 1 send, 2 upload the picked files
    long ticks;
} ui_state;

extern ui_state S;

/* state.c */
void app_start(void);
void api_poll(void);
void api_action(const char *v, const jval *f);
void app_timer(int id);
void explore_action(const char *v, const jval *fields);
void explore_tick(void);
void explore_reset(void);
void app_sse_lost(void);
void load_state(void);
void load_sessions(void);
void load_asters(void);
void refetch(unsigned what);
void stream_open(void);
void toast_add(const char *text, const char *session, bool error);
double now_s(void);
bool idset_has(const idset *s, const char *id);
void idset_put(idset *s, const char *id, bool on);
int project_session_count(const char *id);
const jval *project_get(const char *id);
const jval *session_get(const char *id);
const char *setting(const char *key);
bool has_monitor(void);
bool inference_available(void);
void go_view(view_id v);
void js_op(const char *op, const char *arg);           // js_do with C strings
void save_pref(const char *key, const char *value);    // kept by the browser for next time

// JSON trees as data: take a member out of an object, add a value at the end of an array
jval *jtake(jval *obj, const char *key);
void jpush(jval *arr, jval *v);

/* events.c */
void app_event(const char *json);

/* session.c and session/ */
void reload_session(void);
void open_session(const char *id);
void open_draft(const char *project);
void close_session(void);
void live_clear(void);
void session_send(const char *text);
void session_stop(void);
void session_undo(void);
void session_goal(const char *what);   // pause, resume or drop
void session_draft(const char *text);  // the message being typed: the engine reads it ahead
void session_edit(int k);              // edit message k in the box; -1 leaves
void session_branch(int k);            // a new session with the messages before k
void session_approve(int answer);   // 0 deny, 1 allow, 2 allow always (in the project)
void session_answer(int option);    // the open question's option
void question_clear(void);
void session_diff(int turn, int i);   // open or close the diff of file i of a turn's changes
void search_run(const char *query);
void open_at(const char *id, int message);   // open a session and show one of its messages
void session_set(const char *key, const char *value);   // mode or effort
void session_delete(const char *id);
void app_pick(int slot, const char *name, double size);
void pick_drop(const char *name);
const char *cur_project(void);
const char *cur_value(const char *key);   // mode, effort or title of the open session or draft
int message_owner(int k);                // the assistant message whose call tool message k answers, or -1
int changes_anchor(int turn);            // the message under which a turn's changed files are shown, or -1

/* actions.c */
void app_action(const char *name, const char *value, const char *fields);

/* render.c */
void render_flush(void);
void redraw_message(int k);
void draw(const char *id, const buf *html, bool append);

#endif
