// Download of the converted model from Hugging Face, with curl: resumable, checked by size.
#include "fetch.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "agent/os.h"
#include "util.h"

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#endif
#endif

#define FETCH_REPO "https://huggingface.co/gioeleslfierro/qwen3.8-flash-next-asterism/resolve/main/"

// the published files (docs/MODEL.md): the sizes tell a whole file from a cut one
static const struct { const char *name; int64_t bytes; bool needed; } FILES[] = {
    {"qwen3.8-flash-next-vision.asterism.gguf", 904753152ll, false},   // pictures; the engine runs without it
    {FETCH_MODEL_NAME, 123643334656ll, true},
};

static int64_t file_size(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (int64_t)st.st_size : -1;
}

static int64_t disk_free(const char *dir) {
#ifdef _WIN32
    ULARGE_INTEGER avail;
    return GetDiskFreeSpaceExA(dir, &avail, NULL, NULL) ? (int64_t)avail.QuadPart : -1;
#else
    struct statvfs v;
    return statvfs(dir, &v) == 0 ? (int64_t)v.f_bavail * (int64_t)v.f_frsize : -1;
#endif
}

// curl's exit code; 127 when it could not be started
static int run_curl(char *const argv[]) {
#ifdef _WIN32
    // Windows joins the arguments into one line: quote those with spaces (the path of the models folder)
    static char quoted[2][4300];
    const char *av[32];
    int n = 0, q = 0;
    for (; argv[n] && n < 31; n++) {
        av[n] = argv[n];
        if (strchr(argv[n], ' ') && q < 2) {
            snprintf(quoted[q], sizeof(quoted[q]), "\"%s\"", argv[n]);
            av[n] = quoted[q++];
        }
    }
    av[n] = NULL;
    const intptr_t rc = _spawnvp(_P_WAIT, "curl", av);
    return rc < 0 ? 127 : (int)rc;
#else
    const pid_t pid = fork();
    if (pid < 0) return 127;
    if (pid == 0) {
        execvp("curl", argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
#endif
}

// a new models folder on btrfs: no copy-on-write, so the expert reads can bypass the page cache
static void no_cow(const char *dir) {
#if defined(__linux__) && defined(FS_NOCOW_FL)
    const int fd = open(dir, O_RDONLY | O_DIRECTORY);
    if (fd < 0) return;
    int flags = 0;
    if (ioctl(fd, FS_IOC_GETFLAGS, &flags) == 0) {
        flags |= FS_NOCOW_FL;
        ioctl(fd, FS_IOC_SETFLAGS, &flags);
    }
    close(fd);
#else
    (void)dir;
#endif
}

bool asterism_fetch_model(const char *dir, char *err, size_t errlen) {
    if (!os_exists(dir)) {
        if (!os_mkdirs(dir)) { snprintf(err, errlen, "cannot create %s", dir); return false; }
        no_cow(dir);
    }
    for (size_t i = 0; i < sizeof(FILES) / sizeof(FILES[0]); i++) {
        char path[4096], part[4200], url[512];
        snprintf(path, sizeof(path), "%s/%s", dir, FILES[i].name);
        snprintf(part, sizeof(part), "%s.part", path);
        snprintf(url, sizeof(url), FETCH_REPO "%s", FILES[i].name);
        if (file_size(path) == FILES[i].bytes) continue;
        int64_t have = file_size(part);
        if (have < 0) have = 0;
        if (have != FILES[i].bytes) {
            const int64_t room = disk_free(dir);
            if (room >= 0 && room < FILES[i].bytes - have) {
                snprintf(err, errlen, "%s needs %.1f GB more, %s has %.1f GB free", FILES[i].name,
                         (double)(FILES[i].bytes - have) / 1e9, dir, (double)room / 1e9);
                return false;
            }
            fprintf(stderr, "asterism: downloading %s (%.1f GB) into %s\n"
                            "          Ctrl+C stops it; the same command goes on from where it was\n",
                    FILES[i].name, (double)FILES[i].bytes / 1e9, dir);
            char *argv[] = {"curl", "-fL", "-C", "-", "--retry", "8", "--retry-all-errors", "--connect-timeout", "30",
                            "-A", "asterism/" ASTERISM_VERSION, "-o", part, url, NULL};
            const int rc = run_curl(argv);
            if (rc != 0 || file_size(part) != FILES[i].bytes) {
                if (rc == 127) snprintf(err, errlen, "curl is needed to download the model, and it did not start");
                else if (rc == 0) snprintf(err, errlen, "%s has the wrong size after the download; delete it and try again", part);
                else snprintf(err, errlen, "the download of %s stopped (curl exit %d); run the command again to go on", FILES[i].name, rc);
                if (FILES[i].needed) return false;
                fprintf(stderr, "asterism: %s\n", err);
                continue;
            }
        }
        if (rename(part, path) != 0) { snprintf(err, errlen, "cannot rename %s: %s", part, strerror(errno)); return false; }
    }
    return true;
}
