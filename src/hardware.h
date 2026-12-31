#ifndef ASTERISM_HARDWARE_H
#define ASTERISM_HARDWARE_H
#include "catalog.h"

typedef struct {
    int64_t ram, vram, disk, runtime_disk;
    bool shared, same_disk, has_vllm, has_vllm_cpu, has_ollama, internal_cuda;
    bool cuda, vllm, vllm_cpu;
} hardware;

typedef struct {
    int64_t bytes, disk, ram, vram, missing, install, cache;
} footprint;

typedef struct {
    double cpu, ram, disk, gpu, vram;
} speeds;

hardware hardware_get(void);
void hardware_options(uint64_t cache, double reserve);
bool hardware_fit_path(hardware h, const char *engine, const jval *entry, footprint *f, const char *custom);
bool hardware_fit(hardware h, const char *engine, const jval *entry, footprint *f);
void hardware_catalog(jw *w, const char *filter, hardware h, speeds s);
speeds hardware_measure(void);
void hardware_report(jw *w, speeds s);
#endif
