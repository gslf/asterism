// Collect column statistics for offline quantization.
#define _GNU_SOURCE
#include "internal.h"

int q_imx_register(asterism_engine *e, const char *name, int cols) {
    if (e->n_imx == e->cap_imx) {
        e->cap_imx = e->cap_imx ? 2 * e->cap_imx : 512;
        e->imx = realloc(e->imx, sizeof(imx_entry) * (size_t)e->cap_imx);
    }
    imx_entry *x = &e->imx[e->n_imx];
    snprintf(x->name, sizeof(x->name), "%s", name);
    x->cols = cols;
    x->n = 0;
    x->acc = asterism_calloc((size_t)cols, sizeof(double));
    return ++e->n_imx;
}

void fwd_imx_add(double *acc, const float *X, int ldx, int n, int cols) {
    for (int t = 0; t < n; t++) {
        const float *x = X + (size_t)t * ldx;
        for (int c = 0; c < cols; c++) acc[c] += (double)x[c] * x[c];
    }
}

// file: "ASTIMX01", u32 count, then per entry: u16 name length, name, u32 cols, u64 samples, f32[cols] mean x^2
void q_imx_write(asterism_engine *e) {
    FILE *f = fopen(e->imx_path, "wb");
    if (!f) { LOGI("imatrix: cannot write %s", e->imx_path); return; }
    const int nl = e->n_layer + (e->mtp.present ? 1 : 0);
    uint32_t count = 0;
    for (int i = 0; i < e->n_imx; i++) count += e->imx[i].n > 0;
    for (int k = 0; k < nl * Q_N_EXPERT; k++) count += 2 * (e->imx_exp_n[k] > 0);
    fwrite("ASTIMX01", 1, 8, f);
    fwrite(&count, 4, 1, f);
    float *buf = asterism_malloc(sizeof(float) * Q_HCW);
    for (int i = 0; i < e->n_imx; i++) {
        const imx_entry *x = &e->imx[i];
        if (!x->n) continue;
        const uint16_t len = (uint16_t)strlen(x->name);
        const uint32_t cols = (uint32_t)x->cols;
        for (int c = 0; c < x->cols; c++) buf[c] = (float)(x->acc[c] / (double)x->n);
        fwrite(&len, 2, 1, f); fwrite(x->name, 1, len, f); fwrite(&cols, 4, 1, f); fwrite(&x->n, 8, 1, f);
        fwrite(buf, 4, cols, f);
    }
    for (int k = 0; k < nl * Q_N_EXPERT; k++) {
        if (!e->imx_exp_n[k]) continue;
        const int l = k / Q_N_EXPERT, xid = k % Q_N_EXPERT;
        const double *acc = e->imx_exp + (size_t)k * (Q_H + Q_FF);
        for (int part = 0; part < 2; part++) {
            char name[48];
            if (l < e->n_layer) snprintf(name, sizeof(name), "blk.%d.experts.%d.%s", l, xid, part ? "down" : "gate_up");
            else snprintf(name, sizeof(name), "mtp.experts.%d.%s", xid, part ? "down" : "gate_up");
            const uint16_t len = (uint16_t)strlen(name);
            const uint32_t cols = part ? Q_FF : Q_H;
            for (uint32_t c = 0; c < cols; c++) buf[c] = (float)(acc[(part ? Q_H : 0) + c] / (double)e->imx_exp_n[k]);
            fwrite(&len, 2, 1, f); fwrite(name, 1, len, f); fwrite(&cols, 4, 1, f); fwrite(&e->imx_exp_n[k], 8, 1, f);
            fwrite(buf, 4, cols, f);
        }
    }
    free(buf);
    fclose(f);
    LOGI("imatrix: %u entries written to %s", count, e->imx_path);
}
