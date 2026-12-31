#define _GNU_SOURCE
#include "hardware.h"
#include "agent/os.h"
#include "fetch.h"
#include "gpu.h"
#include "simd.h"
#include "util.h"
#include <math.h>
#include <omp.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#ifdef __GLIBC__
#include <gnu/libc-version.h>
#endif
#endif

#define GIB (1LL << 30)
static int64_t cache_bytes, reserve_bytes;
void hardware_options(uint64_t cache, double reserve) {
    cache_bytes = cache;
    reserve_bytes = reserve > 0 ? reserve * GIB : ASTERISM_MAX(10 * GIB, (int64_t)asterism_mem_total() / 10 * 3);
}

#ifndef _WIN32
static int64_t limit_file(const char *file) {
    FILE *f = fopen(file, "r");
    long long n = -1;
    if (f) {
        if (fscanf(f, "%lld", &n) != 1) n = -1;
        fclose(f);
    }
    return n;
}
#endif

#ifndef _WIN32
static bool on_path(const char *binary) {
    const char *path = getenv("PATH");
    for (const char *p = path; p && *p;) {
        char file[4300];
        size_t n = strcspn(p, ":");
        if (n && n < 4096) {
            snprintf(file, sizeof(file), "%.*s/%s", (int)n, p, binary);
            if (!access(file, X_OK)) return true;
        }
        p = p[n] ? p+n+1 : NULL;
    }
    return false;
}
#endif

static void runtime_space(hardware *h, const char *models) {
    char *data = os_data_dir(), path[4300];
#ifdef _WIN32
    snprintf(path, sizeof(path), "%s/runtimes/ollama-0.40.25/ollama.exe", data);
    h->has_ollama = os_exists(path) || SearchPathA(NULL, "ollama.exe", NULL, sizeof(path), path, NULL);
#else
    snprintf(path, sizeof(path), "%s/runtimes/ollama-0.40.25/bin/ollama", data);
    h->has_ollama = os_exists(path) || on_path("ollama");
    snprintf(path, sizeof(path), "%s/runtimes/vllm-0.35.0-cuda/.ready", data);
    h->has_vllm = os_exists(path);
    snprintf(path, sizeof(path), "%s/runtimes/vllm-0.35.0-cpu/.ready", data);
    h->has_vllm_cpu = os_exists(path);
#endif
    // First launch may precede creation of the user data directory.
    while (!os_is_dir(data)) {
        char *p = strrchr(data, '/'), *b = strrchr(data, '\\');
        if (b && (!p || b > p)) p = b;
        if (!p || p == data || p[-1] == ':') break;
        *p = 0;
    }
    const char *root = os_is_dir(data) ? data : os_home();
    h->runtime_disk = disk_free(root);
    struct stat a, b;
    h->same_disk = !stat(root, &a) && !stat(models, &b) && a.st_dev == b.st_dev;
    free(data);
}

