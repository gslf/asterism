// Per-installation desktop supervisor. Only an explicit restart exit code
// allows a staged release to replace the last known working server.
#define _GNU_SOURCE
#include "desktop.h"
#include "util.h"
#include <errno.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <direct.h>
#define pause_ms Sleep
#define close_sock closesocket
static HANDLE child;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#define pause_ms(ms) usleep((ms)*1000)
#define close_sock close
typedef int SOCKET;
#define INVALID_SOCKET (-1)
static pid_t child;
#endif

static char root[4096];
static unsigned long pid;
static int port;
static bool managed;

#ifdef _WIN32
static void launch_error(const char *action, DWORD code) {
    FILE *f = fopen("launcher.log", "a");
    if (!f) return;
    fprintf(f, "%s (code %lu)\n", action, (unsigned long)code);
    fclose(f);
}
#endif

static bool write_marker(const char *name, const char *value) {
    FILE *f = fopen(".launch.tmp", "wb");
    if (!f) return false;
    bool ok = fprintf(f, "%s\n", value) > 0;
    if (fclose(f) || !ok) return false;
#ifdef _WIN32
    return MoveFileExA(".launch.tmp", name, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    return rename(".launch.tmp", name) == 0;
#endif
}

static bool start_server(const char *version) {
    char bin[4300];
    if (managed) snprintf(bin, sizeof(bin), "%s/releases/%s/asterism" EXE_SUFFIX, root, version);
    else snprintf(bin, sizeof(bin), "%s/asterism" EXE_SUFFIX, root);
#ifdef _WIN32
    // Use a native absolute executable path even when the install folder contains spaces.
    for (char *p = bin; *p; p++) if (*p == '/') *p = '\\';
    char cmd[4500];
    snprintf(cmd, sizeof(cmd), "\"%s\" serve --host 127.0.0.1 --port %d", bin, port);
    STARTUPINFOA si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi;
    SetEnvironmentVariableA("ASTERISM_INSTALL_ROOT", root);
    BOOL started = CreateProcessA(bin, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, root, &si, &pi);
    if (!started) launch_error("CreateProcess failed", GetLastError());
    SetEnvironmentVariableA("ASTERISM_INSTALL_ROOT", NULL);
    if (!started) return false;
    CloseHandle(pi.hThread);
    child = pi.hProcess;
    pid = pi.dwProcessId;
#else
    char number[16];
    snprintf(number, sizeof(number), "%d", port);
    child = fork();
    if (child < 0) return false;
    if (!child) {
        execl(bin, bin, "serve", "--host", "127.0.0.1", "--port", number, (char *)NULL);
        _exit(127);
    }
    pid = child;
#endif
    return true;
}

// -1 means still running. Reap only our own process.
static int child_status(bool wait) {
#ifdef _WIN32
    if (WaitForSingleObject(child, wait ? INFINITE : 0) == WAIT_TIMEOUT) return -1;
    DWORD status = 1;
    GetExitCodeProcess(child, &status);
    CloseHandle(child);
    return (int)status;
#else
    int status;
    pid_t rc;
    // Also reap xdg-open while waiting for the server to exit.
    do rc = waitpid(-1, &status, wait ? 0 : WNOHANG);
    while ((rc < 0 && errno == EINTR) || (rc > 0 && rc != child));
    if (!rc) return -1;
    return rc > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
}

static void abort_start(void) {
#ifdef _WIN32
    TerminateProcess(child, 1);
#else
    kill(child, SIGKILL);
#endif
    child_status(true);
}

static bool boot(const char *version) {
    if (!start_server(version)) return false;
    double end = asterism_now() + 45;
    while (asterism_now() < end) {
        int rc = child_status(false);
        if (rc != -1) {
#ifdef _WIN32
            launch_error("Server exited during startup", (DWORD)rc);
#endif
            return false;
        }
        if (desktop_healthy(port, pid, version)) return true;
        pause_ms(150);
    }
#ifdef _WIN32
    launch_error("Server health check timed out on port", port);
#endif
    abort_start();
    return false;
}

static int open_browser(void) {
    if (getenv("ASTERISM_NO_BROWSER")) return 0;
    char url[80];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/", port);
#ifdef _WIN32
    return (intptr_t)ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL) <= 32;
#else
    pid_t browser = fork();
    if (!browser) {
        unsetenv("ASTERISM_INSTALL_ROOT");
        execlp("xdg-open", "xdg-open", url, (char *)NULL);
        _exit(127);
    }
    return browser < 0;
#endif
}

