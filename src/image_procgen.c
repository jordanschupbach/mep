#include "image_procgen.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

// The C++ called std::floor/cos/sin/sqrt/lround on floats -- the float
// overloads -- so these are floorf/cosf/sinf/sqrtf/lroundf, bit for bit.

#define PI_F 3.14159265358979323846f

static size_t pixel_index(int width, int x, int y) { return ((size_t)y * (size_t)width + (size_t)x) * 4; }

static uint32_t hash_lattice(int32_t x, int32_t y, uint32_t seed) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= (h >> 16);
    return h;
}

static float lattice_value(int32_t x, int32_t y, uint32_t seed) { return (float)hash_lattice(x, y, seed) / (float)0xFFFFFFFFu; }
static float smoothstep(float t) { return t * t * (3.0f - 2.0f * t); }
static float lerp(float a, float b, float t) { return a + (b - a) * t; }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static unsigned char lerp_channel(unsigned char a, unsigned char b, float t) {
    const float clamped_t = clampf(t, 0.0f, 1.0f);
    const float v = lerp((float)a, (float)b, clamped_t);
    return (unsigned char)lroundf(clampf(v, 0.0f, 255.0f));
}

static ProcgenRgba8 lerp_color(ProcgenRgba8 a, ProcgenRgba8 b, float t) {
    ProcgenRgba8 c = {lerp_channel(a.r, b.r, t), lerp_channel(a.g, b.g, t), lerp_channel(a.b, b.b, t),
                      lerp_channel(a.a, b.a, t)};
    return c;
}

static void set_pixel(unsigned char *pixels, int width, int x, int y, ProcgenRgba8 c) {
    const size_t idx = pixel_index(width, x, y);
    pixels[idx + 0] = c.r;
    pixels[idx + 1] = c.g;
    pixels[idx + 2] = c.b;
    pixels[idx + 3] = c.a;
}

float procgen_value_noise_2d(float x, float y, uint32_t seed) {
    const int32_t x0 = (int32_t)floorf(x);
    const int32_t y0 = (int32_t)floorf(y);
    const int32_t x1 = x0 + 1;
    const int32_t y1 = y0 + 1;
    const float tx = smoothstep(x - (float)x0);
    const float ty = smoothstep(y - (float)y0);
    const float v00 = lattice_value(x0, y0, seed);
    const float v10 = lattice_value(x1, y0, seed);
    const float v01 = lattice_value(x0, y1, seed);
    const float v11 = lattice_value(x1, y1, seed);
    const float vx0 = lerp(v00, v10, tx);
    const float vx1 = lerp(v01, v11, tx);
    return lerp(vx0, vx1, ty);
}

float procgen_fbm_2d(float x, float y, uint32_t seed, int octaves) {
    float sum = 0.0f;
    float amplitude = 0.5f;
    float frequency = 1.0f;
    float max_sum = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        const uint32_t octave_seed = seed + (uint32_t)i * 101u;
        sum += procgen_value_noise_2d(x * frequency, y * frequency, octave_seed) * amplitude;
        max_sum += amplitude;
        amplitude *= 0.5f;
        frequency *= 2.0f;
    }
    return max_sum > 0.0f ? sum / max_sum : 0.0f;
}

void procgen_fill_linear_gradient(unsigned char *pixels, int width, int height, ProcgenRgba8 color_a, ProcgenRgba8 color_b,
                                  float angle_degrees) {
    if (width <= 0 || height <= 0) return;
    const float rad = angle_degrees * (PI_F / 180.0f);
    const float dx = cosf(rad);
    const float dy = sinf(rad);
    const float corners_x[4] = {0.0f, (float)width, 0.0f, (float)width};
    const float corners_y[4] = {0.0f, 0.0f, (float)height, (float)height};
    float min_proj = corners_x[0] * dx + corners_y[0] * dy;
    float max_proj = min_proj;
    for (int i = 1; i < 4; ++i) {
        const float proj = corners_x[i] * dx + corners_y[i] * dy;
        if (proj < min_proj) min_proj = proj;
        if (proj > max_proj) max_proj = proj;
    }
    float range = max_proj - min_proj;
    if (range < 1e-6f) range = 1.0f;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float proj = ((float)x + 0.5f) * dx + ((float)y + 0.5f) * dy;
            const float t = (proj - min_proj) / range;
            set_pixel(pixels, width, x, y, lerp_color(color_a, color_b, t));
        }
    }
}

void procgen_fill_radial_gradient(unsigned char *pixels, int width, int height, ProcgenRgba8 color_a, ProcgenRgba8 color_b) {
    if (width <= 0 || height <= 0) return;
    const float cx = (float)width * 0.5f;
    const float cy = (float)height * 0.5f;
    float radius = (float)(width < height ? width : height) * 0.5f;
    if (radius < 1e-6f) radius = 1.0f;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float ddx = ((float)x + 0.5f) - cx;
            const float ddy = ((float)y + 0.5f) - cy;
            const float dist = sqrtf(ddx * ddx + ddy * ddy);
            set_pixel(pixels, width, x, y, lerp_color(color_a, color_b, dist / radius));
        }
    }
}

