"""Simulate Linux DRM sensors and a partial NVML driver. No GPU or SDK required."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DRIVER = r"""
#include <stdint.h>
#include <stdio.h>
int nvmlInit_v2(void) { return 0; }
int nvmlDeviceGetCount_v2(unsigned *n) { *n = 3; return 0; }
int nvmlDeviceGetHandleByIndex_v2(unsigned i, void **p) { *p = (void *)(uintptr_t)(i+1); return i == 2; }
int nvmlDeviceGetName(void *p, char *s, unsigned n) { snprintf(s, n, "GPU %zu", (size_t)p); return 0; }
int nvmlDeviceGetUtilizationRates(void *p, unsigned *u) { u[0] = (uintptr_t)p == 1 ? 64 : 0; u[1] = 87; return 0; }
int nvmlDeviceGetMemoryInfo(void *p, unsigned long long *m) {
    m[0] = 8ULL << 30; m[1] = 6ULL << 30; m[2] = 2ULL << 30;
    return (uintptr_t)p != 1;
}
int nvmlDeviceGetTemperature(void *p, unsigned sensor, unsigned *v) { *v = 62; return (uintptr_t)p != 1; }
int nvmlDeviceGetPowerUsage(void *p, unsigned *v) { *v = 123400; return (uintptr_t)p != 1; }
int nvmlDeviceGetTotalEnergyConsumption(void *p, unsigned long long *v) { *v = 5400000; return (uintptr_t)p != 1; }
"""
PROBE = r"""
#include "gpu_metrics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(void) {
    char *j = monitor_add_gpus(strdup("{\"state\":\"idle\"}"), false);
    puts(j);
    free(j);
    char *p = monitor_add_gpus(strdup("existing 1"), true);
    puts(p);
    free(p);
}
"""


def test_sensors():
    if not sys.platform.startswith("linux"):
        return
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        lib = tmp / "libnvidia-ml.so.1"
        probe = tmp / "probe"
        env = dict(os.environ, LD_LIBRARY_PATH=td + ":" + os.environ.get("LD_LIBRARY_PATH", ""))
        subprocess.run(["cc", "-Isrc", '-DDRM_ROOT="' + td + '"', "-o", probe, "src/gpu_metrics.c",
                        "src/json.c", "-x", "c", "-", "-ldl", "-lm", "-pthread"],
                       cwd=ROOT, input=PROBE, text=True, check=True)

        def sample():
            lines = subprocess.check_output([probe], text=True, env=env).splitlines()
            return json.loads(lines[0]), lines[1:]

        def driver(source):
            subprocess.run(["cc", "-shared", "-fPIC", "-o", lib, "-x", "c", "-"],
                           input=source, text=True, check=True)

        driver("int nvmlInit_v2(void) { return 1; }")
        assert sample() == ({"state": "idle"}, ["existing 1"])
        driver(DRIVER)
        card = tmp / "card2/device"
        hw = card / "hwmon/hwmon0"
        hw.mkdir(parents=True)
        for key, value in {"vendor": "0x1002", "gpu_busy_percent": 31, "mem_info_vram_used": 1024,
                           "mem_info_vram_total": 4096}.items():
            (card / key).write_text(str(value))
        (hw / "temp1_input").write_text("52500")
        (hw / "power1_input").write_text("98700000")
        (hw / "power1_cap").write_text("160000000")
        snapshot, metrics = sample()
        assert snapshot["state"] == "idle"
        first, second, amd = snapshot["host_gpus"]
        assert first == dict(name="GPU 1", id="nvidia-0", utilization_fraction=.64,
                             vram_used_bytes=2 << 30, vram_total_bytes=8 << 30,
                             temperature_celsius=62, power_watts=123.4, energy_joules=5400)
        assert second == dict(name="GPU 2", id="nvidia-1", utilization_fraction=0)
        assert amd == dict(name="AMD", id="card-2", utilization_fraction=.31, vram_used_bytes=1024,
                           vram_total_bytes=4096, temperature_celsius=52.5, power_watts=98.7, power_limit_watts=160)
        assert metrics[0] == "existing 1"
        assert 'asterism_gpu_power_watts{device="nvidia-0"} 123.4' in metrics
        assert 'asterism_gpu_utilization_fraction{device="nvidia-1"} 0' in metrics
        assert 'asterism_gpu_temperature_celsius{device="card-2"} 52.5' in metrics
        (card / "gpu_busy_percent").write_text("101")
        (card / "mem_info_vram_total").write_text("0")
        (hw / "temp1_input").write_text("unavailable")
        (hw / "power1_average").write_text("0")
        assert sample()[0]["host_gpus"][-1] == dict(name="AMD", id="card-2", power_watts=0, power_limit_watts=160)


if __name__ == "__main__":
    test_sensors()
    print("GPU monitor tests passed")
