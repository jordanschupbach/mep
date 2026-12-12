#include "image_doc.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "image_codec.h"

void image_data_init(ImageData *img) { memset(img, 0, sizeof *img); }

void image_data_free(ImageData *img) {
    free(img->pixels);
    str_free(&img->error);
    image_data_init(img);
}

bool image_data_load(ImageData *img, const unsigned char *bytes, size_t len) {
    // (The C++ leaked the previous pixels here when an ImageDoc was reused.)
    free(img->pixels);
    Str error = STR_INIT;
    img->pixels = image_codec_decode(bytes, len, &img->width, &img->height, &error);
    if (!img->pixels) {
        str_set(&img->error, str_view(&error));
        img->width = img->height = 0;
    }
    str_free(&error);
    return img->pixels != NULL;
}

bool image_data_load_rgba(ImageData *img, const unsigned char *rgba, size_t len, int width, int height) {
    if (width <= 0 || height <= 0 || len != (size_t)width * (size_t)height * 4) {
        str_set(&img->error, SV_LIT("bad pixel buffer"));
        return false;
    }
    free(img->pixels);
    img->pixels = (unsigned char *)malloc(len);
    if (!img->pixels) {
        str_set(&img->error, SV_LIT("out of memory"));
        img->width = img->height = 0;
        return false;
    }
    memcpy(img->pixels, rgba, len);
    img->width = width;
    img->height = height;
    return true;
}

static bool ext_in(const Str *ext, const char *const *exts, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (sv_eq_cstr(str_view(ext), exts[i])) return true;
    return false;
}

bool image_is_path(StrView path) {
    const size_t dot = sv_rfind_char(path, '.');
    if (dot == SV_NPOS) return false;
    Str ext = str_from(sv_tail(path, dot + 1));
    str_ascii_lower(&ext);
    static const char *const kExts[] = {"png", "jpg", "jpeg", "bmp", "gif"};
    const bool yes = ext_in(&ext, kExts, sizeof kExts / sizeof kExts[0]);
    str_free(&ext);
    return yes;
}

// The extension after the last '.' of the last component, lowercased; ""
// when there is none.
static Str lower_extension(StrView path) {
    const size_t dot = sv_rfind_char(path, '.');
    const size_t slash = sv_rfind_char(path, '/');
    Str ext = STR_INIT;
    if (dot == SV_NPOS || (slash != SV_NPOS && dot < slash)) return ext;
    str_set(&ext, sv_tail(path, dot + 1));
    str_ascii_lower(&ext);
    return ext;
}

bool image_is_svg_path(StrView path) {
    Str ext = lower_extension(path);
    const bool yes = sv_eq_cstr(str_view(&ext), "svg");
    str_free(&ext);
    return yes;
}

bool image_is_converted_path(StrView path) {
    static const char *const kExts[] = {"webp", "tif", "tiff", "ico", "tga", "ppm", "pgm", "pbm", "pnm", "pam",
                                        "qoi",  "avif", "heic", "heif", "jxl", "jp2", "exr", "dds", "psd"};
    Str ext = lower_extension(path);
    const bool yes = ext_in(&ext, kExts, sizeof kExts / sizeof kExts[0]);
    str_free(&ext);
    return yes;
}

bool image_is_viewer_path(StrView path) {
    return image_is_path(path) || image_is_svg_path(path) || image_is_converted_path(path);
}

static int decode_char(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool image_base64_decode(StrView b64, Str *out) {
    const size_t start = out->len;
    // Unsigned and masked: only the low bits are ever read, and the C++'s
    // signed accumulator overflowed (UB) past five characters.
    unsigned buf = 0;
    int bits = 0;
    for (size_t i = 0; i < b64.len; i++) {
        const char c = b64.ptr[i];
        if (c == '=' || isspace((unsigned char)c)) continue;
        const int v = decode_char(c);
        if (v < 0) {  // malformed input
            str_truncate(out, start);
            return false;
        }
        buf = ((buf << 6) | (unsigned)v) & 0xFFFFFFu;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            str_push(out, (char)((buf >> bits) & 0xFF));
        }
    }
    return true;
}
