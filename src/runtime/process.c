// Spawn, poll and terminate managed processes on each platform.
#define _GNU_SOURCE
#include "internal.h"

bool rt_spawn(child *c, char **av) {
#ifdef _WIN32
    // A job owns the entire process tree, including any installer children.
    char cmd[32768];
    int n = 0;
    for (int i = 0; av[i]; i++) {
        if (strchr(av[i], '"') || n + strlen(av[i]) * 2 + 4 >= sizeof(cmd)) return false;
        n += sprintf(cmd + n, "\"%s", av[i]);
        for (size_t j = strlen(av[i]); j && av[i][--j] == '\\';) cmd[n++] = '\\';
        cmd[n++] = '"'; cmd[n++] = ' '; cmd[n] = 0;
    }
    STARTUPINFOA si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {0};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    HANDLE job = CreateJobObjectA(NULL, NULL);
    if (!job) return false;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim)) ||
        !CreateProcessA(manager.exe, cmd, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NEW_PROCESS_GROUP, NULL, NULL, &si, &pi)) {
        CloseHandle(job);
        return false;
    }
    bool ok = AssignProcessToJobObject(job, pi.hProcess) && ResumeThread(pi.hThread) != (DWORD)-1;
    CloseHandle(pi.hThread);
    if (!ok) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        CloseHandle(job);
        return false;
    }
    *c = (child){pi.hProcess, job};
    return true;
#else
    c->pid = os_spawn_group(av);
    return c->pid > 0;
#endif
}

void rt_terminate(child *c) {
#ifdef _WIN32
    if (c->job) {
        CloseHandle(c->job);
        WaitForSingleObject(c->process, 5000);
        CloseHandle(c->process);
    }
#else
    if (c->pid > 0) os_stop(c->pid);
#endif
    *c = (child){0};
}

// -1 while running. Reap an exited helper exactly once.
int rt_poll_child(child *c) {
#ifdef _WIN32
    if (!c->process) return 1;
    if (WaitForSingleObject(c->process, 0) == WAIT_TIMEOUT) return -1;
    DWORD code = 1;
    GetExitCodeProcess(c->process, &code);
    rt_terminate(c);
    return code ? 1 : 0;
#else
    if (c->pid <= 0) return 1;
    int st;
    int rc = waitpid(c->pid, &st, WNOHANG);
    if (!rc || (rc < 0 && errno == EINTR)) return -1;
    if (rc > 0) kill(-c->pid, SIGKILL);
    c->pid = 0;
    return rc > 0 && WIFEXITED(st) && !WEXITSTATUS(st) ? 0 : 1;
#endif
}

int rt_private_port(void) {
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 0;
    SOCKET fd = socket(AF_INET, SOCK_STREAM, 0);
    int len = sizeof(struct sockaddr_in);
#else
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    socklen_t len = sizeof(struct sockaddr_in);
#endif
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int port = 0;
    if (!bind(fd, (struct sockaddr *)&addr, len) && !getsockname(fd, (struct sockaddr *)&addr, &len))
        port = ntohs(addr.sin_port);
#ifdef _WIN32
    closesocket(fd);
    WSACleanup();
#else
    close(fd);
#endif
    return port;
}
