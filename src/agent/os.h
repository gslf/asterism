// The few operating-system services the agent needs: running a program, folders and paths.
// Linux first; on Windows running programs is not available yet (os_run says so).
#ifndef ASTERISM_AGENT_OS_H
#define ASTERISM_AGENT_OS_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    int status;        // exit code, or -1 when it did not start or was killed
    bool timed_out;    // killed at the deadline
    bool cancelled;    // killed because *cancel became nonzero
    char *out;         // stdout and stderr together (malloc'ed, NUL terminated)
    size_t out_len;
    bool truncated;    // more output than max_out: only the first max_out bytes are kept
} os_result;

// Run argv (argv[0] looked up in PATH) in folder cwd (NULL = current), with `in` on its standard input (NULL = none).
// The program and everything it starts are killed after timeout_s seconds or when *cancel turns nonzero.
// Returns 0 when the program ran (see r->status), -1 when it could not start (r->out holds why).
int os_run(char *const argv[], const char *cwd, const char *in, size_t in_len, double timeout_s, size_t max_out,
           volatile int *cancel, os_result *r);
void os_result_free(os_result *r);
// The same with nothing on its standard input, and its error output dropped: r->out is its output only.
int os_run_quiet(char *const argv[], const char *cwd, double timeout_s, size_t max_out, volatile int *cancel, os_result *r);
// The same with its output going to the file log, for programs that run long: waits for the end. *status: its exit
// code, -1 when it was killed (by cancel, or after timeout_s: *timed_out). -1 when it could not start.
int os_run_logged(char *const argv[], const char *cwd, const char *log, double timeout_s, volatile int *cancel,
                  int *status, bool *timed_out);

// Start argv in its own process group with pipes: *to is its standard input, *from its output; its errors go to
// errlog (NULL: nowhere). env_more: more "NAME=value" (NULL-terminated, may be NULL). The pid, or -1.
int os_start(char *const argv[], const char *cwd, char *const env_more[], const char *errlog, int *to, int *from);
#ifndef _WIN32
int os_spawn_group(char *const argv[]);
#endif
void os_stop(int pid);   // kill it and what it started, and reap it
bool os_readable(int fd, int ms);   // whether fd (from os_start) has something to read within ms
bool os_mkdirs(const char *path);              // like mkdir -p
bool os_rmtree(const char *path);              // a file, or a folder and everything in it (links are not followed)
bool os_copy(const char *from, const char *to);   // a file, or a folder and everything in it; links stay links
long long os_du(const char *path);             // bytes in a file or folder (links are not followed)
bool os_is_dir(const char *path);
bool os_plain_dir(const char *path);   // excludes symlinks and Windows junctions
bool os_exists(const char *path);
long long os_size(const char *path);           // -1 when missing
double os_mtime(const char *path);             // seconds since the epoch, 0 when missing
char *os_read_file(const char *path, size_t *len);                  // malloc'ed, NUL terminated; NULL when missing
bool os_write_file(const char *path, const void *data, size_t n);   // atomic: a temp file renamed over it
bool os_append_file(const char *path, const char *text);

// Names in a folder, without "." and ".."; *n gets the count. Free with os_free_list.
char **os_list(const char *dir, int *n);
bool os_list_checked(const char *dir, char ***names, int *n);   // distinguish an empty directory from an error
void os_free_list(char **names, int n);

// Absolute, normalized path ("." and ".." resolved, "~" expanded); `base` is the folder for relative paths.
// Symbolic links in the part that exists are resolved too. Returns malloc'ed text.
char *os_abspath(const char *path, const char *base);
// true when path is dir itself or lies inside it (both absolute and normalized)
bool os_inside(const char *path, const char *dir);

const char *os_home(void);
// where the agent keeps its data: $XDG_DATA_HOME/asterism or ~/.local/share/asterism (%LOCALAPPDATA%\asterism)
char *os_data_dir(void);
const char *os_name(void);                     // "Linux" or "Windows"
double os_time(void);                          // wall clock, seconds since the epoch
struct tm;
void os_localtime(double t, struct tm *out);   // local calendar time of t (seconds since the epoch)
// case-insensitive strstr (strcasestr is not in every C library)
const char *os_find_nocase(const char *hay, const char *needle);
void os_sleep_ms(int ms);

#endif
