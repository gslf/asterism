#ifndef ASTERISM_INTERNAL_JUDGE_H
#define ASTERISM_INTERNAL_JUDGE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../os.h"
#include "../tools.h"

#define MAX_TOKS 256

typedef enum { T_WORD, T_SEP, T_IN, T_OUT } tkind;

typedef struct {
    tkind k;
    char *s;      // the word as the shell sees it, quotes removed (T_IN / T_OUT: the target)
    bool glob;    // has unquoted * ? [ or {
} tok;

typedef struct {
    tok t[MAX_TOKS];
    int n;
} toks;

typedef enum { P_PATHS, P_TEXT, P_PATTERN, P_CD, P_FIND, P_GIT, P_SED, P_AWK, P_JQ, P_COMMAND } policy;

typedef struct {
    const char *name;
    policy pol;
    const char *arg_opts;   // options whose value is the next word: " -n -c --lines " (spaces around each)
    const char *path_opts;  // options whose value is a file
    const char *bad;        // options that write or run programs: whole words, or "=" prefixes for long ones
    const char *bad_short;  // short option letters that do the same, also inside clusters like -rno
    int max_pos;            // positionals allowed (0 = any)
} rule;
typedef struct {
    const tool_ctx *c;
    char base[4096];   // where relative paths start: the work folder, or where cd went
} judge;

// lexer.c
void judge_toks_free(toks *t);
bool judge_lex(const char *s, toks *t);

// rules.c
bool judge_in_list(const char *list, const char *w);
bool judge_bad_option(const rule *r, const char *w);
bool judge_path_ok(judge *j, const char *w, bool glob);
bool judge_git_ok(judge *j, tok *w, int n);
bool judge_find_ok(judge *j, tok *w, int n);
bool judge_sed_script_ok(const char *s);
bool judge_awk_program_ok(const char *s);

#endif
