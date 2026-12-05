/*
 * Unit tests of the C pixels and the parity corpus of
 * crates/pam-desktop-pixels/tests/parity.rs, regenerated here with the same
 * generator: the FNV-1a digest of every output must equal the digest the
 * Rust reference produced (tests/parity.digest).
 */
#include "pam_desktop_pixels.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(condition)                                                            \
    do {                                                                            \
        if (!(condition)) {                                                         \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
            failures++;                                                             \
        }                                                                           \
    } while (0)

/* ---- the corpus generator (tests/parity.rs `Rng`) ---------------------- */

typedef struct rng {
    uint64_t state;
} rng;

static uint64_t rng_next(rng *r) {
    r->state += 0x9E3779B97F4A7C15ull;
    uint64_t z = r->state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static int64_t rng_int(rng *r, int64_t low, int64_t high) {
    return low + (int64_t)(rng_next(r) % (uint64_t)(high - low + 1));
}

static float rng_hundredths(rng *r, int64_t low, int64_t high) {
    return (float)rng_int(r, low, high) / 100.0f;
}

static uint8_t rng_byte(rng *r) {
    return (uint8_t)(rng_next(r) & 0xff);
}

static void rng_color(rng *r, uint8_t out[4]) {
    for (int i = 0; i < 4; i++) {
        out[i] = rng_byte(r);
    }
}

static void rng_rect(rng *r, float out[4]) {
    float left = rng_hundredths(r, -1000, 6000);
    float top = rng_hundredths(r, -1000, 6000);
    float right = left + rng_hundredths(r, 0, 5000);
    float bottom = top + rng_hundredths(r, 0, 5000);
    if (rng_int(r, 0, 9) == 0) {
        right = left - 3.0f;
    }
    out[0] = left;
    out[1] = top;
    out[2] = right;
    out[3] = bottom;
}

static void rng_radii(rng *r, float out[4]) {
    for (int i = 0; i < 4; i++) {
        out[i] = rng_int(r, 0, 3) == 0 ? 0.0f : rng_hundredths(r, 0, 2000);
    }
}

typedef struct fnv {
    uint64_t hash;
} fnv;

static void fnv_bytes(fnv *f, const uint8_t *bytes, size_t length) {
    for (size_t i = 0; i < length; i++) {
        f->hash ^= bytes[i];
        f->hash *= 0x00000100000001b3ull;
    }
}

static void fnv_word(fnv *f, uint64_t value) {
    uint8_t bytes[8];
    for (int i = 0; i < 8; i++) {
        bytes[i] = (uint8_t)(value >> (8 * i));
    }
    fnv_bytes(f, bytes, 8);
}

#define SEED 0x50414d504958454cull
#define BLURRED_CASES 2000
#define COMPOSITE_CASES 2000

static uint64_t corpus_digest(void) {
    fnv digest = {0xcbf29ce484222325ull};
    for (uint32_t source = 0; source <= 511; source++) {
        for (uint32_t alpha = 0; alpha <= 256; alpha++) {
            for (uint32_t under = 0; under <= 255; under++) {
                uint8_t value = pam_desktop_pixels_over_channel(source, alpha, (uint8_t)under);
                fnv_bytes(&digest, &value, 1);
            }
        }
    }
    for (uint32_t step = 0; step <= 4096; step++) {
        float sigma = (float)step / 64.0f;
        size_t sizes[3];
        size_t count = pam_desktop_pixels_box_sizes(sigma, sizes);
        fnv_word(&digest, count);
        for (size_t i = 0; i < count; i++) {
            fnv_word(&digest, sizes[i]);
        }
        fnv_word(&digest, pam_desktop_pixels_blur_reach(sigma));
    }
    rng r = {SEED};
    for (int index = 0; index < BLURRED_CASES; index++) {
        size_t width = (size_t)rng_int(&r, 0, 40);
        size_t height = (size_t)rng_int(&r, 0, 40);
        float rect[4], radii[4];
        uint8_t color[4];
        rng_rect(&r, rect);
        rng_radii(&r, radii);
        rng_color(&r, color);
        float sigma = rng_hundredths(&r, 0, 1200);
        uint8_t *out = malloc(width * height * 4 + 1);
        CHECK(pam_desktop_pixels_blurred_box(width, height, rect, radii, color, sigma, out) == 0);
        fnv_bytes(&digest, out, width * height * 4);
        free(out);
    }
    r.state = SEED ^ 1;
    for (int index = 0; index < COMPOSITE_CASES; index++) {
        size_t width = (size_t)rng_int(&r, 1, 32);
        size_t height = (size_t)rng_int(&r, 1, 32);
        size_t stride = width * 4;
        stride += (size_t)rng_int(&r, 0, 2) * 4;
        stride += (size_t)rng_int(&r, 0, 3);
        size_t length = stride * (height - 1) + width * 4;
        if (rng_int(&r, 0, 19) == 0) {
            length -= 1;
        }
        uint8_t *pixels = malloc(length);
        for (size_t i = 0; i < length; i++) {
            pixels[i] = rng_byte(&r);
        }
        float sigma = rng_hundredths(&r, 0, 1000);
        uint8_t fill[4];
        bool has_fill = rng_int(&r, 0, 2) != 0;
        if (has_fill) {
            rng_color(&r, fill);
        }
        int64_t count = rng_int(&r, 0, 3);
        pam_desktop_pixels_painted_box boxes[3];
        memset(boxes, 0, sizeof boxes);
        for (int64_t b = 0; b < count; b++) {
            pam_desktop_pixels_painted_box *painted = &boxes[b];
            rng_rect(&r, painted->rect);
            rng_radii(&r, painted->radii);
            painted->has_shadow = rng_int(&r, 0, 2) != 0;
            if (painted->has_shadow) {
                painted->shadow.offset[0] = rng_hundredths(&r, -1000, 1000);
                painted->shadow.offset[1] = rng_hundredths(&r, -1000, 1000);
                painted->shadow.blur = rng_hundredths(&r, 0, 2000);
                painted->shadow.spread = rng_hundredths(&r, -500, 500);
                rng_color(&r, painted->shadow.color);
            }
            painted->has_fill = rng_int(&r, 0, 2) != 0;
            if (painted->has_fill) {
                rng_color(&r, painted->fill);
            }
            painted->has_clip = rng_int(&r, 0, 2) == 0;
            if (painted->has_clip) {
                rng_rect(&r, painted->clip);
            }
        }
        CHECK(pam_desktop_pixels_composite(pixels, length, width, height, stride, sigma,
                                           has_fill ? fill : NULL, boxes, (size_t)count) == 0);
        fnv_bytes(&digest, pixels, length);
        free(pixels);
    }
    return digest.hash;
}

/* ---- unit checks ------------------------------------------------------- */

static void test_over_channel(void) {
    /* rgba(2,6,24,.7) over v is (1,4,17) + floor(v * 77 / 256) (backdrop.rs). */
    CHECK(pam_desktop_pixels_over_channel(1, 179, 255) == 1 + (255 * 77) / 256);
    CHECK(pam_desktop_pixels_over_channel(300, 0, 255) == 255);
    CHECK(pam_desktop_pixels_over_channel(0, 256, 200) == 0);
}

static void test_box_sizes(void) {
    size_t sizes[3] = {0, 0, 0};
    CHECK(pam_desktop_pixels_box_sizes(0.5f, sizes) == 0);
    CHECK(pam_desktop_pixels_box_sizes(NAN, sizes) == 0);
    /* sigma 10: d = floor(10 * 3 * 2.5066 / 4 + .5) = 19, odd. */
    CHECK(pam_desktop_pixels_box_sizes(10.0f, sizes) == 3);
    CHECK(sizes[0] == 19 && sizes[1] == 19 && sizes[2] == 19);
    /* sigma 2: d = floor(4.26) = 4, even: 4, 4, 5. */
    CHECK(pam_desktop_pixels_box_sizes(2.0f, sizes) == 3);
    CHECK(sizes[0] == 4 && sizes[1] == 4 && sizes[2] == 5);
    CHECK(pam_desktop_pixels_blur_reach(2.0f) == 3 + 3 + 3);
    CHECK(pam_desktop_pixels_blur_reach(0.0f) == 0);
}

static void test_blurred_box_without_blur_is_the_shape(void) {
    float rect[4] = {1.0f, 1.0f, 3.0f, 3.0f};
    float radii[4] = {0, 0, 0, 0};
    uint8_t color[4] = {255, 0, 0, 255};
    uint8_t out[4 * 4 * 4];
    CHECK(pam_desktop_pixels_blurred_box(4, 4, rect, radii, color, 0.0f, out) == 0);
    CHECK(out[(1 * 4 + 1) * 4] == 255 && out[(1 * 4 + 1) * 4 + 3] == 255);
    CHECK(out[0] == 0 && out[3] == 0);
    /* Half a pixel covered: alpha 128. */
    float half[4] = {0.5f, 0.0f, 4.0f, 4.0f};
    CHECK(pam_desktop_pixels_blurred_box(4, 4, half, radii, color, 0.0f, out) == 0);
    CHECK(out[3] == 128);
}

static void test_composite_refuses_short_buffers(void) {
    uint8_t pixels[2 * 2 * 4 - 1];
    memset(pixels, 7, sizeof pixels);
    uint8_t fill[4] = {255, 255, 255, 255};
    CHECK(pam_desktop_pixels_composite(pixels, sizeof pixels, 2, 2, 8, 0.0f, fill, NULL, 0) == 0);
    CHECK(pixels[0] == 7);
    CHECK(pam_desktop_pixels_composite(pixels, sizeof pixels, 0, 2, 8, 0.0f, fill, NULL, 0) == 0);
}

static void test_opaque_fill_covers(void) {
    uint8_t pixels[3 * 2 * 4];
    memset(pixels, 40, sizeof pixels);
    uint8_t fill[4] = {10, 20, 30, 255};
    CHECK(pam_desktop_pixels_composite(pixels, sizeof pixels, 3, 2, 12, 0.0f, fill, NULL, 0) == 0);
    CHECK(pixels[0] == 10 && pixels[1] == 20 && pixels[2] == 30 && pixels[3] == 255);
}

static uint64_t recorded_digest(const char *path) {
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        fprintf(stderr, "cannot read %s\n", path);
        failures++;
        return 0;
    }
    unsigned long long value = 0;
    if (fscanf(file, "%16llx", &value) != 1) {
        failures++;
    }
    fclose(file);
    return (uint64_t)value;
}

int main(int argc, char **argv) {
    const char *digest_path = argc > 1 ? argv[1] : "tests/parity.digest";
    test_over_channel();
    test_box_sizes();
    test_blurred_box_without_blur_is_the_shape();
    test_composite_refuses_short_buffers();
    test_opaque_fill_covers();
    uint64_t digest = corpus_digest();
    uint64_t expected = recorded_digest(digest_path);
    if (digest != expected) {
        fprintf(stderr, "corpus digest %016llx, the Rust reference recorded %016llx\n",
                (unsigned long long)digest, (unsigned long long)expected);
        failures++;
    }
    if (failures > 0) {
        fprintf(stderr, "pixels_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("pixels_test: ok (corpus digest %016llx)\n", (unsigned long long)digest);
    return 0;
}