hardware hardware_get(void) {
    hardware h = {.ram = asterism_mem_available()};
    char dir[4200];
    snprintf(dir, sizeof(dir), "%s/models", asterism_model_root());
    const char *models = os_is_dir(dir) ? dir : asterism_model_root();
    h.disk = disk_free(models);
    runtime_space(&h, models);
#if defined(_WIN32) && defined(__aarch64__)
    h.shared = true;
#endif
#ifndef _WIN32
    int64_t limit = limit_file("/sys/fs/cgroup/memory.max"), used = limit_file("/sys/fs/cgroup/memory.current");
    if (limit > 0 && used >= 0) h.ram = ASTERISM_MIN(h.ram, limit - used);
#endif
    uint64_t free_gpu = 0;
    int cc = 0;
    h.cuda = gpu_capacity(&free_gpu, &cc) && cc >= 75;
    h.vram = h.cuda ? free_gpu : 0;
    h.internal_cuda = h.cuda && gpu_module_present() &&
                      (!getenv("ASTERISM_CUDA") || strcmp(getenv("ASTERISM_CUDA"), "0"));
    h.vllm = h.cuda;
#ifdef _WIN32
    static int cpu = -1, gpu = -1;
    if (cpu < 0) {
        char *probe[] = {"wsl.exe", "--exec", "sh", "-c",
            "test -e /proc/version && ldd --version 2>/dev/null | head -1 | grep -Eq '2[.](39|[4-9][0-9])' && grep -Eq 'avx2|asimd' /proc/cpuinfo", NULL};
        cpu = run_program(probe) == 0;
    }
    if (h.cuda && gpu < 0) {
        char *probe[] = {"wsl.exe", "--exec", "sh", "-c", "test -c /dev/dxg && /usr/lib/wsl/lib/nvidia-smi -L >/dev/null", NULL};
        gpu = run_program(probe) == 0;
    }
    h.vllm_cpu = cpu == 1;
    h.vllm = h.cuda && gpu == 1;
#elif defined(__GLIBC__)
    int major = 0, minor = 0;
    sscanf(gnu_get_libc_version(), "%d.%d", &major, &minor);
    // Official v0.35.0 CPU wheels are manylinux_2_39. Asterism already
    // requires AVX2 on x64 and NEON on ARM64.
    h.vllm_cpu = major > 2 || (major == 2 && minor >= 39);
#endif
    return h;
}

// Resident working set at the catalog context, including KV and scratch space.
// The internal model streams experts, so its file size is not its RAM budget.
bool hardware_fit(hardware h, const char *engine, const jval *entry, footprint *f) {
    return hardware_fit_path(h, engine, entry, f, NULL);
}

bool hardware_fit_path(hardware h, const char *engine, const jval *entry, footprint *f, const char *custom) {
    *f = (footprint){0};
    char dir[4096], path[4400];
    if (!entry || !catalog_dir(dir, sizeof(dir), engine, entry)) return false;
    bool internal = !strcmp(engine, INTERNAL_ENGINE), vllm = !strcmp(engine, "vllm");
    const char *worker = internal ? catalog_worker(entry->key) : NULL;
    if (worker) {
#ifdef _WIN32
        return false;
#else
        snprintf(path, sizeof(path), "%s/%s", asterism_exe_dir(), worker);
        if (access(path, X_OK)) return false;
#endif
    }
    for (const jval *file = json_get(entry, "files")->child; file; file = file->next) {
        int64_t size = json_int(file, 0);
        if (worker && custom) {
            f->bytes = os_size(custom);
            if (f->bytes <= 0) return false;
            break;
        }
        if (!catalog_path(path, sizeof(path) - 5, dir, entry, file)) return false;
        f->bytes += size;
        if (os_size(path) == size) continue;
        strcat(path, ".part");
        int64_t have = os_size(path);
        f->missing += size - (have > 0 && have <= size ? have : 0);
    }
    f->disk = f->bytes;
    f->ram = json_int(json_get(entry, "ram_gib"), 0) * GIB;
    int64_t gpu = json_int(json_get(entry, "vram_gib"), 0) * GIB;
    if (worker) {
        // Both workers are CPU builds. NemoChonk maps experts from disk.
        if (!strcmp(json_str(json_get(entry, "format"), ""), "asterism-gguf")) {
            int64_t budget = ASTERISM_MAX(2 * GIB, h.ram - f->ram - reserve_bytes);
            f->cache = cache_bytes ? cache_bytes : ASTERISM_MIN(17 * GIB, budget);
            f->ram += f->cache;
        }
        return f->ram + GIB <= h.ram && f->missing <= h.disk;
    }
    if (!internal) {
        if (vllm) {
            if (h.vllm && h.vram >= gpu && h.ram >= f->ram + GIB + (h.shared ? gpu : 0)) {
                f->vram = gpu;
                if (!h.has_vllm) f->install = 16 * GIB;
            } else {
                if (!h.vllm_cpu) return false;
                f->ram = json_int(json_get(entry, "cpu_ram_gib"), 0) * GIB;
                if (!h.has_vllm_cpu) f->install = 6 * GIB;
            }
        }
        if (!vllm && !h.has_ollama) f->install = 6 * GIB;
        if (f->install && f->install > h.runtime_disk) return false;
    }
    if (internal) {
        int64_t budget = h.ram - f->ram - reserve_bytes;
        if (h.shared && h.internal_cuda && !cache_bytes) budget /= 2;
        f->cache = cache_bytes ? cache_bytes : ASTERISM_MIN(62 * GIB, ASTERISM_MAX(2 * GIB, budget));
        f->ram += f->cache;
        if (h.internal_cuda && h.vram > 2 * GIB) {
            f->vram = ASTERISM_MIN(68 * GIB, h.vram - GIB / 2);
            if (h.shared) f->vram = ASTERISM_MIN(f->vram, ASTERISM_MAX(0, h.ram - f->ram - 2 * GIB));
        }
    } else if (!vllm) {
        // Keep space for Ollama's imported copy as well as the original.
        f->disk += f->bytes;
        snprintf(path, sizeof(path), "%s/registry/blobs", dir);
        bool imported = false;
        int n = 0;
        char **names = os_list(path, &n);
        for (int i = 0; i < n; i++) {
            char blob[4700];
            snprintf(blob, sizeof(blob), "%s/%s", path, names[i]);
            if (os_size(blob) == f->bytes) imported = true;
        }
        os_free_list(names, n);
        if (!imported) f->missing += f->bytes;
        if (h.cuda && h.vram >= gpu) f->vram = gpu;
    }
    int64_t need = f->ram + (h.shared ? f->vram : 0);
    return need + GIB <= h.ram && f->missing + (h.same_disk ? f->install : 0) <= h.disk;
}