static int available_port(int preferred) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) return 0;
    // Match the server's bind policy. A previous instance's closing
    // connections should not move the UI and API to another port.
    int one = 1;
#ifdef _WIN32
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&one, sizeof(one));
#else
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
                               .sin_port = htons((uint16_t)preferred)};
    socklen_t len = sizeof(addr);
    int rc = bind(s, (struct sockaddr *)&addr, len);
    if (rc) {
        addr.sin_port = 0;
        rc = bind(s, (struct sockaddr *)&addr, len);
    }
    int selected = !rc && !getsockname(s, (struct sockaddr *)&addr, &len) ? ntohs(addr.sin_port) : 0;
    close_sock(s);
    return selected;
}

static int reopen(void) {
    double end = asterism_now() + 50;
    do {
        char v[VERSION_SIZE];
        if (desktop_instance(".instance", &port, &pid, v) && desktop_healthy(port, pid, v)) {
#ifndef _WIN32
            fprintf(stderr, "Reopening Asterism %s at http://127.0.0.1:%d/ (PID %lu).\n", v, port, pid);
            if (access("current", F_OK) && strcmp(v, ASTERISM_VERSION))
                fprintf(stderr, "The launcher is version %s. Run 'asterism restart' to switch versions.\n",
                        ASTERISM_VERSION);
#endif
            return open_browser();
        }
        pause_ms(200);
    } while (asterism_now() < end);
    return 1;
}

static int supervise(void) {
    char current[VERSION_SIZE] = ASTERISM_VERSION, next[VERSION_SIZE];
    FILE *f = fopen("current", "r");
    if (f) {
        fclose(f);
        if (!read_version("current", current)) return 1;
        managed = true;
    }
    const char *preferred = getenv("ASTERISM_PORT");
    int requested = preferred ? atoi(preferred) : 8080;
    port = available_port(requested > 0 && requested <= 65535 ? requested : 8080);
    if (!port) return 1;
    bool first = true;
    remove(".instance");
    if (!boot(current)) return 1;
    for (;;) {
        char info[96];
        snprintf(info, sizeof(info), "%d %lu %s", port, pid, current);
        if (!write_marker(".instance", info)) { abort_start(); return 1; }
        if (first) open_browser();
        first = false;
        int rc = child_status(true);
        remove(".instance");
        if (!managed || rc != RESTART_RELEASE || !read_version("pending", next)) return rc;
        remove("pending");
        bool started = boot(next);
        if (started && write_marker("previous", current) && write_marker("current", next)) {
            strcpy(current, next);
            remove("failed");
        } else {
            if (started) abort_start();
            write_marker("failed", next);
            if (!boot(current)) return 1;
        }
    }
}

#ifdef _WIN32
int WINAPI WinMain(HINSTANCE instance, HINSTANCE prev, LPSTR args, int show) {
    WSADATA wsa;
    DWORD n = GetModuleFileNameA(NULL, root, sizeof(root));
    if (!n || n >= sizeof(root) || WSAStartup(MAKEWORD(2, 2), &wsa)) return 1;
    char *slash = strrchr(root, '\\');
    if (!slash) return 1;
    *slash = 0;
    if (_chdir(root)) return 1;
    HANDLE lock = CreateFileA(".launcher.lock", GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, 0, NULL);
    if (lock == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION ? reopen() : 1;
    int rc = supervise();
    if (rc && !getenv("ASTERISM_NO_BROWSER"))
        MessageBoxA(NULL, "The Asterism server could not start or stopped unexpectedly.", "Asterism", MB_ICONERROR);
    return rc;
}
#else
int main(void) {
    ssize_t n = readlink("/proc/self/exe", root, sizeof(root) - 1);
    if (n <= 0 || n >= (ssize_t)sizeof(root) - 1) return 1;
    *strrchr(root, '/') = 0;
    if (chdir(root)) return 1;
    int lock = open(".launcher.lock", O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    if (lock < 0) return 1;
    if (flock(lock, LOCK_EX | LOCK_NB)) return errno == EWOULDBLOCK ? reopen() : 1;
    pid_t supervisor = fork();
    if (supervisor) return supervisor < 0;
    if (setsid() < 0 || !freopen("/dev/null", "r", stdin) ||
        !freopen("launcher.log", "a", stderr) || dup2(2, 1) < 0) return 1;
    signal(SIGPIPE, SIG_IGN);
    setenv("ASTERISM_INSTALL_ROOT", root, 1);
    return supervise();
}
#endif
