#include "image_codec.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "bmp_codec.h"
#include "gif_codec.h"
#include "jpeg_codec.h"
#include "png_codec.h"

static void set_error(Str *out_error, const char *msg) {
    if (out_error) str_set(out_error, sv_from_cstr(msg));
}

// Reads a file's entire contents into `out`; false with a short reason in
// `*out_error` when the read fails.
static bool read_whole_file(const char *path, Str *out, Str *out_error) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        set_error(out_error, "could not open file");
        return false;
    }
    fseek(fp, 0, SEEK_END);
    const long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (size <= 0) {
        fclose(fp);
        set_error(out_error, "empty or unreadable file");
        return false;
    }
    str_reserve(out, (size_t)size);
    const size_t n = fread(out->ptr, 1, (size_t)size, fp);
    fclose(fp);
    if (n != (size_t)size) {
        set_error(out_error, "short read");
        return false;
    }
    out->len = n;
    out->ptr[n] = '\0';
    return true;
}

static unsigned read_be16(const unsigned char *p) { return ((unsigned)p[0] << 8) | (unsigned)p[1]; }
static unsigned read_be32(const unsigned char *p) {
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | (unsigned)p[3];
}
static unsigned read_le16(const unsigned char *p) { return (unsigned)p[0] | ((unsigned)p[1] << 8); }
static unsigned read_le32(const unsigned char *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

// Walks a JPEG's marker chain to its SOF segment and reads the frame
// dimensions; true if an SOF segment was found and read.
static bool jpeg_dimensions(const unsigned char *data, size_t len, int *width, int *height) {
    size_t p = 2;  // past SOI
    while (p + 1 < len) {
        if (data[p] != 0xFF) {  // not at a marker: resync rather than give up
            p++;
            continue;
        }
        const unsigned char m = data[p + 1];
        if (m == 0xFF) {  // fill byte, the marker's real code is the next one
            p++;
            continue;
        }
        if (m == 0x01 || m == 0xD8 || (m >= 0xD0 && m <= 0xD7)) {
            p += 2;
            continue;
        }
        if (m == 0xD9) break;  // EOI
        if (p + 4 > len) break;
        const unsigned seg_len = read_be16(data + p + 2);
        if (seg_len < 2) break;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (p + 9 > len) break;
            *height = (int)read_be16(data + p + 5);
            *width = (int)read_be16(data + p + 7);
            return *width > 0 && *height > 0;
        }
        if (m == 0xDA) break;  // SOS: entropy-coded scan data, no SOF beyond it
        p += 2 + seg_len;
    }
    return false;
}

unsigned char *image_codec_decode(const unsigned char *data, size_t len, int *width, int *height, Str *out_error) {
    if (len >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G')
        return png_decode(data, len, width, height, out_error);
    if (len >= 2 && data[0] == 0xFF && data[1] == 0xD8) return jpeg_decode(data, len, width, height, out_error);
    if (len >= 2 && data[0] == 'B' && data[1] == 'M') return bmp_decode(data, len, width, height, out_error);
    if (len >= 6 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F') return gif_decode(data, len, width, height, out_error);
    set_error(out_error, "unrecognized image format (not PNG/JPEG/BMP/GIF)");
    return NULL;
}

unsigned char *image_codec_decode_file(const char *path, int *width, int *height, Str *out_error) {
    Str buf = STR_INIT;
    unsigned char *px = NULL;
    if (read_whole_file(path, &buf, out_error))
        px = image_codec_decode((const unsigned char *)buf.ptr, buf.len, width, height, out_error);
    str_free(&buf);
    return px;
}

bool image_codec_dimensions(const unsigned char *data, size_t len, int *width, int *height, Str *out_error) {
    int w = 0, h = 0;
    if (len >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') {
        if (len >= 24 && data[12] == 'I' && data[13] == 'H' && data[14] == 'D' && data[15] == 'R') {
            w = (int)read_be32(data + 16);
            h = (int)read_be32(data + 20);
        }
    } else if (len >= 2 && data[0] == 0xFF && data[1] == 0xD8) {
        jpeg_dimensions(data, len, &w, &h);
    } else if (len >= 2 && data[0] == 'B' && data[1] == 'M') {
        if (len >= 22) {
            const unsigned dib = read_le32(data + 14);
            if (dib == 12) {
                w = (int16_t)read_le16(data + 18);
                h = (int16_t)read_le16(data + 20);
            } else if (len >= 26) {
                w = (int32_t)read_le32(data + 18);
                h = (int32_t)read_le32(data + 22);
            }
            // (INT_MIN stays negative, as the C++'s negation left it; caught below.)
            if (h < 0 && h != INT32_MIN) h = -h;
            if (w < 0 && w != INT32_MIN) w = -w;
        }
    } else if (len >= 10 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F') {
        w = (int)read_le16(data + 6);
        h = (int)read_le16(data + 8);
    } else {
        set_error(out_error, "unrecognized image format (not PNG/JPEG/BMP/GIF)");
        return false;
    }
    if (w <= 0 || h <= 0) {
        set_error(out_error, "truncated or malformed image header");
        return false;
    }
    if (width) *width = w;
    if (height) *height = h;
    return true;
}

bool image_codec_dimensions_file(const char *path, int *width, int *height, Str *out_error) {
    Str buf = STR_INIT;
    bool ok = read_whole_file(path, &buf, out_error) &&
              image_codec_dimensions((const unsigned char *)buf.ptr, buf.len, width, height, out_error);
    str_free(&buf);
    return ok;
}
