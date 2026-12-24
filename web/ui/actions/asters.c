// Create, edit and run scheduled agents.
#include "internal.h"

static void a_aster_new(const char *v, const jval *f) { show_modal(M_ASTER, NULL); }
static void a_aster_edit(const char *v, const jval *f) { show_modal(M_ASTER, v); }

static void a_aster_save(const char *v, const jval *f) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    static const char *keys[] = {"name", "project", "schedule", "check", "when", "until", "mode", "prompt"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) jw_kstr(&w, keys[i], field(f, keys[i]));
    jw_kbool(&w, "enabled", json_bool(json_get(f, "enabled"), true));
    jw_obj_end(&w);
    buf u = {0};
    url_id(&u, S.modal_id[0] ? "/api/asters/" : "/api/asters", S.modal_id, NULL);
    net_req("POST", buf_str(&u), w.buf, on_saved, 0);
    buf_free(&u);
    jw_free(&w);
}

static void a_aster_del(const char *v, const jval *f) {
    if (!confirm("Delete this aster? The sessions of its past runs stay.")) return;
    buf u = {0};
    url_id(&u, "/api/asters/", v, NULL);
    net_req("DELETE", buf_str(&u), NULL, on_done, 0);
    buf_free(&u);
    close_modal();
}

static void on_ran(int status, jval **body, intptr_t arg) {
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
    else toast_add("The aster is running.", NULL, false);
}

static void a_aster_run(const char *v, const jval *f) {
    buf u = {0};
    url_id(&u, "/api/asters/", v, "/run");
    net_req("POST", buf_str(&u), NULL, on_ran, 0);
    buf_free(&u);
}

static void a_aster_toggle(const char *v, const jval *f) {
    bool on = true;
    for (const jval *a = S.asters ? S.asters->child : NULL; a; a = a->next)
        if (!strcmp(json_str(json_get(a, "id"), ""), v)) on = json_bool(json_get(a, "enabled"), true);
    buf u = {0};
    url_id(&u, "/api/asters/", v, NULL);
    net_req("POST", buf_str(&u), on ? "{\"enabled\":false}" : "{\"enabled\":true}", on_done, 0);
    buf_free(&u);
}

const action_entry aster_actions[] = {
    {"aster-new", a_aster_new},
    {"aster-edit", a_aster_edit},
    {"aster-save", a_aster_save},
    {"aster-del", a_aster_del},
    {"aster-run", a_aster_run},
    {"aster-toggle", a_aster_toggle},
    {NULL, NULL}
};
