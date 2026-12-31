#ifndef ASTERISM_INTERNAL_CTX_H
#define ASTERISM_INTERNAL_CTX_H

#include "../prompt.h"
#include "../run.h"

#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../diary.h"
#include "../memory.h"
#include "../os.h"
#include "../../util.h"
#include "../../model.h"
#include "../tools/tools.h"

#define BYTES_PER_TOKEN 2      // agent sessions (code, JSON, logs) measure about 2.2 bytes per token
#define FIXED_BYTES_PER_TOKEN 4   // the instructions and the tools: 4.5 and 3.8 bytes per token, measured
#define REPLY_RESERVE 8192     // tokens of the context left for the reply
#define USER_TEXT_MAX 1200     // bytes of one user message in the ledger
#define FILES_MAX 30           // changed files listed in the ledger
#define DIARY_ENTRIES 5        // turns of the project's diary a new session starts with
#define PICTURE_TOKENS 700     // a picture in the prompt (the engine reads at most ~640 tokens of one)

typedef struct { char *p; size_t n, cap; } text;

// context.c
void ctx_add(text *t, const char *s, size_t n);
void ctx_adds(text *t, const char *s);
void ctx_addf(text *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// limits.c
const char *ctx_role_of(const jval *m);
bool ctx_is_compact(const jval *m);
const jval *ctx_latest_compact(const jval *msgs, int *kept, int *at);
bool ctx_in_prompt(const jval *m, int k, int kept);

#endif
