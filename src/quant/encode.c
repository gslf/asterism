// Learn lookup tables and encode a matrix offline.
#include "internal.h"

#include "fit.h"

// Weighted Lloyd-Max on (already rotated) rows, using a deterministic subsample of groups.
// Output: levels in integer units (-63..63), sorted ascending.
void asterism_learn_lut_rotated(const float *Wr, int rows, int cols, const float *imp, int bits, int iters, int sample_groups,
                           float *Lout) {
    const int nl = 1 << bits, ng = cols / ASTERISM_GROUP;
    const int64_t total = (int64_t)rows * ng;
    int64_t ns = sample_groups > 0 ? sample_groups : 8192;
    if (ns > total) ns = total;
    if (iters <= 0) iters = 5;
    float L[16];
    gaussian_levels(bits, L);
    float *dsc = asterism_malloc(sizeof(float) * (size_t)ns);
    uint8_t *ix = asterism_malloc((size_t)ns * ASTERISM_GROUP);
    const int64_t stride = total / ns;
    for (int it = 0; it < iters; it++) {
        lvlset ls;
        lvlset_init(&ls, L, nl);
        double num[16] = {0}, den[16] = {0};
        for (int64_t s = 0; s < ns; s++) {
            int64_t gi = s * stride;
            int r = (int)(gi / ng), g = (int)(gi % ng);
            const float *x = Wr + (size_t)r * cols + (size_t)g * ASTERISM_GROUP;
            const float *w = imp + g * ASTERISM_GROUP;
            fit_group(x, w, &ls, &dsc[s], ix + s * ASTERISM_GROUP);
            float d = dsc[s];
            if (d == 0) continue;
            for (int j = 0; j < ASTERISM_GROUP; j++) {
                int k = ix[s * ASTERISM_GROUP + j];
                num[k] += (double)w[j] * d * x[j];
                den[k] += (double)w[j] * d * d;
            }
        }
        for (int k = 0; k < nl; k++) if (den[k] > 0) L[k] = (float)(num[k] / den[k]);
        for (int a = 1; a < nl; a++) {
            float v = L[a];
            int b = a - 1;
            while (b >= 0 && L[b] > v) { L[b + 1] = L[b]; b--; }
            L[b + 1] = v;
        }
    }
    float lmax = 0;
    for (int k = 0; k < nl; k++) lmax = fmaxf(lmax, fabsf(L[k]));
    for (int k = 0; k < nl; k++) {
        int v = (int)lrintf(L[k] / lmax * 63.0f);
        v = v < -63 ? -63 : v > 63 ? 63 : v;
        Lout[k] = (float)v;
    }
    // rounding may create duplicates; nudge them apart to keep levels distinct and sorted
    for (int k = 1; k < nl; k++) if (Lout[k] <= Lout[k - 1]) Lout[k] = Lout[k - 1] + 1;
    free(dsc);
    free(ix);
}

