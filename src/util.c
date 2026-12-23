#define _GNU_SOURCE
#include "util.h"

#include <errno.h>
#include "simd.h"
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/mman.h>
#endif
#include <unistd.h>

int asterism_log_level = 1;

void asterism_log(int level, const char *fmt, ...) {
    if (level > asterism_log_level) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("asterism: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void asterism_die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("asterism: fatal: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

void *asterism_malloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) asterism_die("out of memory (%zu bytes)", n);
    return p;
}

void *asterism_calloc(size_t n, size_t sz) {
    void *p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p) asterism_die("out of memory (%zu x %zu bytes)", n, sz);
    return p;
}

void *asterism_mmap_anon(size_t n, bool huge) {
#ifdef _WIN32
    void *p = VirtualAlloc(NULL, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p) asterism_die("VirtualAlloc %zu bytes failed (%lu)", n, GetLastError());
#else
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) asterism_die("mmap %zu bytes: %s", n, strerror(errno));
    if (huge) madvise(p, n, MADV_HUGEPAGE);
#endif
    return p;
}

void asterism_munmap(void *p, size_t n) {
#ifdef _WIN32
    if (p) VirtualFree(p, 0, MEM_RELEASE);
#else
    if (p) munmap(p, n);
#endif
}

void *asterism_aligned(size_t align, size_t n) {
#ifdef _WIN32
    void *p = _aligned_malloc(n ? n : 1, align);
    if (!p) asterism_die("out of memory (%zu bytes)", n);
    memset(p, 0, n);
#else
    // large blocks are 2 MiB aligned so transparent huge pages can back them
    if (n >= (4u << 20) && align < (2u << 20)) align = 2u << 20;
    size_t sz = ASTERISM_ALIGN_UP(n ? n : 1, align);
    void *p = aligned_alloc(align, sz);
    if (!p) asterism_die("out of memory (%zu bytes)", n);
    if (sz >= (4u << 20)) madvise(p, sz, MADV_HUGEPAGE);
    memset(p, 0, sz);
#endif
    return p;
}

char *asterism_read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    off_t n;
    if (fseeko(f, 0, SEEK_END) || (n = ftello(f)) < 0 || fseeko(f, 0, SEEK_SET)) {
        fclose(f);
        return NULL;
    }
    char *b = asterism_malloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
    b[n] = 0;
    fclose(f);
    if (len) *len = (size_t)n;
    return b;
}

const char *asterism_exe_dir(void) {
    static char dir[4096];
    if (dir[0]) return dir;
#ifdef _WIN32
    const DWORD n = GetModuleFileNameA(NULL, dir, sizeof(dir));
    if (!n || n >= sizeof(dir)) dir[0] = 0;
#else
    const ssize_t n = readlink("/proc/self/exe", dir, sizeof(dir) - 1);
    dir[n > 0 ? n : 0] = 0;
#endif
    char *slash = strrchr(dir, '/'), *back = strrchr(dir, '\\');
    if (back > slash) slash = back;
    if (slash) *slash = 0;
    else strcpy(dir, ".");
    return dir;
}

const char *asterism_model_root(void) {
    // The CLI can also be run directly from releases/VERSION.
    const char *root = getenv("ASTERISM_INSTALL_ROOT");
    if (root && *root) return root;
    static _Thread_local char path[4096];
    const char *dir = asterism_exe_dir();
    strcpy(path, dir);
#ifdef _WIN32
    for (char *p = path; *p; p++) if (*p == '\\') *p = '/';
#endif
    const char suffix[] = "/releases/" ASTERISM_VERSION;
    size_t n = strlen(path), len = sizeof(suffix) - 1;
    if (n <= len || strcmp(path + n - len, suffix)) return dir;
    strcpy(path + n - len, "/current");
    FILE *f = fopen(path, "r");
    if (!f) return dir;
    fclose(f);
    path[n - len] = 0;
    return path;
}

char *asterism_strdup(const char *s) {
    size_t n = strlen(s);
    char *d = asterism_malloc(n + 1);
    memcpy(d, s, n + 1);
    return d;
}

#ifdef _WIN32
static MEMORYSTATUSEX memory_status(void) {
    MEMORYSTATUSEX m = {.dwLength = sizeof(m)};
    GlobalMemoryStatusEx(&m);
    return m;
}
uint64_t asterism_mem_available(void) {
    MEMORYSTATUSEX m = memory_status();
    return ASTERISM_MIN(m.ullAvailPhys, m.ullAvailPageFile);
}
uint64_t asterism_mem_total(void) { return memory_status().ullTotalPhys; }
uint64_t asterism_rss(void) {
    PROCESS_MEMORY_COUNTERS m;
    return GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof(m)) ? m.WorkingSetSize : 0;
}
#else
uint64_t asterism_mem_available(void) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    char line[256];
    unsigned long long kb = 0;
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1) break;
    fclose(f);
    return (uint64_t)kb * 1024;
}

uint64_t asterism_mem_total(void) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    char line[256];
    unsigned long long kb = 0;
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "MemTotal: %llu kB", &kb) == 1) break;
    fclose(f);
    return (uint64_t)kb * 1024;
}

uint64_t asterism_rss(void) {
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return 0;
    unsigned long long sz = 0, res = 0;
    if (fscanf(f, "%llu %llu", &sz, &res) != 2) res = 0;
    fclose(f);
    return (uint64_t)res * (uint64_t)sysconf(_SC_PAGESIZE);
}

#endif

float asterism_f16_to_f32(uint16_t h) { return _cvtsh_ss(h); }
uint16_t asterism_f32_to_f16(float f) { return _cvtss_sh(f, 0); }

float asterism_e4m3_to_f32(uint8_t x) {
    uint32_t s = x >> 7, e = (x >> 3) & 0xF, m = x & 7;
    float v;
    if (e == 0) v = (float)m / 8.0f / 64.0f;               // subnormal: m/8 * 2^-6
    else if (e == 15 && m == 7) v = __builtin_nanf("");
    else v = (1.0f + (float)m / 8.0f) * __builtin_ldexpf(1.0f, (int)e - 7);
    return s ? -v : v;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char *asterism_base64(const void *data, size_t n) {
    const unsigned char *p = data;
    char *out = malloc((n + 2) / 3 * 4 + 1), *o = out;
    for (size_t i = 0; i < n; i += 3) {
        const unsigned v = (unsigned)p[i] << 16 | (i + 1 < n ? (unsigned)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        *o++ = B64[v >> 18 & 63];
        *o++ = B64[v >> 12 & 63];
        *o++ = i + 1 < n ? B64[v >> 6 & 63] : '=';
        *o++ = i + 2 < n ? B64[v & 63] : '=';
    }
    *o = 0;
    return out;
}

void *asterism_unbase64(const char *s, size_t *n) {
    const size_t len = strlen(s);
    unsigned char *out = malloc(len / 4 * 3 + 3);
    size_t k = 0;
    unsigned v = 0;
    int bits = 0;
    for (size_t i = 0; i < len; i++) {
        const char c = s[i];
        if (c == '=' || c == '\n' || c == '\r' || c == ' ') continue;
        const char *at = strchr(B64, c);
        if (!c || !at) { free(out); return NULL; }
        v = v << 6 | (unsigned)(at - B64);
        bits += 6;
        if (bits >= 8) { bits -= 8; out[k++] = (unsigned char)(v >> bits); }
    }
    *n = k;
    return out;
}
