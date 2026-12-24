// Prepare vision features for the language model.
#define _GNU_SOURCE
#include "vision/internal.h"

// ⁂ asterism vision: pictures into the embeddings of the model's image tokens.
//
// A picture (PNG or JPEG) is decoded, resized so both sides are multiples of 32 pixels within a pixel budget, cut into
// 16 x 16 patches (each seen as two equal frames: the encoder reads video too) and read by the model's vision encoder:
// a ViT of 27 blocks, 1152 wide, 16 heads, with 2D rotary positions and learned positions resampled to the grid.
// Its merger turns every 2 x 2 block of patches into one 2560-wide embedding, the input of one image token. The math
// follows the official code (transformers qwen4_exp); tests/ref_vision.py checks it.
//
// The weights live in a file of their own (asterism convert --vision), mapped and read only when a picture comes.

static uint64_t bytes_hash(const uint8_t *d, size_t n) {
    uint64_t h = q_splitmix64(n);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t x;
        memcpy(&x, d + i, 8);
        h = q_splitmix64(h ^ x);
    }
    uint64_t x = 0;
    memcpy(&x, d + i, n - i);
    return q_splitmix64(h ^ x) | 1;   // never 0 (a free slot)
}

static int32_t token_id(uint64_t hash, int rows, int cols, int k) {
    return Q_VOCAB + (int32_t)((uint32_t)(rows - 1) << 24 | (uint32_t)(cols - 1) << 18 | (uint32_t)(q_splitmix64(hash + (uint64_t)k) >> 46));
}

static int write_ids(const q_image *im, int32_t *ids, int cap, char *err, size_t errlen) {
    const int n = im->rows * im->cols;
    if (n > cap) { snprintf(err, errlen, "no room for the picture's %d tokens", n); return -1; }
    for (int k = 0; k < n; k++) ids[k] = token_id(im->hash, im->rows, im->cols, k);
    return n;
}

int engine_image(asterism_engine *e, const uint8_t *data, size_t n, int32_t *ids, int cap, char *err, size_t errlen) {
    if (!e->vision) { snprintf(err, errlen, "this model reads no pictures: its vision encoder is missing (asterism convert --vision)"); return -1; }
    const uint64_t hash = bytes_hash(data, n);
    pthread_mutex_lock(&e->img_mu);
    for (int i = 0; i < Q_IMG_MAX; i++)
        if (e->img[i].hash == hash) {
            q_image *im = &e->img[i];
            const int r = write_ids(im, ids, cap, err, errlen);
            if (r > 0) { im->pins++; im->used = asterism_now(); }
            pthread_mutex_unlock(&e->img_mu);
            return r;
        }
    pthread_mutex_unlock(&e->img_mu);

    int w = 0, h = 0;
    uint8_t *src = n >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8) ? vit_decode_png(data, n, &w, &h, err, errlen)
                 : n >= 3 && !memcmp(data, "\xff\xd8\xff", 3) ? vit_decode_jpeg(data, n, &w, &h, err, errlen)
                 : NULL;
    if (!src) {
        if (!(n >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8)) && !(n >= 3 && !memcmp(data, "\xff\xd8\xff", 3)))
            snprintf(err, errlen, "pictures must be PNG or JPEG");
        return -1;
    }
    q_image im = {.hash = hash};
    vit_grid_of(w, h, &im.rows, &im.cols);
    im.rgb = asterism_malloc((size_t)im.rows * 32 * im.cols * 32 * 3);
    vit_resize(src, w, h, im.rgb, im.cols * 32, im.rows * 32);
    free(src);
    im.first = token_id(hash, im.rows, im.cols, 0);
    im.pins = 1;
    im.used = asterism_now();

    pthread_mutex_lock(&e->img_mu);
    int slot = -1;
    for (int i = 0; i < Q_IMG_MAX; i++)   // the same first id twice would mix two pictures up: the new one wins
        if (e->img[i].hash && e->img[i].first == im.first) slot = i;
    for (int i = 0; i < Q_IMG_MAX && slot < 0; i++)
        if (!e->img[i].hash) slot = i;
    for (int i = 0; i < Q_IMG_MAX && slot < 0; i++)   // else the least recently used one no request holds
        if (!e->img[i].pins && (slot < 0 || e->img[i].used < e->img[slot].used)) slot = i;
    int r = -1;
    if (slot < 0 || e->img[slot].pins) snprintf(err, errlen, "too many pictures at once (at most %d)", Q_IMG_MAX);
    else {
        free(e->img[slot].rgb);
        free(e->img[slot].emb);
        e->img[slot] = im;
        im.rgb = NULL;
        r = write_ids(&e->img[slot], ids, cap, err, errlen);
        if (r < 0) e->img[slot].pins = 0;
    }
    pthread_mutex_unlock(&e->img_mu);
    free(im.rgb);
    return r;
}

void engine_images_done(asterism_engine *e, const int32_t *ids, int n) {
    pthread_mutex_lock(&e->img_mu);
    for (int p = 0; p < n; p++) {
        if (!q_is_image(ids[p]) || (p > 0 && q_is_image(ids[p - 1]))) continue;
        for (int i = 0; i < Q_IMG_MAX; i++)
            if (e->img[i].hash && e->img[i].first == ids[p] && e->img[i].pins > 0) { e->img[i].pins--; break; }
    }
    pthread_mutex_unlock(&e->img_mu);
}

// the embedding of the image token at hist[p]; the picture is encoded the first time one of its tokens is read
void q_image_embedding(asterism_engine *e, int p, float *out) {
    const int32_t *hist = e->hist;
    const int n = q_img_rows(hist[p]) * q_img_cols(hist[p]);
    int s = p;
    while (s > 0 && q_is_image(hist[s - 1])) s--;
    const int k = (p - s) % n;
    const int32_t first = hist[p - k];
    pthread_mutex_lock(&e->img_mu);
    q_image *im = NULL;
    for (int i = 0; i < Q_IMG_MAX; i++)
        if (e->img[i].hash && e->img[i].first == first) im = &e->img[i];
    if (im && !im->emb && im->rgb) {
        uint8_t *rgb = im->rgb;
        const int rows = im->rows, cols = im->cols;
        im->pins++;
        pthread_mutex_unlock(&e->img_mu);
        const double t0 = asterism_now();
        float *emb = vit_encode(e, rgb, rows, cols);
        const double dt = asterism_now() - t0;
        LOGI("picture %dx%d read in %.2f s (%d tokens)", cols * 32, rows * 32, dt, rows * cols);
        pthread_mutex_lock(&e->img_mu);
        im->emb = emb;
        free(im->rgb);
        im->rgb = NULL;
        im->pins--;
        e->img_encoded++;
        e->img_seconds += dt;
    }
    if (im && im->emb && k < im->rows * im->cols) memcpy(out, im->emb + (size_t)k * Q_H, sizeof(float) * Q_H);
    else {
        memset(out, 0, sizeof(float) * Q_H);
        LOGI("picture of token %d at %d is gone: read as zeros", first, p);
    }
    pthread_mutex_unlock(&e->img_mu);
}
