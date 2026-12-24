// Check paths, options and command-specific read-only restrictions.
#define _GNU_SOURCE
#include "internal.h"

bool judge_in_list(const char *list, const char *w) {   // w is one of the words of " a b c "
    if (!list) return false;
    const size_t n = strlen(w);
    for (const char *p = strstr(list, w); p; p = strstr(p + 1, w))
        if (p > list && p[-1] == ' ' && p[n] == ' ') return true;
    return false;
}

bool judge_bad_option(const rule *r, const char *w) {
    if (judge_in_list(r->bad, w)) return true;
    const char *eq = strchr(w, '=');
    if (eq && r->bad) {   // --output=x
        char head[64];
        snprintf(head, sizeof(head), "%.*s", (int)(eq - w), w);
        if (judge_in_list(r->bad, head)) return true;
    }
    if (w[0] == '-' && w[1] != '-' && r->bad_short)
        for (const char *p = w + 1; *p; p++)
            if (strchr(r->bad_short, *p)) return true;
    return false;
}

// A file named by the command: inside the work or files folder, and not a place of keys. A glob is judged by the
// folder it starts in.
bool judge_path_ok(judge *j, const char *w, bool glob) {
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
bool judge_git_ok(judge *j, tok *w, int n) {
    int i = 1;
    for (; i < n; i++) {   // options before the subcommand
        const char *a = w[i].s;
        if (!strcmp(a, "--no-pager") || !strcmp(a, "-P") || !strcmp(a, "--no-optional-locks")) continue;
        if (!strcmp(a, "-C") && i + 1 < n) {
            if (!judge_path_ok(j, w[i + 1].s, w[i + 1].glob)) return false;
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
bool judge_find_ok(judge *j, tok *w, int n) {
    int i = 1;
    for (; i < n && w[i].s[0] != '-' && strcmp(w[i].s, "(") && strcmp(w[i].s, "!"); i++)
        if (!judge_path_ok(j, w[i].s, w[i].glob)) return false;
    static const char *const BAD[] = {"-exec", "-execdir", "-ok", "-okdir", "-delete", "-fprint", "-fprint0", "-fprintf",
                                      "-fls"};
    for (; i < n; i++)
        for (size_t k = 0; k < sizeof(BAD) / sizeof(BAD[0]); k++)
            if (!strcmp(w[i].s, BAD[k])) return false;
    return true;
}

// a sed script that only prints, deletes and substitutes (no w, W, e, r, R, a, i, c)
bool judge_sed_script_ok(const char *s) {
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
bool judge_awk_program_ok(const char *s) {
    if (strstr(s, "system") || strstr(s, "getline") || strchr(s, '|') || strstr(s, "close")) return false;
    for (const char *p = strchr(s, '>'); p; p = strchr(p + 1, '>'))
        if (p[1] != '=') return false;
    return true;
}
