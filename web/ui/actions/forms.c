// Shared form values, dialog state and request completion callbacks.
#include "internal.h"

const char *field(const jval *f, const char *name) { return json_str(json_get(f, name), ""); }

bool confirm(const char *q) { return js_confirm(q, (int)strlen(q)) == 1; }

void url_id(buf *b, const char *base, const char *id, const char *tail) {
    buf_s(b, base);
    buf_url(b, id);
    if (tail) buf_s(b, tail);
}

/* ---------------- dialogs ---------------- */

void show_modal(modal_id m, const char *id) {
    json_free(S.api_secret);
    S.api_secret = NULL;
    S.modal = m;
    snprintf(S.modal_id, sizeof(S.modal_id), "%s", id ? id : "");
    S.modal_err[0] = 0;
    S.dirty |= R_MODAL;
}

void close_modal(void) { show_modal(M_NONE, NULL); }

// a dialog's save: close it, or show the server's complaint in it
void on_saved(int status, jval **body, intptr_t open_new_project) {
    if (status != 200) {
        snprintf(S.modal_err, sizeof(S.modal_err), "%s", net_error(status, *body));
        S.dirty |= R_MERR;
        return;
    }
    close_modal();
    if (open_new_project) open_draft(json_str(json_get(*body, "id"), "chat"));
}

void on_done(int status, jval **body, intptr_t arg) {   // the change comes back as an event
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
}

void on_settings(int status, jval **body, intptr_t arg) {
    if (status != 200) { toast_add(net_error(status, *body), NULL, true); return; }
    toast_add((const char *)arg, NULL, false);
}

void post_settings(jw *w, const char *done) {
    jw_obj_end(w);
    net_req("POST", "/api/settings", w->buf, on_settings, (intptr_t)done);
    jw_free(w);
}
