// Skills (skills.c): SKILL.md folders from <data>/skills, ~/.claude/skills, ~/.codex/skills and ~/.agents/skills.
#ifndef ASTERISM_AGENT_SKILLS_H
#define ASTERISM_AGENT_SKILLS_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char name[64];
    char description[1024];
    char dir[1024];
} skill;

int skills_find(skill **out);   // every skill once (asterism's own win over a namesake); free(*out)
char *skills_names(void);       // sorted names only for the local prompt, NULL when none
char *skills_lines(void);       // "name: description; ..." with descriptions cut short, NULL when none
char *skill_read(const char *name, char *err, size_t errlen);   // the instructions and the list of its files
bool skill_create(const char *name, const char *description, const char *body, char *err, size_t errlen);

#endif
