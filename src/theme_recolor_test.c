// theme_recolor.h: the two properties the PDF/image "night mode"
// recolour has to satisfy, and a third that catches the mistake it was
// written to fix.
//
// These are pure numeric invariants with no visible failure mode short
// of someone noticing that dark-theme text looks wrong, which is exactly
// the kind of thing that rots silently -- and the code used to live in
// the C++ main.cpp, which had no test and which `just lint-tidy` could not analyse.

#include "theme_recolor.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

static int g_checks = 0;

// Plain `if`, never assert: this project defaults to Release, where
// NDEBUG compiles assert's side effects away along with the check (see
// agent_rpc_test.c's own note on the bug that caused). The message
// goes to stderr, not stdout, for the same reason the other tests here
// do it: stdout is fully buffered when the runner pipes it, and abort()
// does not flush, so a printf'd failure prints nothing at all.
static void check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

typedef struct Rgb {
    unsigned char r, g, b;
} Rgb;

// Pure black text on pure white paper: the default light theme.
static const Rgb kLightFg = {0, 0, 0};
static const Rgb kLightBg = {255, 255, 255};
// A representative dark theme.
static const Rgb kDarkFg = {0xc0, 0xca, 0xf5};
static const Rgb kDarkBg = {0x1a, 0x1b, 0x26};

// Heap-allocated: a ramp is ~13 KB of tables.
static ThemeRamp *make_ramp(Rgb fg, Rgb bg) {
    ThemeRamp *ramp = malloc(sizeof *ramp);
    if (!ramp) abort();
    theme_ramp_make(ramp, fg.r, fg.g, fg.b, bg.r, bg.g, bg.b);
    return ramp;
}

// Property 1: a light theme is a no-op.
//
// Black-on-white has to map every grey to itself exactly. It is not
// automatic -- the coverage index is quantized in linear light while the
// output is gamma-encoded, and near black the sRGB curve is steep enough
// that a 256-entry ramp was off by up to 6 levels here.
static void test_light_theme_is_identity(void) {
    ThemeRamp *ramp = make_ramp(kLightFg, kLightBg);
    for (int v = 0; v < 256; ++v) {
        const unsigned char c = (unsigned char)v;
        const int idx = theme_coverage_index(c, c, c);
        CHECK(ramp->r[(size_t)idx] == c);
        CHECK(ramp->g[(size_t)idx] == c);
        CHECK(ramp->b[(size_t)idx] == c);
    }
    free(ramp);
}

// Property 2: a recolour preserves how heavy the text looks.
//
// "Perceived ink" is the mean effective coverage in linear light: for
// each pixel, how far its luminance sits from the paper's, as a fraction
// of the full paper-to-ink span. A recolour that preserves it renders
// stems and fraction bars at the same weight; the old gamma-ignoring
// lerp lost 31.7% of it on a real page of equations.
//
// The synthetic page here is a ramp of coverages rather than a real
// raster, which exercises the whole range rather than whatever a
// particular page happened to contain.
static double perceived_ink(const unsigned char *grey, size_t count, Rgb fg, Rgb bg) {
    ThemeRamp *ramp = make_ramp(fg, bg);
    const float l_fg = theme_relative_luminance(fg.r, fg.g, fg.b);
    const float l_bg = theme_relative_luminance(bg.r, bg.g, bg.b);
    CHECK(l_bg != l_fg);
    double total = 0;
    for (size_t i = 0; i < count; ++i) {
        const unsigned char v = grey[i];
        const int idx = theme_coverage_index(v, v, v);
        const size_t k = (size_t)idx;
        const float lum = theme_relative_luminance(ramp->r[k], ramp->g[k], ramp->b[k]);
        total += (double)((l_bg - lum) / (l_bg - l_fg));
    }
    free(ramp);
    return total / (double)count;
}

