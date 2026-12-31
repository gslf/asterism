#ifndef ASTERISM_INTERNAL_CHAT_H
#define ASTERISM_INTERNAL_CHAT_H

#include "../chat.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../util.h"

#define IM_START "<|im_start|>"
#define IM_END "<|im_end|>"
#ifdef ASTERISM_NANO
#define THINK_BEGIN "[THINK]"
#define THINK_END "[/THINK]"
#define TOOLCALL_BEGIN "[TOOL_CALLS]"
#else
#define THINK_BEGIN "<think>"
#define THINK_END "</think>"
#define TOOLCALL_BEGIN "<tool_call>"
#define TOOLCALL_END "</tool_call>"
#endif

typedef struct { char *b; size_t n, cap; } sbuf;

// json.c
void chat_sb_put(sbuf *s, const char *p, size_t n);
void chat_sb_puts(sbuf *s, const char *p);
void chat_py_json_str(sbuf *s, const char *str, size_t n);
void chat_py_json(sbuf *s, const jval *v);

// parse.c
const char *chat_memstr(const char *h, size_t hn, const char *n);
void chat_advance(chat_parser *p, bool final, size_t *r0, size_t *rn, size_t *c0, size_t *cn);

#endif
