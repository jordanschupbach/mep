#include "gif_codec.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

static uint16_t read_u16le(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

typedef struct RgbColor {
    unsigned char r, g, b;
} RgbColor;

// -- LZW --------------------------------------------------------------------------------------
//
// The dictionary as prefix chains: entry `code` is entry `prefix[code]`
// followed by byte `suffix[code]`, `length[code]` bytes long, beginning
// with `first[code]`. The same strings the C++ kept as a vector per entry.

#define LZW_TABLE 4096

typedef struct Lzw {
    const unsigned char *data;
    size_t len;
    int min_code_size;
    int clear_code;
    int end_code;
    int next_code;
    int code_size;
    size_t byte_pos;
    int bit_pos;
    int prefix[LZW_TABLE];
    unsigned char suffix[LZW_TABLE];
    unsigned char first[LZW_TABLE];
    int length[LZW_TABLE];
} Lzw;

static void lzw_reset(Lzw *z) {
    memset(z->length, 0, sizeof z->length);
    for (int i = 0; i < z->clear_code; i++) {
        z->prefix[i] = -1;
        z->suffix[i] = (unsigned char)i;
        z->first[i] = (unsigned char)i;
        z->length[i] = 1;
    }
    z->next_code = z->end_code + 1;
    z->code_size = z->min_code_size + 1;
}

static int lzw_read_code(Lzw *z) {
    int code = 0;
    for (int i = 0; i < z->code_size; i++) {
        if (z->byte_pos >= z->len) return -1;
        const int bit = (z->data[z->byte_pos] >> z->bit_pos) & 1;
        code |= bit << i;
        z->bit_pos++;
        if (z->bit_pos == 8) {
            z->bit_pos = 0;
            z->byte_pos++;
        }
    }
    return code;
}

// Appends entry `code`'s bytes to `out`.
static void lzw_emit(const Lzw *z, int code, Str *out) {
    const size_t n = (size_t)z->length[code];
    const size_t at = out->len;
    str_reserve(out, at + n);
    size_t i = n;
    for (int c = code; c >= 0 && i > 0; c = z->prefix[c]) out->ptr[at + --i] = (char)z->suffix[c];
    out->len = at + n;
    out->ptr[out->len] = '\0';
}

static bool lzw_decode(Lzw *z, Str *out) {
    int prev_code = -1;
    for (;;) {
        const int code = lzw_read_code(z);
        if (code < 0) return false;
        if (code == z->clear_code) {
            lzw_reset(z);
            prev_code = -1;
            continue;
        }
        if (code == z->end_code) return true;
        unsigned char entry_first;
        if (code < z->next_code && z->length[code] > 0) {
            lzw_emit(z, code, out);
            entry_first = z->first[code];
        } else if (code == z->next_code && prev_code >= 0) {
            // KwKwK: the previous entry plus its own first byte.
            lzw_emit(z, prev_code, out);
            str_push(out, (char)z->first[prev_code]);
            entry_first = z->first[prev_code];
        } else {
            return false;  // invalid code
        }
        if (prev_code >= 0 && z->next_code < LZW_TABLE) {
            const int nc = z->next_code;
            z->prefix[nc] = prev_code;
            z->suffix[nc] = entry_first;
            z->first[nc] = z->first[prev_code];
            z->length[nc] = z->length[prev_code] + 1;
            z->next_code++;
            if (z->next_code == (1 << z->code_size) && z->code_size < 12) z->code_size++;
        }
        prev_code = code;
    }
}

static bool read_sub_blocks(const unsigned char *data, size_t len, size_t *pos, Str *out) {
    for (;;) {
        if (*pos >= len) return false;
        const unsigned char block_len = data[*pos];
        (*pos)++;
        if (block_len == 0) return true;
        if (*pos + block_len > len) return false;
        str_append_n(out, (const char *)data + *pos, block_len);
        *pos += block_len;
    }
}

static bool skip_sub_blocks(const unsigned char *data, size_t len, size_t *pos) {
    for (;;) {
        if (*pos >= len) return false;
        const unsigned char block_len = data[*pos];
        (*pos)++;
        if (block_len == 0) return true;
        if (*pos + block_len > len) return false;
        *pos += block_len;
    }
}

static unsigned char *fail(Str *out_error, const char *msg) {
    if (out_error) str_set(out_error, sv_from_cstr(msg));
    return NULL;
}

static void read_table(const unsigned char *data, size_t *pos, RgbColor *table, int n) {
    for (int i = 0; i < n; i++) {
        table[i].r = data[*pos];
        table[i].g = data[*pos + 1];
        table[i].b = data[*pos + 2];
        *pos += 3;
    }
}

// The first image: decoded, deinterlaced and composited onto a
// screen_w x screen_h canvas. Split out so its buffers have one owner.
static unsigned char *decode_image(const unsigned char *data, size_t len, size_t pos, int screen_w, int screen_h,
                                   const RgbColor *global_table, int global_size, bool has_global_table,
                                   unsigned char bg_color_index, int transparent_index, Str *out_error) {
    if (pos + 9 > len) return fail(out_error, "GIF: truncated image descriptor");
    const int img_left = read_u16le(data + pos);
    const int img_top = read_u16le(data + pos + 2);
    const int img_w = read_u16le(data + pos + 4);
    const int img_h = read_u16le(data + pos + 6);
    const unsigned char img_packed = data[pos + 8];
    pos += 9;
    const bool has_local_table = (img_packed & 0x80) != 0;
    const bool interlaced = (img_packed & 0x40) != 0;
    const int local_table_size = 2 << (img_packed & 0x07);
    RgbColor local_table[256];
    const RgbColor *palette = global_table;
    int palette_size = global_size;
    if (has_local_table) {
        if (pos + (size_t)local_table_size * 3 > len) return fail(out_error, "GIF: truncated local color table");
        read_table(data, &pos, local_table, local_table_size);
        palette = local_table;
        palette_size = local_table_size;
    }
    if (palette_size == 0) return fail(out_error, "GIF: no color table available for image data");
    if (img_w <= 0 || img_h <= 0) return fail(out_error, "GIF: invalid image dimensions");
    if (pos >= len) return fail(out_error, "GIF: truncated image data");
    const int min_code_size = data[pos];
    pos++;
    if (min_code_size < 2 || min_code_size > 8) return fail(out_error, "GIF: invalid LZW minimum code size");
    Str compressed = STR_INIT;
    if (!read_sub_blocks(data, len, &pos, &compressed)) {
        str_free(&compressed);
        return fail(out_error, "GIF: truncated image sub-blocks");
    }
    const size_t npix = (size_t)img_w * (size_t)img_h;
    Str indices = STR_INIT;
    str_reserve(&indices, npix);
    Lzw *z = (Lzw *)xmalloc(sizeof *z);
    z->data = (const unsigned char *)str_cstr(&compressed);
    z->len = compressed.len;
    z->min_code_size = min_code_size;
    z->clear_code = 1 << min_code_size;
    z->end_code = z->clear_code + 1;
    z->byte_pos = 0;
    z->bit_pos = 0;
    lzw_reset(z);
    const bool lzw_ok = lzw_decode(z, &indices);
    free(z);
    str_free(&compressed);
    const char *err = !lzw_ok ? "GIF: corrupt LZW data"
                      : indices.len < npix ? "GIF: LZW stream shorter than image dimensions"
                                           : NULL;
    if (err) {
        str_free(&indices);
        return fail(out_error, err);
    }
    const unsigned char *row_source = (const unsigned char *)indices.ptr;
    unsigned char *deinterlaced = NULL;
    if (interlaced) {
        deinterlaced = (unsigned char *)xmalloc(npix);
        static const int kStarts[4] = {0, 4, 2, 1};
        static const int kSteps[4] = {8, 8, 4, 2};
        size_t src_row = 0;
        for (int pass = 0; pass < 4; pass++) {
            for (int y = kStarts[pass]; y < img_h; y += kSteps[pass]) {
                memcpy(deinterlaced + (size_t)y * (size_t)img_w, row_source + src_row * (size_t)img_w, (size_t)img_w);
                src_row++;
            }
        }
        row_source = deinterlaced;
    }
    // Plain malloc, not xmalloc: an absurd size is "out of memory", not an abort.
    unsigned char *out = (unsigned char *)malloc((size_t)screen_w * (size_t)screen_h * 4);
    if (!out) {
        free(deinterlaced);
        str_free(&indices);
        return fail(out_error, "GIF: out of memory");
    }
    RgbColor bg = {0, 0, 0};
    if (has_global_table && bg_color_index < global_size) bg = global_table[bg_color_index];
    for (int y = 0; y < screen_h; y++) {
        for (int x = 0; x < screen_w; x++) {
            const size_t di = ((size_t)y * (size_t)screen_w + (size_t)x) * 4;
            out[di + 0] = bg.r;
            out[di + 1] = bg.g;
            out[di + 2] = bg.b;
            out[di + 3] = transparent_index >= 0 ? (unsigned char)0 : (unsigned char)255;
        }
    }
    for (int y = 0; y < img_h; y++) {
        const int dy = img_top + y;
        if (dy < 0 || dy >= screen_h) continue;
        for (int x = 0; x < img_w; x++) {
            const int dx = img_left + x;
            if (dx < 0 || dx >= screen_w) continue;
            const unsigned char idx = row_source[(size_t)y * (size_t)img_w + (size_t)x];
            if (idx >= palette_size) continue;
            if ((int)idx == transparent_index) continue;  // leave background/prior pixel showing
            const RgbColor c = palette[idx];
            const size_t di = ((size_t)dy * (size_t)screen_w + (size_t)dx) * 4;
            out[di + 0] = c.r;
            out[di + 1] = c.g;
            out[di + 2] = c.b;
            out[di + 3] = 255;
        }
    }
    free(deinterlaced);
    str_free(&indices);
    return out;
}

unsigned char *gif_decode(const unsigned char *data, size_t len, int *width, int *height, Str *out_error) {
    if (len < 13 || (memcmp(data, "GIF87a", 6) != 0 && memcmp(data, "GIF89a", 6) != 0))
        return fail(out_error, "not a GIF file");
    const int screen_w = read_u16le(data + 6);
    const int screen_h = read_u16le(data + 8);
    const unsigned char packed = data[10];
    const unsigned char bg_color_index = data[11];
    const bool has_global_table = (packed & 0x80) != 0;
    const int global_table_size = 2 << (packed & 0x07);
    RgbColor global_table[256];
    int global_size = 0;
    size_t pos = 13;
    if (has_global_table) {
        if (pos + (size_t)global_table_size * 3 > len) return fail(out_error, "GIF: truncated global color table");
        read_table(data, &pos, global_table, global_table_size);
        global_size = global_table_size;
    }
    if (screen_w <= 0 || screen_h <= 0) return fail(out_error, "GIF: invalid logical screen size");
    int transparent_index = -1;
    for (;;) {
        if (pos >= len) return fail(out_error, "GIF: unexpected end of file before an image descriptor");
        const unsigned char block_type = data[pos];
        pos++;
        if (block_type == 0x3B) return fail(out_error, "GIF: no image descriptor found (file ends at trailer)");
        if (block_type == 0x21) {  // Extension
            if (pos >= len) return fail(out_error, "GIF: truncated extension");
            const unsigned char label = data[pos];
            pos++;
            if (label == 0xF9) {  // Graphic Control Extension
                if (pos >= len) return fail(out_error, "GIF: truncated graphic control extension");
                const unsigned char sub_block_size = data[pos];
                if (sub_block_size != 4 || pos + 1 + 4 > len) return fail(out_error, "GIF: malformed graphic control extension");
                const unsigned char gce_packed = data[pos + 1];
                const unsigned char trans_idx = data[pos + 1 + 3];
                if (gce_packed & 0x01) transparent_index = trans_idx;
                pos += 1 + sub_block_size;
                const unsigned char terminator = pos < len ? data[pos] : 0xFF;
                if (terminator == 0) pos++;
            } else if (!skip_sub_blocks(data, len, &pos)) {
                return fail(out_error, "GIF: truncated extension sub-blocks");
            }
            continue;
        }
        if (block_type != 0x2C) return fail(out_error, "GIF: unexpected block type in stream");
        unsigned char *out = decode_image(data, len, pos, screen_w, screen_h, global_table, global_size, has_global_table,
                                          bg_color_index, transparent_index, out_error);
        if (!out) return NULL;
        *width = screen_w;
        *height = screen_h;
        return out;
    }
}
