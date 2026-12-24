// Require every command and redirection to satisfy the read-only policy.
#define _GNU_SOURCE
#include "judge/internal.h"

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

static bool simple_ok(judge *j, tok *w, int n) {
    if (!n) return true;
    const char *name = w[0].s;
    if (strchr(name, '/') || strchr(name, '=')) return false;   // ./script, VAR=value
    const rule *r = NULL;
    for (size_t i = 0; i < sizeof(RULES) / sizeof(RULES[0]) && !r; i++)
        if (!strcmp(RULES[i].name, name)) r = &RULES[i];
    if (!r) return false;
    if (r->pol == P_GIT) return judge_git_ok(j, w, n);
    if (r->pol == P_FIND) return judge_find_ok(j, w, n);
    if (r->pol == P_COMMAND) return n >= 2 && (!strcmp(w[1].s, "-v") || !strcmp(w[1].s, "-V"));
    bool opts = true, pattern_given = false, first_pos = true;
    int npos = 0;
    for (int i = 1; i < n; i++) {
        const char *a = w[i].s;
        if (opts && !strcmp(a, "--")) { opts = false; continue; }
        if (opts && a[0] == '-' && a[1]) {
            if (judge_bad_option(r, a)) return false;
            if (!strcmp(a, "-e") || !strcmp(a, "--regexp") || !strncmp(a, "--regexp=", 9) || !strcmp(a, "-f") ||
                !strcmp(a, "--file") || !strncmp(a, "--file=", 7) || (a[1] == 'e' && a[2] && r->pol == P_PATTERN))
                pattern_given = true;
            if (r->pol == P_SED && (!strcmp(a, "-e") || !strcmp(a, "--expression"))) {
                if (i + 1 >= n || !judge_sed_script_ok(w[i + 1].s)) return false;
                pattern_given = true;
                i++;
                continue;
            }
            if (r->pol == P_SED && !strncmp(a, "--expression=", 13)) {
                if (!judge_sed_script_ok(a + 13)) return false;
                pattern_given = true;
                continue;
            }
            if (judge_in_list(r->arg_opts, a) || judge_in_list(r->path_opts, a)) {
                if (i + 1 >= n) return false;
                if (judge_in_list(r->path_opts, a) && !judge_path_ok(j, w[i + 1].s, w[i + 1].glob)) return false;
                if (r->pol == P_JQ && (!strcmp(a, "--arg") || !strcmp(a, "--argjson"))) i++;   // name and value
                i++;
            }
            continue;
        }
        if (r->pol == P_TEXT) continue;
        if (first_pos && (r->pol == P_PATTERN || r->pol == P_JQ || r->pol == P_SED || r->pol == P_AWK) && !pattern_given) {
            first_pos = false;
            if (r->pol == P_SED && !judge_sed_script_ok(a)) return false;
            if (r->pol == P_AWK && !judge_awk_program_ok(a)) return false;
            continue;
        }
        if (r->pol == P_AWK && strchr(a, '=')) continue;   // var=value between the files
        first_pos = false;
        if (r->max_pos && ++npos > r->max_pos) return false;
        if (!judge_path_ok(j, a, w[i].glob)) return false;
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
    if (!cmd || !*cmd || !judge_lex(cmd, &t)) {
        judge_toks_free(&t);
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
        else ok = judge_path_ok(&j, t.t[i].s, t.t[i].glob);
    }
    judge_toks_free(&t);
    return ok;
}
