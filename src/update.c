// The browser can request a release we have checked, never a URL, script or path.
#include "update.h"
#include "agent/os.h"
#include "agent/store.h"
#include "fetch.h"
#include "release.h"
#include "runtime.h"
#include "util.h"
#include <pthread.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static bool working;
static char latest[VERSION_SIZE];

static bool marker(const char *root, const char *name, char *version) {
    char path[4200];
    snprintf(path, sizeof(path), "%s/%s", root, name);
    return read_version(path, version);
}

static bool managed(const char *root) {
    char version[VERSION_SIZE];
    return root && marker(root, "current", version) && !strcmp(version, ASTERISM_VERSION);
}

void update_state(jw *w) {
    const char *root = getenv("ASTERISM_INSTALL_ROOT");
    char version[VERSION_SIZE];
    jw_key(w, "updates");
    jw_obj(w);
    jw_kbool(w, "launcher", root != NULL);
    jw_kbool(w, "managed", managed(root));
    if (root && marker(root, "previous", version) && strcmp(version, ASTERISM_VERSION))
        jw_kstr(w, "previous", version);
    if (root && marker(root, "failed", version)) jw_kstr(w, "failed", version);
    pthread_mutex_lock(&lock);
    jw_kstr(w, "latest", latest);
    jw_kbool(w, "available", release_number(latest) > release_number(ASTERISM_VERSION));
    pthread_mutex_unlock(&lock);
    jw_obj_end(w);
}

#ifdef _WIN32
// Neither curl nor PowerShell should open a console on the desktop.
static bool hidden(const char *tool, char *command) {
    char system[MAX_PATH], exe[MAX_PATH + 80];
    UINT n = GetSystemDirectoryA(system, sizeof(system));
    if (!n || n >= sizeof(system)) return false;
    snprintf(exe, sizeof(exe), "%s\\%s", system, tool);
    STARTUPINFOA si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(exe, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return false;
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return code == 0;
}
#endif

#define LATEST_URL "https://github.com/gslf/asterism/releases/latest/download/VERSION"
static bool check_release(char *version) {
    char file[4200];
    snprintf(file, sizeof(file), "%s/.version-%lu", store_root(), (unsigned long)getpid());
#ifdef _WIN32
    char cmd[4800];
    snprintf(cmd, sizeof(cmd), "curl.exe -q -fsSL --proto =https --proto-redir =https --max-time 25 "
             "--max-filesize 32 -o \"%s\" " LATEST_URL, file);
    bool ok = hidden("curl.exe", cmd);
#else
    char *args[] = {"curl", "-q", "-fsSL", "--proto", "=https", "--proto-redir", "=https",
                    "--max-time", "25", "--max-filesize", "32", "-o", file, LATEST_URL, NULL};
    bool ok = run_program(args) == 0;
#endif
    ok = ok && read_version(file, version);
    remove(file);
    return ok;
}

static bool stage(char *version) {
#ifdef _WIN32
    char cmd[4600];
    snprintf(cmd, sizeof(cmd), "powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass "
             "-File \"%s\\install.ps1\" %s", asterism_exe_dir(), version);
    return hidden("WindowsPowerShell\\v1.0\\powershell.exe", cmd);
#else
    char path[4200];
    snprintf(path, sizeof(path), "%s/install.sh", asterism_exe_dir());
    return run_program((char *[]){"sh", path, "--stage", version, NULL}) == 0;
#endif
}

static const char *perform(const char *action, const char *version, char *target, bool *exit_server) {
    const char *root = getenv("ASTERISM_INSTALL_ROOT");
    if (!strcmp(action, "check")) {
        if (!check_release(target)) return "Could not read the latest version from GitHub Releases.";
        return NULL;
    }
    if (!root) return "Start Asterism from the desktop launcher first.";
    if (strcmp(action, "stop")) {
        if (!managed(root)) return "Start the installed version of Asterism first.";
        if (!strcmp(action, "rollback")) {
            if (!marker(root, "previous", target) || strcmp(version, target) || !strcmp(target, ASTERISM_VERSION))
                return "The previous version is unavailable.";
        } else if (!strcmp(action, "apply")) {
            if (strcmp(version, target) || release_number(target) <= release_number(ASTERISM_VERSION))
                return "Check for updates again before installing.";
            if (!stage(target)) return "Could not download or verify the release. The current version is still running.";
        } else return "Unknown update operation.";
        char path[4300];
        snprintf(path, sizeof(path), "%s/releases/%s/asterism" EXE_SUFFIX, root, target);
        if (!os_exists(path)) return "The requested release is missing.";
        snprintf(path, sizeof(path), "%s/pending", root);
        if (!os_write_file(path, target, strlen(target))) return "Cannot save the restart request.";
    }
    // Reserve shutdown only after the download, and only between requests.
    if (!runtime_begin_exit()) return "Asterism is busy. Wait for the active task to finish and try again.";
    *exit_server = true;
    return NULL;
}

const char *update_action(const char *action, const char *version, bool *exit_server) {
    char target[VERSION_SIZE];
    pthread_mutex_lock(&lock);
    if (working) {
        pthread_mutex_unlock(&lock);
        return "Another update operation is in progress.";
    }
    working = true;
    strcpy(target, latest);
    pthread_mutex_unlock(&lock);
    const char *error = perform(action, version, target, exit_server);
    pthread_mutex_lock(&lock);
    if (!strcmp(action, "check")) strcpy(latest, error ? "" : target);
    working = *exit_server;
    pthread_mutex_unlock(&lock);
    return error;
}