// One stream, warm decode. Empirical utilization factors account for
// dequantization, kernel launches and indirect reads. Never substitute a
// CPU measurement for an unavailable GPU measurement.
static double estimate(const jval *m, footprint f, speeds s) {
    if (catalog_worker(m->key)) return 0;
    double params = json_num(json_get(m, "active_billion"), 0);
    bool moe = !strcmp(json_str(json_get(m,"format"), ""), "asterism-gguf");
    double compute = f.vram ? s.gpu : s.cpu, bandwidth = f.vram ? s.vram : s.ram;
    if (compute <= 0 || bandwidth <= 0) return 0;
    double bytes = moe ? 6.0 : f.bytes / 1e9;
    double seconds = fmax(2 * params / (compute * .25), bytes / (bandwidth * .55));
    if (moe) {
        if (s.disk <= 0) return 0;
        double cached = fmin(1., (f.ram + f.vram - 12 * GIB) / (61.1 * GIB));
        seconds += 1.24 * (1 - cached) / s.disk;
        if (f.vram && s.ram > 0) seconds += 1.24 / s.ram;
    }
    return 1. / seconds;
}

void hardware_catalog(jw *w, const char *filter, hardware h, speeds s) {
    jw_obj(w);
    for (const jval *e = catalog()->child; e; e = e->next) {
        if (filter && strcmp(e->key, filter)) continue;
        bool shown = false;
        for (const jval *m = e->child; m; m = m->next) {
            footprint f;
            if (!hardware_fit(h, e->key, m, &f)) continue;
            if (!shown) { jw_key(w, e->key); jw_arr(w); shown = true; }
            jw_obj(w);
            jw_kstr(w, "id", m->key);
            jw_kstr(w, "device", f.vram ? "CUDA" : "CPU");
            jw_kstr(w, "repo", json_str(json_get(m, "repo"), ""));
            jw_kstr(w, "format", json_str(json_get(m, "format"), ""));
            jw_kint(w, "bytes", f.bytes);
            jw_kint(w, "disk", f.disk);
            jw_kint(w, "install", f.install);
            jw_kint(w, "ram", f.ram);
            jw_kint(w, "vram", f.vram);
            jw_knum(w, "tok_s", estimate(m, f, s));
            jw_obj_end(w);
        }
        if (shown) jw_arr_end(w);
    }
    jw_obj_end(w);
}

