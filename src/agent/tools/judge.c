// The command judge: tells without the model whether a shell command only reads, so it can run without asking.
// It reads the command the way the shell does: words, quotes, pipes, lists (; && ||) and redirections. A command only
// reads when every part of it is a known reader (cat, grep, ls, git status, ...) used without the options that write
// or run programs, writes only to /dev/null, and names only files inside the work folder (or the session's files
// folder) that are not places of keys. Anything it does not understand (expansions, subshells, here-documents,
// background jobs, variables) is left to the user.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../os.h"
#include "tools.h"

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

static void toks_free(toks *t) {
    for (int i = 0; i < t->n; i++) free(t->t[i].s);
    t->n = 0;
}

static bool add(toks *t, tkind k, char *s, bool glob) {
    if (t->n == MAX_TOKS) { free(s); return false; }
    t->t[t->n++] = (tok){k, s, glob};
    return true;
}

// A $ the shell leaves as it is: at the end of a word or a regular expression, as in grep 'x$' or "E42($|[^0-9])".
static bool plain_dollar(char next) { return !next || strchr(" \t\n)|/];&\"", next); }

// One word from *pp: quotes removed. False on what is not plain text: $ expansions, backquotes, parentheses.
static bool word(const char **pp, char **out, bool *glob) {
    const char *p = *pp;
    size_t cap = strlen(p) + 1, n = 0;
    char *w = malloc(cap);
    *glob = false;
    while (*p && !strchr(" \t\n;&|<>()", *p)) {
        if (*p == '\'') {
            const char *e = strchr(p + 1, '\'');
            if (!e) goto bad;
            memcpy(w + n, p + 1, (size_t)(e - p - 1));
            n += (size_t)(e - p - 1);
            p = e + 1;
        } else if (*p == '"') {
            for (p++; *p && *p != '"'; p++) {
                if ((*p == '$' && !plain_dollar(p[1])) || *p == '`') goto bad;
                if (*p == '\\' && p[1] && strchr("\"\\$`\n", p[1])) p++;
                w[n++] = *p;
            }
            if (*p != '"') goto bad;
            p++;
        } else if (*p == '\\') {
            if (!p[1]) goto bad;
            w[n++] = p[1];
            p += 2;
        } else if ((*p == '$' && !plain_dollar(p[1])) || *p == '`') goto bad;
        else {
            if (strchr("*?[{", *p)) *glob = true;
            w[n++] = *p++;
        }
    }
    w[n] = 0;
    *pp = p;
    *out = w;
    return true;
bad:
    free(w);
    return false;
}

static bool lex(const char *s, toks *t) {
    const char *p = s;
    t->n = 0;
    while (*p) {
        if (*p == ' ' || *p == '\t') { p++; continue; }
        if (*p == '#') { while (*p && *p != '\n') p++; continue; }
        if (*p == '\n' || *p == ';') { p++; if (!add(t, T_SEP, NULL, false)) return false; continue; }
        if ((p[0] == '&' && p[1] == '&') || (p[0] == '|' && p[1] == '|') || (p[0] == '|' && p[1] == '&')) {
            p += 2;
            if (!add(t, T_SEP, NULL, false)) return false;
            continue;
        }
        if (*p == '|') { p++; if (!add(t, T_SEP, NULL, false)) return false; continue; }
        // redirections: [N]> [N]>> [N]>| &> &>> [N]>&M [N]<
        const char *q = p;
        while (*q >= '0' && *q <= '9') q++;
        const bool amp = *p == '&' && q == p && p[1] == '>';
        if (amp) q = p + 1;
        if (*q == '>' || *q == '<') {
            const bool out = *q == '>';
            q++;
            if (!out && (*q == '<' || *q == '>' || *q == '&')) return false;   // here-documents, <>, <&
            if (out && (*q == '>' || *q == '|')) q++;
            if (out && *q == '&' && !amp) {   // >&M: to another descriptor
                q++;
                if (*q < '0' || *q > '9') return false;
                while (*q >= '0' && *q <= '9') q++;
                p = q;
                continue;
            }
            while (*q == ' ' || *q == '\t') q++;
            char *w = NULL;
            bool g;
            if (!word(&q, &w, &g)) return false;
            if (!*w) { free(w); return false; }
            p = q;
            if (!add(t, out ? T_OUT : T_IN, w, g)) return false;
            continue;
        }
        if (*p == '&' || *p == '(' || *p == ')' || *p == '<' || *p == '>') return false;   // jobs, subshells
        char *w;
        bool g;
        if (!word(&p, &w, &g)) return false;
        if (!add(t, T_WORD, w, g)) return false;
    }
    return true;
}

