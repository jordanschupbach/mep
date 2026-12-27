#include "png_codec.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "deflate.h"

static const unsigned char kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};

static uint32_t read_u32be(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void write_u32be(Str *s, uint32_t v) {
    str_push(s, (char)((v >> 24) & 0xFF));
    str_push(s, (char)((v >> 16) & 0xFF));
    str_push(s, (char)((v >> 8) & 0xFF));
    str_push(s, (char)(v & 0xFF));
}

static int iabs(int v) { return v < 0 ? -v : v; }

static int paeth_predictor(int a, int b, int c) {
    const int p = a + b - c;
    const int pa = iabs(p - a), pb = iabs(p - b), pc = iabs(p - c);
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

// -- Decode -----------------------------------------------------------------------------

// Number of samples (channel values) per pixel, for each PNG color type.
static int channels_for_color_type(int color_type) {
    switch (color_type) {
    case 0: return 1;  // grayscale
    case 2: return 3;  // truecolor
    case 3: return 1;  // indexed
    case 4: return 2;  // grayscale + alpha
    case 6: return 4;  // truecolor + alpha
    default: return -1;
    }
}

bool png_unfilter_row(int type, const unsigned char *filt, const unsigned char *prior, size_t n, size_t bpp,
                      unsigned char *out) {
    const size_t lead = n < bpp ? n : bpp;  // no pixel to the left
    switch (type) {
    case 0:
        if (n) memcpy(out, filt, n);
        return true;
    case 1:
        if (lead) memcpy(out, filt, lead);
        for (size_t x = lead; x < n; x++) out[x] = (unsigned char)(filt[x] + out[x - bpp]);
        return true;
    case 2:
        for (size_t x = 0; x < n; x++) out[x] = (unsigned char)(filt[x] + prior[x]);
        return true;
    case 3:
        for (size_t x = 0; x < lead; x++) out[x] = (unsigned char)(filt[x] + prior[x] / 2);
        for (size_t x = lead; x < n; x++) out[x] = (unsigned char)(filt[x] + (out[x - bpp] + prior[x]) / 2);
        return true;
    case 4:
        for (size_t x = 0; x < lead; x++) out[x] = (unsigned char)(filt[x] + prior[x]);
        for (size_t x = lead; x < n; x++)
            out[x] = (unsigned char)(filt[x] + paeth_predictor(out[x - bpp], prior[x], prior[x - bpp]));
        return true;
    default: return false;
    }
}

// Reverses the per-scanline filtering (PNG spec section 6), producing the
// unfiltered "raw" byte stream (still bit-packed per bit_depth, not yet
// expanded to samples) in a malloc'd buffer of row_bytes * height bytes.
static unsigned char *unfilter(const Str *inflated, int width, int height, int channels, int bit_depth,
                               const char **error) {
    int bpp = (channels * bit_depth) / 8;
    if (bpp < 1) bpp = 1;
    const size_t row_bits = (size_t)width * (size_t)channels * (size_t)bit_depth;
    const size_t row_bytes = (row_bits + 7) / 8;
    const size_t expected = (row_bytes + 1) * (size_t)height;
    if (inflated->len < expected) {
        *error = "PNG: truncated pixel data";
        return NULL;
    }
    unsigned char *raw = (unsigned char *)xcalloc(row_bytes * (size_t)height + 1, 1);
    unsigned char *zeros = (unsigned char *)xcalloc(row_bytes + 1, 1);
    const unsigned char *src = (const unsigned char *)inflated->ptr;
    const unsigned char *prior = zeros;
    for (int y = 0; y < height; y++) {
        unsigned char *out = raw + (size_t)y * row_bytes;
        if (!png_unfilter_row(src[0], src + 1, prior, row_bytes, (size_t)bpp, out)) {
            *error = "PNG: invalid scanline filter type";
            free(zeros);
            free(raw);
            return NULL;
        }
        prior = out;
        src += 1 + row_bytes;
    }
    free(zeros);
    return raw;
}

// Reads `bit_depth`-wide sample `index` (0-based, MSB-first packing within
// each byte, per PNG spec 7.2) out of one scanline's raw bytes.
static unsigned sample(const unsigned char *row, int bit_depth, size_t index) {
    if (bit_depth == 8) return row[index];
    if (bit_depth == 16) return row[index * 2];  // high byte only -- matches stb_image's 16-bit-per-channel truncation to 8
    const size_t bit_off = index * (size_t)bit_depth;
    const size_t byte_off = bit_off / 8;
    const int shift = 8 - bit_depth - (int)(bit_off % 8);
    const unsigned mask = (1u << bit_depth) - 1u;
    return (row[byte_off] >> shift) & mask;
}

// Scales a `bit_depth`-wide sample up to a full 0-255 byte (exact
// bit-replication scaling, e.g. 1-bit 0/1 -> 0/255, matching PNG's own
// spec-recommended approach for sub-8-bit grayscale).
static unsigned char scale(unsigned val, int bit_depth) {
    if (bit_depth >= 8) return (unsigned char)val;
    const unsigned max_val = (1u << bit_depth) - 1u;
    return (unsigned char)((val * 255u) / max_val);
}

static unsigned char *decode_fail(Str *out_error, const char *msg) {
    if (out_error) str_set(out_error, sv_from_cstr(msg));
    return NULL;
}

unsigned char *png_decode(const unsigned char *data, size_t len, int *width, int *height, Str *out_error) {
    if (len < 8 || memcmp(data, kSignature, 8) != 0) return decode_fail(out_error, "not a PNG file");
    size_t pos = 8;
    bool have_ihdr = false;
    int w = 0, h = 0, bit_depth = 0, color_type = 0, interlace = 0;
    StrView palette = {NULL, 0};  // RGB triples (a view into `data`)
    StrView trns = {NULL, 0};     // per-palette-entry alpha (indexed) or a single transparent value (gray/truecolor)
    bool have_trns = false;
    Str idat = STR_INIT;
    while (pos + 8 <= len) {
        const uint32_t clen = read_u32be(data + pos);
        if (pos + 8 + clen + 4 > len) {
            str_free(&idat);
            return decode_fail(out_error, "PNG: truncated chunk");
        }
        const StrView ctype = sv_make((const char *)data + pos + 4, 4);
        const unsigned char *cdata = data + pos + 8;
        if (sv_eq(ctype, SV_LIT("IHDR"))) {
            const char *bad = NULL;
            if (clen < 13) {
                bad = "PNG: malformed IHDR";
            } else {
                w = (int)read_u32be(cdata);
                h = (int)read_u32be(cdata + 4);
                bit_depth = cdata[8];
                color_type = cdata[9];
                interlace = cdata[12];
                have_ihdr = true;
                if (w <= 0 || h <= 0) bad = "PNG: invalid dimensions";
                else if (interlace != 0) bad = "PNG: interlaced (Adam7) images aren't supported";
                // Not in the C++ this replaces, which divided by zero (and
                // read past its row buffer) on any other depth.
                else if (bit_depth != 1 && bit_depth != 2 && bit_depth != 4 && bit_depth != 8 && bit_depth != 16)
                    bad = "PNG: invalid bit depth";
            }
            if (bad) {
                str_free(&idat);
                return decode_fail(out_error, bad);
            }
        } else if (sv_eq(ctype, SV_LIT("PLTE"))) {
            palette = sv_make((const char *)cdata, clen);
        } else if (sv_eq(ctype, SV_LIT("tRNS"))) {
            trns = sv_make((const char *)cdata, clen);
            have_trns = true;
        } else if (sv_eq(ctype, SV_LIT("IDAT"))) {
            str_append_n(&idat, (const char *)cdata, clen);
        } else if (sv_eq(ctype, SV_LIT("IEND"))) {
            pos += 8 + clen + 4;
            break;
        }
        pos += 8 + clen + 4;
    }
    if (!have_ihdr) {
        str_free(&idat);
        return decode_fail(out_error, "PNG: missing IHDR");
    }
    if (idat.len == 0) {
        str_free(&idat);
        return decode_fail(out_error, "PNG: missing IDAT");
    }
    const int channels = channels_for_color_type(color_type);
    if (channels < 0) {
        str_free(&idat);
        return decode_fail(out_error, "unsupported PNG color type");
    }
    if (color_type == 3 && palette.len == 0) {
        str_free(&idat);
        return decode_fail(out_error, "PNG: indexed color image with no PLTE chunk");
    }
    Str inflated = STR_INIT;
    const bool inflated_ok = deflate_inflate_zlib((const unsigned char *)idat.ptr, idat.len, &inflated);
    str_free(&idat);
    if (!inflated_ok) {
        str_free(&inflated);
        return decode_fail(out_error, "PNG: failed to decompress IDAT (corrupt or unsupported zlib stream)");
    }
    const char *uerr = NULL;
    unsigned char *raw = unfilter(&inflated, w, h, channels, bit_depth, &uerr);
    str_free(&inflated);
    if (!raw) return decode_fail(out_error, uerr);
    const size_t row_bits = (size_t)w * (size_t)channels * (size_t)bit_depth;
    const size_t row_bytes = (row_bits + 7) / 8;
    // Plain malloc, not xmalloc: an absurd size is "out of memory", not an abort.
    unsigned char *out = (unsigned char *)malloc((size_t)w * (size_t)h * 4);
    if (!out) {
        free(raw);
        return decode_fail(out_error, "PNG: out of memory");
    }
    const unsigned char *tr = (const unsigned char *)trns.ptr;
    // tRNS's single-transparent-value form (color types 0/2 only): PNG
    // stores this as 16-bit sample(s) regardless of the image's own bit
    // depth (spec 11.3.2.1).
    const bool gray_trns_set = have_trns && color_type == 0 && trns.len >= 2;
    const unsigned gray_trns_val = gray_trns_set ? (((unsigned)tr[0] << 8) | tr[1]) : 0;
    const bool rgb_trns_set = have_trns && color_type == 2 && trns.len >= 6;
    const unsigned r_trns = rgb_trns_set ? (((unsigned)tr[0] << 8) | tr[1]) : 0;
    const unsigned g_trns = rgb_trns_set ? (((unsigned)tr[2] << 8) | tr[3]) : 0;
    const unsigned b_trns = rgb_trns_set ? (((unsigned)tr[4] << 8) | tr[5]) : 0;
    const unsigned char *pal = (const unsigned char *)palette.ptr;
    for (int y = 0; y < h; y++) {
        const unsigned char *row = raw + (size_t)y * row_bytes;
        unsigned char *dst = out + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; x++) {
            unsigned char r = 0, g = 0, b = 0, a = 255;
            switch (color_type) {
            case 0: {  // grayscale
                const unsigned raw_gray = sample(row, bit_depth, (size_t)x);
                const unsigned char gray = scale(raw_gray, bit_depth);
                r = g = b = gray;
                const unsigned full_val =
                    bit_depth == 16 ? (((unsigned)row[(size_t)x * 2] << 8) | row[(size_t)x * 2 + 1]) : raw_gray;
                if (gray_trns_set && full_val == gray_trns_val) a = 0;
                break;
            }
            case 2: {  // truecolor
                const size_t base = (size_t)x * 3;
                const unsigned rv = sample(row, bit_depth, base), gv = sample(row, bit_depth, base + 1),
                               bv = sample(row, bit_depth, base + 2);
                r = scale(rv, bit_depth);
                g = scale(gv, bit_depth);
                b = scale(bv, bit_depth);
                if (rgb_trns_set) {
                    const unsigned fr = bit_depth == 16 ? (((unsigned)row[base * 2] << 8) | row[base * 2 + 1]) : rv;
                    const unsigned fg =
                        bit_depth == 16 ? (((unsigned)row[(base + 1) * 2] << 8) | row[(base + 1) * 2 + 1]) : gv;
                    const unsigned fb =
                        bit_depth == 16 ? (((unsigned)row[(base + 2) * 2] << 8) | row[(base + 2) * 2 + 1]) : bv;
                    if (fr == r_trns && fg == g_trns && fb == b_trns) a = 0;
                }
                break;
            }
            case 3: {  // indexed
                const unsigned idx = sample(row, bit_depth, (size_t)x);
                if (idx * 3 + 2 < palette.len) {
                    r = pal[idx * 3];
                    g = pal[idx * 3 + 1];
                    b = pal[idx * 3 + 2];
                }
                a = (have_trns && idx < trns.len) ? tr[idx] : 255;
                break;
            }
            case 4: {  // grayscale + alpha
                const size_t base = (size_t)x * 2;
                r = g = b = scale(sample(row, bit_depth, base), bit_depth);
                a = scale(sample(row, bit_depth, base + 1), bit_depth);
                break;
            }
            case 6: {  // truecolor + alpha
                const size_t base = (size_t)x * 4;
                r = scale(sample(row, bit_depth, base), bit_depth);
                g = scale(sample(row, bit_depth, base + 1), bit_depth);
                b = scale(sample(row, bit_depth, base + 2), bit_depth);
                a = scale(sample(row, bit_depth, base + 3), bit_depth);
                break;
            }
            default: break;
            }
            dst[x * 4 + 0] = r;
            dst[x * 4 + 1] = g;
            dst[x * 4 + 2] = b;
            dst[x * 4 + 3] = a;
        }
    }
    free(raw);
    *width = w;
    *height = h;
    return out;
}

// -- Encode -------------------------------------------------------------------------------

// PNG color type for a given component count (see png_codec.h on the 4
// supported `comp` values) -- always 8 bits/channel, no palette, matching
// every real call site's plain RGBA8 buffers.
static int color_type_for_comp(int comp) {
    switch (comp) {
    case 1: return 0;
    case 2: return 4;
    case 3: return 2;
    case 4: return 6;
    default: return -1;
    }
}

static void write_chunk(Str *out, const char *type, StrView data) {
    write_u32be(out, (uint32_t)data.len);
    const size_t start = out->len;
    str_append_n(out, type, 4);
    str_append(out, data);
    const uint32_t crc = deflate_crc32(0, (const unsigned char *)out->ptr + start, out->len - start);
    write_u32be(out, crc);
}

static long filtered_score(const unsigned char *bytes, size_t n) {
    long score = 0;
    for (size_t x = 0; x < n; x++) score += iabs((int)(signed char)bytes[x]);
    return score;
}

// The Paeth predictor, free of branches so the loop over a row vectorizes.
static inline unsigned char paeth_byte(short a, short b, short c) {
    const short pb_ = (short)(a - c), pa_ = (short)(b - c), pc_ = (short)(pa_ + pb_);
    const short pa = pa_ < 0 ? (short)-pa_ : pa_, pb = pb_ < 0 ? (short)-pb_ : pb_, pc = pc_ < 0 ? (short)-pc_ : pc_;
    const short bc = pb <= pc ? b : c;
    return (unsigned char)(((pa <= pb) & (pa <= pc)) ? a : bc);
}

static void filter_row(int type, const unsigned char *restrict row, const unsigned char *restrict prior, size_t n,
                       size_t bpp, unsigned char *restrict out) {
    const size_t lead = n < bpp ? n : bpp;  // no pixel to the left
    switch (type) {
    case 0: memcpy(out, row, n); break;
    case 1:
        memcpy(out, row, lead);
        for (size_t x = lead; x < n; x++) out[x] = (unsigned char)(row[x] - row[x - bpp]);
        break;
    case 2:
        for (size_t x = 0; x < n; x++) out[x] = (unsigned char)(row[x] - prior[x]);
        break;
    case 3:
        for (size_t x = 0; x < lead; x++) out[x] = (unsigned char)(row[x] - prior[x] / 2);
        for (size_t x = lead; x < n; x++) out[x] = (unsigned char)(row[x] - (row[x - bpp] + prior[x]) / 2);
        break;
    default:
        for (size_t x = 0; x < lead; x++) out[x] = (unsigned char)(row[x] - prior[x]);
        for (size_t x = lead; x < n; x++)
            out[x] = (unsigned char)(row[x] - paeth_byte(row[x - bpp], prior[x], prior[x - bpp]));
        break;
    }
}

void png_encode(int width, int height, int comp, const unsigned char *pixels, int stride_bytes, Str *out) {
    if (width <= 0 || height <= 0 || pixels == NULL) return;
    const int color_type = color_type_for_comp(comp);
    if (color_type < 0) return;
    const int bpp = comp;  // 8 bits/channel always
    const size_t row_bytes = (size_t)width * (size_t)comp;
    Str filtered = STR_INIT;
    str_reserve(&filtered, (size_t)height * (row_bytes + 1));
    unsigned char *candidate = (unsigned char *)xmalloc(row_bytes + 1);
    unsigned char *best = (unsigned char *)xmalloc(row_bytes + 1);
    unsigned char *zeros = (unsigned char *)xcalloc(row_bytes, 1);
    const unsigned char *prior = zeros;
    for (int y = 0; y < height; y++) {
        const unsigned char *row = pixels + (size_t)y * (size_t)stride_bytes;
        // Per scanline, whichever of PNG's 5 filter types minimizes the sum
        // of absolute (signed) filtered-byte values -- the standard "minimum
        // sum of absolute differences" heuristic real encoders (including
        // libpng's default) use. Each buffer is a filter byte, then the row.
        long best_score = -1;
        for (int type = 0; type < 5; type++) {
            candidate[0] = (unsigned char)type;
            filter_row(type, row, prior, row_bytes, (size_t)bpp, candidate + 1);
            const long score = filtered_score(candidate + 1, row_bytes);
            if (best_score < 0 || score < best_score) {
                best_score = score;
                unsigned char *swap = best;
                best = candidate;
                candidate = swap;
            }
        }
        str_append_n(&filtered, (const char *)best, row_bytes + 1);
        prior = row;
    }
    free(best);
    free(candidate);
    free(zeros);
    Str compressed = STR_INIT;
    deflate_zlib((const unsigned char *)str_cstr(&filtered), filtered.len, &compressed);
    str_free(&filtered);
    str_append_n(out, (const char *)kSignature, 8);
    Str ihdr = STR_INIT;
    write_u32be(&ihdr, (uint32_t)width);
    write_u32be(&ihdr, (uint32_t)height);
    str_push(&ihdr, (char)8);  // bit depth
    str_push(&ihdr, (char)color_type);
    str_push(&ihdr, (char)0);  // compression method
    str_push(&ihdr, (char)0);  // filter method
    str_push(&ihdr, (char)0);  // interlace method
    write_chunk(out, "IHDR", str_view(&ihdr));
    write_chunk(out, "IDAT", str_view(&compressed));
    write_chunk(out, "IEND", SV_LIT(""));
    str_free(&ihdr);
    str_free(&compressed);
}
