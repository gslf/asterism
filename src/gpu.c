// Locate the optional module next to the executable and query driver capabilities.
#include "gpu/internal.h"

#ifdef _WIN32
module gpu_load_module(void) {
    wchar_t path[32768];
    DWORD n = GetModuleFileNameW(NULL, path, 32768);
    if (!n || n >= 32768) return NULL;
    wchar_t *base = wcsrchr(path, L'\\');
    if (!base || (size_t)(base - path) + sizeof(L"\\asterism_cuda.dll") / sizeof(wchar_t) > 32768) return NULL;
    wcscpy(base + 1, L"asterism_cuda.dll");
    return LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
}
#else
module gpu_load_module(void) {
    char path[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n <= 0 || (size_t)n >= sizeof(path) - 1) return NULL;
    path[n] = 0;
    char *base = strrchr(path, '/');
    if (!base || (size_t)(base - path) + sizeof("/libasterism_cuda.so") > sizeof(path)) return NULL;
    strcpy(base + 1, "libasterism_cuda.so");
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
}
#endif

// Query the driver directly so a CPU-only Asterism distribution can still
// discover CUDA for another engine. Use its first visible device throughout.
bool gpu_module_present(void) {
#ifdef ASTERISM_CPU_ONLY
    return false;
#else
    module lib = gpu_load_module();
    if (!lib) return false;
    bool ok = symbol(lib, "asterism_cuda_create") != NULL;
    unload(lib);
    return ok;
#endif
}

bool gpu_capacity(uint64_t *available, int *capability) {
#ifdef _WIN32
    module lib = LoadLibraryExW(L"nvcuda.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
    module lib = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
#endif
    if (!lib) return false;
    int (*init)(unsigned) = (void *)symbol(lib, "cuInit");
    int (*device)(int *, int) = (void *)symbol(lib, "cuDeviceGet");
    int (*cc)(int *, int *, int) = (void *)symbol(lib, "cuDeviceComputeCapability");
    int (*retain)(void **, int) = (void *)symbol(lib, "cuDevicePrimaryCtxRetain");
    int (*release)(int) = (void *)symbol(lib, "cuDevicePrimaryCtxRelease_v2");
    int (*push)(void *) = (void *)symbol(lib, "cuCtxPushCurrent_v2");
    int (*pop)(void **) = (void *)symbol(lib, "cuCtxPopCurrent_v2");
    int (*info)(size_t *, size_t *) = (void *)symbol(lib, "cuMemGetInfo_v2");
    int dev, major, minor;
    void *ctx;
    size_t total;
    bool ok = false;
    if (init && device && cc && retain && release && push && pop && info &&
        !init(0) && !device(&dev, 0) && !cc(&major, &minor, dev) && !retain(&ctx, dev)) {
        if (!push(ctx)) {
            ok = !info(available, &total);
            *capability = major * 10 + minor;
            pop(&ctx);
        }
        release(dev);
    }
    unload(lib);
    return ok;
}

void gpu_measure(double *compute, double *bandwidth) {
    module lib = gpu_load_module();
    if (!lib) return;
    void (*probe)(double *, double *) = (void *)symbol(lib, "asterism_cuda_probe");
    if (probe) probe(compute, bandwidth);
    unload(lib);
}
