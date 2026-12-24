// Conversation history and the consistent prefix copied into a new branch.
#define _GNU_SOURCE
#include "internal.h"

jval *store_messages(const char *id) {
    char path[4096];
    store_path_of(path, sizeof(path), "sessions", id, "messages.jsonl");
    char err[64];
    jval *arr = json_parse("[]", 2, err, sizeof(err));
    if (!store_id_ok(id)) return arr;
    pthread_mutex_lock(&store_mutex);
    char *text = os_read_file(path, NULL);
    pthread_mutex_unlock(&store_mutex);
    jval **tail = &arr->child;
    for (char *line = text; line && *line;) {
        char *nl = strchr(line, '\n');
        size_t n = nl ? (size_t)(nl - line) : strlen(line);
        jval *m = n ? json_parse(line, n, err, sizeof(err)) : NULL;
        if (m && m->type == JOBJ) {
            *tail = m;
            tail = &m->next;
            arr->len++;
        } else json_free(m);
        line = nl ? nl + 1 : NULL;
    }
    free(text);
    return arr;
}

char *store_messages_text(const char *id) {
    char path[4096];
    store_path_of(path, sizeof(path), "sessions", id, "messages.jsonl");
    size_t n = 0;
    pthread_mutex_lock(&store_mutex);
    char *text = store_id_ok(id) ? os_read_file(path, &n) : NULL;
    pthread_mutex_unlock(&store_mutex);
    char *out = malloc(n + 3), *o = out;   // the lines, joined with commas
    *o++ = '[';
    for (size_t i = 0; i < n; i++) {
        if (text[i] != '\n') *o++ = text[i];
        else if (i + 1 < n) *o++ = ',';
    }
    *o++ = ']';
    *o = 0;
    free(text);
    return out;
}

int store_append(const char *id, const char *message_json) {
    if (!store_id_ok(id) || strchr(message_json, '\n')) return -1;   // the writer escapes newlines: one line each
    char path[4096];
    store_path_of(path, sizeof(path), "sessions", id, "messages.jsonl");
    pthread_mutex_lock(&store_mutex);
    size_t n = 0;
    char *text = os_read_file(path, &n);
    int index = 0;
    for (size_t i = 0; i < n; i++) index += text[i] == '\n';
    free(text);
    if (!os_append_file(path, message_json) || !os_append_file(path, "\n")) index = -1;
    pthread_mutex_unlock(&store_mutex);
    return index;
}

bool store_truncate(const char *id, int n) {
    if (!store_id_ok(id) || n < 0) return false;
    char path[4096];
    store_path_of(path, sizeof(path), "sessions", id, "messages.jsonl");
    pthread_mutex_lock(&store_mutex);
    size_t len = 0;
    char *text = os_read_file(path, &len);
    size_t cut = 0;
    for (int k = 0; text && cut < len && k < n; k++) {
        const char *nl = memchr(text + cut, '\n', len - cut);
        cut = nl ? (size_t)(nl - text) + 1 : len;
    }
    const bool ok = text && os_write_file(path, text, cut);
    pthread_mutex_unlock(&store_mutex);
    free(text);
    return ok;
}

bool store_branch(const char *id, int n, session_info *out) {
    if (!store_id_ok(id)) return false;
    char from[4096], to[4096];
    store_path_of(from, sizeof(from), "sessions", id, "session.json");
    pthread_mutex_lock(&store_mutex);
    session_info s;
    if (!store_session_load(from, &s)) { pthread_mutex_unlock(&store_mutex); return false; }
    *out = s;
    store_new_id('s', out->id);
    snprintf(out->title, sizeof(out->title), "%.140s (branch)", s.title);
    out->aster[0] = 0;
    if (!s.files_of[0]) snprintf(out->files_of, sizeof(out->files_of), "%s", s.id);
    out->copied = n;
    if (!project_available_locked(out->project) || !store_session_put_locked(out, true)) { pthread_mutex_unlock(&store_mutex); return false; }
    store_path_of(from, sizeof(from), "sessions", id, "messages.jsonl");
    store_path_of(to, sizeof(to), "sessions", out->id, "messages.jsonl");
    size_t len = 0;
    char *text = os_read_file(from, &len);
    size_t cut = 0;
    for (int k = 0; text && cut < len && k < n; k++) {
        const char *nl = memchr(text + cut, '\n', len - cut);
        cut = nl ? (size_t)(nl - text) + 1 : len;
    }
    bool ok = os_write_file(to, text ? text : "", cut);
    free(text);
    // the same context: the prompt starts as the origin's did, so the engine resumes where they part
    store_path_of(from, sizeof(from), "sessions", id, "context.txt");
    store_path_of(to, sizeof(to), "sessions", out->id, "context.txt");
    if (os_exists(from)) ok &= os_copy(from, to);
    if (!ok) {
        store_path_of(to, sizeof(to), "sessions", out->id, NULL);
        os_rmtree(to);
    }
    pthread_mutex_unlock(&store_mutex);
    return ok;
}
