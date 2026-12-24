// The project diary: three lines the harness writes at the end of each turn (what was asked, what changed, how it
// ended), no model involved. A new session of the project starts with the latest entries, so the model knows what
// happened before without reading old sessions. Kept in <data>/diary/<project>.txt.
#define _GNU_SOURCE
#include "diary.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "os.h"
#include "store.h"

#define LINE_MAX_TEXT 160   // bytes of the request and of the answer in a line
#define KEEP_BYTES 65536    // the file is cut back to its newest half past this

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static char *file_of(const char *project) {
    char *p = malloc(4200);
    snprintf(p, 4200, "%s/diary/%s.txt", store_root(), project);
    return p;
}

// the start of s on one line, cut at a character boundary
static void one_line(char *out, size_t n, const char *s) {
    while (*s == ' ' || *s == '\n' || *s == '#' || *s == '*') s++;
    size_t k = 0;
    for (; *s && k + 4 < n && k < LINE_MAX_TEXT; s++) out[k++] = *s == '\n' || *s == '\t' ? ' ' : *s;
    while (k > 0 && ((unsigned char)out[k - 1] & 0xC0) == 0x80) k--;   // a cut character
    if (k > 0 && ((unsigned char)out[k - 1] & 0xC0) == 0xC0) k--;
    out[k] = 0;
    if (*s) snprintf(out + k, n - k, "…");
}

void diary_turn(const char *project, const char *title, const jval *msgs, int from) {
    const jval *m = json_at(msgs, (size_t)from);
    if (!m) return;
    char asked[256], answer[256] = "", changed[512] = "", ran[256] = "";
    one_line(asked, sizeof(asked), json_str(json_get(m, "content"), ""));
    size_t nc = 0, nchanged = 0;
    for (const jval *x = m->next; x; x = x->next) {
        const char *role = json_str(json_get(x, "role"), "");
        if (!strcmp(role, "assistant")) {
            const char *c = json_str(json_get(x, "content"), "");
            if (*c && !json_get(x, "tool_calls")) one_line(answer, sizeof(answer), c);
            const jval *tc = json_get(x, "tool_calls");
            for (const jval *c2 = tc ? tc->child : NULL; c2; c2 = c2->next) {
                const char *name = json_str(json_path(c2, "function.name"), "");
                const char *args = json_str(json_path(c2, "function.arguments"), "");
                char err[64];
                jval *a = json_parse(args, strlen(args), err, sizeof(err));
                const char *path = json_str(json_get(a, "path"), json_str(json_get(a, "to"), NULL));
                if (path && (!strcmp(name, "write_file") || !strcmp(name, "edit_file") || !strcmp(name, "move_path") ||
                             !strcmp(name, "delete_path"))) {
                    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
                    if (!strstr(changed, base) && nc + strlen(base) + 4 < sizeof(changed)) {
                        nc += (size_t)snprintf(changed + nc, sizeof(changed) - nc, "%s%s", nchanged ? ", " : "", base);
                        nchanged++;
                    }
                }
                if (!strcmp(name, "run_command")) one_line(ran, sizeof(ran), json_str(json_get(a, "command"), ""));
                json_free(a);
            }
        }
    }
    char when[32];
    struct tm tm;
    os_localtime(os_time(), &tm);
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M", &tm);
    char entry[1600];
    snprintf(entry, sizeof(entry), "%s · %.80s\n- Asked: %s\n- Changed: %s%s%s\n- Answer: %s\n", when, title, asked,
             nchanged ? changed : "nothing", *ran ? " · last command: " : "", ran, *answer ? answer : "(none)");
    char *path = file_of(project), *dir = strdup(path);
    *strrchr(dir, '/') = 0;
    pthread_mutex_lock(&g_mu);
    os_mkdirs(dir);
    os_append_file(path, entry);
    if (os_size(path) > KEEP_BYTES) {   // keep the newest entries
        size_t n;
        char *all = os_read_file(path, &n), *cut = all ? strstr(all + n / 2, "\n20") : NULL;
        if (cut) os_write_file(path, cut + 1, n - (size_t)(cut + 1 - all));
        free(all);
    }
    pthread_mutex_unlock(&g_mu);
    free(path);
    free(dir);
}

char *diary_recent(const char *project, int entries) {
    char *path = file_of(project);
    size_t n;
    pthread_mutex_lock(&g_mu);
    char *all = os_read_file(path, &n);
    pthread_mutex_unlock(&g_mu);
    free(path);
    if (!all || !n) { free(all); return NULL; }
    // entries start with a date at the start of a line: go back `entries` of them from the end
    const char *start = all;
    int found = 0;
    for (size_t i = n; i-- > 0;)
        if ((i == 0 || all[i - 1] == '\n') && !strncmp(all + i, "20", 2) && ++found == entries) { start = all + i; break; }
    char *out = strdup(start);
    free(all);
    return out;
}

bool diary_delete(const char *project) {
    char *path = file_of(project);
    pthread_mutex_lock(&g_mu);
    bool ok = os_rmtree(path);
    pthread_mutex_unlock(&g_mu);
    free(path);
    return ok;
}
