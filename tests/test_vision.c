// The vision encoder on one picture, through the engine's own path (engine_image, then the image tokens' embeddings),
// for tests/ref_vision.py to compare with the official code:
//
//   tests/test_vision VISION.gguf PICTURE OUTDIR [THREADS]
//
// writes OUTDIR/grid.txt (rows cols), OUTDIR/rgb.u8 (the picture as resized) and OUTDIR/emb.f32 ([rows*cols][2560]).
#include "../src/forward/internal.h"

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: %s VISION.gguf PICTURE OUTDIR [THREADS]\n", argv[0]); return 1; }
    asterism_engine *e = calloc(1, sizeof(*e));
    e->tp = tp_create(argc > 4 ? atoi(argv[4]) : 0, NULL);
    e->ctx = 4096;
    q_scratch_alloc(e);
    pthread_mutex_init(&e->img_mu, NULL);
    char err[512];
    if (!q_vision_open(e, argv[1], err, sizeof(err))) { fprintf(stderr, "%s\n", err); return 1; }
    size_t n;
    char *data = asterism_read_file(argv[2], &n);
    if (!data) { fprintf(stderr, "cannot read %s\n", argv[2]); return 1; }
    static int32_t ids[V_GRID_MAX * V_GRID_MAX];
    const int nt = engine_image(e, (const uint8_t *)data, n, ids, V_GRID_MAX * V_GRID_MAX, err, sizeof(err));
    if (nt < 0) { fprintf(stderr, "%s\n", err); return 1; }
    const q_image *im = NULL;
    for (int i = 0; i < Q_IMG_MAX; i++) if (e->img[i].first == ids[0]) im = &e->img[i];
    char path[4096];
    snprintf(path, sizeof(path), "%s/grid.txt", argv[3]);
    FILE *f = fopen(path, "w");
    fprintf(f, "%d %d\n", im->rows, im->cols);
    fclose(f);
    snprintf(path, sizeof(path), "%s/rgb.u8", argv[3]);
    f = fopen(path, "wb");
    fwrite(im->rgb, 1, (size_t)im->rows * 32 * im->cols * 32 * 3, f);
    fclose(f);
    e->hist = ids;
    float *emb = malloc(sizeof(float) * (size_t)nt * Q_H);
    const double t0 = asterism_now();
    for (int k = 0; k < nt; k++) q_image_embedding(e, k, emb + (size_t)k * Q_H);
    printf("%d tokens (%dx%d px) in %.2f s\n", nt, im->cols * 32, im->rows * 32, asterism_now() - t0);
    snprintf(path, sizeof(path), "%s/emb.f32", argv[3]);
    f = fopen(path, "wb");
    fwrite(emb, sizeof(float), (size_t)nt * Q_H, f);
    fclose(f);
    engine_images_done(e, ids, nt);
    q_vision_close(e);
    return 0;
}
