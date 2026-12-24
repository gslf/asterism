// Look up per-column importance weights by tensor name.
#define _GNU_SOURCE
#include "internal.h"

typedef struct { char *name; uint32_t cols; float *v; } imx_item;
static imx_item *g_imx;
static size_t g_nimx;

static int imx_cmp(const void *a, const void *b) { return strcmp(((const imx_item *)a)->name, ((const imx_item *)b)->name); }

void cvt_imx_load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) asterism_die("convert: cannot open imatrix %s", path);
    char magic[8];
    uint32_t count;
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "ASTIMX01", 8) || fread(&count, 4, 1, f) != 1) asterism_die("convert: %s is not an imatrix", path);
    g_imx = asterism_calloc(count, sizeof(imx_item));
    for (uint32_t i = 0; i < count; i++) {
        uint16_t len;
        uint64_t n;
        if (fread(&len, 2, 1, f) != 1) asterism_die("convert: truncated imatrix");
        g_imx[i].name = asterism_malloc(len + 1u);
        if (fread(g_imx[i].name, 1, len, f) != len || fread(&g_imx[i].cols, 4, 1, f) != 1 || fread(&n, 8, 1, f) != 1)
            asterism_die("convert: truncated imatrix");
        g_imx[i].name[len] = 0;
        g_imx[i].v = asterism_malloc(sizeof(float) * g_imx[i].cols);
        if (fread(g_imx[i].v, 4, g_imx[i].cols, f) != g_imx[i].cols) asterism_die("convert: truncated imatrix");
    }
    fclose(f);
    g_nimx = count;
    qsort(g_imx, g_nimx, sizeof(imx_item), imx_cmp);
    fprintf(stderr, "asterism convert: imatrix with %u entries\n", count);
}

// importance of the columns of tensor `name` (GGUF name), or NULL
const float *cvt_imx_get(const char *name, int cols) {
    if (!g_nimx || !name) return NULL;
    imx_item key = {(char *)name, 0, NULL};
    const imx_item *it = bsearch(&key, g_imx, g_nimx, sizeof(imx_item), imx_cmp);
    return it && it->cols == (uint32_t)cols ? it->v : NULL;
}