double asterism_quantize(const float *W, int rows, int cols, const asterism_quant_params *p, void *out) {
    const int type = p->type;
    if (type == ASTERISM_T_Q4N) return quantize_q4n(W, rows, cols, out);
    const int bits = asterism_qtype_bits(type);
    if (!bits || cols % ASTERISM_GROUP) asterism_die("asterism_quantize: unsupported type %d or cols %d", type, cols);
    const int ng = cols / ASTERISM_GROUP;
    int rot = p->rot_block == 0 ? asterism_auto_rot_block(cols) : p->rot_block < 0 ? 0 : p->rot_block;
    if (rot && cols % rot) asterism_die("rotation block %d does not divide %d", rot, cols);
    // int8 needs no incoherence processing for its own error, but rotating spreads activation outliers before
    // their per-group int8 quantization; Q8G is rotated only when the caller asks for a block explicitly
    if (type == ASTERISM_T_Q8G && p->rot_block <= 0) rot = 0;
    const uint32_t seed = p->rot_seed ? p->rot_seed : 0x5EEDu;

    memset(out, 0, asterism_qmat_bytes(type, rows, cols));
    asterism_qhdr *h = out;
    h->magic = QMAGIC;
    h->type = (uint16_t)type;
    h->rot_block = (uint16_t)rot;
    h->rows = (uint32_t)rows;
    h->cols = (uint32_t)cols;
    h->rot_seed = seed;
    h->bits = (uint8_t)bits;
    uint8_t *qout = (uint8_t *)out + sizeof(asterism_qhdr);
    uint16_t *dout = (uint16_t *)(qout + (size_t)rows * ng * asterism_qtype_group_bytes(type));

    // importance in the rotated basis: diagonal approximation = block mean
    float *imp = asterism_malloc(sizeof(float) * cols);
    for (int j = 0; j < cols; j++) imp[j] = p->imatrix ? fmaxf(p->imatrix[j], 1e-8f) : 1.0f;
    if (rot && p->imatrix) {
        for (int b = 0; b < cols; b += rot) {
            double s = 0;
            for (int j = 0; j < rot; j++) s += imp[b + j];
            for (int j = 0; j < rot; j++) imp[b + j] = (float)(s / rot);
        }
    }

    // rotated copy of the weights
    float *Wr = asterism_malloc(sizeof(float) * (size_t)rows * cols);
    const int nthr = p->threads > 0 ? p->threads : omp_get_max_threads();
    #pragma omp parallel for schedule(static) if(nthr != 1) num_threads(nthr)
    for (int r = 0; r < rows; r++) {
        memcpy(Wr + (size_t)r * cols, W + (size_t)r * cols, sizeof(float) * cols);
        if (rot) asterism_rotate(Wr + (size_t)r * cols, cols, rot, seed);
    }

    const int nl = 1 << bits;
    double total_err = 0, total_energy = 0;
    uint8_t *idx_all = asterism_malloc((size_t)rows * cols);
    float *d_all = asterism_malloc(sizeof(float) * (size_t)rows * ng);

    if (type == ASTERISM_T_Q8G) {
        #pragma omp parallel for schedule(static) reduction(+:total_err,total_energy) if(nthr != 1) num_threads(nthr)
        for (int r = 0; r < rows; r++) {
            for (int g = 0; g < ng; g++) {
                const float *x = Wr + (size_t)r * cols + (size_t)g * ASTERISM_GROUP;
                const float *w = imp + g * ASTERISM_GROUP;
                float amax = 0;
                for (int j = 0; j < ASTERISM_GROUP; j++) amax = fmaxf(amax, fabsf(x[j]));
                float d = amax / 127.0f;
                float inv = d > 0 ? 1.0f / d : 0;
                uint8_t *ix = idx_all + (size_t)r * cols + (size_t)g * ASTERISM_GROUP;
                for (int j = 0; j < ASTERISM_GROUP; j++) {
                    int q = (int)lrintf(x[j] * inv);
                    q = q < -127 ? -127 : q > 127 ? 127 : q;
                    ix[j] = (uint8_t)(q + 128);
                    total_energy += w[j] * x[j] * x[j];
                }
                float stored = asterism_f16_to_f32(asterism_f32_to_f16(d));
                double best = 0;
                for (int j = 0; j < ASTERISM_GROUP; j++) {
                    float decoded = stored * ((int)ix[j] - 128);
                    double diff = (double)x[j] - decoded;
                    best += w[j] * diff * diff;
                }
                total_err += best;
                d_all[(size_t)r * ng + g] = d;
            }
        }
    } else {
        // Levels: either fixed by the caller (shared per layer/projection) or learned here with
        // weighted Lloyd-Max on a subsample of groups, then frozen to their 7-bit biased form.
        float Lq[16];
        if (p->fixed_lut) {
            for (int k = 0; k < nl; k++) Lq[k] = p->fixed_lut[k];
        } else {
            asterism_learn_lut_rotated(Wr, rows, cols, imp, bits, p->lut_iters, p->lut_sample_groups, Lq);
        }
        for (int k = 0; k < nl; k++) h->lut[k] = (uint8_t)((int)Lq[k] + ASTERISM_LUT_BIAS);
        lvlset ls;
        lvlset_init(&ls, Lq, nl);
        total_err = 0;
        total_energy = 0;
        #pragma omp parallel for schedule(static) reduction(+:total_err,total_energy) if(nthr != 1) num_threads(nthr)
        for (int r = 0; r < rows; r++) {
            for (int g = 0; g < ng; g++) {
                const float *x = Wr + (size_t)r * cols + (size_t)g * ASTERISM_GROUP;
                const float *w = imp + g * ASTERISM_GROUP;
                uint8_t *ix = idx_all + (size_t)r * cols + (size_t)g * ASTERISM_GROUP;
                float d;
                total_err += fit_group(x, w, &ls, &d, ix);
                d_all[(size_t)r * ng + g] = d;
                for (int jj = 0; jj < ASTERISM_GROUP; jj++) total_energy += w[jj] * x[jj] * x[jj];
            }
        }
    }
    // pack
    const size_t gb = asterism_qtype_group_bytes(type);
    uint8_t *fout = type == ASTERISM_T_Q3P ? (uint8_t *)(dout + (size_t)rows * ng) : NULL;
    #pragma omp parallel for schedule(static) if(nthr != 1) num_threads(nthr)
    for (int r = 0; r < rows; r++)
        for (int g = 0; g < ng; g++) {
            const uint8_t *ix = idx_all + (size_t)r * cols + (size_t)g * ASTERISM_GROUP;
            pack_group(type, ix, qout + ((size_t)r * ng + g) * gb);
            if (fout) pack_fine(ix, fout + ((size_t)r * ng + g) * 8);
            dout[(size_t)r * ng + g] = asterism_f32_to_f16(d_all[(size_t)r * ng + g]);
        }
    if (type == ASTERISM_T_Q3P) {
        // coarse levels: occupancy-weighted mean of each pair of adjacent levels (the conditional mean of
        // a weight given only its coarse code), so a coarse-only read still decodes sensibly
        uint64_t cnt[8] = {0};
        for (size_t i = 0; i < (size_t)rows * cols; i++) cnt[idx_all[i] & 7]++;
        for (int c = 0; c < 4; c++) {
            double a = (double)h->lut[2 * c] - ASTERISM_LUT_BIAS, b = (double)h->lut[2 * c + 1] - ASTERISM_LUT_BIAS;
            double na_ = (double)cnt[2 * c], nb_ = (double)cnt[2 * c + 1];
            double v = na_ + nb_ > 0 ? (a * na_ + b * nb_) / (na_ + nb_) : 0.5 * (a + b);
            int iv = (int)lrint(v);
            h->lut[8 + c] = (uint8_t)((iv < -63 ? -63 : iv > 63 ? 63 : iv) + ASTERISM_LUT_BIAS);
        }
    }
    free(idx_all);
    free(d_all);
    free(Wr);
    free(imp);
    return total_energy > 0 ? total_err / total_energy : 0;
}