/* ---------------- what each command may do ---------------- */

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

static const rule RULES[] = {
    {"cat", P_PATHS, NULL, NULL, NULL, NULL, 0},
    {"head", P_PATHS, " -n -c --lines --bytes ", NULL, NULL, NULL, 0},
    {"tail", P_PATHS, " -n -c --lines --bytes -s --sleep-interval --pid ", NULL, NULL, NULL, 0},
    {"wc", P_PATHS, NULL, NULL, " --files0-from ", NULL, 0},
    {"nl", P_PATHS, NULL, NULL, NULL, NULL, 0},
    {"ls", P_PATHS, " -I -w -T --ignore --width --tabsize --hide ", NULL, NULL, NULL, 0},
    {"tree", P_PATHS, " -L -I -P --filelimit ", NULL, " --fromfile ", "o", 0},
    {"du", P_PATHS, " -d --max-depth -t --threshold --exclude ", NULL, " --files0-from ", NULL, 0},
    {"df", P_PATHS, " -t -x --type --exclude-type ", NULL, NULL, NULL, 0},
    {"stat", P_PATHS, " -c --format --printf ", NULL, NULL, NULL, 0},
    {"file", P_PATHS, " -m -F --magic-file --separator ", NULL, " -f --files-from -C --compile ", NULL, 0},
    {"cut", P_PATHS, " -d -f -c -b --delimiter --fields --characters --bytes --output-delimiter ", NULL, NULL, NULL, 0},
    {"sort", P_PATHS, " -k -t -S --key --field-separator --buffer-size ", NULL,
     " -o --output --compress-program -T --temporary-directory --files0-from ", "oT", 0},
    {"uniq", P_PATHS, " -f -s -w --skip-fields --skip-chars --check-chars ", NULL, NULL, NULL, 1},
    {"column", P_PATHS, " -s -c -t -o -N --separator --output-separator --table-columns ", NULL, NULL, NULL, 0},
    {"diff", P_PATHS, " -U -C -x -X -I -L --label --exclude --ignore-matching-lines ", NULL, " --from-file --to-file ", NULL, 0},
    {"cmp", P_PATHS, " -i -n --ignore-initial --bytes ", NULL, NULL, NULL, 0},
    {"comm", P_PATHS, " --output-delimiter ", NULL, NULL, NULL, 0},
    {"md5sum", P_PATHS, NULL, NULL, NULL, NULL, 0},
    {"sha1sum", P_PATHS, NULL, NULL, NULL, NULL, 0},
    {"sha256sum", P_PATHS, NULL, NULL, NULL, NULL, 0},
    {"sha512sum", P_PATHS, NULL, NULL, NULL, NULL, 0},
    {"b2sum", P_PATHS, NULL, NULL, NULL, NULL, 0},
    {"cksum", P_PATHS, NULL, NULL, NULL, NULL, 0},
    {"strings", P_PATHS, " -n -t -e --bytes --radix --encoding ", NULL, NULL, NULL, 0},
    {"od", P_PATHS, " -A -j -N -t -w --address-radix --skip-bytes --read-bytes --format --width ", NULL, NULL, NULL, 0},
    {"hexdump", P_PATHS, " -n -s -e ", NULL, " -f ", NULL, 0},
    {"xxd", P_PATHS, " -c -g -l -s -o ", NULL, NULL, "r", 1},
    {"realpath", P_PATHS, NULL, NULL, NULL, NULL, 0},
    {"readlink", P_PATHS, NULL, NULL, NULL, NULL, 0},
    {"grep", P_PATTERN, " -e -f -m -A -B -C -d -D --regexp --file --max-count --after-context --before-context --context "
                         "--include --exclude --exclude-dir --label --devices --directories --binary-files ",
     " -f --file ", NULL, NULL, 0},
    {"egrep", P_PATTERN, " -e -f -m -A -B -C --regexp --file --max-count --include --exclude --exclude-dir ", " -f --file ",
     NULL, NULL, 0},
    {"fgrep", P_PATTERN, " -e -f -m -A -B -C --regexp --file --max-count --include --exclude --exclude-dir ", " -f --file ",
     NULL, NULL, 0},
    {"rg", P_PATTERN, " -e -f -g -m -A -B -C -t -T -M -j -E -r --regexp --file --glob --iglob --max-count --type "
                       "--type-not --max-columns --threads --encoding --replace --max-depth --sort --sortr --context "
                       "--after-context --before-context --max-filesize --type-add ",
     " -f --file ", " --pre --pre-glob --search-zip -z ", "z", 0},
    {"sed", P_SED, " -l --line-length ", NULL, " -i --in-place -f --file ", "if", 0},
    {"awk", P_AWK, " -F -v --field-separator --assign ", NULL, " -f --file -i --include -l --load -E --exec ", "fiIlE", 0},
    {"gawk", P_AWK, " -F -v --field-separator --assign ", NULL, " -f --file -i --include -l --load -E --exec ", "fiIlE", 0},
    {"jq", P_JQ, " --indent --arg --argjson ", NULL, " -f --from-file --rawfile --slurpfile ", "f", 0},
    {"find", P_FIND, NULL, NULL, NULL, NULL, 0},
    {"git", P_GIT, NULL, NULL, NULL, NULL, 0},
    {"cd", P_CD, NULL, NULL, NULL, NULL, 1},
    {"command", P_COMMAND, NULL, NULL, NULL, NULL, 0},
    {"echo", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"printf", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"basename", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"dirname", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"tr", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"seq", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"sleep", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"true", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"false", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"test", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"[", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"pwd", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"which", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"type", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"whoami", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"id", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"uname", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"nproc", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"uptime", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"free", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"ps", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"pgrep", P_TEXT, NULL, NULL, NULL, NULL, 0},
    {"date", P_TEXT, " -d --date -r --reference ", NULL, " -s --set -f --file ", "sf", 0},
};

