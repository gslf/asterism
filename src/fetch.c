// Download of the converted model from Hugging Face, with curl: resumable, checked by size and catalog digest when available.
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
#include <openssl/evp.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#endif
#endif

static int64_t file_size(const char *path) {
#ifdef _WIN32
    struct _stat64 st;
    return _stat64(path, &st) == 0 ? st.st_size : -1;
#else
    struct stat st;
    return stat(path, &st) == 0 ? (int64_t)st.st_size : -1;
#endif
}

// Keep the existing lock name for Flash Next and the per-model backend directories.
static void download_lock(char *lock, size_t cap, const char *dir, const jval *model) {
    if (catalog_worker(model->key)) snprintf(lock, cap, "%s/.download-%s.lock", dir, model->key);
    else snprintf(lock, cap, "%s/.download.lock", dir);
}

// A .part survives interruption. Report it only while this model's lock is held.
static bool downloading(const char *dir, const jval *model) {
    char lock[4200];
    download_lock(lock, sizeof(lock), dir, model);
#ifdef _WIN32
    HANDLE fd = CreateFileA(lock, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (fd == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(fd);
    return false;
#else
    int fd = open(lock, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool active = flock(fd, LOCK_SH | LOCK_NB) < 0 && errno == EWOULDBLOCK;
    close(fd);
    return active;
#endif
}

void fetch_progress(jw *w) {
    for (const jval *e = catalog()->child; e; e = e->next) {
        for (const jval *m = e->child; m; m = m->next) {
            char dir[4096], path[4400];
            if (!catalog_dir(dir, sizeof(dir), e->key, m) || !downloading(dir, m)) continue;
            // fetch_files transfers the first missing file in catalog order.
            for (const jval *f = json_get(m, "files")->child; f; f = f->next) {
                if (!catalog_path(path, sizeof(path) - 5, dir, m, f)) continue;
                if (file_size(path) >= 0) continue;
                strcat(path, ".part");
                int64_t have = file_size(path), total = json_int(f, 0);
                if (have < 0 || have > total) have = 0;
                jw_obj(w);
                jw_kstr(w, "kind", "model");
                jw_kstr(w, "engine", e->key);
                jw_kstr(w, "model", m->key);
                jw_kstr(w, "name", f->key);
                jw_kint(w, "received", have);
                jw_kint(w, "total", total);
                jw_knum(w, "percent", 100. * have / total);
                jw_obj_end(w);
                break;
            }
        }
    }
}

int64_t disk_free(const char *dir) {
#ifdef _WIN32
    ULARGE_INTEGER avail;
    return GetDiskFreeSpaceExA(dir, &avail, NULL, NULL) ? (int64_t)avail.QuadPart : -1;
#else
    struct statvfs v;
    return statvfs(dir, &v) == 0 ? (int64_t)v.f_bavail * (int64_t)v.f_frsize : -1;
#endif
}

// The child's exit code; 127 when it could not be started
int run_program(char *const argv[]) {
#ifdef _WIN32
    // Windows joins the arguments into one line: quote those with spaces (the path of the models folder)
    char quoted[2][4300];
    const char *av[32];
    int n = 0, q = 0;
    for (; n < 31 && argv[n]; n++) {
        av[n] = argv[n];
        if (strchr(argv[n], ' ') && q < 2) {
            snprintf(quoted[q], sizeof(quoted[q]), "\"%s\"", argv[n]);
            av[n] = quoted[q++];
        }
    }
    if (argv[n]) return 127;
    av[n] = NULL;
    const intptr_t rc = _spawnvp(_P_WAIT, argv[0], av);
    return rc < 0 ? 127 : (int)rc;
#else
    extern char **environ;
    pid_t pid;
    if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ)) return 127;
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) return 127;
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

// Only newly downloaded files are hashed. A second activation stays offline
// and avoids reading tens of GB before mapping the weights.
static bool matches_sha256(const char *path, const char *expected) {
#ifdef _WIN32
    // The catalog's checksummed CPU workers are Linux-only.
    return false;
#else
    FILE *in = fopen(path, "rb");
    if (!in) return false;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    unsigned char buf[65536], digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    bool ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0) ok = EVP_DigestUpdate(ctx, buf, n);
    ok = ok && !ferror(in) && EVP_DigestFinal_ex(ctx, digest, &len) && len == 32;
    EVP_MD_CTX_free(ctx);
    fclose(in);
    if (!ok) return false;
    char hex[65];
    for (unsigned i = 0; i < len; i++) snprintf(hex + 2*i, 3, "%02x", digest[i]);
    return !strcmp(hex, expected);
#endif
}

