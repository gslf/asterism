// Desktop lifecycle commands target this installation only. A server started
// with "serve" has neither a launcher lock nor an instance marker.
#define _GNU_SOURCE
#include "desktop.h"

#include <errno.h>
#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include "agent/os.h"
#include "fetch.h"
#include "json.h"
#include "util.h"

// .instance can outlive a crash or disappear during an update. The supervisor
// holds the lock from startup through the end of the last child.
static int launcher_running(const char *path) {
#ifdef _WIN32
    HANDLE lock = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (lock == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) return 0;
        return err == ERROR_SHARING_VIOLATION ? 1 : -1;
    }
    CloseHandle(lock);
    return 0;
#else
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    int running = 0;
    if (flock(fd, LOCK_SH | LOCK_NB)) running = errno == EWOULDBLOCK ? 1 : -1;
    close(fd);
    return running;
#endif
}

static int launch(const char *path) {
#ifdef _WIN32
    return _spawnl(_P_DETACH, path, "asterism-launch", NULL) == -1;
#else
    return run_program((char *[]){(char *)path, NULL});
#endif
}

static bool request_stop(int port, unsigned long pid) {
    char url[96], body[64], err[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/api/updates/stop", port);
    snprintf(body, sizeof(body), "{\"pid\":%lu}", pid);
    hc_result res = {0};
    char *text = hc_probe(url, NULL, body, 10, NULL, &res);
    jval *answer = text ? json_parse(text, strlen(text), err, sizeof(err)) : NULL;
    bool ok = res.status == 200 && json_int(json_get(answer, "pid"), -1) == (int64_t)pid;
    if (!ok) fprintf(stderr, "Cannot stop Asterism: %s\n", json_str(json_get(answer, "error"),
                     res.err[0] ? res.err : "unexpected response from the server"));
    json_free(answer);
    free(text);
    return ok;
}

int desktop_command(const char *cmd) {
    const char *root = asterism_model_root();
    char launcher[4200], lock[4200], marker[4200];
    snprintf(launcher, sizeof(launcher), "%s/asterism-launch" EXE_SUFFIX, root);
    if (!strcmp(cmd, "launch")) return launch(launcher);
    snprintf(lock, sizeof(lock), "%s/.launcher.lock", root);
    snprintf(marker, sizeof(marker), "%s/.instance", root);
    bool restart = !strcmp(cmd, "restart");
    if (restart) {
#ifdef _WIN32
        bool available = os_exists(launcher);
#else
        bool available = access(launcher, X_OK) == 0;
#endif
        if (!available) {
            fprintf(stderr, "Cannot restart: launcher unavailable at %s.\n", launcher);
            return 1;
        }
    }

    int running = launcher_running(lock), port = 0;
    unsigned long pid;
    char version[VERSION_SIZE];
    if (running < 0) {
        fprintf(stderr, "Cannot check the launcher lock at %s.\n", lock);
        return 1;
    }
    if (running) {
        if (!desktop_instance(marker, &port, &pid, version) || !desktop_healthy(port, pid, version)) {
            fprintf(stderr, "Cannot verify the running instance. If Asterism is starting, try again shortly.\n");
            return 1;
        }
        if (!request_stop(port, pid)) return 1;
        double end = asterism_now() + 60;
        while ((running = launcher_running(lock)) == 1 && asterism_now() < end) os_sleep_ms(100);
        if (running != 0) {
            fprintf(stderr, "Shutdown requested but the launcher has not confirmed exit. Check %s/launcher.log.\n", root);
            return 1;
        }
        puts("Asterism stopped.");
    } else if (!restart) puts("Asterism is already stopped.");
    if (!restart) return 0;

    // Run the launcher from disk so a freshly built executable is picked up.
    // Keep existing clients on the same origin and avoid opening another tab.
    char number[16];
    snprintf(number, sizeof(number), "%d", port);
#ifdef _WIN32
    _putenv_s("ASTERISM_NO_BROWSER", "1");
    if (port) _putenv_s("ASTERISM_PORT", number);
#else
    setenv("ASTERISM_NO_BROWSER", "1", 1);
    if (port) setenv("ASTERISM_PORT", number, 1);
#endif
    if (launch(launcher)) {
        fprintf(stderr, "Could not start %s.\n", launcher);
        return 1;
    }
    double end = asterism_now() + 50;
    do {
        if (desktop_instance(marker, &port, &pid, version) && launcher_running(lock) == 1 &&
            desktop_healthy(port, pid, version)) {
            printf("Asterism %s is running at http://127.0.0.1:%d/ (PID %lu).\n", version, port, pid);
            return 0;
        }
        os_sleep_ms(100);
    } while (asterism_now() < end);
    fprintf(stderr, "Could not confirm startup. Check %s/launcher.log.\n", root);
    return 1;
}