typedef struct {
    const tool_ctx *c;
    char base[4096];   // where relative paths start: the work folder, or where cd went
} judge;

static bool in_list(const char *list, const char *w) {   // w is one of the words of " a b c "
    if (!list) return false;
    const size_t n = strlen(w);
    for (const char *p = strstr(list, w); p; p = strstr(p + 1, w))
        if (p > list && p[-1] == ' ' && p[n] == ' ') return true;
    return false;
}

static bool bad_option(const rule *r, const char *w) {
    if (in_list(r->bad, w)) return true;
    const char *eq = strchr(w, '=');
    if (eq && r->bad) {   // --output=x
        char head[64];
        snprintf(head, sizeof(head), "%.*s", (int)(eq - w), w);
        if (in_list(r->bad, head)) return true;
    }
    if (w[0] == '-' && w[1] != '-' && r->bad_short)
        for (const char *p = w + 1; *p; p++)
            if (strchr(r->bad_short, *p)) return true;
    return false;
}

// A file named by the command: inside the work or files folder, and not a place of keys. A glob is judged by the
// folder it starts in.
static bool path_ok(judge *j, const char *w, bool glob) {
    if (!*w || !strcmp(w, "-")) return true;
    char part[4096];
    snprintf(part, sizeof(part), "%s", w);
    if (glob) {
        char *g = part + strcspn(part, "*?[{");
        *g = 0;
        char *slash = strrchr(part, '/');
        if (slash) slash[slash == part ? 1 : 0] = 0;
        else part[0] = 0;
    }
    char *abs = os_abspath(*part ? part : ".", j->base);
    const bool ok = tool_inside(j->c, abs) && !tool_secret(abs);
    free(abs);
    return ok;
}