static void test_recolour_preserves_perceived_ink(void) {
    unsigned char page[256];
    for (int v = 0; v < 256; ++v) page[v] = (unsigned char)v;
    const size_t count = sizeof page;

    // What the page perceptually shows as rendered: white paper, black
    // ink, so coverage is one minus the linear luminance.
    double reference = 0;
    for (size_t i = 0; i < count; ++i) {
        const unsigned char v = page[i];
        reference += 1.0 - (double)theme_relative_luminance(v, v, v);
    }
    reference /= (double)count;

    const double dark = perceived_ink(page, count, kDarkFg, kDarkBg);
    const double light = perceived_ink(page, count, kLightFg, kLightBg);
    // Within a quarter of a percent; the residual is 8-bit rounding.
    CHECK(dark > reference * 0.9975 && dark < reference * 1.0025);
    CHECK(light > reference * 0.9975 && light < reference * 1.0025);
}

// Property 3: the ramp hits its endpoints exactly and runs monotonically
// between them. An off-by-one at either end would tint the paper or cap
// the text contrast; a non-monotonic ramp would band.
static void test_ramp_endpoints_and_monotonicity(void) {
    const Rgb pairs[2][2] = {{kDarkFg, kDarkBg}, {kLightFg, kLightBg}};
    for (size_t p = 0; p < 2; ++p) {
        const Rgb first = pairs[p][0];
        const Rgb second = pairs[p][1];
        ThemeRamp *ramp = make_ramp(first, second);
        CHECK(ramp->r[0] == second.r);
        CHECK(ramp->g[0] == second.g);
        CHECK(ramp->b[0] == second.b);
        const size_t last = THEME_RAMP_SIZE - 1;
        CHECK(ramp->r[last] == first.r);
        CHECK(ramp->g[last] == first.g);
        CHECK(ramp->b[last] == first.b);
        for (size_t i = 1; i < THEME_RAMP_SIZE; ++i) {
            const bool up = first.r >= second.r;
            CHECK(up ? ramp->r[i] >= ramp->r[i - 1] : ramp->r[i] <= ramp->r[i - 1]);
        }
        free(ramp);
    }
}

// A half-covered pixel must come back perceptually halfway between the
// two theme colours, not arithmetically halfway. This is the single
// number the old code got wrong, and the one that made glyph edges --
// which is most of what small text is -- land in the wrong place.
static void test_mid_coverage_is_perceptually_midway(void) {
    ThemeRamp *ramp = make_ramp(kDarkFg, kDarkBg);
    const size_t mid = THEME_RAMP_SIZE / 2;
    const float l_fg = theme_relative_luminance(kDarkFg.r, kDarkFg.g, kDarkFg.b);
    const float l_bg = theme_relative_luminance(kDarkBg.r, kDarkBg.g, kDarkBg.b);
    const float got = theme_relative_luminance(ramp->r[mid], ramp->g[mid], ramp->b[mid]);
    const float want = l_bg + (l_fg - l_bg) * 0.5f;
    CHECK(got > want * 0.99f && got < want * 1.01f);
    // ...and it is NOT the arithmetic midpoint of the encoded channels,
    // which is what a plain lerp would have produced.
    const int arithmetic = ((int)kDarkFg.g + (int)kDarkBg.g) / 2;
    CHECK(abs((int)ramp->g[mid] - arithmetic) > 10);
    free(ramp);
}

// Round-tripping every byte through the two transfer functions must come
// back where it started, or every value in the ramp is slightly off.
static void test_srgb_round_trip(void) {
    const float *lut = theme_srgb_to_linear_table();
    for (int v = 0; v < 256; ++v) CHECK(theme_linear_to_srgb_byte(lut[(size_t)v]) == v);
    CHECK(lut[0] == 0.0f);
    CHECK(lut[255] > 0.999f && lut[255] <= 1.0f);
}

int main(void) {
    test_srgb_round_trip();
    test_light_theme_is_identity();
    test_ramp_endpoints_and_monotonicity();
    test_mid_coverage_is_perceptually_midway();
    test_recolour_preserves_perceived_ink();
    printf("theme_recolor_test: all %d checks passed\n", g_checks);
    return 0;
}
