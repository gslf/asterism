// Asters: agents that run on a schedule ("every hour check this, and if so do that").
// An aster has a schedule, a prompt and, optionally, a check command that runs first: with `when` set to fails,
// succeeds or changes, the model wakes only on that result, so a quiet hour costs no model time.
// Each run that wakes the model is a new session in the aster's project; the last ASTER_KEEP runs are kept.
// An `until` command ends the repetition: when it succeeds, before a run, the aster turns off and the user is told.
#ifndef ASTERISM_AGENT_ASTERS_H
#define ASTERISM_AGENT_ASTERS_H

#include <stdbool.h>
#include <stddef.h>

#include "../json.h"

#define ASTER_KEEP 20

typedef struct {
    char id[32];
    char name[128];
    char project[32];
    char schedule[96];        // see schedule.h
    char check[1024];         // shell command run before waking the model; "" = none
    char when[12];            // always, fails, succeeds or changes
    char until[1024];         // shell command: when it succeeds, the aster is done; "" = none
    char mode[8];             // permission mode of its runs
    char *prompt;             // what to do on each run (malloc'ed)
    bool enabled;
    double created, last_run, next_run;
    char last_note[256];      // what the last run did
    char last_session[32];    // the session of the last run that woke the model
    unsigned long long check_hash;   // the last check's output, for "changes"
} aster;

void asters_start(void);
void asters_stop(void);

int asters_list(aster **out);                 // free with asters_free
void asters_free(aster *a, int n);
bool aster_get(const char *id, aster *a);     // release with aster_clear
void aster_clear(aster *a);
// Create (empty id) or update from JSON fields; checks the schedule, project, when and mode. Returns the id.
bool aster_set(const char *id, const jval *fields, char out_id[32], char *err, size_t errlen);
bool aster_delete(const char *id);
void asters_delete_project(const char *project);
bool aster_run_now(const char *id, char *err, size_t errlen);
void aster_json(jw *w, const aster *a);

#endif
