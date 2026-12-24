// Route messages, attachments and approval callbacks.
#define _GNU_SOURCE
#include "telegram/internal.h"

telegram_state bot = { .mu = PTHREAD_MUTEX_INITIALIZER };

static const char *HELP =
    "⁂ asterism\n"
    "Write a message to talk to the current session.\n\n"
    "/new [project] – a new session\n"
    "/sessions – recent sessions of this project\n"
    "/use N – switch to session N of that list\n"
    "/projects – the projects\n"
    "/project NAME – work in a project\n"
    "/mode [manual|auto|full] – what needs your OK in this session\n"
    "/stop – stop the current answer\n"
    "/undo – undo the file changes of the latest turn that made some\n"
    "/skill [NAME] – keep what this session did as a skill\n"
    "/goal TEXT – a long goal, done step by step; /goal pause, resume or drop\n"
    "/status – what is running\n"
    "/asters – scheduled agents; /run ID runs one now\n\n"
    "Files and photos you send go with your next message; voice notes are written out and sent.";

static void send_text(const char *text) {
    session_info s;
    if (!tgcmd_current(&s)) { tgcmd_say("Cannot open a session."); return; }
    char err[256];
    const char *files[MAX_PENDING];
    pthread_mutex_lock(&bot.mu);
    int nf = bot.npending;
    for (int i = 0; i < nf; i++) files[i] = bot.pending[i];
    snprintf(bot.mirror, sizeof(bot.mirror), "%s", s.id);
    pthread_mutex_unlock(&bot.mu);
    bool queued;
    if (!run_send(s.id, text, files, nf, &queued, err, sizeof(err))) tgcmd_say("%s", err);
    else if (queued) tgcmd_say("Got it: the model reads it at its next step.");
    pthread_mutex_lock(&bot.mu);
    bot.npending = 0;
    pthread_mutex_unlock(&bot.mu);
}

// A document or photo goes to the session's files folder and waits for the next message.
static void save_file(const jval *msg) {
    const jval *doc = json_get(msg, "document"), *photos = json_get(msg, "photo");
    const jval *photo = photos && photos->len ? json_at(photos, photos->len - 1) : NULL;   // the largest size
    const char *fid = json_str(json_get(doc ? doc : photo, "file_id"), NULL);
    if (!fid) return;
    char name[200];
    const char *fn = json_str(json_get(doc, "file_name"), NULL);
    if (fn) snprintf(name, sizeof(name), "%s", fn);
    else snprintf(name, sizeof(name), "photo-%lld.jpg", (long long)os_time());
    for (char *p = name; *p; p++) if (*p == '/' || *p == '\\' || (p == name && *p == '.')) *p = '_';
    session_info s;
    if (!tgcmd_current(&s)) return;
    char *dir = store_files_dir(s.id), path[4400];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    free(dir);
    if (!tg_download(fid, path)) { tgcmd_say("Could not download %s.", name); return; }
    pthread_mutex_lock(&bot.mu);
    if (bot.npending < MAX_PENDING) snprintf(bot.pending[bot.npending++], sizeof(bot.pending[0]), "%s", name);
    pthread_mutex_unlock(&bot.mu);
    char ev[300];
    snprintf(ev, sizeof(ev), "{\"type\":\"files\",\"session\":\"%s\"}", s.id);
    ev_emit(s.id, ev);
}

// A voice note, transcribed on this computer (ffmpeg, then whisper-cli): the text, or NULL after saying why not.
static char *transcribe(const jval *msg) {
    const jval *v = json_get(msg, "voice") ? json_get(msg, "voice") : json_get(msg, "audio");
    const char *fid = json_str(json_get(v, "file_id"), NULL);
    settings st;
    settings_get(&st);
    if (!fid) return NULL;
    if (!st.whisper[0] || !st.whisper_model[0]) { tgcmd_say("Voice notes need a transcriber: set it in Settings."); return NULL; }
    session_info s;
    if (!tgcmd_current(&s)) return NULL;
    char *dir = store_temp_dir(s.id);
    if (!dir) return NULL;
    char *in = tool_printf("%s/note", dir), *wav = tool_printf("%s/note.wav", dir), *text = NULL;
    os_result r = {0};
    char *ff[] = {"ffmpeg", "-nostdin", "-loglevel", "error", "-i", in, "-ar", "16000", "-ac", "1", "-y", wav, NULL};
    char *wh[] = {st.whisper, "-m", st.whisper_model, "-f", wav, "-l", "auto", "-nt", "-np", NULL};
    if (!tg_download(fid, in)) tgcmd_say("Could not download the voice note.");
    else if (os_run_quiet(ff, NULL, 120, 1 << 16, NULL, &r) != 0 || r.status) tgcmd_say("Could not convert the voice note: is ffmpeg installed?");
    else {
        os_result_free(&r);
        if (os_run_quiet(wh, NULL, 600, 1 << 20, NULL, &r) != 0 || r.status) tgcmd_say("The transcriber failed.");
        else {   // its lines, joined
            text = calloc(1, r.out_len + 1);
            size_t k = 0;
            for (const char *p = r.out; *p; p++) {
                const char ch = *p == '\n' || *p == '\r' ? ' ' : *p;
                if (ch == ' ' && (!k || text[k - 1] == ' ')) continue;
                text[k++] = ch;
            }
            while (k && text[k - 1] == ' ') text[--k] = 0;
            if (!k) { tgcmd_say("The voice note is silent."); free(text); text = NULL; }
        }
    }
    os_result_free(&r);
    os_rmtree(dir);
    free(dir);
    free(in);
    free(wav);
    if (!store_session_get(s.id, &s)) { free(text); return NULL; }
    return text;
}

