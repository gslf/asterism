// Device-wide measurements. Sample only on diagnostic requests, outside engine locks.
#include "gpu_metrics.h"
#include "json.h"
#include "util.h"
#include <math.h>
#include <pthread.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define GPU_MAX 16
enum field { BUSY, USED, TOTAL, TEMP_C, WATTS, LIMIT_W, ENERGY_J, AWAKE, CLOCK_MHZ, FIELDS };
static const char *keys[FIELDS] = {
    "utilization_fraction", "vram_used_bytes", "vram_total_bytes", "temperature_celsius",
    "power_watts", "power_limit_watts", "energy_joules", "awake_fraction", "clock_mhz"
};
typedef struct {
    char id[32], name[128];
    double value[FIELDS];
} gpu;

static gpu device(const char *driver, unsigned index, const char *name) {
    gpu g = {0};
    snprintf(g.id, sizeof(g.id), "%s-%u", driver, index);
    snprintf(g.name, sizeof(g.name), "%s", name);
    for (int i = 0; i < FIELDS; i++) g.value[i] = NAN;
    return g;
}

static void add(gpu *list, int *n, const gpu *g) {
    for (int i = 0; i < FIELDS; i++) {
        if (i != LIMIT_W && isfinite(g->value[i])) {
            list[(*n)++] = *g;
            return;
        }
    }
}

// Load the stable NVML C ABI from the installed driver without requiring the CUDA SDK.
// Each optional query can fail independently, including on an otherwise working GPU.
typedef struct { unsigned gpu, memory; } utilization;
typedef struct { unsigned long long total, free, used; } memory_info;
static struct {
    int (*init)(void);
    int (*count)(unsigned *);
    int (*handle)(unsigned, void **);
    int (*name)(void *, char *, unsigned);
    int (*load)(void *, utilization *);
    int (*memory)(void *, memory_info *);
    int (*temp)(void *, unsigned, unsigned *);
    int (*power)(void *, unsigned *);
    int (*limit)(void *, unsigned *);
    int (*energy)(void *, unsigned long long *);
} nv;

static bool load_nvml(void) {
#ifdef _WIN32
    HMODULE lib = LoadLibraryExW(L"nvml.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
#define SYMBOL(name) GetProcAddress(lib, name)
#else
    void *lib = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
#define SYMBOL(name) dlsym(lib, name)
#endif
    if (!lib) return false;
#define RESOLVE(field, name) nv.field = (__typeof__(nv.field))SYMBOL("nvml" #name)
    RESOLVE(init, Init_v2);
    RESOLVE(count, DeviceGetCount_v2);
    RESOLVE(handle, DeviceGetHandleByIndex_v2);
    RESOLVE(name, DeviceGetName);
    RESOLVE(load, DeviceGetUtilizationRates);
    RESOLVE(memory, DeviceGetMemoryInfo);
    RESOLVE(temp, DeviceGetTemperature);
    RESOLVE(power, DeviceGetPowerUsage);
    RESOLVE(limit, DeviceGetEnforcedPowerLimit);
    RESOLVE(energy, DeviceGetTotalEnergyConsumption);
#undef RESOLVE
#undef SYMBOL
    return nv.init && nv.count && nv.handle && !nv.init();
}

static int nvidia(gpu *list) {
    static bool tried, ready;
    if (!tried) {
        ready = load_nvml();
        tried = true;
    }
    unsigned count = 0;
    if (!ready || nv.count(&count)) return 0;
    int n = 0;
    for (unsigned i = 0; i < count && n < GPU_MAX; i++) {
        void *dev;
        if (nv.handle(i, &dev)) continue;
        gpu g = device("nvidia", i, "NVIDIA");
        char name[128] = {0};
        if (nv.name && !nv.name(dev, name, sizeof(name)) && *name)
            snprintf(g.name, sizeof(g.name), "%.127s", name);
        utilization u;
        memory_info mem;
        unsigned v;
        unsigned long long energy;
        if (nv.load && !nv.load(dev, &u) && u.gpu <= 100) g.value[BUSY] = u.gpu / 100.;
        if (nv.memory && !nv.memory(dev, &mem) && mem.total && mem.total != UINT64_MAX && mem.used <= mem.total) {
            g.value[USED] = mem.used;
            g.value[TOTAL] = mem.total;
        }
        if (nv.temp && !nv.temp(dev, 0, &v) && v < 200) g.value[TEMP_C] = v;
        if (nv.power && !nv.power(dev, &v) && v != UINT32_MAX) g.value[WATTS] = v / 1000.;
        if (nv.limit && !nv.limit(dev, &v) && v && v != UINT32_MAX) g.value[LIMIT_W] = v / 1000.;
        if (nv.energy && !nv.energy(dev, &energy) && energy != UINT64_MAX) g.value[ENERGY_J] = energy / 1000.;
        add(list, &n, &g);
    }
    return n;
}

#ifdef __linux__
#include <glob.h>
#ifndef DRM_ROOT
#define DRM_ROOT "/sys/class/drm"
#endif

static double sensor(const char *root, const char *file) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", root, file);
    FILE *f = fopen(path, "re");
    if (!f) return NAN;
    long long value;
    int ok = fscanf(f, "%lli", &value);
    fclose(f);
    return ok == 1 && value >= 0 ? (double)value : NAN;
}