// git: only the subcommands that read, and only their reading forms
static bool git_ok(judge *j, tok *w, int n) {
    int i = 1;
    for (; i < n; i++) {   // options before the subcommand
        const char *a = w[i].s;
        if (!strcmp(a, "--no-pager") || !strcmp(a, "-P") || !strcmp(a, "--no-optional-locks")) continue;
        if (!strcmp(a, "-C") && i + 1 < n) {
            if (!path_ok(j, w[i + 1].s, w[i + 1].glob)) return false;
            char *abs = os_abspath(w[i + 1].s, j->base);
            snprintf(j->base, sizeof(j->base), "%s", abs);
            free(abs);
            i++;
            continue;
        }
        if (a[0] == '-') return false;   // -c, --exec-path, --git-dir ...
        break;
    }
    if (i == n) return true;   // git alone prints its help
    const char *sub = w[i].s;
    static const char *const READ[] = {"status", "log", "diff", "show", "rev-parse", "ls-files", "ls-tree", "blame",
                                       "describe", "shortlog", "cat-file", "grep", "rev-list", "whatchanged", "help",
                                       "version", "merge-base", "name-rev", "count-objects"};
    bool known = false;
    for (size_t k = 0; k < sizeof(READ) / sizeof(READ[0]); k++) known |= !strcmp(sub, READ[k]);
    const int first = i + 1;
    if (!known) {
        if (!strcmp(sub, "branch") || !strcmp(sub, "tag")) {
            static const char *const LIST[] = {"-a", "-r", "-v", "-vv", "-l", "--list", "--all", "--remotes",
                                               "--verbose", "--show-current", "--merged", "--no-merged", "--contains",
                                               "-n"};
            bool listing = !strcmp(sub, "branch");   // git tag NAME makes a tag; git branch NAME a branch
            for (int k = first; k < n; k++) {
                const char *a = w[k].s;
                bool ok = !strncmp(a, "--sort=", 7) || !strncmp(a, "--format=", 9);
                for (size_t m = 0; m < sizeof(LIST) / sizeof(LIST[0]); m++) ok |= !strcmp(a, LIST[m]);
                if (!strcmp(a, "-l") || !strcmp(a, "--list")) listing = true;
                if (!ok && (a[0] == '-' || !listing)) return false;
                if (!ok && !strcmp(sub, "branch") && k == first) return false;
            }
            return true;
        }
        if (!strcmp(sub, "remote")) return first == n || !strcmp(w[first].s, "-v") || !strcmp(w[first].s, "show") ||
                                           !strcmp(w[first].s, "get-url");
        if (!strcmp(sub, "stash") || !strcmp(sub, "reflog") || !strcmp(sub, "worktree"))
            return first < n && (!strcmp(w[first].s, "list") || !strcmp(w[first].s, "show"));
        if (!strcmp(sub, "config")) {
            for (int k = first; k < n; k++)
                if (!strcmp(w[k].s, "--get") || !strcmp(w[k].s, "--list") || !strcmp(w[k].s, "-l") ||
                    !strcmp(w[k].s, "--get-regexp") || !strcmp(w[k].s, "--get-all"))
                    return true;
            return false;
        }
        return false;
    }
    for (int k = first; k < n; k++) {
        const char *a = w[k].s;
        if (!strncmp(a, "--output", 8) || !strcmp(a, "--ext-diff") || !strncmp(a, "--open-files-in-pager", 21) ||
            !strcmp(a, "-O"))
            return false;
    }
    return true;
}

// find: start folders inside, and no action that runs or deletes
static bool find_ok(judge *j, tok *w, int n) {
    int i = 1;
    for (; i < n && w[i].s[0] != '-' && strcmp(w[i].s, "(") && strcmp(w[i].s, "!"); i++)
        if (!path_ok(j, w[i].s, w[i].glob)) return false;
    static const char *const BAD[] = {"-exec", "-execdir", "-ok", "-okdir", "-delete", "-fprint", "-fprint0", "-fprintf",
                                      "-fls"};
    for (; i < n; i++)
        for (size_t k = 0; k < sizeof(BAD) / sizeof(BAD[0]); k++)
            if (!strcmp(w[i].s, BAD[k])) return false;
    return true;
}

// a sed script that only prints, deletes and substitutes (no w, W, e, r, R, a, i, c)
static bool sed_script_ok(const char *s) {
    const char *p = s;
    for (;;) {
        while (*p && strchr(" \t\n;{}!", *p)) p++;
        if (!*p) return true;
        for (int a = 0; a < 2; a++) {   // up to two addresses
            if (*p == '/') {
                for (p++; *p && *p != '/'; p++) if (*p == '\\' && p[1]) p++;
                if (*p != '/') return false;
                p++;
            } else while ((*p >= '0' && *p <= '9') || *p == '$' || *p == '~' || *p == '+') p++;
            if (*p != ',') break;
            p++;
        }
        while (*p == ' ' || *p == '!') p++;
        const char c = *p;
        if (!c) return true;
        p++;
        if (strchr("pdDqQnN=lgGhHxzP", c)) continue;
        if (c == 's' || c == 'y') {
            const char d = *p;
            if (!d || d == '\\' || d == '\n') return false;
            p++;
            for (int part = 0; part < 2; part++) {
                for (; *p && *p != d; p++) if (*p == '\\' && p[1]) p++;
                if (*p != d) return false;
                p++;
            }
            for (; *p && !strchr(" \t\n;}", *p); p++)
                if (c == 'y' || !strchr("gpiImM0123456789", *p)) return false;   // w and e write or run
            continue;
        }
        return false;
    }
}

// an awk program that does not run commands or write files: no system, getline or pipes, and every > a comparison
static bool awk_program_ok(const char *s) {
    if (strstr(s, "system") || strstr(s, "getline") || strchr(s, '|') || strstr(s, "close")) return false;
    for (const char *p = strchr(s, '>'); p; p = strchr(p + 1, '>'))
        if (p[1] != '=') return false;
    return true;
}

