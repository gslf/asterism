// Background commands (jobs.c): run_command with background starts one and returns at once. Its output goes to a
// log file; when it ends, its session is told (run_tell), also after the turn that started it.
#ifndef ASTERISM_AGENT_JOBS_H
#define ASTERISM_AGENT_JOBS_H

#include <stdbool.h>
#include <stddef.h>

// Start argv (the shell running cmd, maybe in the sandbox) in workdir. Returns the job's number, -1 and err when
// it cannot start; log gets the path of its output.
int jobs_start(const char *sid, const char *cmd, char *const argv[], const char *workdir, double timeout, char *log,
               size_t loglen, char *err, size_t errlen);
char *jobs_text(const char *sid);         // the session's jobs, one per line, for the model
bool jobs_stop(const char *sid, int id);  // false when there is no such job running
bool jobs_forget(const char *sid);        // cancel commands and release their records before deleting their logs
void jobs_shutdown(void);                 // the server stops: every job is stopped

#endif
