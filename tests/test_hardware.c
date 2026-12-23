#include <assert.h>
#include <stdio.h>
#include "../src/hardware.h"

#define GIB (1LL << 30)

int main(void) {
    const jval *small = catalog_find("vllm", NULL), *big = small->next;
    const jval *gguf = catalog_find("ollama", NULL), *internal = catalog_find(INTERNAL_ENGINE, NULL);
    hardware h = {.ram = 64 * GIB, .disk = 160 * GIB, .runtime_disk = 32 * GIB};
    footprint f;
    hardware_options(0, 0);
    assert(!hardware_fit(h, "vllm", small, &f));
    h.vllm_cpu = true;
    assert(hardware_fit(h, "vllm", small, &f) && !f.vram && f.ram == 12 * GIB);
    assert(hardware_fit(h, "vllm", big, &f) && !f.vram && f.ram == 26 * GIB);
    h.ram = 13 * GIB;
    assert(!hardware_fit(h, "vllm", big, &f));
    h.ram = 64 * GIB;
    assert(hardware_fit(h, "ollama", gguf, &f));
    assert(f.disk == 2 * f.bytes && f.ram == 4 * GIB && !f.vram);
    h.ram = 3 * GIB;
    assert(!hardware_fit(h, "ollama", gguf, &f));
    h.ram = 64 * GIB;
    h.runtime_disk = GIB;
    assert(!hardware_fit(h, "ollama", gguf, &f));
    h.has_ollama = true;
    assert(hardware_fit(h, "ollama", gguf, &f));
    h.disk = -1;
    assert(!hardware_fit(h, "ollama", gguf, &f));
    h.disk = 160 * GIB;
    h.runtime_disk = 32 * GIB;
    h.cuda = h.vllm = h.internal_cuda = true;
    h.vram = 10 * GIB;
    assert(hardware_fit(h, "vllm", small, &f) && f.vram == 8 * GIB);
    assert(hardware_fit(h, "vllm", big, &f) && !f.vram);
    h.vram = 24 * GIB;
    assert(hardware_fit(h, "vllm", big, &f) && f.vram == 22 * GIB);
    h.shared = true;
    h.ram = 24 * GIB;
    assert(!hardware_fit(h, "vllm", big, &f));
    assert(hardware_fit(h, INTERNAL_ENGINE, internal, &f));
    assert(f.vram > 0 && f.ram + f.vram < h.ram);
    hardware_options(40 * GIB, 0);
    assert(!hardware_fit(h, INTERNAL_ENGINE, internal, &f));
    puts("Hardware selection and shared memory budgets passed");
}
