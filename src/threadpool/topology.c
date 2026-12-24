// Group physical cores by performance and avoid SMT siblings by default.
#define _GNU_SOURCE
#include "../threadpool.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef _WIN32
#include <windows.h>
void tp_detect_topology(tp_topology *t) {
    memset(t, 0, sizeof(*t));
    DWORD bytes = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &bytes);
    char *buf = malloc(bytes);
    unsigned fastest = 0;
    if (buf && GetLogicalProcessorInformationEx(RelationProcessorCore, (void *)buf, &bytes)) {
        for (DWORD off = 0; off < bytes;) {
            SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *info = (void *)(buf + off);
            PROCESSOR_RELATIONSHIP *core = &info->Processor;
            if (core->EfficiencyClass > fastest) fastest = core->EfficiencyClass;
            int first = 1;
            for (int j = 0; j < core->GroupCount; j++) {
                GROUP_AFFINITY mask = core->GroupMask[j];
                for (int bit = 0; bit < 64 && t->n_cpu < TP_MAX; bit++) {
                    if (!(mask.Mask & ((KAFFINITY)1 << bit))) continue;
                    int i = t->n_cpu++;
                    t->cpu_id[i] = 64 * mask.Group + bit;
                    t->cpu_class[i] = core->EfficiencyClass;
                    t->first_sibling[i] = first;
                    first = 0;
                }
            }
            off += info->Size;
        }
    }
    free(buf);
    if (!t->n_cpu) {
        t->n_cpu = 1;
        t->first_sibling[0] = 1;
    }
    for (int i = 0; i < t->n_cpu; i++) {
        t->cpu_class[i] = (unsigned)t->cpu_class[i] < fastest;
        if (t->cpu_class[i]) t->n_e++;
        else { t->n_p++; t->n_p_cores += t->first_sibling[i]; }
    }
}
#else
static int read_int_file(const char *path, int def) {
    FILE *f = fopen(path, "r");
    if (!f) return def;
    int v = def;
    if (fscanf(f, "%d", &v) != 1) v = def;
    fclose(f);
    return v;
}

void tp_detect_topology(tp_topology *t) {
    memset(t, 0, sizeof(*t));
    int ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu > TP_MAX) ncpu = TP_MAX;
    int maxf = 0, minf = 1 << 30;
    for (int i = 0; i < ncpu; i++) {
        char p[128];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
        t->cpu_id[i] = i;
        t->max_khz[i] = read_int_file(p, 0);
        if (t->max_khz[i] > maxf) maxf = t->max_khz[i];
        if (t->max_khz[i] && t->max_khz[i] < minf) minf = t->max_khz[i];
    }
    t->n_cpu = ncpu;
    for (int i = 0; i < ncpu; i++) {
        char p[160];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", i);
        int first = read_int_file(p, i);  // "0-1" or "0,1" -> fscanf reads the first number
        t->first_sibling[i] = first == i;
    }
    // Classify by max frequency tiers: top tier = P, lowest tier (if clearly lower) = LP-E.
    for (int i = 0; i < ncpu; i++) {
        int f = t->max_khz[i];
        if (f == 0 || f >= maxf * 0.95) t->cpu_class[i] = 0;
        else if (f <= minf * 1.05 && minf < maxf * 0.6) t->cpu_class[i] = 2;
        else t->cpu_class[i] = 1;
        if (t->cpu_class[i] == 0) { t->n_p++; if (t->first_sibling[i]) t->n_p_cores++; }
        else if (t->cpu_class[i] == 1) t->n_e++;
        else t->n_lp++;
    }
}

#endif

int tp_default_cpus(const tp_topology *t, int *cpus, int max) {
    int k = 0;
    for (int cls = 0; cls < 2; cls++)
        for (int i = 0; i < t->n_cpu && k < max; i++)
            if (t->cpu_class[i] == cls && t->first_sibling[i]) cpus[k++] = t->cpu_id[i];
    if (k == 0)
        for (int i = 0; i < t->n_cpu && k < max; i++) cpus[k++] = t->cpu_id[i];
    return k;
}