static bool fetch_files(const jval *model, const char *dir, char *err, size_t errlen) {
    const char *repo = json_str(json_get(model, "repo"), "");
    const char *revision = json_str(json_get(model, "revision"), "");
    const char *optional = json_str(json_get(model, "optional"), "");
    for (const jval *f = json_get(model, "files")->child; f; f = f->next) {
        const int64_t bytes = json_int(f, 0);
        const bool needed = strcmp(f->key, optional) != 0;
        char path[4096], part[4200], url[512];
        if (!catalog_path(path, sizeof(path), dir, model, f) ||
            snprintf(url, sizeof(url), "https://huggingface.co/%s/resolve/%s/%s", repo, revision, f->key) >= (int)sizeof(url)) {
            snprintf(err, errlen, "model path too long");
            return false;
        }
        snprintf(part, sizeof(part), "%s.part", path);
        if (file_size(path) == bytes) continue;
        if (os_exists(path)) {
            snprintf(err, errlen, "wrong size for %s; move it aside before downloading", path);
            if (needed) return false;
            fprintf(stderr, "asterism: %s\n", err);
            continue;
        }
        int64_t have = file_size(part);
        if (have < 0) have = 0;
        if (have != bytes) {
            const int64_t room = disk_free(dir);
            if (have > bytes) { snprintf(err, errlen, "oversized partial file %s", part); return false; }
            if (room >= 0 && room < bytes - have) {
                snprintf(err, errlen, "%s needs %.1f GB more, %s has %.1f GB free", f->key,
                         (double)(bytes - have) / 1e9, dir, (double)room / 1e9);
                if (needed) return false;
                fprintf(stderr, "asterism: %s\n", err);
                continue;
            }
            fprintf(stderr, "asterism: downloading %s (%.1f GB) into %s\n"
                            "          Ctrl+C stops it; the same command goes on from where it was\n",
                    f->key, (double)bytes / 1e9, dir);
            char *argv[] = {"curl", "-q", "--proto", "=https", "-fL", "-C", "-", "--retry", "8", "--retry-all-errors", "--connect-timeout", "30",
                            "-A", "asterism/" ASTERISM_VERSION, "-o", part, url, NULL};
            const int rc = run_program(argv);
            if (rc != 0 || file_size(part) != bytes) {
                if (rc == 127) snprintf(err, errlen, "curl is needed to download the model, and it did not start");
                else if (rc == 0) snprintf(err, errlen, "%s has the wrong size after the download; delete it and try again", part);
                else snprintf(err, errlen, "the download of %s stopped (curl exit %d); run the command again to go on", f->key, rc);
                if (needed) return false;
                fprintf(stderr, "asterism: %s\n", err);
                continue;
            }
        }
        const char *sha = json_str(json_get(model, "sha256"), NULL);
        if (sha && f == json_get(model, "files")->child && !matches_sha256(part, sha)) {
            snprintf(err, errlen, "SHA-256 verification failed for %s. Move the partial file aside and retry.", part);
            return false;
        }
        if (rename(part, path) != 0) { snprintf(err, errlen, "cannot rename %s: %s", part, strerror(errno)); return false; }
    }
    return true;
}

// The terminal and web UI may request the same files at the same time.
// Hold an OS lock rather than leaving a stale busy flag after interruption.
bool asterism_fetch_model(const jval *model, const char *dir, char *err, size_t errlen) {
    if (!os_exists(dir)) {
        if (!os_mkdirs(dir)) { snprintf(err, errlen, "cannot create %s", dir); return false; }
        no_cow(dir);
    }
    char lock[4200];
    download_lock(lock, sizeof(lock), dir, model);
#ifdef _WIN32
    HANDLE fd = CreateFileA(lock, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fd == INVALID_HANDLE_VALUE) {
#else
    int fd = open(lock, O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB)) {
        if (fd >= 0) close(fd);
#endif
        snprintf(err, errlen, "model folder busy or not writable: %s", dir);
        return false;
    }
    bool ok = fetch_files(model, dir, err, errlen);
#ifdef _WIN32
    CloseHandle(fd);
#else
    close(fd);
#endif
    return ok;
}
