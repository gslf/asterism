// Create drafts on first use and wait for attachments before sending.
#include "internal.h"

enum { THEN_SEND = 1, THEN_UPLOAD = 2 };

/* ---------------- making a draft's session ---------------- */

static void upload(pick *p);
static void try_send(void);

static void go_on(void) {   // the session exists: do what waited for it
    if (S.then & THEN_UPLOAD)
        for (int i = 0; i < S.npicks; i++) if (S.picks[i].state == P_WAIT) upload(&S.picks[i]);
    S.then = 0;
    try_send();
}

static void on_configured(int status, jval **body, intptr_t arg) {
    if (status == 200 && *body) { json_free(S.sess); S.sess = *body; *body = NULL; }
    go_on();
}

static void on_created(int status, jval **body, intptr_t arg) {
    S.creating = false;
    if (status != 200 || !*body) {
        toast_add(net_error(status, *body), NULL, true);
        free(S.send_text);
        S.send_text = NULL;
        S.npicks = S.then = 0;
        S.dirty |= R_ATTACH;
        return;
    }
    session_snapshot(*body);
    if (!S.draft_mode[0] && !S.draft_effort[0]) { go_on(); return; }
    jw w;   // the mode and effort chosen in the draft
    jw_init(&w);
    jw_obj(&w);
    if (S.draft_mode[0]) jw_kstr(&w, "mode", S.draft_mode);
    if (S.draft_effort[0]) jw_kstr(&w, "effort", S.draft_effort);
    jw_obj_end(&w);
    buf u = {0};
    session_url(&u, NULL);
    net_req("POST", buf_str(&u), w.buf, on_configured, 0);
    buf_free(&u);
    jw_free(&w);
}

static void create(int then) {
    S.then |= then;
    if (S.creating) return;
    // The first upload or send can precede the initial sessions list.
    if (!S.draft_project[0]) snprintf(S.draft_project, sizeof(S.draft_project), "chat");
    S.creating = true;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "project", S.draft_project);
    jw_obj_end(&w);
    net_req("POST", "/api/sessions", w.buf, on_created, 0);
    jw_free(&w);
}

/* ---------------- sending ---------------- */

void session_sent(int status, jval **body, intptr_t arg) {
    if (status == 200) return;
    snprintf(S.err, sizeof(S.err), "%s", net_error(status, *body));
    S.dirty |= R_LIVE;
}

static void ready_files(jw *w) {
    jw_key(w, "files");
    jw_arr(w);
    for (int i = 0; i < S.npicks; i++) if (S.picks[i].state == P_READY) jw_str(w, S.picks[i].name);
    jw_arr_end(w);
}

// Send the waiting message once the session exists and no file is still on its way.
static void try_send(void) {
    if (!S.send_text || !S.cur[0]) return;
    for (int i = 0; i < S.npicks; i++) if (S.picks[i].state == P_WAIT || S.picks[i].state == P_UPLOADING) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "text", S.send_text);
    ready_files(&w);
    if (S.edit_at >= 0) jw_kint(&w, "at", S.edit_at);
    jw_obj_end(&w);
    buf u = {0};
    session_url(&u, S.edit_at >= 0 ? "edit" : "send");
    S.edit_at = -1;
    S.draft_sig = 0;
    net_req("POST", buf_str(&u), w.buf, session_sent, 0);
    buf_free(&u);
    jw_free(&w);
    free(S.send_text);
    S.send_text = NULL;
    S.npicks = 0;
    S.dirty |= R_ATTACH;
}

// While a turn runs the message waits for its next step (the server says so with a "queued" event).
void session_send(const char *text) {
    if (S.send_text) { toast_add("The last message is still on its way.", NULL, false); return; }
    bool files = false;
    for (int i = 0; i < S.npicks; i++) files |= S.picks[i].state != P_FAILED;
    if (!*text && !files) return;
    if (!inference_available()) {
        toast_add("Wait for the model or activate one in Settings. Your draft is still here.", NULL, false);
        return;
    }
    S.send_text = strdup(text);
    S.err[0] = 0;
    S.dirty |= R_LIVE;
    js_op("bottom", "");   // the user sees their message go
    js_op("clear", "#input");
    if (S.cur[0]) try_send();
    else create(THEN_SEND);
}

// The message being typed, with the files attached so far: the engine reads the conversation with it while the user
// writes, so the reply starts at once. Only for an idle session, a message long enough, and once per version.
void session_draft(const char *text) {
    if (!inference_available() || !S.cur[0] || S.busy || S.loading || S.edit_at >= 0 || S.send_text) return;
    unsigned sig = 2166136261u;
    int files = 0;
    for (const char *p = text; *p; p++) sig = (sig ^ (unsigned char)*p) * 16777619u;
    for (int i = 0; i < S.npicks; i++)
        if (S.picks[i].state == P_READY) {
            files++;
            for (const char *p = S.picks[i].name; *p; p++) sig = (sig ^ (unsigned char)*p) * 16777619u;
        }
    if ((strlen(text) < 20 && !files) || sig == S.draft_sig) return;
    S.draft_sig = sig;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "text", text);
    ready_files(&w);
    jw_obj_end(&w);
    buf u = {0};
    session_url(&u, "draft");
    net_req("POST", buf_str(&u), w.buf, NULL, 0);
    buf_free(&u);
    jw_free(&w);
}

/* ---------------- attachments ---------------- */

static pick *pick_by_slot(int slot) {
    for (int i = 0; i < S.npicks; i++) if (S.picks[i].slot == slot) return &S.picks[i];
    return NULL;
}

static void on_uploaded(int status, jval **body, intptr_t slot) {
    pick *p = pick_by_slot((int)slot);
    if (!p) return;
    p->state = status == 200 ? P_READY : P_FAILED;
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
    S.dirty |= R_ATTACH;
    try_send();
}

static void upload(pick *p) {
    p->state = P_UPLOADING;
    buf u = {0};
    session_url(&u, "files?name=");
    buf_url(&u, p->name);
    net_upload(buf_str(&u), p->slot, on_uploaded, p->slot);
    buf_free(&u);
}

void app_pick(int slot, const char *name, double size) {
    if (S.view != V_CHAT) return;
    if (S.npicks == MAX_PICKS) { toast_add("That is enough files for one message.", NULL, false); return; }
    for (int i = 0; i < S.npicks; i++)   // the same name again replaces it
        if (!strcmp(S.picks[i].name, name)) memmove(&S.picks[i], &S.picks[i + 1], sizeof(pick) * (size_t)(--S.npicks - i));
    pick *p = &S.picks[S.npicks++];
    p->slot = slot;
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->size = size;
    p->state = P_WAIT;
    S.dirty |= R_ATTACH;
    if (S.cur[0]) upload(p);
    else create(THEN_UPLOAD);
}

void pick_drop(const char *name) {
    for (int i = 0; i < S.npicks; i++) {
        if (strcmp(S.picks[i].name, name)) continue;
        if (S.picks[i].state == P_READY) {   // it is in the session's files: take it away again
            buf u = {0};
            session_url(&u, "files/");
            buf_url(&u, name);
            net_req("DELETE", buf_str(&u), NULL, NULL, 0);
            buf_free(&u);
        }
        memmove(&S.picks[i], &S.picks[i + 1], sizeof(pick) * (size_t)(--S.npicks - i));
        S.dirty |= R_ATTACH;
        return;
    }
}
