// Read one draft prefix in the background until foreground work takes over.
#define _GNU_SOURCE
#include "internal.h"

typedef struct {
    char sid[64];
    char *text;
    char *files[32];
    int nfiles;
} draft;

static void *draft_read(void *arg) {
    draft *d = arg;
    session_info s;
    project p;
    if (store_session_get(d->sid, &s) && store_project_get(s.project, &p)) {
        char *wd = store_workdir(&s), *fd = store_files_dir(d->sid);
        char *workdir = os_abspath(wd, NULL), *files = os_abspath(fd, NULL);
        jval *msgs = store_messages(d->sid);
        char *tools = tools_json(runner.local), *system = prompt_system(runner.local ? tools : NULL);
        char *context = run_context(&s, &p, workdir, files, msgs);
        settings st;
        settings_get(&st);
        // a conversation about to be compacted starts otherwise: nothing to read ahead
        if (!prompt_full(msgs, strlen(system) + strlen(context) + (runner.local ? 0 : strlen(tools)), st.context)) {
            char *msg = turn_user_message(d->sid, d->text, (const char *const *)d->files, d->nfiles, false);
            char perr[64];
            jval *m = json_parse(msg, strlen(msg), perr, sizeof(perr));
            free(msg);
            jval **last = &msgs->child;
            while (*last) last = &(*last)->next;
            *last = m;
            msgs->len++;
            char *req = prompt_bounded(system, context, msgs, s.effort, tools, NULL, 0, run_vision(), runner.local ? 0 : -1);
            char url[1100], auth[300] = "";
            snprintf(url, sizeof(url), "%s/read_ahead", runner.url);
            if (*runner.key) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", runner.key);
            hc_result res;
            hc_request("POST", url, auth, req, strlen(req), NULL, NULL, &runner.cancel_draft, &res);
            free(req);
        }
        json_free(msgs);
        free(system);
        free(context);
        free(tools);
        free(workdir);
        free(files);
        free(wd);
        free(fd);
    }
    free(d->text);
    for (int i = 0; i < d->nfiles; i++) free(d->files[i]);
    free(d);
    pthread_mutex_lock(&runner.mu);
    runner.drafting = false;
    pthread_cond_broadcast(&runner.cv);
    pthread_mutex_unlock(&runner.mu);
    return NULL;
}

bool run_draft(const char *sid, const char *text, const char *const *files, int nfiles) {
    session_info s;
    if (!store_session_get(sid, &s) || (!*text && !nfiles)) return false;
    pthread_mutex_lock(&runner.mu);
    const bool go = !runner.down && !runner.switching && *runner.url && !runner.runs && !runner.drafting &&
                    strcmp(runner.engine, "vllm") && strcmp(runner.engine, "ollama");
    if (go) { runner.cancel_draft = 0; runner.drafting = true; }
    runner.activity = os_time();
    pthread_mutex_unlock(&runner.mu);
    if (!go) return false;
    night_interrupt();
    draft *d = calloc(1, sizeof(draft));
    snprintf(d->sid, sizeof(d->sid), "%s", sid);
    d->text = strdup(text);
    for (int i = 0; i < nfiles && i < 32; i++) d->files[d->nfiles++] = strdup(files[i]);
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    const bool ok = pthread_create(&t, &at, draft_read, d) == 0;
    pthread_attr_destroy(&at);
    if (!ok) {
        free(d->text);
        for (int i = 0; i < d->nfiles; i++) free(d->files[i]);
        free(d);
        pthread_mutex_lock(&runner.mu);
        runner.drafting = false;
        pthread_mutex_unlock(&runner.mu);
    }
    return ok;
}
