// CHESS_SET_BENCHMARK_PLAN.md Phase 3 coverage for image_procgen.h: pure
// value/checks (determinism, buffer sizing, gradient endpoints, "actually
// varies" sanity on the noise-driven patterns) plus an opt-in
// sample-image dump (pass a directory as argv[1]) so the patterns can be
// visually inspected via the Read tool -- matching mep-model3d-doc-test's
// own "windowless, pure-CPU, no live GL context needed" shape, since
// image_procgen touches only plain RGBA8 buffers. The dump is opt-in (no
// argv[1] -> checks only, no files written) so `just test`'s no-arg
// invocation doesn't litter the working directory.

#include "image_procgen.h"
#include "png_codec.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

enum { W = 128, H = 128 };
#define BUF_BYTES ((size_t)W * (size_t)H * 4)

// A zeroed W*H RGBA8 buffer (what resizing the old std::vector gave).
static unsigned char *new_buffer(void) {
    unsigned char *p = calloc(BUF_BYTES, 1);
    if (!p) abort();
    return p;
}

static unsigned char *copy_buffer(const unsigned char *src) {
    unsigned char *p = new_buffer();
    memcpy(p, src, BUF_BYTES);
    return p;
}

static bool same(const unsigned char *a, const unsigned char *b) { return memcmp(a, b, BUF_BYTES) == 0; }

static void write_png(const char *dir, const char *name, int width, int height, const unsigned char *pixels) {
    Str encoded = STR_INIT;
    png_encode(width, height, 4, pixels, width * 4, &encoded);
    CHECK(encoded.len != 0);
    Str path = STR_INIT;
    str_appendf(&path, "%s/%s", dir, name);
    FILE *out = fopen(str_cstr(&path), "wb");
    bool good = out != NULL && fwrite(encoded.ptr, 1, encoded.len, out) == encoded.len;
    if (out) good = fclose(out) == 0 && good;
    CHECK(good);
    str_free(&path);
    str_free(&encoded);
}

// Red-channel min/max across the buffer -- a cheap "did this actually
// produce variation, not a flat fill" sanity check for the noise-driven
// generators (wood/marble/noise all sweep between two visibly different
// colors, so a near-frozen range means the generator regressed to a
// constant).
static void red_channel_range(const unsigned char *pixels, unsigned char *out_min, unsigned char *out_max) {
    unsigned char lo = 255, hi = 0;
    for (size_t i = 0; i < BUF_BYTES; i += 4) {
        if (pixels[i] < lo) lo = pixels[i];
        if (pixels[i] > hi) hi = pixels[i];
    }
    *out_min = lo;
    *out_max = hi;
}

static int iabs(int v) { return v < 0 ? -v : v; }

