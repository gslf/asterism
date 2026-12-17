// Skills: instructions for one kind of task, in the SKILL.md format Claude Code and Codex use (a folder with a
// SKILL.md that starts with name and description, and maybe more files). asterism reads its own folder,
// <data>/skills, and the ones of Claude Code, Codex and other agents in the home folder, so skills made there work
// here as they are. The model sees the list in the skill tool's description and loads one when it needs it.
#define _GNU_SOURCE
#include "skills.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "os.h"
#include "store.h"

#define MAX_SKILLS 64
#define DESC_SHOWN 200   // bytes of a description in the list

static const char *const PLACES[] = {".claude/skills", ".codex/skills", ".agents/skills"};

static void trim(char *s) {
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    size_t k = 0;
    while (s[k] && isspace((unsigned char)s[k])) k++;
    memmove(s, s + k, strlen(s + k) + 1);
    n = strlen(s);
    if (n >= 2 && (s[0] == '"' || s[0] == '\'') && s[n - 1] == s[0]) {
        memmove(s, s + 1, n - 2);
        s[n - 2] = 0;
    }
}

// name and description from the front matter: plain values, quoted ones, and > or | blocks of indented lines
static bool front(const char *md, char *name, size_t nn, char *desc, size_t dn) {
    *name = *desc = 0;
    if (strncmp(md, "---", 3)) return false;
    const char *p = strchr(md, '\n'), *end = p ? strstr(p, "\n---") : NULL;
    if (!p || !end) return false;
    for (p++; p < end;) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        char line[1024];
        snprintf(line, sizeof(line), "%.*s", (int)(len < sizeof(line) ? len : sizeof(line) - 1), p);
        p += len + (nl ? 1 : 0);
        char *colon = strchr(line, ':');
        if (!colon || isspace((unsigned char)line[0])) continue;
        *colon = 0;
        char *key = line, *val = colon + 1;
        trim(key);
        trim(val);
        char *out = !strcmp(key, "name") ? name : !strcmp(key, "description") ? desc : NULL;
        const size_t on = out == name ? nn : dn;
        if (!out) continue;
        if (val[0] == '>' || val[0] == '|') {   // a block: the indented lines that follow
            const bool fold = val[0] == '>';
            size_t k = 0;
            out[0] = 0;
            while (p < end && (*p == ' ' || *p == '\t' || *p == '\n')) {
                const char *e = memchr(p, '\n', (size_t)(end - p));
                const size_t l = e ? (size_t)(e - p) : (size_t)(end - p);
                char part[1024];
                snprintf(part, sizeof(part), "%.*s", (int)(l < sizeof(part) ? l : sizeof(part) - 1), p);
                trim(part);
                if (*part && k + strlen(part) + 2 < on) k += (size_t)snprintf(out + k, on - k, "%s%s", k ? (fold ? " " : "\n") : "", part);
                p += l + (e ? 1 : 0);
            }
        } else snprintf(out, on, "%s", val);
    }
    return *name != 0;
}

static int add_dir(skill *out, int n, const char *dir) {
    int k;
    char **names = os_list(dir, &k);
    for (int i = 0; i < k && n < MAX_SKILLS; i++) {
        char path[4200];
        snprintf(path, sizeof(path), "%s/%s/SKILL.md", dir, names[i]);
        char *md = os_read_file(path, NULL);
        if (!md) continue;
        skill s = {0};
        if (front(md, s.name, sizeof(s.name), s.description, sizeof(s.description))) {
            bool dup = false;
            for (int j = 0; j < n && !dup; j++) dup = !strcmp(out[j].name, s.name);
            snprintf(s.dir, sizeof(s.dir), "%s/%s", dir, names[i]);
            if (!dup) out[n++] = s;
        }
        free(md);
    }
    os_free_list(names, k);
    return n;
}

static char *own_dir(void) {
    char *d = malloc(4200);
    snprintf(d, 4200, "%s/skills", store_root());
    return d;
}

int skills_find(skill **out) {
    *out = calloc(MAX_SKILLS, sizeof(skill));
    char *own = own_dir();
    int n = add_dir(*out, 0, own);   // asterism's own first: they win over a namesake elsewhere
    free(own);
    const char *home = os_home();
    for (size_t i = 0; home && i < sizeof(PLACES) / sizeof(PLACES[0]); i++) {
        char dir[4200];
        snprintf(dir, sizeof(dir), "%s/%s", home, PLACES[i]);
        n = add_dir(*out, n, dir);
    }
    return n;
}

static int by_name(const void *a, const void *b) {
    return strcmp(((const skill *)a)->name, ((const skill *)b)->name);
}

