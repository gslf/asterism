// Exercise the encoder's input path without loading any weights.
#include <assert.h>
#include <png.h>
#include <stdlib.h>
#include <string.h>

#include "../src/engine_internal.h"

int main(void) {
    // At 256x256 there is no resize. The reference processor composites
    // straight RGBA over white in 8-bit space before resizing.
    static const uint8_t rgba[] = {7, 9, 11, 0, 0, 64, 255, 128, 12, 34, 56, 255};
    static const uint8_t rgb[] = {255, 255, 255, 127, 159, 255, 12, 34, 56};
    static uint8_t pixels[256 * 256 * 4], buf[sizeof(pixels) + 4096];
    for (size_t i = 0; i < sizeof(pixels); i++) pixels[i] = rgba[i % sizeof(rgba)];
    png_image png = {.version = PNG_IMAGE_VERSION, .width = 256, .height = 256, .format = PNG_FORMAT_RGBA};
    png_alloc_size_t size = sizeof(buf);
    assert(png_image_write_to_memory(&png, buf, &size, 0, pixels, 0, NULL));

    asterism_engine *e = calloc(1, sizeof(*e));
    assert(e && !pthread_mutex_init(&e->img_mu, NULL));
    q_vision vision = {0};
    e->vision = &vision;
    char err[256];
    int32_t ids[64];
    assert(engine_image(e, buf, size / 2, ids, 64, err, sizeof(err)) < 0);
    assert(engine_image(e, buf, size, ids, 64, err, sizeof(err)) == 64);
    assert(e->img[0].first == ids[0]);
    for (size_t i = 0; i < 256 * 256 * 3; i++)
        assert(e->img[0].rgb[i] == rgb[i % sizeof(rgb)]);
    engine_images_done(e, ids, 64);
    e->vision = NULL;
    q_vision_close(e);
    pthread_mutex_destroy(&e->img_mu);
    free(e);
    return 0;
}