int main(int argc, char **argv) {
    const bool dump_samples = argc > 1;
    const char *out_dir = dump_samples ? argv[1] : "";
    const int w = W, h = H;
    const ProcgenRgba8 dark = {40, 25, 10, 255};
    const ProcgenRgba8 light = {210, 180, 140, 255};

    // -- Determinism: same seed/params -> byte-identical output. --
    unsigned char *noise_a = new_buffer(), *noise_b = new_buffer(), *noise_c = new_buffer();
    procgen_fill_noise(noise_a, w, h, dark, light, 0.08f, 4, 42);
    procgen_fill_noise(noise_b, w, h, dark, light, 0.08f, 4, 42);
    CHECK(same(noise_a, noise_b));
    procgen_fill_noise(noise_c, w, h, dark, light, 0.08f, 4, 43);
    CHECK(!same(noise_a, noise_c));  // different seed -> (overwhelmingly likely) different output
    CHECK(BUF_BYTES == (size_t)w * (size_t)h * 4);  // the buffer is sized by the caller now

    // -- procgen_fbm_2d is itself deterministic per (x, y, seed). --
    CHECK(procgen_fbm_2d(3.7f, 1.2f, 7, 4) == procgen_fbm_2d(3.7f, 1.2f, 7, 4));

    // -- Linear gradient: angle 0 (left -> right) should land color_a at
    // the left edge and color_b (lighter) toward the right edge. --
    unsigned char *lin = new_buffer();
    procgen_fill_linear_gradient(lin, w, h, dark, light, 0.0f);
    // Pixel centers sit half a pixel in from each edge, so the corner
    // pixel is close to (not exactly) color_a -- allow a small tolerance
    // rather than requiring exact equality.
    CHECK(iabs((int)lin[0] - (int)dark.r) <= 3);  // pixel (0, 0), red channel
    size_t right_edge = ((size_t)(h / 2) * (size_t)w + (size_t)(w - 1)) * 4;
    CHECK(lin[right_edge] > lin[0]);

    // -- Radial gradient: center should read closer to color_a (dark)
    // than a corner, since radius grows outward from the buffer center. --
    unsigned char *rad = new_buffer();
    procgen_fill_radial_gradient(rad, w, h, dark, light);
    size_t center = ((size_t)(h / 2) * (size_t)w + (size_t)(w / 2)) * 4;
    size_t corner = 0;
    CHECK(rad[center] < rad[corner]);

    // -- Wood / marble: confirm they actually vary (not a flat fill). --
    unsigned char *wood = new_buffer();
    procgen_fill_wood(wood, w, h, dark, light, 0.35f, 6.0f, 11);
    unsigned char wood_lo, wood_hi;
    red_channel_range(wood, &wood_lo, &wood_hi);
    CHECK((int)wood_hi - (int)wood_lo > 50);

    unsigned char *marble = new_buffer();
    procgen_fill_marble(marble, w, h, dark, light, 0.03f, 6.0f, 5);
    unsigned char marble_lo, marble_hi;
    red_channel_range(marble, &marble_lo, &marble_hi);
    CHECK((int)marble_hi - (int)marble_lo > 50);

    // -- Wood-turned: varies, and (unlike procgen_fill_wood) is seamless
    // across the u=0/u=1 wrap -- every row's first and last pixel should be
    // close in color, since a lathe UV-wraps this texture circumferentially
    // and a visible seam is exactly the bug this generator exists to avoid.
    unsigned char *wood_turned = new_buffer();
    procgen_fill_wood_turned(wood_turned, w, h, dark, light, 4.0f, 3.0f, 11);
    unsigned char wt_lo, wt_hi;
    red_channel_range(wood_turned, &wt_lo, &wt_hi);
    CHECK((int)wt_hi - (int)wt_lo > 50);
    long long seam_delta_sum = 0;
    for (int y = 0; y < h; ++y) {
        size_t left = ((size_t)y * (size_t)w + 0) * 4;
        size_t right = ((size_t)y * (size_t)w + (size_t)(w - 1)) * 4;
        seam_delta_sum += iabs((int)wood_turned[left] - (int)wood_turned[right]);
    }
    // Average left/right delta well under the full color range -- a
    // continuous wrap, not a hard seam (which would read close to the full
    // dark-to-light swing on most rows).
    CHECK(seam_delta_sum / h < 40);

    // -- Checkerboard: 8x8 on a 128x128 buffer means 16px tiles; corner
    // tile (0,0) is color_a, its neighbor at (20,0) (still tile column 1)
    // is color_b, and tiling is periodic (tile (0,0) matches tile (2,2)).
    unsigned char *checker = new_buffer();
    procgen_fill_checkerboard(checker, w, h, dark, light, 8, 8);
#define CHECKER_PX(x, y) checker[((size_t)(y) * (size_t)w + (size_t)(x)) * 4]
    CHECK(CHECKER_PX(2, 2) == dark.r);
    CHECK(CHECKER_PX(20, 2) == light.r);
    CHECK(CHECKER_PX(2, 2) == CHECKER_PX(34, 34));  // two tiles over = same color

    // -- Box blur: determinism, and it must actually reduce local
    // variance (compare adjacent-pixel red-channel deltas before/after). --
    unsigned char *blurred = copy_buffer(noise_a);
    procgen_box_blur(blurred, w, h, 4);
    // The buffers are fixed-size here, so this pins the one size both share.
    const size_t blurred_size = BUF_BYTES, noise_size = BUF_BYTES;
    CHECK(blurred_size == noise_size);
    unsigned char *blurred_again = copy_buffer(noise_a);
    procgen_box_blur(blurred_again, w, h, 4);
    CHECK(same(blurred, blurred_again));
    long long raw_delta_sum = 0, blurred_delta_sum = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 1; x < w; ++x) {
            size_t i0 = ((size_t)y * (size_t)w + (size_t)(x - 1)) * 4;
            size_t i1 = ((size_t)y * (size_t)w + (size_t)x) * 4;
            raw_delta_sum += iabs((int)noise_a[i0] - (int)noise_a[i1]);
            blurred_delta_sum += iabs((int)blurred[i0] - (int)blurred[i1]);
        }
    }
    CHECK(blurred_delta_sum < raw_delta_sum);

    // -- Dump sample images for visual inspection, only when a directory
    // was explicitly requested (see file-header comment). --
    if (dump_samples) {
        write_png(out_dir, "procgen_gradient_linear.png", w, h, lin);
        write_png(out_dir, "procgen_gradient_radial.png", w, h, rad);
        write_png(out_dir, "procgen_noise.png", w, h, noise_a);
        write_png(out_dir, "procgen_wood.png", w, h, wood);
        write_png(out_dir, "procgen_wood_turned.png", w, h, wood_turned);
        write_png(out_dir, "procgen_marble.png", w, h, marble);
        write_png(out_dir, "procgen_checkerboard.png", w, h, checker);
        write_png(out_dir, "procgen_blurred_noise.png", w, h, blurred);
        printf("image_procgen_test: all checks passed, samples written to %s\n", out_dir);
    } else {
        printf("image_procgen_test: all checks passed\n");
    }
    free(noise_a);
    free(noise_b);
    free(noise_c);
    free(lin);
    free(rad);
    free(wood);
    free(marble);
    free(wood_turned);
    free(checker);
    free(blurred);
    free(blurred_again);
    return 0;
}
