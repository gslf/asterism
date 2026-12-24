// Serve and remove individual session attachments. Directory cleanup belongs to the store.
#define _GNU_SOURCE
#include "internal.h"
#include <strings.h>
#include "../os.h"

// a file name of a session: no folders, not "." or ".."
bool api_file_name_ok(const char *n) {
    return *n && strlen(n) < 200 && !strchr(n, '/') && !strchr(n, '\\') && strcmp(n, ".") && strcmp(n, "..");
}

static void files_json(jw *w, const char *sid) {
    char *dir = store_files_dir(sid);
    int n;
    char **names = os_list(dir, &n);
    jw_arr(w);
    for (int i = 0; i < n; i++) {
        char path[4400];
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (os_is_dir(path)) continue;
        jw_obj(w);
        jw_kstr(w, "name", names[i]);
        jw_kint(w, "size", os_size(path));
        jw_obj_end(w);
    }
    jw_arr_end(w);
    os_free_list(names, n);
    free(dir);
}

const char *api_content_type(const char *name) {
    const char *dot = strrchr(name, '.');
    static const char *map[][2] = {
        {"png", "image/png"}, {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"gif", "image/gif"}, {"webp", "image/webp"},
        {"pdf", "application/pdf"}, {"json", "application/json"}, {"txt", "text/plain; charset=utf-8"},
        {"md", "text/plain; charset=utf-8"}, {"csv", "text/plain; charset=utf-8"}, {"log", "text/plain; charset=utf-8"},
        {"c", "text/plain; charset=utf-8"}, {"h", "text/plain; charset=utf-8"}, {"py", "text/plain; charset=utf-8"},
        {"js", "text/plain; charset=utf-8"}, {"sh", "text/plain; charset=utf-8"}, {"html", "text/plain; charset=utf-8"}};
    for (size_t i = 0; dot && i < sizeof(map) / sizeof(map[0]); i++)
        if (!strcasecmp(dot + 1, map[i][0])) return map[i][1];
    return "application/octet-stream";   // never served as a page: a file must not run scripts here
}

void api_session_files(http_req *r, http_conn *c, const session_info *s, const char *name) {
    char *dir = store_files_dir(s->id), path[4400];
    const bool get = !strcmp(r->method, "GET");
    char qname[256] = "";
    if (!name && !get) api_query(r->query, "name", qname, sizeof(qname));
    const char *n = name ? name : qname;
    snprintf(path, sizeof(path), "%s/%s", dir, n);
    if (!name && get) {
        jw w;
        jw_init(&w);
        files_json(&w, s->id);
        api_reply(c, 200, &w);
    } else if (!api_file_name_ok(n)) api_fail(c, 400, "bad file name");
    else if (get) {
        size_t len;
        char *data = os_is_dir(path) ? NULL : os_read_file(path, &len);
        if (!data) api_fail(c, 404, "no such file");
        else http_send(c, 200, api_content_type(n), data, len);
        free(data);
    } else if (!strcmp(r->method, "DELETE")) {
        if (remove(path) == 0) api_ok(c);
        else api_fail(c, 404, "no such file");
    } else {   // POST: upload
        if (!store_save_attachment(s->id, n, r->body, r->body_len)) api_fail(c, 500, "cannot save the file");
        else api_ok(c);
    }
    free(dir);
}
