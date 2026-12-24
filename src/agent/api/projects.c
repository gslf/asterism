// Project requests validate user input. The project service owns cleanup.
#define _GNU_SOURCE
#include "internal.h"
#include "../events.h"
#include "../os.h"
#include "../projects.h"
#include "../store.h"

static bool project_fields(project *p, const jval *b, char *err, size_t n) {
    api_set_str(p->name, sizeof(p->name), b, "name");
    api_set_str(p->mode, sizeof(p->mode), b, "mode");
    const jval *f = json_get(b, "folder");
    if (f && f->type == JSTR) {
        if (!*f->str) p->folder[0] = 0;
        else {
            char *abs = os_abspath(f->str, os_home());
            snprintf(p->folder, sizeof(p->folder), "%s", abs);
            char *parent = strdup(abs), *slash = strrchr(parent, '/');
            if (slash && slash != parent) *slash = 0;
            bool made = os_is_dir(abs) || (os_is_dir(parent) && os_mkdirs(abs));   // a new folder, in one that exists
            free(parent);
            free(abs);
            if (!made) { snprintf(err, n, "the folder %s does not exist", p->folder); return false; }
        }
    }
    while (p->name[0] == ' ') memmove(p->name, p->name + 1, strlen(p->name));
    if (!p->name[0]) { snprintf(err, n, "a project needs a name"); return false; }
    if (!mode_valid(p->mode)) { snprintf(err, n, "mode must be manual, auto or full"); return false; }
    return true;
}

void api_projects(http_req *r, http_conn *c, const char *id) {
    char err[1200];
    project p;
    if (!id) {   // POST /api/projects
        memset(&p, 0, sizeof(p));
        store_new_id('p', p.id);
        settings st;
        settings_get(&st);
        snprintf(p.mode, sizeof(p.mode), "%s", st.mode);
        p.created = os_time();
    } else if (!store_project_get(id, &p)) { api_fail(c, 404, "no such project"); return; }
    if (!strcmp(r->method, "DELETE")) {
        switch (project_remove(p.id)) {
        case PROJECT_REMOVED: api_ok(c); break;
        case PROJECT_BUSY:
            api_fail(c, 409, "Wait for active sessions or another project deletion to finish, then retry.");
            break;
        case PROJECT_CLEANUP_FAILED:
            api_fail(c, 500, "Could not remove all project data. Check file permissions and retry.");
            break;
        }
        return;
    }
    jval *b = api_body(r);
    bool good = project_fields(&p, b, err, sizeof(err));
    json_free(b);
    if (good && !strcmp(p.id, CHAT_PROJECT) && p.folder[0]) { good = false; snprintf(err, sizeof(err), "Chat has no folder"); }
    if (!good) { api_fail(c, 400, err); return; }
    bool saved = id ? store_project_update(&p) : store_project_put(&p);
    if (!saved) { api_fail(c, 500, "cannot save the project"); return; }
    ev_changed("projects");
    jw w;
    jw_init(&w);
    project_json(&w, &p);
    api_reply(c, 200, &w);
}
