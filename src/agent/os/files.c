// Read, write and traverse files and directories.
#define _GNU_SOURCE
#include "internal.h"

bool os_is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool os_plain_dir(const char *path) {
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

bool os_exists(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

long long os_size(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (long long)st.st_size : -1;
}

double os_mtime(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (double)st.st_mtime : 0;
}

bool os_mkdirs(const char *path) {
    char tmp[4096];
    snprintf(tmp, sizeof(tmp), "%s", path);
    if (!*tmp) return false;
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/' && *p != '\\') continue;
#ifdef _WIN32
        // The drive prefix in C:\Users is not a directory named "C:".
        if (p == tmp + 2 && tmp[1] == ':') continue;
#endif
        char c = *p;
        *p = 0;
        if (!os_is_dir(tmp) && mkdir_one(tmp) != 0 && errno != EEXIST) return false;
        *p = c;
    }
    return os_is_dir(tmp) || mkdir_one(tmp) == 0 || errno == EEXIST;
}

bool os_rmtree(const char *path) {
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT))
        return (attr & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryA(path) : DeleteFileA(path);
#endif
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return remove(path) == 0;
    int n;
    char **names;
    if (!os_list_checked(path, &names, &n)) return false;
    bool ok = true;
    for (int i = 0; i < n; i++) {
        size_t size = strlen(path) + strlen(names[i]) + 2;
        char *child = malloc(size);
        snprintf(child, size, "%s/%s", path, names[i]);
        ok &= os_rmtree(child);
        free(child);
    }
    os_free_list(names, n);
    return ok && rmdir(path) == 0;
}

long long os_du(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) return (long long)st.st_size;
    int n;
    char **names = os_list(path, &n);
    long long total = 0;
    for (int i = 0; i < n; i++) {
        char child[4096];
        snprintf(child, sizeof(child), "%s/%s", path, names[i]);
        total += os_du(child);
    }
    os_free_list(names, n);
    return total;
}

bool os_copy(const char *from, const char *to) {
    struct stat st;
    if (lstat(from, &st) != 0) return false;
#ifndef _WIN32
    if (S_ISLNK(st.st_mode)) {
        char target[4096];
        ssize_t k = readlink(from, target, sizeof(target) - 1);
        if (k < 0) return false;
        target[k] = 0;
        return symlink(target, to) == 0;
    }
#endif
    if (S_ISDIR(st.st_mode)) {
        if (!os_mkdirs(to)) return false;
        int n;
        char **names = os_list(from, &n);
        bool ok = true;
        for (int i = 0; i < n; i++) {
            char a[4096], b[4096];
            snprintf(a, sizeof(a), "%s/%s", from, names[i]);
            snprintf(b, sizeof(b), "%s/%s", to, names[i]);
            ok &= os_copy(a, b);
        }
        os_free_list(names, n);
        return ok;
    }
    size_t len;
    char *data = os_read_file(from, &len);
    if (!data) return false;
    bool ok = os_write_file(to, data, len);
    free(data);
#ifndef _WIN32
    if (ok) chmod(to, st.st_mode & 07777);
#endif
    return ok;
}

char *os_read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, n = 0;
    char *b = malloc(cap);
    for (size_t k; (k = fread(b + n, 1, cap - n - 1, f)) > 0;) {
        n += k;
        if (n + 1 == cap) b = realloc(b, cap *= 2);
    }
    fclose(f);
    b[n] = 0;
    if (len) *len = n;
    return b;
}

bool os_write_file(const char *path, const void *data, size_t n) {
    char tmp[4200];
    snprintf(tmp, sizeof(tmp), "%s.tmp%d", path, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, n, f) == n;
    ok &= fclose(f) == 0;
#ifdef _WIN32
    if (ok) remove(path);   // rename does not replace on Windows
#endif
    if (ok && rename(tmp, path) != 0) ok = false;
    if (!ok) remove(tmp);
    return ok;
}

bool os_append_file(const char *path, const char *text) {
    FILE *f = fopen(path, "ab");
    if (!f) return false;
    size_t n = strlen(text);
    bool ok = fwrite(text, 1, n, f) == n;
    return (fclose(f) == 0) && ok;
}

static int cmp_names(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

char **os_list(const char *dir, int *n) {
    char **names;
    os_list_checked(dir, &names, n);
    return names;
}

bool os_list_checked(const char *dir, char ***names, int *n) {
    *n = 0;
    *names = NULL;
    DIR *d = opendir(dir);
    if (!d) return false;
    int cap = 0;
    char **v = NULL;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(d);
        if (!e) break;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (*n == cap) { cap = cap ? cap * 2 : 32; v = realloc(v, sizeof(char *) * (size_t)cap); }
        v[(*n)++] = strdup(e->d_name);
    }
    bool ok = errno == 0;
    if (closedir(d) != 0 || !ok) {
        os_free_list(v, *n);
        *n = 0;
        return false;
    }
    if (*n) qsort(v, (size_t)*n, sizeof(char *), cmp_names);
    *names = v;
    return true;
}

void os_free_list(char **names, int n) {
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
}
