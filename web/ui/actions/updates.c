// Apply desktop updates and request a clean shutdown.
#include "internal.h"

static void on_update(int status, jval **body, intptr_t arg) {
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
    else if (!strcmp(S.update_action, "check")) {
        json_free(S.update_check);
        S.update_check = *body;
        *body = NULL;
    } else {
        char pid[24];
        snprintf(pid, sizeof(pid), "%lld", (long long)json_int(json_get(*body, "pid"), 0));
        js_op(!strcmp(S.update_action, "stop") ? "stopped" : "restart", pid);
    }
    S.update_action[0] = 0;
    S.dirty |= R_UPDATES;
}

static void a_update(const char *v, const jval *f) {
    if (*S.update_action) return;
    if (!strcmp(v, "apply") && !confirm("Install the checked version and restart Asterism? Save any edits first.")) return;
    if (!strcmp(v, "rollback") && !confirm("Restore the previous program version and restart? Models and data stay in place.")) return;
    if (!strcmp(v, "stop") && !confirm("Stop Asterism and its local inference engine?")) return;
    const jval *u = json_get(S.update_check ? S.update_check : S.st, "updates");
    char url[64];
    snprintf(url, sizeof(url), "/api/updates/%s", v);
    snprintf(S.update_action, sizeof(S.update_action), "%s", v);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "version", field(u, !strcmp(v, "rollback") ? "previous" : "latest"));
    jw_obj_end(&w);
    net_req("POST", url, w.buf, on_update, 0);
    jw_free(&w);
    S.dirty |= R_UPDATES;
}

const action_entry update_actions[] = {
    {"update", a_update},
    {NULL, NULL}
};
