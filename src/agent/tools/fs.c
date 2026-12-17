// File tools: read, write, edit, move and delete.
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../os.h"
#include "tools.h"

#define LINE_MAX_SHOWN 2000   // longer lines (minified code) are cut when shown
#define READ_BYTES 4096       // a read without limit stops here: data files cost up to a token per 1.4 bytes

static char *missing(const char *what) { return tool_printf("error: %s is missing", what); }

tool_risk risk_write_path(const tool_ctx *c, const jval *a) {
    char *abs = tool_path(c, arg_str(a, "path", ""));
    tool_risk r = tool_inside(c, abs) ? RISK_WRITE : RISK_EXEC;
    free(abs);
    return r;
}

tool_risk risk_move_path(const tool_ctx *c, const jval *a) {
    char *from = tool_path(c, arg_str(a, "from", "")), *to = tool_path(c, arg_str(a, "to", ""));
    tool_risk r = tool_inside(c, from) && tool_inside(c, to) ? RISK_WRITE : RISK_EXEC;
    free(from);
    free(to);
    return r;
}

// growable text
typedef struct { char *p; size_t n, cap; } buf;

static void put(buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        while (b->n + n + 1 > b->cap) b->cap = b->cap ? b->cap * 2 : 4096;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

// Lines [from, from+count) of text, numbered like "    12| text". Stops early when the output passes max bytes;
// *next is then the first line not shown (0 when all were shown).
static void numbered(buf *out, const char *text, long from, long count, size_t max, long *next) {
    long line = 1;
    *next = 0;
    for (const char *p = text; *p && line < from + count; line++) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (line >= from) {
            if (out->n > max) { *next = line; return; }
            char num[24];
            int k = snprintf(num, sizeof(num), "%6ld| ", line);
            put(out, num, (size_t)k);
            put(out, p, n > LINE_MAX_SHOWN ? LINE_MAX_SHOWN : n);
            if (n > LINE_MAX_SHOWN) put(out, " [line cut]", 11);
            put(out, "\n", 1);
        }
        if (!nl) break;
        p = nl + 1;
    }
}

static long count_lines(const char *t, size_t n) {
    long k = n && t[n - 1] != '\n' ? 1 : 0;
    for (size_t i = 0; i < n; i++) k += t[i] == '\n';
    return k;
}

static const char *DOC_NAMES[] = {"", "PDF document", "text document", "spreadsheet", "presentation"};

char *tool_read_file(const tool_ctx *c, const jval *a, bool *ok) {
    const char *path = arg_str(a, "path", NULL);
    if (!path) return missing("path");
    char *abs = tool_path(c, path);
    char *res = NULL, *err = NULL;
    size_t n = 0;
    const doc_kind doc = os_is_dir(abs) || !os_exists(abs) ? DOC_NONE : doc_kind_of(abs);
    char *text = os_is_dir(abs) ? NULL : doc ? doc_text(c, abs, &err) : os_read_file(abs, &n);
    if (text && doc) n = strlen(text);
    if (os_is_dir(abs)) res = tool_printf("error: %s is a folder; use list_files", abs);
    else if (err) res = err;
    else if (!text) res = tool_printf("error: cannot read %s: %s", abs, strerror(errno));
    else if (tool_picture_kind(abs)) {
        res = tool_printf("%s is a %s picture of %zu bytes", abs, tool_picture_kind(abs), n);
        tool_set_picture(c, abs);
        *ok = true;
    } else if (memchr(text, 0, n < 8192 ? n : 8192)) {
        res = tool_printf("%s is a binary file of %zu bytes", abs, n);
        *ok = true;
    } else {
        long from = arg_int(a, "offset", 1), count = arg_int(a, "limit", 200), total = count_lines(text, n), next;
        if (from < 1) from = 1;
        if (count < 1) count = 1;
        buf out = {0};
        char *head = doc ? tool_printf("%s (the text of a %s, %ld line%s)\n", abs, DOC_NAMES[doc], total, total == 1 ? "" : "s")
                         : tool_printf("%s (%ld line%s)\n", abs, total, total == 1 ? "" : "s");
        put(&out, head, strlen(head));
        free(head);
        numbered(&out, text, from, count, json_get(a, "limit") ? TOOL_OUT_MAX : READ_BYTES, &next);
        if (!next && from + count <= total) next = from + count;
        if (next) {
            char tail[96];
            int k = snprintf(tail, sizeof(tail), "[more: read on with offset=%ld]\n", next);
            put(&out, tail, (size_t)k);
        }
        if (from > total && total) {
            char tail[96];
            int k = snprintf(tail, sizeof(tail), "[the file ends at line %ld]\n", total);
            put(&out, tail, (size_t)k);
        }
        res = out.p;
        *ok = true;
    }
    free(text);
    free(abs);
    return res;
}

static bool write_text(const char *abs, const char *text, size_t n) {
    char *dir = strdup(abs);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) { *slash = 0; os_mkdirs(dir); }
    free(dir);
    FILE *f = fopen(abs, "wb");   // in place, so the file keeps its permissions and links
    if (!f) return false;
    bool good = fwrite(text, 1, n, f) == n;
    return (fclose(f) == 0) && good;
}

