// Shared path resolution, picture handling and argument accessors.
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../os.h"
#include "tools.h"

char *tool_path(const tool_ctx *c, const char *path) { return os_abspath(path && *path ? path : ".", c->workdir); }

bool tool_inside(const tool_ctx *c, const char *abs) {
    return os_inside(abs, c->workdir) || (c->files_dir && os_inside(abs, c->files_dir));
}

const char *tool_picture_kind(const char *abs) {
    unsigned char head[8] = {0};
    FILE *f = fopen(abs, "rb");
    if (!f) return NULL;
    const size_t n = fread(head, 1, sizeof(head), f);
    fclose(f);
    if (n == 8 && !memcmp(head, "\x89PNG\r\n\x1a\n", 8)) return "PNG";
    if (n >= 3 && !memcmp(head, "\xff\xd8\xff", 3)) return "JPEG";
    return NULL;
}

void tool_set_picture(const tool_ctx *c, const char *abs) {
    if (!c->picture) return;
    free(*c->picture);
    *c->picture = strdup(abs);
}

char *tool_printf(const char *fmt, ...) {
    va_list ap, aq;
    va_start(ap, fmt);
    va_copy(aq, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *s = malloc(n > 0 ? (size_t)n + 1 : 1);
    vsnprintf(s, n > 0 ? (size_t)n + 1 : 1, fmt, aq);
    va_end(aq);
    return s;
}

const char *arg_str(const jval *args, const char *key, const char *def) {
    const jval *v = json_get(args, key);
    return v && v->type == JSTR ? v->str : def;
}

long long arg_int(const jval *args, const char *key, long long def) {
    const jval *v = json_get(args, key);
    if (v && v->type == JSTR) return atoll(v->str);   // small models sometimes quote numbers
    return v && v->type == JNUM ? (long long)v->num : def;
}

bool arg_bool(const jval *args, const char *key, bool def) {
    const jval *v = json_get(args, key);
    if (v && v->type == JSTR) return !strcmp(v->str, "true");
    return v && v->type == JBOOL ? v->b : def;
}