void procgen_fill_noise(unsigned char *pixels, int width, int height, ProcgenRgba8 color_a, ProcgenRgba8 color_b, float scale,
                        int octaves, uint32_t seed) {
    if (width <= 0 || height <= 0) return;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float t = procgen_fbm_2d((float)x * scale, (float)y * scale, seed, octaves);
            set_pixel(pixels, width, x, y, lerp_color(color_a, color_b, t));
        }
    }
}

void procgen_fill_wood(unsigned char *pixels, int width, int height, ProcgenRgba8 color_a, ProcgenRgba8 color_b,
                       float ring_scale, float warp, uint32_t seed) {
    if (width <= 0 || height <= 0) return;
    const float cx = (float)width * 0.5f;
    const float cy = (float)height * 0.5f;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float ddx = (float)x - cx;
            const float ddy = (float)y - cy;
            const float dist = sqrtf(ddx * ddx + ddy * ddy);
            const float warp_noise = procgen_fbm_2d((float)x * 0.02f, (float)y * 0.02f, seed, 4) - 0.5f;
            const float warped_dist = dist + warp_noise * warp;
            const float ring = sinf(warped_dist * ring_scale) * 0.5f + 0.5f;
            set_pixel(pixels, width, x, y, lerp_color(color_a, color_b, ring));
        }
    }
}

void procgen_fill_marble(unsigned char *pixels, int width, int height, ProcgenRgba8 color_a, ProcgenRgba8 color_b, float scale,
                         float turbulence, uint32_t seed) {
    if (width <= 0 || height <= 0) return;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float fx = (float)x;
            const float fy = (float)y;
            const float turb = procgen_fbm_2d(fx * scale, fy * scale, seed, 4);
            const float t = sinf((fx + fy) * scale + turb * turbulence) * 0.5f + 0.5f;
            set_pixel(pixels, width, x, y, lerp_color(color_a, color_b, t));
        }
    }
}

void procgen_fill_wood_turned(unsigned char *pixels, int width, int height, ProcgenRgba8 color_a, ProcgenRgba8 color_b,
                              float ring_scale, float warp, uint32_t seed) {
    if (width <= 0 || height <= 0) return;
    const float two_pi = 2.0f * PI_F;
    for (int y = 0; y < height; ++y) {
        const float v = (float)y / (float)height;
        for (int x = 0; x < width; ++x) {
            const float u = (float)x / (float)width;
            const float cx = cosf(u * two_pi);
            const float cy = sinf(u * two_pi);
            const float streak = procgen_fbm_2d(cx * 2.5f, cy * 2.5f, seed, 3);
            const float length_wobble = procgen_fbm_2d(v * 3.0f, streak * 6.0f + 100.0f, seed + 17u, 2);
            const float band = sinf((streak + length_wobble * warp * 0.15f) * ring_scale * two_pi) * 0.5f + 0.5f;
            set_pixel(pixels, width, x, y, lerp_color(color_a, color_b, band));
        }
    }
}

void procgen_fill_checkerboard(unsigned char *pixels, int width, int height, ProcgenRgba8 color_a, ProcgenRgba8 color_b,
                               int squares_x, int squares_y) {
    if (width <= 0 || height <= 0 || squares_x <= 0 || squares_y <= 0) return;
    for (int y = 0; y < height; ++y) {
        const int ty = y * squares_y / height;
        for (int x = 0; x < width; ++x) {
            const int tx = x * squares_x / width;
            set_pixel(pixels, width, x, y, (tx + ty) % 2 == 0 ? color_a : color_b);
        }
    }
}

void procgen_box_blur(unsigned char *pixels, int width, int height, int radius) {
    if (width <= 0 || height <= 0 || radius <= 0) return;
    const size_t n = (size_t)width * (size_t)height * 4;
    unsigned char *temp = (unsigned char *)xmalloc(n);
    const int window = radius * 2 + 1;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            int sum[4] = {0, 0, 0, 0};
            for (int k = -radius; k <= radius; ++k) {
                int sx = x + k;
                sx = sx < 0 ? 0 : sx > width - 1 ? width - 1 : sx;
                const size_t idx = pixel_index(width, sx, y);
                for (int c = 0; c < 4; ++c) sum[c] += pixels[idx + (size_t)c];
            }
            const size_t didx = pixel_index(width, x, y);
            for (int c = 0; c < 4; ++c) temp[didx + (size_t)c] = (unsigned char)(sum[c] / window);
        }
    }
    for (int x = 0; x < width; ++x) {
        for (int y = 0; y < height; ++y) {
            int sum[4] = {0, 0, 0, 0};
            for (int k = -radius; k <= radius; ++k) {
                int sy = y + k;
                sy = sy < 0 ? 0 : sy > height - 1 ? height - 1 : sy;
                const size_t idx = pixel_index(width, x, sy);
                for (int c = 0; c < 4; ++c) sum[c] += temp[idx + (size_t)c];
            }
            const size_t didx = pixel_index(width, x, y);
            for (int c = 0; c < 4; ++c) pixels[didx + (size_t)c] = (unsigned char)(sum[c] / window);
        }
    }
    free(temp);
}