char *tool_write_file(const tool_ctx *c, const jval *a, bool *ok) {
    const char *path = arg_str(a, "path", NULL), *content = arg_str(a, "content", NULL);
    if (!path) return missing("path");
    if (!content) return missing("content");
    char *abs = tool_path(c, path);
    bool existed = os_exists(abs);
    size_t n = strlen(content);
    char *res, *err = NULL;
    const doc_kind doc = doc_kind_of(abs);
    if (os_is_dir(abs)) res = tool_printf("error: %s is a folder", abs);
    else if (doc && !doc_make(c, abs, content, &err)) res = err;
    else if (doc) {
        res = tool_printf("%s %s: a %s of %lld bytes, made from %s", existed ? "replaced" : "created", abs, DOC_NAMES[doc],
                          os_size(abs), doc == DOC_SHEET ? "CSV" : "HTML");
        *ok = true;
    } else if (!write_text(abs, content, n)) res = tool_printf("error: cannot write %s: %s", abs, strerror(errno));
    else {
        const long lines = count_lines(content, n);
        res = tool_printf("%s %s: %zu bytes, %ld line%s", existed ? "replaced" : "created", abs, n, lines, lines == 1 ? "" : "s");
        *ok = true;
    }
    free(abs);
    return res;
}

static size_t occurrences(const char *text, const char *needle) {
    size_t k = 0, nl = strlen(needle);
    for (const char *p = text; (p = strstr(p, needle)); p += nl) k++;
    return k;
}

char *tool_edit_file(const tool_ctx *c, const jval *a, bool *ok) {
    const char *path = arg_str(a, "path", NULL), *old = arg_str(a, "old_text", NULL), *new = arg_str(a, "new_text", NULL);
    if (!path) return missing("path");
    if (!old || !*old) return missing("old_text");
    if (!new) return missing("new_text");
    char *abs = tool_path(c, path);
    if (doc_kind_of(abs)) {
        char *e = tool_printf("error: %s is a document: write it again with write_file", abs);
        free(abs);
        return e;
    }
    size_t n;
    char *text = os_read_file(abs, &n), *res;
    size_t k = text ? occurrences(text, old) : 0;
    const bool all = arg_bool(a, "replace_all", false);
    if (!text) res = tool_printf("error: cannot read %s: %s", abs, strerror(errno));
    else if (!k) res = tool_printf("error: old_text was not found in %s; search for a short nearby snippet and copy it exactly, "
                                   "spaces and indentation included", abs);
    else if (k > 1 && !all) res = tool_printf("error: old_text occurs %zu times in %s; include more surrounding lines to "
                                              "make it unique, or set replace_all", k, abs);
    else {
        buf out = {0};
        const size_t ol = strlen(old), nw = strlen(new);
        long first_line = 0;
        const char *p = text;
        for (const char *hit; (hit = strstr(p, old)) && (all || p == text); p = hit + ol) {
            if (!first_line) {
                first_line = 1;
                for (const char *q = text; q < hit; q++) first_line += *q == '\n';
            }
            put(&out, p, (size_t)(hit - p));
            put(&out, new, nw);
            if (!all) { p = hit + ol; break; }
        }
        put(&out, p, strlen(p));
        if (!out.p) put(&out, "", 0);
        if (!write_text(abs, out.p, out.n)) res = tool_printf("error: cannot write %s: %s", abs, strerror(errno));
        else {
            // show the changed lines, so the model can check the result without reading the file again
            buf show = {0};
            char *head = tool_printf("edited %s: %zu replacement%s. Now:\n", abs, all ? k : 1, (all ? k : 1) > 1 ? "s" : "");
            put(&show, head, strlen(head));
            free(head);
            // The replacement itself is already in the conversation. Show how
            // it joins the existing code, without returning a large block twice.
            long next, lines = count_lines(new, nw);
            long from = first_line > 1 ? first_line - 1 : 1;
            if (lines > 6) {
                numbered(&show, out.p, from, first_line - from + 2, 768, &next);
                put(&show, "...\n", 4);
                numbered(&show, out.p, first_line + lines - 2, 3, show.n + 768, &next);
            } else numbered(&show, out.p, from, first_line - from + lines + 1, 1536, &next);
            res = show.p;
            *ok = true;
        }
        free(out.p);
    }
    free(text);
    free(abs);
    return res;
}

char *tool_move_path(const tool_ctx *c, const jval *a, bool *ok) {
    const char *from = arg_str(a, "from", NULL), *to = arg_str(a, "to", NULL);
    if (!from) return missing("from");
    if (!to) return missing("to");
    char *f = tool_path(c, from), *t = tool_path(c, to), *res;
    char *dir = strdup(t), *slash = strrchr(dir, '/');
    if (slash && slash != dir) { *slash = 0; os_mkdirs(dir); }
    free(dir);
    if (!os_exists(f)) res = tool_printf("error: %s does not exist", f);
    else if (os_exists(t)) res = tool_printf("error: %s already exists", t);
    else if (rename(f, t) != 0) res = tool_printf("error: cannot move %s to %s: %s", f, t, strerror(errno));
    else {
        res = tool_printf("moved %s to %s", f, t);
        *ok = true;
    }
    free(f);
    free(t);
    return res;
}

char *tool_delete_path(const tool_ctx *c, const jval *a, bool *ok) {
    const char *path = arg_str(a, "path", NULL);
    if (!path) return missing("path");
    char *abs = tool_path(c, path), *res;
    if (!strcmp(abs, "/") || !strcmp(abs, os_home()) || !strcmp(abs, c->workdir))
        res = tool_printf("error: refusing to delete %s", abs);
    else if (!os_exists(abs)) res = tool_printf("error: %s does not exist", abs);
    else if (!os_rmtree(abs)) res = tool_printf("error: cannot delete all of %s: %s", abs, strerror(errno));
    else {
        res = tool_printf("deleted %s", abs);
        *ok = true;
    }
    free(abs);
    return res;
}