// RC6 is a power state. Its complement measures time awake, not engine utilization.
static void intel_gt(gpu *g, const char *card, unsigned index, double now) {
    static struct { double time, rc6; } prev[GPU_MAX];
    double clock = sensor(card, "gt/gt0/rps_act_freq_mhz");
    g->value[CLOCK_MHZ] = isfinite(clock) ? clock : sensor(card, "gt_act_freq_mhz");
    if (index >= GPU_MAX || !(sensor(card, "gt/gt0/rc6_enable") > 0)) return;
    double rc6 = sensor(card, "gt/gt0/rc6_residency_ms");
    double ms = (now - prev[index].time) * 1000., asleep = rc6 - prev[index].rc6;
    if (prev[index].time && ms > 0 && ms < 4000 && asleep >= 0 && asleep <= ms * 1.02)
        g->value[AWAKE] = fmax(0, 1 - asleep / ms);
    prev[index].time = now;
    prev[index].rc6 = rc6;
}

static void hwmon(gpu *g, const char *card) {
    char pattern[512];
    snprintf(pattern, sizeof(pattern), "%s/device/hwmon/hwmon*", card);
    glob_t paths = {0};
    if (!glob(pattern, 0, NULL, &paths)) {
        const char *root = paths.gl_pathv[0];
        double temp = sensor(root, "temp1_input");
        if (temp < 200000) g->value[TEMP_C] = temp / 1000.;
        double power = sensor(root, "power1_average");
        if (!isfinite(power)) power = sensor(root, "power1_input");
        g->value[WATTS] = power / 1e6;
        double limit = sensor(root, "power1_cap");
        if (limit > 0) g->value[LIMIT_W] = limit / 1e6;
        g->value[ENERGY_J] = sensor(root, "energy1_input") / 1e6;
    }
    globfree(&paths);
}

static int drm(gpu *list, int n, double now) {
    bool have_nvml = n > 0;
    glob_t paths = {0};
    glob(DRM_ROOT "/card[0-9]*", 0, NULL, &paths);
    for (size_t i = 0; i < paths.gl_pathc && n < GPU_MAX; i++) {
        const char *card = paths.gl_pathv[i];
        unsigned index;
        char extra;
        if (sscanf(strrchr(card, '/') + 1, "card%u%c", &index, &extra) != 1) continue;
        double vendor = sensor(card, "device/vendor");
        if (vendor == 0x10de && have_nvml) continue;
        gpu g = device("card", index, vendor == 0x1002 ? "AMD" : vendor == 0x8086 ? "Intel" :
                                     vendor == 0x10de ? "NVIDIA" : "DRM");
        double busy = sensor(card, "device/gpu_busy_percent");
        if (busy <= 100) g.value[BUSY] = busy / 100.;
        double used = sensor(card, "device/mem_info_vram_used"), total = sensor(card, "device/mem_info_vram_total");
        if (total > 0 && used <= total) {
            g.value[USED] = used;
            g.value[TOTAL] = total;
        }
        hwmon(&g, card);
        if (vendor == 0x8086) intel_gt(&g, card, index, now);
        add(list, &n, &g);
    }
    globfree(&paths);
    return n;
}
#endif

// Concurrent dashboard polls and Prometheus scrapes share the same short-lived sample.
static int collect(gpu *list) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static gpu cache[GPU_MAX];
    static double last;
    static int n;
    pthread_mutex_lock(&lock);
    double now = asterism_now();
    if (!last || now - last >= .75) {
        n = nvidia(cache);
#ifdef __linux__
        n = drm(cache, n, now);
#endif
        last = now;
    }
    int count = n;
    memcpy(list, cache, count * sizeof(*list));
    pthread_mutex_unlock(&lock);
    return count;
}

char *monitor_add_gpus(char *response, bool prometheus) {
    if (!response) return NULL;
    gpu list[GPU_MAX];
    int n = collect(list);
    if (!n) return response;
    size_t len = strlen(response);
    jw w = {.buf = response, .len = len, .cap = len + 1};
    if (!prometheus) {
        // Reopen the compact JSON object produced by the engine's writer.
        if (len < 2 || response[0] != '{' || response[len - 1] != '}') return response;
        w.len--;
        w.depth = 1;
        w.need_comma[1] = len > 2;
        jw_key(&w, "host_gpus");
        jw_arr(&w);
    } else if (len && response[len - 1] != '\n') jw_raw(&w, "\n");
    for (int i = 0; i < n; i++) {
        gpu *g = &list[i];
        if (!prometheus) {
            jw_obj(&w);
            jw_kstr(&w, "id", g->id);
            jw_kstr(&w, "name", g->name);
        }
        for (int k = 0; k < FIELDS; k++) {
            double v = g->value[k];
            if (!isfinite(v)) continue;
            if (prometheus) {
                char line[160];
                snprintf(line, sizeof(line), "asterism_gpu_%s{device=\"%.31s\"} %.15g\n", keys[k], g->id, v);
                jw_raw(&w, line);
            } else jw_knum(&w, keys[k], v);
        }
        if (!prometheus) jw_obj_end(&w);
    }
    if (!prometheus) {
        jw_arr_end(&w);
        jw_obj_end(&w);
    }
    return w.buf;
}