void tgc_message(const jval *msg) {
    if (json_get(msg, "voice") || json_get(msg, "audio")) {   // said, not typed: the same as a message
        char *said = transcribe(msg);
        if (said) {
            tgcmd_say("🎤 %s", said);
            send_text(said);
        }
        free(said);
        return;
    }
    const char *text = json_str(json_get(msg, "text"), json_str(json_get(msg, "caption"), ""));
    const bool file = json_get(msg, "document") || json_get(msg, "photo");
    if (file) save_file(msg);
    if (text[0] != '/') {
        if (*text) send_text(text);
        else if (file) tgcmd_say("Saved. It goes with your next message.");
        return;
    }
    char cmd[32];
    size_t n = strcspn(text, " @");   // "/new@my_bot args"
    snprintf(cmd, sizeof(cmd), "%.*s", (int)(n < 31 ? n : 31), text);
    const char *arg = strchr(text, ' ');
    arg = arg ? arg + 1 : "";
    while (*arg == ' ') arg++;
    session_info s;
    if (!strcmp(cmd, "/new")) tgcmd_new(arg);
    else if (!strcmp(cmd, "/sessions")) tgcmd_sessions();
    else if (!strcmp(cmd, "/use")) tgcmd_use(arg);
    else if (!strcmp(cmd, "/projects")) tgcmd_projects();
    else if (!strcmp(cmd, "/project")) tgcmd_project(arg);
    else if (!strcmp(cmd, "/mode")) tgcmd_mode(arg);
    else if (!strcmp(cmd, "/stop")) tgcmd_say(tgcmd_current(&s) && run_stop(s.id) ? "Stopping." : "Nothing is running.");
    else if (!strcmp(cmd, "/undo")) {
        char err[200] = "there is no session";
        if (tgcmd_current(&s) && run_undo(s.id, err, sizeof(err))) tgcmd_say("Changes undone.");
        else tgcmd_say("Cannot undo: %s.", err);
    }
    else if (!strcmp(cmd, "/skill")) send_text(text);   // run_send turns it into the request
    else if (!strcmp(cmd, "/goal")) tgcmd_goal(text, arg);
    else if (!strcmp(cmd, "/status")) tgcmd_status();
    else if (!strcmp(cmd, "/asters")) tgcmd_asters();
    else if (!strcmp(cmd, "/run")) {
        char err[256];
        if (aster_run_now(arg, err, sizeof(err))) tgcmd_say("Started.");
        else tgcmd_say("%s", err);
    } else tg_send(HELP, NULL);
}

void tgc_callback(const jval *cb) {
    // "y:<session>:<approval>", "a:..." (always) or "n:..."; "q:<session>:<question>:<option>"
    const char *data = json_str(json_get(cb, "data"), "");
    char sid[32] = "", aid[32] = "";
    bool done = false;
    int option = -1;
    if (!strncmp(data, "q:", 2) && sscanf(data + 2, "%31[^:]:%31[^:]:%d", sid, aid, &option) == 3) {
        char *text = run_question_option(sid, aid, option);
        done = text && run_answer(sid, aid, text);
        free(text);
        tg_answer(json_str(json_get(cb, "id"), ""), done ? "Answered" : "Already answered");
        return;
    }
    if (data[0] && strchr("yan", data[0]) && data[1] == ':' && sscanf(data + 2, "%31[^:]:%31s", sid, aid) == 2)
        done = run_approve(sid, aid, data[0] != 'n', data[0] == 'a');
    tg_answer(json_str(json_get(cb, "id"), ""),
              !done ? "Already answered" : data[0] == 'n' ? "Denied" : data[0] == 'a' ? "Always allowed" : "Allowed");
}

/* ---------------- the mirror ---------------- */
