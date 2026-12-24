// Anchor changed files to the final reply of the corresponding turn.
#include "internal.h"

// a step of a long goal: it starts a turn with a clean context
bool thread_is_goal(const jval *m) { return json_bool(json_get(m, "goal"), false); }

// a message that starts a turn: the user's or a goal's step, not one written into a turn or by the harness
bool thread_starts_turn(const jval *m) {
    return !strcmp(thread_role_of(m), "user") && !json_bool(json_get(m, "steer"), false) && !json_bool(json_get(m, "note"), false) &&
           (!json_bool(json_get(m, "compact"), false) || thread_is_goal(m)) && !json_bool(json_get(m, "undo"), false);
}

#define MAX_ANCHORS 64
static int g_turn[MAX_ANCHORS], g_anchor[MAX_ANCHORS], g_nanchors, g_for_msgs = -1, g_for_ver = -1;

// each turn with changes, and its last reply: found again when the messages or the changes change
static void thread_anchors(void) {
    if (g_for_msgs == S.nmsgs && g_for_ver == S.changes_ver) return;
    g_for_msgs = S.nmsgs;
    g_for_ver = S.changes_ver;
    g_nanchors = 0;
    int k = 0, turn = -1, last = -1;
    for (const jval *m = S.msgs ? S.msgs->child : NULL;; m = m->next, k++) {
        if (!m || thread_starts_turn(m)) {
            char key[16];
            snprintf(key, sizeof(key), "%d", turn);
            if (turn >= 0 && last >= 0 && json_get(S.changes, key) && g_nanchors < MAX_ANCHORS) {
                g_turn[g_nanchors] = turn;
                g_anchor[g_nanchors++] = last;
            }
            if (!m) break;
            turn = k;
            last = -1;
        } else if (!strcmp(thread_role_of(m), "assistant")) last = k;
    }
}

int changes_anchor(int turn) {
    thread_anchors();
    for (int i = 0; i < g_nanchors; i++) if (g_turn[i] == turn) return g_anchor[i];
    return -1;
}

static const char *status_label(const char *s) {
    if (!strcmp(s, "added")) return "new";
    if (!strcmp(s, "deleted")) return "deleted";
    if (!strcmp(s, "written")) return "written";
    return "edited";
}

static void file_url(buf *b, int turn, const char *path) {
    buf_s(b, "/api/sessions/");
    buf_url(b, S.cur);
    buf_f(b, "/changed?turn=%d&amp;path=", turn);
    buf_url(b, path);
}

// a path as the user knows it: inside the work folder without it, in the files folder by its name
static const char *shown_path(const char *path) {
    const size_t w = strlen(S.workdir), f = strlen(S.files_dir);
    if (f && !strncmp(path, S.files_dir, f) && path[f] == '/') return path + f + 1;
    if (w && !strncmp(path, S.workdir, w) && path[w] == '/') return path + w + 1;
    return path;
}

static void diff_text(buf *b) {
    buf_s(b, "<pre class=\"diff\">");
    for (const char *p = buf_str(&S.diff); *p;) {
        const size_t n = strcspn(p, "\n");
        const char *cls = *p == '+' ? "add" : *p == '-' ? "del" : *p == '@' ? "hunk" : NULL;
        if (cls) buf_f(b, "<span class=\"%s\">", cls);
        buf_escn(b, p, n);
        buf_s(b, cls ? "</span>\n" : "\n");
        p += n + (p[n] == '\n');
    }
    buf_s(b, "</pre>");
}

static void thread_changes_panel(buf *b, int turn) {
    char key[16];
    snprintf(key, sizeof(key), "%d", turn);
    const jval *files = json_get(S.changes, key);
    if (!files || !files->len) return;
    buf_f(b, "<div class=\"changes\"><div class=\"chead\">Files <span>%d</span></div>", (int)files->len);
    int i = 0;
    for (const jval *f = files->child; f; f = f->next, i++) {
        const char *path = json_str(json_get(f, "path"), ""), *status = json_str(json_get(f, "status"), "");
        const char *kind = json_str(json_get(f, "kind"), "");
        const bool open = S.diff_turn == turn && !strcmp(S.diff_path, path);
        buf_f(b, "<div class=\"chg%s\"><button class=\"cfile\" data-a=\"diff\" data-v=\"%d:%d\"><span class=\"cst %s\">%s</span>",
              open ? " open" : "", turn, i, status, status_label(status));
        buf_esc(b, shown_path(path));
        buf_s(b, "</button><span class=\"cnum\">");
        const long long added = json_int(json_get(f, "added"), 0), removed = json_int(json_get(f, "removed"), 0);
        if (!strcmp(kind, "text")) {
            if (added) buf_f(b, "<span class=\"plus\">+%lld</span>", added);
            if (removed) buf_f(b, "<span class=\"minus\">−%lld</span>", removed);
        } else if (!strcmp(kind, "folder")) buf_s(b, "folder");
        else if (strcmp(status, "deleted")) fmt_size(b, json_num(json_get(f, "size"), 0));
        buf_s(b, "</span>");
        if (strcmp(status, "deleted") && strcmp(kind, "folder")) {
            buf_s(b, "<a class=\"copen\" target=\"_blank\" href=\"");
            file_url(b, turn, path);
            buf_s(b, "\">Open</a>");
        }
        buf_s(b, "</div>");
        if (!open) continue;
        if (thread_is_image(path) && strcmp(status, "deleted")) {
            buf_s(b, "<img class=\"cimg\" alt=\"\" src=\"");
            file_url(b, turn, path);
            buf_s(b, "\">");
        } else if (strcmp(kind, "text")) {
        } else if (S.diff_err[0]) {
            buf_s(b, "<div class=\"cnote\">");
            buf_esc(b, S.diff_err);
            buf_s(b, "</div>");
        } else if (S.diff.n) diff_text(b);
        else buf_s(b, "<div class=\"cnote\"><span class=\"spin\"></span></div>");
    }
    buf_s(b, "</div>");
}

void thread_changes_at(buf *b, int k, bool last) {
    thread_anchors();
    for (int t = 0; t < g_nanchors; t++)
        if (g_anchor[t] == k && !(S.busy && last)) thread_changes_panel(b, g_turn[t]);
}