void catalog_list(jw *w, const char *filter) {
    hardware_catalog(w, filter, hardware_get(), (speeds){0});
}

// Time reads on the actual model volume. Only touch a new, delete-on-close
// scratch file. Filesystems without uncached I/O get no disk score.
static double disk_probe(void *buf, int size) {
    char dir[4096], path[4200];
    if (!catalog_dir(dir, sizeof(dir), INTERNAL_ENGINE, NULL) || !os_mkdirs(dir)) return 0;
    double speed = 0;
#ifdef _WIN32
    snprintf(path, sizeof(path), "%s/probe-%lu-%llu.tmp", dir, GetCurrentProcessId(), GetTickCount64());
    HANDLE fd = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW,
                            FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_NO_BUFFERING, NULL);
    if (fd == INVALID_HANDLE_VALUE) return 0;
    DWORD n;
    LARGE_INTEGER zero = {0};
    if (WriteFile(fd, buf, size, &n, NULL) && n == (DWORD)size && FlushFileBuffers(fd) &&
        SetFilePointerEx(fd, zero, NULL, FILE_BEGIN)) {
        double t = asterism_now();
        if (ReadFile(fd, buf, size, &n, NULL) && n == (DWORD)size) speed = size / (asterism_now() - t);
    }
    CloseHandle(fd);
#else
    snprintf(path, sizeof(path), "%s/.probe-XXXXXX", dir);
    int fd = mkostemp(path, O_CLOEXEC | O_DIRECT);
    if (fd < 0) return 0;
    unlink(path);
    if (write(fd, buf, size) == size && fsync(fd) == 0) {
        double t = asterism_now();
        if (pread(fd, buf, size, 0) == size) speed = size / (asterism_now() - t);
    }
    close(fd);
#endif
    return isfinite(speed) ? speed / 1e9 : 0;
}

speeds hardware_measure(void) {
    speeds s = {0};
    int threads = ASTERISM_MIN(omp_get_max_threads(), 32);
    double start = asterism_now(), ops = 0;
#pragma omp parallel num_threads(threads) reduction(+:ops)
    {
        __m256 x[8];
        for (int i = 0; i < 8; i++) x[i] = _mm256_set1_ps(i + omp_get_thread_num());
        do {
            for (int k = 0; k < 4096; k++)
                for (int i = 0; i < 8; i++) x[i] = _mm256_fmadd_ps(x[i], _mm256_set1_ps(.99999f), _mm256_set1_ps(.01f));
            ops += 4096 * 8 * 8 * 2;
        } while (asterism_now() - start < .15);
        __asm__ volatile("" : : "m"(x) : "memory");  // keep every accumulator live through the last iteration
    }
    s.cpu = ops / (asterism_now() - start) / 1e9;
    int n = 16 << 20;
    float *p = asterism_aligned(4096, n * sizeof(float));
    for (int i = 0; i < n; i++) p[i] = i;
    start = asterism_now();
    int passes = 0;
    do {
#pragma omp parallel for num_threads(threads) schedule(static)
        for (int i = 0; i < n; i++) p[i] += 1;
        ++passes;
    } while (asterism_now() - start < .15);
    s.ram = passes * 8. * n / (asterism_now() - start) / 1e9;
    s.disk = disk_probe(p, 32 << 20);
    asterism_aligned_free(p);
    gpu_measure(&s.gpu, &s.vram);
    return s;
}

void hardware_report(jw *w, speeds s) {
    jw_obj(w);
    jw_knum(w, "cpu", s.cpu);
    jw_knum(w, "ram", s.ram);
    jw_knum(w, "disk", s.disk);
    jw_knum(w, "gpu", s.gpu);
    jw_knum(w, "vram", s.vram);
    jw_obj_end(w);
}