static bool simple_ok(judge *j, tok *w, int n) {
    if (!n) return true;
    const char *name = w[0].s;
    if (strchr(name, '/') || strchr(name, '=')) return false;   // ./script, VAR=value
    const rule *r = NULL;
    for (size_t i = 0; i < sizeof(RULES) / sizeof(RULES[0]) && !r; i++)
        if (!strcmp(RULES[i].name, name)) r = &RULES[i];
    if (!r) return false;
    if (r->pol == P_GIT) return git_ok(j, w, n);
    if (r->pol == P_FIND) return find_ok(j, w, n);
    if (r->pol == P_COMMAND) return n >= 2 && (!strcmp(w[1].s, "-v") || !strcmp(w[1].s, "-V"));
    bool opts = true, pattern_given = false, first_pos = true;
    int npos = 0;
    for (int i = 1; i < n; i++) {
        const char *a = w[i].s;
        if (opts && !strcmp(a, "--")) { opts = false; continue; }
        if (opts && a[0] == '-' && a[1]) {
            if (bad_option(r, a)) return false;
            if (!strcmp(a, "-e") || !strcmp(a, "--regexp") || !strncmp(a, "--regexp=", 9) || !strcmp(a, "-f") ||
                !strcmp(a, "--file") || !strncmp(a, "--file=", 7) || (a[1] == 'e' && a[2] && r->pol == P_PATTERN))
                pattern_given = true;
            if (r->pol == P_SED && (!strcmp(a, "-e") || !strcmp(a, "--expression"))) {
                if (i + 1 >= n || !sed_script_ok(w[i + 1].s)) return false;
                pattern_given = true;
                i++;
                continue;
            }
            if (r->pol == P_SED && !strncmp(a, "--expression=", 13)) {
                if (!sed_script_ok(a + 13)) return false;
                pattern_given = true;
                continue;
            }
            if (in_list(r->arg_opts, a) || in_list(r->path_opts, a)) {
                if (i + 1 >= n) return false;
                if (in_list(r->path_opts, a) && !path_ok(j, w[i + 1].s, w[i + 1].glob)) return false;
                if (r->pol == P_JQ && (!strcmp(a, "--arg") || !strcmp(a, "--argjson"))) i++;   // name and value
                i++;
            }
            continue;
        }
        if (r->pol == P_TEXT) continue;
        if (first_pos && (r->pol == P_PATTERN || r->pol == P_JQ || r->pol == P_SED || r->pol == P_AWK) && !pattern_given) {
            first_pos = false;
            if (r->pol == P_SED && !sed_script_ok(a)) return false;
            if (r->pol == P_AWK && !awk_program_ok(a)) return false;
            continue;
        }
        if (r->pol == P_AWK && strchr(a, '=')) continue;   // var=value between the files
        first_pos = false;
        if (r->max_pos && ++npos > r->max_pos) return false;
        if (!path_ok(j, a, w[i].glob)) return false;
        if (r->pol == P_CD) {
            char *abs = os_abspath(a, j->base);
            snprintf(j->base, sizeof(j->base), "%s", abs);
            free(abs);
        }
    }
    if (r->pol == P_TEXT && !strcmp(name, "date"))   // date MMDDhhmm sets the clock
        for (int i = 1; i < n; i++) if (w[i].s[0] != '-' && w[i].s[0] != '+' && i > 1 && strcmp(w[i - 1].s, "-d")) return false;
    return true;
}

bool judge_reads_only(const tool_ctx *c, const char *cmd) {
    toks t = {.n = 0};
    if (!cmd || !*cmd || !lex(cmd, &t)) {
        toks_free(&t);
        return false;
    }
    judge j = {.c = c};
    snprintf(j.base, sizeof(j.base), "%s", c->workdir);
    bool ok = true;
    tok words[MAX_TOKS];
    int nw = 0;
    for (int i = 0; i <= t.n && ok; i++) {
        if (i == t.n || t.t[i].k == T_SEP) {
            ok = simple_ok(&j, words, nw);
            nw = 0;
            continue;
        }
        if (t.t[i].k == T_WORD) words[nw++] = t.t[i];
        else if (t.t[i].k == T_OUT) ok = !strcmp(t.t[i].s, "/dev/null");
        else ok = path_ok(&j, t.t[i].s, t.t[i].glob);
    }
    toks_free(&t);
    return ok;
}
