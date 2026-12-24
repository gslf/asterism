// Manage scheduled agents and request immediate runs.
#define _GNU_SOURCE
#include "internal.h"
#include "../asters.h"

void api_asters(http_req *r, http_conn *c, char **seg, int nseg) {
    const bool get = !strcmp(r->method, "GET"), post = !strcmp(r->method, "POST");
    char err[400], id[32];
    if (nseg == 2 && get) {
        aster *all;
        int n = asters_list(&all);
        jw w;
        jw_init(&w);
        jw_arr(&w);
        for (int i = 0; i < n; i++) aster_json(&w, &all[i]);
        jw_arr_end(&w);
        api_reply(c, 200, &w);
        asters_free(all, n);
        return;
    }
    if (nseg == 4 && post && !strcmp(seg[3], "run")) {
        if (aster_run_now(seg[2], err, sizeof(err))) api_ok(c);
        else api_fail(c, 404, err);
        return;
    }
    if (nseg == 3 && !strcmp(r->method, "DELETE")) {
        if (aster_delete(seg[2])) api_ok(c);
        else api_fail(c, 404, "no such aster");
        return;
    }
    if ((nseg == 2 || nseg == 3) && post) {
        jval *b = api_body(r);
        const bool good = aster_set(nseg == 3 ? seg[2] : NULL, b, id, err, sizeof(err));
        json_free(b);
        aster a;
        if (!good || !aster_get(id, &a)) { api_fail(c, 400, err); return; }
        jw w;
        jw_init(&w);
        aster_json(&w, &a);
        api_reply(c, 200, &w);
        aster_clear(&a);
        return;
    }
    api_fail(c, 404, "not found");
}
