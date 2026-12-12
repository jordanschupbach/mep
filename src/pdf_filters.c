#include "pdf_filters.h"

#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "ccitt_codec.h"
#include "deflate.h"
#include "jpeg_codec.h"

static int paeth_predictor(int a, int b, int c) {
    int p = a + b - c;
    int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

// PNG-style predictors (10-15 all select this reversal -- the actual
// per-row filter type, 0-4, is carried in each row's own leading byte,
// same convention png_codec.c's unfilter uses for real PNG IDAT data).
static bool unfilter_png(StrView inflated, int columns, int colors, int bpc, Str *out) {
    // colors * bpc as the int multiply wraps (absurd /Colors and
    // /BitsPerComponent values overflow it), without the overflow.
    int bpp = (int)((unsigned)colors * (unsigned)bpc) / 8;
    if (bpp < 1) bpp = 1;
    size_t row_bits = (size_t)columns * (size_t)colors * (size_t)bpc;
    size_t row_bytes = (row_bits + 7) / 8;
    if (row_bytes == 0) return false;
    size_t stride = row_bytes + 1;
    if (inflated.len % stride != 0) return false;
    size_t rows = inflated.len / stride;
    if (rows == 0) {
        // Nothing to unfilter -- and a row length an absurd /Columns
        // made too large to allocate must not be allocated for nothing.
        str_clear(out);
        return true;
    }

    unsigned char *dst = (unsigned char *)xcalloc(row_bytes * rows + 1, 1);
    const unsigned char *src = (const unsigned char *)inflated.ptr;
    unsigned char *prior = (unsigned char *)xcalloc(row_bytes, 1);
    for (size_t y = 0; y < rows; ++y) {
        unsigned char filter_type = src[0];
        const unsigned char *filt = src + 1;
        unsigned char *row_out = dst + y * row_bytes;
        for (size_t x = 0; x < row_bytes; ++x) {
            int a = x >= (size_t)bpp ? row_out[x - (size_t)bpp] : 0;
            int b = prior[x];
            int c = x >= (size_t)bpp ? prior[x - (size_t)bpp] : 0;
            int value;
            switch (filter_type) {
                case 0:
                    value = filt[x];
                    break;
                case 1:
                    value = filt[x] + a;
                    break;
                case 2:
                    value = filt[x] + b;
                    break;
                case 3:
                    value = filt[x] + (a + b) / 2;
                    break;
                case 4:
                    value = filt[x] + paeth_predictor(a, b, c);
                    break;
                default:
                    free(prior);
                    free(dst);
                    return false;  // unrecognized filter type: caller falls back to no-predictor output
            }
            row_out[x] = (unsigned char)(value & 0xFF);
        }
        memcpy(prior, row_out, row_bytes);
        src += stride;
    }
    free(prior);
    str_set(out, sv_make((const char *)dst, row_bytes * rows));
    free(dst);
    return true;
}

// TIFF predictor 2: horizontal differencing per component, no per-row
// tag byte -- each sample (bpc-wide) is the previous same-component
// sample's value plus a delta. Only 8-bit-per-component is handled
// (the overwhelming common case for PDF image/xref-stream data); other
// bit depths are tolerated as a no-op passthrough rather than a hard
// failure.
static bool unfilter_tiff(StrView inflated, int columns, int colors, int bpc, Str *out) {
    if (bpc != 8) {
        str_set(out, inflated);
        return true;
    }
    int bpp = colors > 1 ? colors : 1;
    size_t row_bytes = (size_t)columns * (size_t)colors;
    if (row_bytes == 0 || inflated.len % row_bytes != 0) {
        str_set(out, inflated);
        return true;
    }
    size_t rows = inflated.len / row_bytes;
    unsigned char *dst_all = (unsigned char *)xmalloc(inflated.len + 1);
    for (size_t y = 0; y < rows; ++y) {
        const unsigned char *src = (const unsigned char *)inflated.ptr + y * row_bytes;
        unsigned char *dst = dst_all + y * row_bytes;
        for (size_t x = 0; x < row_bytes; ++x) {
            int left = x >= (size_t)bpp ? dst[x - (size_t)bpp] : 0;
            dst[x] = (unsigned char)((src[x] + left) & 0xFF);
        }
    }
    str_set(out, sv_make((const char *)dst_all, inflated.len));
    free(dst_all);
    return true;
}

// Shared by FlateDecode and LZWDecode -- both can carry a `/Predictor`
// in decode_parms (spec Table 8). Always succeeds in the sense of
// leaving the bytes usable: an unrecognized predictor value or
// inconsistent row-length math is tolerated by leaving the bytes as the
// plain (unpredicted) bytes, matching this codebase's "skip bad
// content" convention.
static void apply_predictor_if_any(const PdfObj *decode_parms, Str *inout) {
    long long predictor = 1;
    if (decode_parms) {
        const PdfObj *p = pdf_obj_find(decode_parms, "Predictor");
        if (p) predictor = pdf_obj_as_int(p, 1);
    }
    if (predictor <= 1) return;

    int columns = 1, colors = 1, bpc = 8;
    const PdfObj *c = pdf_obj_find(decode_parms, "Columns");
    if (c) columns = (int)pdf_obj_as_int(c, 1);
    c = pdf_obj_find(decode_parms, "Colors");
    if (c) colors = (int)pdf_obj_as_int(c, 1);
    c = pdf_obj_find(decode_parms, "BitsPerComponent");
    if (c) bpc = (int)pdf_obj_as_int(c, 8);

    Str unfiltered = STR_INIT;
    bool ok = predictor == 2 ? unfilter_tiff(str_view(inout), columns, colors, bpc, &unfiltered)
                             : unfilter_png(str_view(inout), columns, colors, bpc, &unfiltered);
    if (ok) {
        str_free(inout);
        *inout = unfiltered;
    } else {
        str_free(&unfiltered);
    }
}

// PDF's own LZW variant (spec 7.4.4.2): MSB-first variable-width codes,
// 9 bits growing to 12 as the dictionary fills, code 256 = Clear table,
// code 257 = EOD. `early_change` (default true) makes the code width
// grow one code earlier than the dictionary size would strictly demand
// -- the de facto standard behavior inherited from TIFF's original (and
// famously off-by-one) LZW implementation, which is why PDF's own
// default for this parameter is 1/true.
typedef struct LzwBitReader {
    const unsigned char *data;
    size_t len;
    size_t bit_pos;
} LzwBitReader;

// Returns -1 at end of input.
static int lzw_read_code(LzwBitReader *r, int width) {
    int value = 0;
    for (int i = 0; i < width; ++i) {
        size_t byte_index = r->bit_pos / 8;
        if (byte_index >= r->len) return -1;
        int bit = (r->data[byte_index] >> (7 - (r->bit_pos % 8))) & 1;
        value = (value << 1) | bit;
        ++r->bit_pos;
    }
    return value;
}

// The dictionary, as prefix links: entry i is entry prefix[i]'s bytes
// followed by last[i], len[i] bytes in all. Codes are at most 12 bits, so
// only the first 4096 entries can ever be named; the table's logical size
// keeps counting past that (a stream with no Clear keeps adding entries)
// without storing what no code can reach.
#define LZW_MAX_ENTRIES 4096

typedef struct LzwTable {
    int prefix[LZW_MAX_ENTRIES];
    unsigned char last[LZW_MAX_ENTRIES];
    unsigned char first[LZW_MAX_ENTRIES];
    int len[LZW_MAX_ENTRIES];
    size_t size;  // logical entry count, 256/257 (Clear/EOD placeholders) included
} LzwTable;

static void lzw_reset_table(LzwTable *t) {
    for (int i = 0; i < 256; ++i) {
        t->prefix[i] = -1;
        t->last[i] = (unsigned char)i;
        t->first[i] = (unsigned char)i;
        t->len[i] = 1;
    }
    t->len[256] = t->len[257] = 0;  // 256: Clear, 257: EOD (placeholders, never indexed as data)
    t->size = 258;
}

// Appends entry `code`'s bytes to `out`.
static void lzw_append_entry(const LzwTable *t, int code, Str *out) {
    size_t n = (size_t)t->len[code];
    size_t at = out->len;
    str_reserve(out, at + n);
    out->len = at + n;
    out->ptr[out->len] = '\0';
    for (int c = code; c >= 0; c = t->prefix[c]) out->ptr[at + (size_t)t->len[c] - 1] = (char)t->last[c];
}

// Adds entry `prefix` + `byte`.
static void lzw_push(LzwTable *t, int prefix, unsigned char byte) {
    if (t->size < LZW_MAX_ENTRIES) {
        t->prefix[t->size] = prefix;
        t->last[t->size] = byte;
        t->first[t->size] = t->first[prefix];
        t->len[t->size] = t->len[prefix] + 1;
    }
    ++t->size;
}

static bool lzw_decode_core(StrView raw, bool early_change, Str *out) {
    str_clear(out);
    LzwBitReader reader = {(const unsigned char *)raw.ptr, raw.len, 0};
    LzwTable *table = (LzwTable *)xmalloc(sizeof *table);
    lzw_reset_table(table);

    int code_width = 9;
    int prev = -1;  // the previous code's entry, -1 for none
    bool ok = true;
    while (true) {
        int code = lzw_read_code(&reader, code_width);
        if (code < 0 || code == 257) break;  // EOD or ran out of input
        if (code == 256) {
            lzw_reset_table(table);
            code_width = 9;
            prev = -1;
            continue;
        }
        int entry;
        if ((size_t)code < table->size && (code < 256 || code >= 258)) {
            entry = code;
            if (prev >= 0) lzw_push(table, prev, table->first[entry]);
        } else if ((size_t)code == table->size && prev >= 0) {
            // The classic "KwKwK" special case: prev + prev[0], which is
            // exactly the entry about to be added.
            lzw_push(table, prev, table->first[prev]);
            entry = code;
        } else {
            ok = false;  // corrupt stream: code references a not-yet-defined entry
            break;
        }
        lzw_append_entry(table, entry, out);
        prev = entry;
        if (table->size >= 4096) continue;  // spec requires a Clear before code 4095 overflows; tolerate one that doesn't
        size_t bump = early_change ? (size_t)(1 << code_width) - 1 : (size_t)(1 << code_width);
        if (table->size == bump && code_width < 12) ++code_width;
    }
    free(table);
    return ok;
}

bool pdffilter_flate_decode(StrView raw, const PdfObj *decode_parms, Str *out) {
    Str inflated = STR_INIT;
    if (!deflate_inflate_zlib((const unsigned char *)raw.ptr, raw.len, &inflated)) {
        str_free(&inflated);
        return false;
    }
    apply_predictor_if_any(decode_parms, &inflated);
    str_free(out);
    *out = inflated;
    return true;
}

bool pdffilter_ascii_hex_decode(StrView raw, Str *out) {
    Str res = STR_INIT;
    int hi = -1;
    for (size_t i = 0; i < raw.len; ++i) {
        unsigned char c = (unsigned char)raw.ptr[i];
        if (c == '>') break;
        int v;
        if (c >= '0' && c <= '9')
            v = c - '0';
        else if (c >= 'a' && c <= 'f')
            v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            v = c - 'A' + 10;
        else
            continue;  // whitespace/garbage: skip, matches pdf_object.c's own hex-string tolerance
        if (hi < 0) {
            hi = v;
        } else {
            str_push(&res, (char)((hi << 4) | v));
            hi = -1;
        }
    }
    if (hi >= 0) str_push(&res, (char)(hi << 4));
    str_free(out);
    *out = res;
    return true;
}

bool pdffilter_ascii85_decode(StrView raw, Str *out) {
    Str res = STR_INIT;
    unsigned char group[5];
    int group_len = 0;
    for (size_t i = 0; i < raw.len; ++i) {
        unsigned char c = (unsigned char)raw.ptr[i];
        if (c == '~') break;  // "~>" terminator
        if (c == 'z' && group_len == 0) {
            str_append_n(&res, "\0\0\0\0", 4);
            continue;
        }
        if (c < '!' || c > 'u') continue;  // whitespace/garbage: skip
        group[group_len++] = (unsigned char)(c - '!');
        if (group_len == 5) {
            unsigned long value = 0;
            for (int i2 = 0; i2 < 5; ++i2) value = value * 85 + group[i2];
            str_push(&res, (char)((value >> 24) & 0xFF));
            str_push(&res, (char)((value >> 16) & 0xFF));
            str_push(&res, (char)((value >> 8) & 0xFF));
            str_push(&res, (char)(value & 0xFF));
            group_len = 0;
        }
    }
    if (group_len > 0) {
        int missing = 5 - group_len;
        for (int i2 = group_len; i2 < 5; ++i2) group[i2] = 84;  // pad with the highest-value digit, per spec
        unsigned long value = 0;
        for (int i2 = 0; i2 < 5; ++i2) value = value * 85 + group[i2];
        char bytes[4] = {(char)((value >> 24) & 0xFF), (char)((value >> 16) & 0xFF), (char)((value >> 8) & 0xFF),
                         (char)(value & 0xFF)};
        str_append_n(&res, bytes, (size_t)(4 - missing));
    }
    str_free(out);
    *out = res;
    return true;
}

bool pdffilter_run_length_decode(StrView raw, Str *out) {
    Str res = STR_INIT;
    size_t pos = 0;
    while (pos < raw.len) {
        unsigned char length = (unsigned char)raw.ptr[pos];
        ++pos;
        if (length == 128) break;  // EOD
        if (length < 128) {
            size_t count = (size_t)length + 1;
            size_t avail = count < raw.len - pos ? count : raw.len - pos;
            str_append_n(&res, raw.ptr + pos, avail);
            pos += avail;
        } else {
            if (pos >= raw.len) break;
            size_t count = 257 - (size_t)length;
            for (size_t k = 0; k < count; ++k) str_push(&res, raw.ptr[pos]);
            ++pos;
        }
    }
    str_free(out);
    *out = res;
    return true;
}

bool pdffilter_lzw_decode(StrView raw, const PdfObj *decode_parms, Str *out) {
    bool early_change = true;
    if (decode_parms) {
        const PdfObj *ec = pdf_obj_find(decode_parms, "EarlyChange");
        if (ec) early_change = pdf_obj_as_int(ec, 1) != 0;
    }
    Str decoded = STR_INIT;
    if (!lzw_decode_core(raw, early_change, &decoded)) {
        str_free(&decoded);
        return false;
    }
    apply_predictor_if_any(decode_parms, &decoded);
    str_free(out);
    *out = decoded;
    return true;
}

bool pdffilter_dct_decode(StrView raw, Str *out_rgba, int *out_width, int *out_height) {
    Str error = STR_INIT;
    unsigned char *rgba = jpeg_decode((const unsigned char *)raw.ptr, raw.len, out_width, out_height, &error);
    str_free(&error);
    if (!rgba) return false;
    str_set(out_rgba, sv_make((const char *)rgba, (size_t)*out_width * (size_t)*out_height * 4));
    free(rgba);
    return true;
}

bool pdffilter_ccitt_fax_decode(StrView raw, const PdfObj *decode_parms, int rows_fallback, Str *out) {
    CcittParams p = CCITT_PARAMS_INIT;
    p.rows = rows_fallback > 0 ? rows_fallback : 0;
    if (decode_parms) {
        const PdfObj *v = pdf_obj_find(decode_parms, "K");
        if (v) p.k = (int)pdf_obj_as_int(v, 0);
        v = pdf_obj_find(decode_parms, "Columns");
        if (v) p.columns = (int)pdf_obj_as_int(v, 1728);
        v = pdf_obj_find(decode_parms, "Rows");
        if (v) {
            int rows = (int)pdf_obj_as_int(v, 0);
            if (rows > 0) p.rows = rows;
        }
        v = pdf_obj_find(decode_parms, "BlackIs1");
        if (v) p.black_is_1 = v->type == PDF_BOOL && v->bool_val;
        v = pdf_obj_find(decode_parms, "EncodedByteAlign");
        if (v) p.byte_align = v->type == PDF_BOOL && v->bool_val;
    }
    int rows_out = 0;
    Str res = STR_INIT;
    bool ok = ccitt_decode(raw, &p, &res, &rows_out);
    str_free(out);
    *out = res;
    return ok;
}

// The `index`th stage's /DecodeParms dict, or NULL.
static const PdfObj *parms_for(const PdfObj *parms, size_t index) {
    if (!parms) return NULL;
    if (pdf_obj_is_dict(parms)) return index == 0 ? parms : NULL;
    if (pdf_obj_is_array(parms) && index < parms->array_val.len) {
        const PdfObj *p = &parms->array_val.items[index];
        return pdf_obj_is_dict(p) ? p : NULL;
    }
    return NULL;
}

bool pdffilter_decode_stream(StrView raw, const PdfObj *stream_dict, Str *out) {
    str_set(out, raw);
    if (!stream_dict) return true;
    const PdfObj *filter = pdf_obj_find(stream_dict, "Filter");
    if (!filter) return true;

    // The filter names, borrowed from `filter`.
    const PdfObj *single = NULL;
    size_t count = 0;
    if (pdf_obj_is_name(filter)) {
        single = filter;
        count = 1;
    } else if (pdf_obj_is_array(filter)) {
        count = filter->array_val.len;
    }

    const PdfObj *parms = pdf_obj_find(stream_dict, "DecodeParms");
    for (size_t i = 0; i < count; ++i) {
        const PdfObj *name_obj = single ? single : &filter->array_val.items[i];
        StrView name = pdf_obj_as_sv(name_obj, SV_LIT(""));
        const PdfObj *dp = parms_for(parms, i);
        Str stage_out = STR_INIT;
        bool failed = false;
        if (sv_eq_cstr(name, "FlateDecode") || sv_eq_cstr(name, "Fl")) {
            failed = !pdffilter_flate_decode(str_view(out), dp, &stage_out);
        } else if (sv_eq_cstr(name, "ASCIIHexDecode") || sv_eq_cstr(name, "AHx")) {
            pdffilter_ascii_hex_decode(str_view(out), &stage_out);
        } else if (sv_eq_cstr(name, "ASCII85Decode") || sv_eq_cstr(name, "A85")) {
            pdffilter_ascii85_decode(str_view(out), &stage_out);
        } else if (sv_eq_cstr(name, "RunLengthDecode") || sv_eq_cstr(name, "RL")) {
            pdffilter_run_length_decode(str_view(out), &stage_out);
        } else if (sv_eq_cstr(name, "LZWDecode") || sv_eq_cstr(name, "LZW")) {
            failed = !pdffilter_lzw_decode(str_view(out), dp, &stage_out);
        } else if (sv_eq_cstr(name, "CCITTFaxDecode") || sv_eq_cstr(name, "CCF")) {
            // /Rows is optional; the image's own /Height is the
            // fallback, and this dict is that image's dict.
            long long height = 0;
            const PdfObj *h = pdf_obj_find(stream_dict, "Height");
            if (h)
                height = pdf_obj_as_int(h, 0);
            else if ((h = pdf_obj_find(stream_dict, "H")) != NULL)
                height = pdf_obj_as_int(h, 0);
            failed = !pdffilter_ccitt_fax_decode(str_view(out), dp, (int)height, &stage_out);
        } else if (sv_eq_cstr(name, "DCTDecode") || sv_eq_cstr(name, "DCT") || sv_eq_cstr(name, "JBIG2Decode") ||
                   sv_eq_cstr(name, "JPXDecode")) {
            return false;  // image-format filters: see this function's own doc comment
        } else {
            str_set(&stage_out, str_view(out));  // unrecognized filter: tolerate, pass through unchanged
        }
        if (failed) {
            str_free(&stage_out);
            return false;
        }
        str_free(out);
        *out = stage_out;
    }
    return true;
}
