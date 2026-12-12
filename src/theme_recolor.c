#include "theme_recolor.h"

#include <math.h>

#include "base/thread.h"

static float g_srgb_to_linear[256];
static Once g_table_once = ONCE_INIT;

static void build_table(void) {
    for (int i = 0; i < 256; ++i) {
        const double c = (double)i / 255.0;
        g_srgb_to_linear[i] = (float)(c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4));
    }
}

const float *theme_srgb_to_linear_table(void) {
    once_run(&g_table_once, build_table);
    return g_srgb_to_linear;
}

unsigned char theme_linear_to_srgb_byte(float lin) {
    double c = (double)lin;
    if (c < 0.0) c = 0.0;
    if (c > 1.0) c = 1.0;
    const double enc = c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
    return (unsigned char)lround(enc * 255.0);
}

int theme_coverage_index(unsigned char r, unsigned char g, unsigned char b) {
    const float *lut = theme_srgb_to_linear_table();
    const float lin = 0.2126f * lut[r] + 0.7152f * lut[g] + 0.0722f * lut[b];
    // lroundf: the C++ this replaces called std::lround on a float.
    const int idx = (int)lroundf((1.0f - lin) * (THEME_RAMP_SIZE - 1));
    return idx < 0 ? 0 : idx > THEME_RAMP_SIZE - 1 ? THEME_RAMP_SIZE - 1 : idx;
}

void theme_ramp_make(ThemeRamp *ramp, unsigned char fr8, unsigned char fg8, unsigned char fb8, unsigned char br8,
                     unsigned char bg8, unsigned char bb8) {
    const float *lut = theme_srgb_to_linear_table();
    const float fr = lut[fr8], fg = lut[fg8], fb = lut[fb8];
    const float br = lut[br8], bg = lut[bg8], bb = lut[bb8];
    for (int i = 0; i < THEME_RAMP_SIZE; ++i) {
        const float a = (float)i / (float)(THEME_RAMP_SIZE - 1);
        ramp->r[i] = theme_linear_to_srgb_byte(br + (fr - br) * a);
        ramp->g[i] = theme_linear_to_srgb_byte(bg + (fg - bg) * a);
        ramp->b[i] = theme_linear_to_srgb_byte(bb + (fb - bb) * a);
    }
    for (int v = 0; v < 256; ++v) {
        const unsigned char u = (unsigned char)v;
        const int k = theme_coverage_index(u, u, u);
        ramp->grey[v * 3 + 0] = ramp->r[k];
        ramp->grey[v * 3 + 1] = ramp->g[k];
        ramp->grey[v * 3 + 2] = ramp->b[k];
    }
}

void theme_ramp_apply(const ThemeRamp *ramp, const unsigned char *src, unsigned char *dst) {
    if (src[0] == src[1] && src[1] == src[2]) {
        const unsigned char *e = &ramp->grey[(size_t)src[0] * 3];
        dst[0] = e[0];
        dst[1] = e[1];
        dst[2] = e[2];
        return;
    }
    const int k = theme_coverage_index(src[0], src[1], src[2]);
    dst[0] = ramp->r[k];
    dst[1] = ramp->g[k];
    dst[2] = ramp->b[k];
}

void theme_ramp_apply_rgba(const ThemeRamp *ramp, const unsigned char *src, unsigned char *dst, size_t count) {
    for (size_t i = 0; i < count; i++) {
        theme_ramp_apply(ramp, src + i * 4, dst + i * 4);
        dst[i * 4 + 3] = src[i * 4 + 3];  // alpha untouched -- only color channels ride the theme gradient
    }
}

float theme_relative_luminance(unsigned char r, unsigned char g, unsigned char b) {
    const float *lut = theme_srgb_to_linear_table();
    return 0.2126f * lut[r] + 0.7152f * lut[g] + 0.0722f * lut[b];
}
