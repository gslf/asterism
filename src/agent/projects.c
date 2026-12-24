// One removal path for project-owned data. External work folders are never targets.
#include "projects.h"

#include <stdlib.h>
#include <string.h>

#include "allow.h"
#include "asters.h"
#include "diary.h"
#include "events.h"
#include "memory.h"
#include "run.h"
#include "store.h"

static project_result clear_contents(const char *id, const session_info *sessions, int count) {
    // Preflight every session before removing the first one.
    if (count < 0) return PROJECT_CLEANUP_FAILED;
    for (int i = 0; i < count; ++i)
        if (run_busy(sessions[i].id)) return PROJECT_BUSY;

    for (int i = 0; i < count; ++i)
        if (!run_delete_session(sessions[i].id)) return PROJECT_CLEANUP_FAILED;
    if (!asters_delete_project(id) || !allow_delete_project(id) ||
        !memory_delete_scope(id) || !diary_delete(id)) return PROJECT_CLEANUP_FAILED;
    return PROJECT_REMOVED;
}

project_result project_remove(const char *id) {
    if (!store_project_begin_removal(id)) return PROJECT_BUSY;
    session_info *sessions;
    int count = store_sessions_for_removal(id, &sessions);
    project_result result = clear_contents(id, sessions, count);
    free(sessions);

    bool remove_record = result == PROJECT_REMOVED && strcmp(id, CHAT_PROJECT);
    if (!store_project_finish_removal(id, remove_record)) result = PROJECT_CLEANUP_FAILED;
    // Partial cleanup can also change the sidebar and the project settings.
    if (result != PROJECT_BUSY) {
        ev_changed("projects");
        ev_changed("sessions");
    }
    return result;
}
