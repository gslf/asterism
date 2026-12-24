// Own UI state, preferences, local lookups and navigation.
#include "state/internal.h"

ui_state S = {.append_from = -1, .diff_turn = -1, .reveal = -1, .edit_at = -1};

double now_s(void) { return js_now() / 1000; }

void js_op(const char *op, const char *arg) { js_do(op, (int)strlen(op), arg, (int)strlen(arg)); }

void save_pref(const char *key, const char *value) {
    buf b = {0};
    buf_f(&b, "%s=%s", key, value);
    js_op("save", buf_str(&b));
    buf_free(&b);
}

/* ---------------- small helpers ---------------- */

bool idset_has(const idset *s, const char *id) {
    for (int i = 0; i < s->n; i++) if (!strcmp(s->id[i], id)) return true;
    return false;
}

void idset_put(idset *s, const char *id, bool on) {
    for (int i = 0; i < s->n; i++)
        if (!strcmp(s->id[i], id)) {
            if (!on) s->id[i][0] = 0, memmove(s->id[i], s->id[i + 1], sizeof(s->id[0]) * (size_t)(--s->n - i));
            return;
        }
    if (on && s->n < MAX_IDS) snprintf(s->id[s->n++], sizeof(s->id[0]), "%s", id);
}

jval *jtake(jval *obj, const char *key) {
    for (jval **p = obj ? &obj->child : NULL; p && *p; p = &(*p)->next)
        if ((*p)->key && !strcmp((*p)->key, key)) {
            jval *v = *p;
            *p = v->next;
            v->next = NULL;
            obj->len--;
            return v;
        }
    return NULL;
}

void jpush(jval *arr, jval *v) {
    jval **p = &arr->child;
    while (*p) p = &(*p)->next;
    *p = v;
    v->next = NULL;
    arr->len++;
}

static const jval *find_id(const jval *arr, const char *id) {
    for (const jval *x = arr ? arr->child : NULL; x; x = x->next)
        if (!strcmp(json_str(json_get(x, "id"), ""), id)) return x;
    return NULL;
}

int project_session_count(const char *id) {
    int count = 0;
    for (const jval *s = S.sessions ? S.sessions->child : NULL; s; s = s->next)
        if (!strcmp(json_str(json_get(s, "project"), ""), id)) count++;
    return count;
}

const jval *project_get(const char *id) { return find_id(json_get(S.st, "projects"), id); }
const jval *session_get(const char *id) { return find_id(S.sessions, id); }

const char *setting(const char *key) { return json_str(json_get(json_get(S.st, "settings"), key), ""); }

void toast_add(const char *text, const char *session, bool error) {
    if (S.ntoasts == MAX_TOASTS) memmove(S.toasts, S.toasts + 1, sizeof(toast) * --S.ntoasts);
    toast *t = &S.toasts[S.ntoasts++];
    t->id = ++S.toast_ids;
    snprintf(t->text, sizeof(t->text), "%s", text);
    snprintf(t->session, sizeof(t->session), "%s", session ? session : "");
    t->error = error;
    t->until = now_s() + (error ? 12 : 8);
    S.dirty |= R_TOASTS;
}

bool inference_available(void) {
    return S.st && !S.offline && !S.setup && !json_bool(json_path(S.st, "readiness.activating"), false);
}

bool has_monitor(void) {
    return json_bool(json_get(S.st, "diagnostics"), json_bool(json_get(S.st, "engine"), false));
}

void go_view(view_id v) {
    static const char *const panels[] = {
        [V_CHAT] = "", [V_ASTERS] = "asters", [V_SETTINGS] = "settings",
        [V_MONITOR] = "monitor", [V_API] = "api", [V_EXPLORE] = "explore"
    };
    S.view = v;
    js_op("panel", panels[v]);
    S.dirty |= R_HEAD | R_CARD;
    if (v != V_CHAT) S.dirty |= R_VIEW;
    if (v == V_API) {
        json_free(S.api);
        S.api = NULL;
        S.api_down = false;
        api_poll();
    }
    if (v == V_ASTERS) load_asters();
    if (v == V_MONITOR) ui_poll_diag();
}

/* ---------------- loading ---------------- */

void ui_reopen_chat(void) {
    char *last = js_load("last", 4);
    if (last && *last && session_get(last)) open_session(last);
    else open_draft("chat");
    free(last);
}