// A changed description or directory enumeration order should not invalidate
// the local model's entire prefix. The list action still exposes descriptions.
char *skills_names(void) {
    skill *s;
    const int n = skills_find(&s);
    qsort(s, (size_t)n, sizeof(*s), by_name);
    size_t cap = 1 + (size_t)n * (sizeof(s->name) + 1), len = 0;
    char *out = n ? malloc(cap) : NULL;
    for (int i = 0; i < n; i++)
        len += (size_t)snprintf(out + len, cap - len, "%s%s", i ? ", " : "", s[i].name);
    free(s);
    return out;
}

char *skills_lines(void) {
    skill *s;
    const int n = skills_find(&s);
    size_t cap = 64 + (size_t)n * (DESC_SHOWN + 96), k = 0;
    char *out = n ? malloc(cap) : NULL;
    for (int i = 0; i < n; i++) {
        char d[DESC_SHOWN + 8];
        const size_t dl = strlen(s[i].description);
        size_t cut = dl > DESC_SHOWN ? DESC_SHOWN : dl;
        while (cut < dl && cut > 0 && ((unsigned char)s[i].description[cut] & 0xC0) == 0x80) cut--;
        snprintf(d, sizeof(d), "%.*s%s", (int)cut, s[i].description, cut < dl ? "…" : "");
        for (char *p = d; *p; p++) if (*p == '\n' || *p == '"') *p = *p == '"' ? '\'' : ' ';
        k += (size_t)snprintf(out + k, cap - k, "%s%s: %s", i ? "; " : "", s[i].name, d);
    }
    free(s);
    return out;
}

char *skill_read(const char *name, char *err, size_t errlen) {
    skill *s;
    const int n = skills_find(&s);
    char *out = NULL;
    for (int i = 0; i < n && !out; i++) {
        if (strcmp(s[i].name, name)) continue;
        char path[1200];
        snprintf(path, sizeof(path), "%s/SKILL.md", s[i].dir);
        char *md = os_read_file(path, NULL);
        const char *body = md;
        if (md && !strncmp(md, "---", 3)) {   // without the front matter
            const char *end = strstr(md + 3, "\n---");
            if (end) body = strchr(end + 4, '\n') ? strchr(end + 4, '\n') + 1 : end + 4;
        }
        // its other files, for the model to read when the instructions point at them
        int k;
        char **files = os_list(s[i].dir, &k);
        size_t cap = strlen(body ? body : "") + 256 + (size_t)k * 1100, at = 0;
        out = malloc(cap);
        at += (size_t)snprintf(out + at, cap - at, "Skill %s (folder %s):\n\n%s", s[i].name, s[i].dir, body ? body : "");
        bool any = false;
        for (int f = 0; f < k; f++) {
            if (!strcmp(files[f], "SKILL.md")) continue;
            at += (size_t)snprintf(out + at, cap - at, "%s%s/%s", any ? ", " : "\n\nIts files: ", s[i].dir, files[f]);
            any = true;
        }
        os_free_list(files, k);
        free(md);
    }
    if (!out) snprintf(err, errlen, "there is no skill called %s", name);
    free(s);
    return out;
}

bool skill_create(const char *name, const char *description, const char *body, char *err, size_t errlen) {
    if (!name || !*name || strlen(name) > 48) { snprintf(err, errlen, "a skill needs a short name"); return false; }
    for (const char *p = name; *p; p++)
        if (!(islower((unsigned char)*p) || isdigit((unsigned char)*p) || *p == '-')) {
            snprintf(err, errlen, "a skill name has lowercase letters, digits and '-' only");
            return false;
        }
    if (!description || !*description || !body || !*body) {
        snprintf(err, errlen, "a skill needs a description and instructions");
        return false;
    }
    char *own = own_dir(), dir[4300], path[4400];
    snprintf(dir, sizeof(dir), "%s/%s", own, name);
    snprintf(path, sizeof(path), "%s/SKILL.md", dir);
    free(own);
    char *desc = strdup(description);
    for (char *p = desc; *p; p++) if (*p == '\n' || *p == '"') *p = *p == '"' ? '\'' : ' ';
    size_t cap = strlen(desc) + strlen(body) + strlen(name) + 64;
    char *md = malloc(cap);
    const int n = snprintf(md, cap, "---\nname: %s\ndescription: \"%s\"\n---\n\n%s\n", name, desc, body);
    const bool ok = os_mkdirs(dir) && os_write_file(path, md, (size_t)n);
    if (!ok) snprintf(err, errlen, "cannot write %s", path);
    free(md);
    free(desc);
    return ok;
}
