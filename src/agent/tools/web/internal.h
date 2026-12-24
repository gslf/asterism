#ifndef ASTERISM_INTERNAL_WEB_H
#define ASTERISM_INTERNAL_WEB_H

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "../../os.h"
#include "../../store.h"
#include "../tools.h"

#define TYPE_MARK "\n@@asterism-content-type:"

typedef struct { char *p; size_t n, cap; } buf;

// fetch.c
char *web_page_result(const char *what, const char *text, bool *ok);
char *web_download(const char *url, const tool_ctx *c, char **type, size_t *len, char **err);
char *web_fetch(const tool_ctx *c, const char *url, bool *ok);

// search.c
char *web_search(const tool_ctx *c, const char *query, bool *ok);

#endif
