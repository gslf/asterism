// Project lifecycle. Chat is permanent, but its contents can be cleared.
#ifndef ASTERISM_AGENT_PROJECTS_H
#define ASTERISM_AGENT_PROJECTS_H

typedef enum { PROJECT_REMOVED, PROJECT_BUSY, PROJECT_CLEANUP_FAILED } project_result;

project_result project_remove(const char *id);

#endif
