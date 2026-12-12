#include "bmp_codec.h"

#include <stdint.h>
#include <stdlib.h>

static uint32_t read_u32le(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t read_u16le(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static int32_t read_i32le(const unsigned char *p) { return (int32_t)read_u32le(p); }

static void mask_shift_width(uint32_t mask, int *shift, int *width) {
    *shift = 0;
    *width = 0;
    if (mask == 0) return;
    while ((mask & 1) == 0) {
        mask >>= 1;
        (*shift)++;
    }
    while (mask & 1) {
        mask >>= 1;
        (*width)++;
    }
}

static unsigned char extract_channel(uint32_t pixel, uint32_t mask) {
    if (mask == 0) return 0;
    int shift = 0, width = 0;
    mask_shift_width(mask, &shift, &width);
    const uint32_t raw = (pixel & mask) >> shift;
    const uint32_t max_raw = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
    if (max_raw == 0) return 0;
    if (width == 8) return (unsigned char)raw;
    return (unsigned char)((raw * 255u + max_raw / 2u) / max_raw);
}

static unsigned char *fail(Str *out_error, const char *msg) {
    if (out_error) str_set(out_error, sv_from_cstr(msg));
    return NULL;
}

unsigned char *bmp_decode(const unsigned char *data, size_t len, int *width, int *height, Str *out_error) {
    if (len < 14 + 40 || data[0] != 'B' || data[1] != 'M') return fail(out_error, "not a BMP file");
    const uint32_t pixel_data_offset = read_u32le(data + 10);
    const uint32_t dib_header_size = read_u32le(data + 14);
    if (dib_header_size < 40 || 14u + dib_header_size > len) return fail(out_error, "BMP: unsupported or truncated DIB header");
    const unsigned char *dib = data + 14;
    const int32_t raw_width = read_i32le(dib + 4);
    const int32_t raw_height = read_i32le(dib + 8);
    const uint16_t bitcount = read_u16le(dib + 14);
    const uint32_t compression = read_u32le(dib + 16);
    if (raw_width <= 0) return fail(out_error, "BMP: invalid width");
    // INT32_MIN too: the C++ negated it, which overflowed.
    if (raw_height == 0 || raw_height == INT32_MIN) return fail(out_error, "BMP: invalid height");
    const bool top_down = raw_height < 0;
    const int w = raw_width;
    const int h = top_down ? -raw_height : raw_height;
    if (bitcount != 16 && bitcount != 24 && bitcount != 32) return fail(out_error, "BMP: only 16/24/32-bit images are supported");
    if (compression != 0 /* BI_RGB */ && compression != 3 /* BI_BITFIELDS */)
        return fail(out_error, "BMP: only uncompressed (BI_RGB/BI_BITFIELDS) images are supported");
    uint32_t r_mask = 0, g_mask = 0, b_mask = 0, a_mask = 0;
    const size_t pixel_start = pixel_data_offset;
    if (compression == 3) {
        if (dib_header_size >= 56) {
            r_mask = read_u32le(dib + 40);
            g_mask = read_u32le(dib + 44);
            b_mask = read_u32le(dib + 48);
            a_mask = read_u32le(dib + 52);
        } else if (dib_header_size >= 52) {
            r_mask = read_u32le(dib + 40);
            g_mask = read_u32le(dib + 44);
            b_mask = read_u32le(dib + 48);
        } else {
            if (len < 14 + 40 + 12) return fail(out_error, "BMP: truncated bitfield masks");
            r_mask = read_u32le(data + 14 + 40);
            g_mask = read_u32le(data + 14 + 40 + 4);
            b_mask = read_u32le(data + 14 + 40 + 8);
        }
    } else if (bitcount == 16) {
        r_mask = 0x7C00;
        g_mask = 0x03E0;
        b_mask = 0x001F;
    } else {
        r_mask = 0xFF0000;
        g_mask = 0x00FF00;
        b_mask = 0x0000FF;
    }
    const int bytes_per_pixel = bitcount / 8;
    const size_t row_stride = ((size_t)w * (size_t)bytes_per_pixel + 3u) & ~(size_t)3;
    const size_t needed = pixel_start + row_stride * (size_t)h;
    if (needed > len) return fail(out_error, "BMP: truncated pixel data");
    // Plain malloc, not xmalloc: an absurd size is "out of memory", not an abort.
    unsigned char *out = (unsigned char *)malloc((size_t)w * (size_t)h * 4);
    if (!out) return fail(out_error, "BMP: out of memory");
    for (int y = 0; y < h; y++) {
        const int src_row = top_down ? y : (h - 1 - y);
        const unsigned char *row = data + pixel_start + row_stride * (size_t)src_row;
        for (int x = 0; x < w; x++) {
            const unsigned char *px = row + (size_t)x * (size_t)bytes_per_pixel;
            uint32_t pixel;
            if (bytes_per_pixel == 2) pixel = read_u16le(px);
            else if (bytes_per_pixel == 3) pixel = (uint32_t)px[0] | ((uint32_t)px[1] << 8) | ((uint32_t)px[2] << 16);
            else pixel = read_u32le(px);
            const size_t di = ((size_t)y * (size_t)w + (size_t)x) * 4;
            out[di + 0] = extract_channel(pixel, r_mask);
            out[di + 1] = extract_channel(pixel, g_mask);
            out[di + 2] = extract_channel(pixel, b_mask);
            out[di + 3] = a_mask != 0 ? extract_channel(pixel, a_mask) : (unsigned char)255;
        }
    }
    *width = w;
    *height = h;
    return out;
}
