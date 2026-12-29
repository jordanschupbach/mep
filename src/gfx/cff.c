#include "gfx/cff.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "gfx/rasterizer.h"

static uint16_t u16(const unsigned char *p) { return (uint16_t)((p[0] << 8) | p[1]); }

static void index_free(CffIndex *idx) {
    free(idx->offsets);
    idx->count = 0;
    idx->offsets = NULL;
    idx->data_start = NULL;
}

void cff_font_info_init(CffFontInfo *info) {
    const CffFontInfo init = CFF_FONT_INFO_INIT;
    *info = init;
}

void cff_font_info_free(CffFontInfo *info) {
    index_free(&info->charstrings);
    index_free(&info->global_subrs);
    index_free(&info->strings);
    index_free(&info->local_subrs);
    for (size_t i = 0; i < info->fd_array.len; i++) index_free(&info->fd_array.items[i].local_subrs);
    array_free(&info->fd_array);
    array_free(&info->fd_select);
    array_free(&info->charset);
    array_free(&info->builtin_encoding);
    cff_font_info_init(info);
}

// -- INDEX (CFF spec section 5) -------------------------------------------

// Parses one INDEX starting at `p` (at most `remaining` bytes available).
// On success, *consumed is the INDEX's total byte length (including its
// own count/offSize/offsets header). Returns false only on a truncated/
// malformed INDEX -- an empty INDEX (count 0) is valid and succeeds.
static bool parse_index(const unsigned char *p, size_t remaining, CffIndex *out, size_t *consumed) {
    if (remaining < 2) return false;
    const int count = u16(p);
    if (count == 0) {
        index_free(out);
        *consumed = 2;
        return true;
    }
    if (remaining < 3) return false;
    const uint8_t off_size = p[2];
    if (off_size < 1 || off_size > 4) return false;
    const size_t offsets_start = 3;
    const size_t offsets_bytes = (size_t)(count + 1) * off_size;
    if (remaining < offsets_start + offsets_bytes) return false;

    out->count = count;
    out->offsets = (uint32_t *)xrealloc(out->offsets, xmul((size_t)count + 1, sizeof(uint32_t)));
    for (int i = 0; i <= count; ++i) {
        uint32_t v = 0;
        for (int b = 0; b < off_size; ++b) v = (v << 8) | p[offsets_start + (size_t)i * off_size + (size_t)b];
        if (v == 0) return false;  // offsets are 1-based; 0 is never valid
        out->offsets[i] = v - 1;
    }
    const size_t data_off = offsets_start + offsets_bytes;
    const size_t data_len = out->offsets[count];
    if (remaining < data_off + data_len) return false;
    out->data_start = p + data_off;
    *consumed = data_off + data_len;
    return true;
}

bool cff_get_index_item(const CffIndex *idx, int i, const unsigned char **out_ptr, uint32_t *out_len) {
    if (i < 0 || i >= idx->count || !idx->data_start) return false;
    // parse_index bounds only the last offset; a corrupt INDEX whose
    // offsets aren't monotonic would otherwise hand out an item outside
    // the buffer (or a wrapped length).
    if (idx->offsets[i] > idx->offsets[i + 1] || idx->offsets[i + 1] > idx->offsets[idx->count]) return false;
    *out_ptr = idx->data_start + idx->offsets[i];
    *out_len = idx->offsets[i + 1] - idx->offsets[i];
    return true;
}

// -- DICT (CFF spec section 4) ---------------------------------------------
// Operator keys are the 1-byte operator value, or 1200+XX for the
// 2-byte "escape" operators (12 XX) -- distinguishing e.g. plain `7`
// from `12 7` (FontMatrix) without a second map.

// A parsed DICT: each operator with its operands (a slice of `vals`). An
// operator appearing twice keeps its last operands -- lookups search
// from the end.
typedef struct DictEntry {
    int op;
    size_t start, n;
} DictEntry;

typedef struct Dict {
    struct {
        DictEntry *items;
        size_t len, cap;
    } entries;
    struct {
        double *items;
        size_t len, cap;
    } vals;
} Dict;

static void dict_free(Dict *d) {
    array_free(&d->entries);
    array_free(&d->vals);
}

static double parse_dict_real(const unsigned char *p, size_t len, size_t *ip) {
    struct {
        char *items;
        size_t len, cap;
    } s = {NULL, 0, 0};
    size_t i = *ip;
    bool done = false;
    while (i < len && !done) {
        const uint8_t byte = p[i++];
        for (int half = 0; half < 2; ++half) {
            const int nibble = half == 0 ? (byte >> 4) : (byte & 0xf);
            if (nibble <= 9) {
                array_push(&s, (char)('0' + nibble));
            } else if (nibble == 0xa) {
                array_push(&s, '.');
            } else if (nibble == 0xb) {
                array_push(&s, 'E');
            } else if (nibble == 0xc) {
                array_push(&s, 'E');
                array_push(&s, '-');
            } else if (nibble == 0xe) {
                array_push(&s, '-');
            } else if (nibble == 0xf) {
                done = true;
                break;
            }
            // 0xd: reserved, skip.
        }
    }
    array_push(&s, '\0');
    *ip = i;
    const double v = strtod(s.items, NULL);
    array_free(&s);
    return v;
}

static bool parse_dict(const unsigned char *p, size_t len, Dict *out) {
    size_t operands_start = out->vals.len;
    size_t i = 0;
    while (i < len) {
        const uint8_t b0 = p[i];
        if (b0 <= 21) {
            int op = b0;
            ++i;
            if (b0 == 12) {
                if (i >= len) return false;
                op = 1200 + p[i];
                ++i;
            }
            const DictEntry e = {op, operands_start, out->vals.len - operands_start};
            array_push(&out->entries, e);
            operands_start = out->vals.len;
        } else if (b0 == 28) {
            if (i + 3 > len) return false;
            const int16_t v = (int16_t)((p[i + 1] << 8) | p[i + 2]);
            array_push(&out->vals, (double)v);
            i += 3;
        } else if (b0 == 29) {
            if (i + 5 > len) return false;
            const int32_t v = (int32_t)(((uint32_t)p[i + 1] << 24) | ((uint32_t)p[i + 2] << 16) | ((uint32_t)p[i + 3] << 8) | p[i + 4]);
            array_push(&out->vals, (double)v);
            i += 5;
        } else if (b0 == 30) {
            ++i;
            const double v = parse_dict_real(p, len, &i);
            array_push(&out->vals, v);
        } else if (b0 >= 32 && b0 <= 246) {
            array_push(&out->vals, (double)((int)b0 - 139));
            ++i;
        } else if (b0 >= 247 && b0 <= 250) {
            if (i + 2 > len) return false;
            array_push(&out->vals, (double)((b0 - 247) * 256 + p[i + 1] + 108));
            i += 2;
        } else if (b0 >= 251 && b0 <= 254) {
            if (i + 2 > len) return false;
            array_push(&out->vals, (double)(-(b0 - 251) * 256 - p[i + 1] - 108));
            i += 2;
        } else {
            return false;  // 255: reserved, not used in Top/Private DICTs
        }
    }
    return true;
}

// The operands of `op`, or NULL if the DICT doesn't set it (*n = count).
static const double *dict_get(const Dict *d, int op, size_t *n) {
    for (size_t k = d->entries.len; k-- > 0;) {
        if (d->entries.items[k].op == op) {
            *n = d->entries.items[k].n;
            return d->vals.items + d->entries.items[k].start;
        }
    }
    *n = 0;
    return NULL;
}

// -- charset (CFF spec section 13) -----------------------------------------
// Maps gid -> SID (non-CID) or gid -> CID (CID-keyed); .notdef (gid 0)
// is always SID/CID 0 and isn't stored in the table itself.

static void parse_charset(const unsigned char *data, int data_size, uint32_t offset, int num_glyphs, CffFontInfo *info) {
    // Offsets 0/1/2 mean a predefined charset (ISOAdobe/Expert/
    // ExpertSubset) -- essentially never used by embedded PDF fonts
    // (which always carry a custom charset); left empty, tolerated by
    // Phase 10's CID<->GID mapping via an identity fallback.
    if (offset <= 2 || offset >= (uint32_t)data_size) return;
    array_clear(&info->charset);
    (void)array_push_zeroed(&info->charset, (size_t)num_glyphs);
    uint16_t *out = info->charset.items;
    const unsigned char *p = data + offset;
    const size_t remaining = (size_t)data_size - offset;
    if (remaining < 1) return;
    const uint8_t format = p[0];
    size_t pos = 1;
    int gid = 1;  // gid 0 (.notdef) is implicit
    if (format == 0) {
        while (gid < num_glyphs && pos + 2 <= remaining) {
            out[gid] = u16(p + pos);
            pos += 2;
            ++gid;
        }
    } else if (format == 1 || format == 2) {
        const size_t left_size = format == 1 ? 1 : 2;
        while (gid < num_glyphs && pos + 2 + left_size <= remaining) {
            const uint16_t first = u16(p + pos);
            pos += 2;
            const uint32_t n_left = left_size == 1 ? p[pos] : u16(p + pos);
            pos += left_size;
            for (uint32_t k = 0; k <= n_left && gid < num_glyphs; ++k) out[gid++] = (uint16_t)(first + k);
        }
    }
}

// -- Standard Encoding (CFF spec Appendix B): code -> SID -------------------
// The predefined encoding a CFF font declares by omitting its Encoding
// offset (or writing 0) -- and the one `seac`'s bchar/achar codes are
// always interpreted through, whatever the font's own encoding is.

static const uint16_t kStandardEncodingSid[256] = {
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    // 0-15
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    // 16-31
    1,   2,   3,   4,   5,   6,   7,   8,   9,   10,  11,  12,  13,  14,  15,  16,   // 32-47
    17,  18,  19,  20,  21,  22,  23,  24,  25,  26,  27,  28,  29,  30,  31,  32,   // 48-63
    33,  34,  35,  36,  37,  38,  39,  40,  41,  42,  43,  44,  45,  46,  47,  48,   // 64-79
    49,  50,  51,  52,  53,  54,  55,  56,  57,  58,  59,  60,  61,  62,  63,  64,   // 80-95
    65,  66,  67,  68,  69,  70,  71,  72,  73,  74,  75,  76,  77,  78,  79,  80,   // 96-111
    81,  82,  83,  84,  85,  86,  87,  88,  89,  90,  91,  92,  93,  94,  95,  0,    // 112-127
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    // 128-143
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    // 144-159
    0,   96,  97,  98,  99,  100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110,  // 160-175
    0,   111, 112, 113, 114, 0,   115, 116, 117, 118, 119, 120, 121, 122, 0,   123,  // 176-191
    0,   124, 125, 126, 127, 128, 129, 130, 131, 0,   132, 133, 0,   134, 135, 136,  // 192-207
    137, 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    // 208-223
    0,   138, 0,   139, 0,   0,   0,   0,   140, 141, 142, 143, 0,   0,   0,   0,    // 224-239
    0,   144, 0,   0,   0,   145, 0,   0,   146, 147, 148, 149, 0,   0,   0,   0,    // 240-255
};

// -- Encoding (CFF spec section 12) ----------------------------------------
// Maps code -> GID for a font's own built-in encoding: format 0 (a
// code per glyph, in GID order) or 1 (ranges of consecutive codes),
// either optionally followed (high bit of the format byte) by
// supplements mapping extra codes to glyphs by SID.

static void set_code(CffFontInfo *info, int num_glyphs, int code, int gid) {
    if (code >= 0 && code < 256 && gid >= 0 && gid < num_glyphs) info->builtin_encoding.items[code] = (int16_t)gid;
}

static void parse_encoding(const unsigned char *data, int data_size, uint32_t offset, int num_glyphs, CffFontInfo *info) {
    if (offset >= (uint32_t)data_size) return;
    info->encoding_standard = false;
    array_resize(&info->builtin_encoding, 256);
    for (size_t k = 0; k < 256; k++) info->builtin_encoding.items[k] = -1;
    const unsigned char *p = data + offset;
    const size_t remaining = (size_t)data_size - offset;
    if (remaining < 1) return;
    const uint8_t format = p[0];
    size_t pos = 1;
    if ((format & 0x7f) == 0) {
        if (pos >= remaining) return;
        const int n_codes = p[pos++];
        for (int i = 1; i <= n_codes && pos < remaining; ++i) set_code(info, num_glyphs, p[pos++], i);
    } else if ((format & 0x7f) == 1) {
        if (pos >= remaining) return;
        const int n_ranges = p[pos++];
        int gid = 1;
        for (int r = 0; r < n_ranges && pos + 2 <= remaining; ++r) {
            const int first = p[pos];
            const int n_left = p[pos + 1];
            pos += 2;
            for (int k = 0; k <= n_left; ++k) set_code(info, num_glyphs, first + k, gid++);
        }
    } else {
        return;
    }
    if (format & 0x80) {
        if (pos >= remaining) return;
        const int n_sups = p[pos++];
        for (int i = 0; i < n_sups && pos + 3 <= remaining; ++i) {
            const int code = p[pos];
            const uint16_t sid = u16(p + pos + 1);
            pos += 3;
            for (int gid = 1; gid < (int)info->charset.len; ++gid) {
                if (info->charset.items[gid] == sid) {
                    set_code(info, num_glyphs, code, gid);
                    break;
                }
            }
        }
    }
}

// -- FDSelect (CFF spec section 19) ----------------------------------------

static void parse_fd_select(const unsigned char *data, int data_size, uint32_t offset, int num_glyphs, CffFontInfo *info) {
    array_clear(&info->fd_select);
    (void)array_push_zeroed(&info->fd_select, (size_t)num_glyphs);
    uint8_t *out = info->fd_select.items;
    if (offset >= (uint32_t)data_size) return;
    const unsigned char *p = data + offset;
    const size_t remaining = (size_t)data_size - offset;
    if (remaining < 1) return;
    const uint8_t format = p[0];
    if (format == 0) {
        if (remaining < 1 + (size_t)num_glyphs) return;
        for (int i = 0; i < num_glyphs; ++i) out[i] = p[1 + (size_t)i];
    } else if (format == 3) {
        if (remaining < 3) return;
        const int n_ranges = u16(p + 1);
        size_t pos = 3;
        for (int r = 0; r < n_ranges; ++r) {
            if (pos + 3 > remaining) return;
            const uint16_t first = u16(p + pos);
            const uint8_t fd = p[pos + 2];
            const uint16_t next_first = pos + 5 <= remaining ? u16(p + pos + 3) : (uint16_t)num_glyphs;
            for (int g = first; g < next_first && g < num_glyphs; ++g) out[g] = fd;
            pos += 3;
        }
    }
}

// -- Type2 charstring interpreter ------------------------------------------

static double read_t2_number(const unsigned char *p, size_t *ip) {
    size_t i = *ip;
    const uint8_t b0 = p[i];
    double v;
    if (b0 == 28) {
        v = (int16_t)((p[i + 1] << 8) | p[i + 2]);
        i += 3;
    } else if (b0 >= 32 && b0 <= 246) {
        ++i;
        v = (double)((int)b0 - 139);
    } else if (b0 >= 247 && b0 <= 250) {
        v = (b0 - 247) * 256 + p[i + 1] + 108;
        i += 2;
    } else if (b0 >= 251 && b0 <= 254) {
        v = -(b0 - 251) * 256 - p[i + 1] - 108;
        i += 2;
    } else {
        // b0 == 255: Fixed 16.16.
        const int32_t f = (int32_t)(((uint32_t)p[i + 1] << 24) | ((uint32_t)p[i + 2] << 16) | ((uint32_t)p[i + 3] << 8) | p[i + 4]);
        i += 5;
        v = (double)f / 65536.0;
    }
    *ip = i;
    return v;
}

static int subr_bias(int count) { return count < 1240 ? 107 : count < 33900 ? 1131 : 32768; }

// An outline under construction: contours whose segments sit back to
// back in `segs` (a contour's segments are always contiguous -- only the
// newest contour ever grows).
typedef struct OutlineContour {
    float start_x, start_y;
    size_t first, n;
} OutlineContour;

typedef struct Outline {
    struct {
        OutlineContour *items;
        size_t len, cap;
    } contours;
    struct {
        RasterSegment *items;
        size_t len, cap;
    } segs;
} Outline;

static void outline_free(Outline *o) {
    array_free(&o->contours);
    array_free(&o->segs);
}

typedef struct T2Interp {
    struct {
        double *items;
        size_t len, cap;
    } stack;
    float x, y;
    int stem_count;
    bool width_parsed;
    bool open_contour;
    Outline outline;
    // Set by a 4-argument `endchar` (the deprecated seac-like accented-
    // character form): build_glyph_contours composes base + accent glyphs.
    bool has_seac;
    float seac_adx, seac_ady;
    int seac_bchar, seac_achar;
    const CffIndex *global_subrs;
    const CffIndex *local_subrs;
    int global_bias, local_bias;
    int depth;
    bool done;
} T2Interp;

// Removes a leading width argument the first time a stack-clearing
// operator runs, if the stack has more operands than that operator
// expects (spec 16-bit Type 2 Charstring Format, section 5, "Width").
static void consume_width_if_present(T2Interp *t, size_t expected) {
    if (t->width_parsed) return;
    t->width_parsed = true;
    if (t->stack.len > expected) array_remove(&t->stack, 0);
}

static void t2_move_to(T2Interp *t, float dx, float dy) {
    t->x += dx;
    t->y += dy;
    const OutlineContour c = {t->x, t->y, t->outline.segs.len, 0};
    array_push(&t->outline.contours, c);
    t->open_contour = true;
}

static void t2_line_to(T2Interp *t, float dx, float dy) {
    if (!t->open_contour) t2_move_to(t, 0, 0);  // tolerate a charstring lacking an initial moveto
    t->x += dx;
    t->y += dy;
    RasterSegment e;
    memset(&e, 0, sizeof e);
    e.x = t->x;
    e.y = t->y;
    array_push(&t->outline.segs, e);
    array_last(&t->outline.contours).n++;
}

static void t2_curve_to(T2Interp *t, float dx1, float dy1, float dx2, float dy2, float dx3, float dy3) {
    if (!t->open_contour) t2_move_to(t, 0, 0);
    const float c1x = t->x + dx1, c1y = t->y + dy1;
    const float c2x = c1x + dx2, c2y = c1y + dy2;
    const float ex = c2x + dx3, ey = c2y + dy3;
    RasterSegment e;
    memset(&e, 0, sizeof e);
    e.is_curve = true;
    e.c1x = c1x;
    e.c1y = c1y;
    e.c2x = c2x;
    e.c2y = c2y;
    e.x = ex;
    e.y = ey;
    array_push(&t->outline.segs, e);
    array_last(&t->outline.contours).n++;
    t->x = ex;
    t->y = ey;
}

#define F(v) ((float)(v))

static void run_vv_curve_to(T2Interp *t) {
    const double *args = t->stack.items;
    const size_t n = t->stack.len;
    size_t i = 0;
    float dx1 = 0;
    if (n % 4 == 1) {
        dx1 = F(args[0]);
        i = 1;
    }
    while (i + 4 <= n) {
        t2_curve_to(t, dx1, F(args[i]), F(args[i + 1]), F(args[i + 2]), 0, F(args[i + 3]));
        dx1 = 0;
        i += 4;
    }
}

static void run_hh_curve_to(T2Interp *t) {
    const double *args = t->stack.items;
    const size_t n = t->stack.len;
    size_t i = 0;
    float dy1 = 0;
    if (n % 4 == 1) {
        dy1 = F(args[0]);
        i = 1;
    }
    while (i + 4 <= n) {
        t2_curve_to(t, F(args[i]), dy1, F(args[i + 1]), F(args[i + 2]), F(args[i + 3]), 0);
        dy1 = 0;
        i += 4;
    }
}

// hvcurveto (horiz=true first) / vhcurveto (horiz=false first): curves
// alternate which axis each one starts tangent to; the final curve may
// carry one extra trailing argument for its otherwise-implicit-zero
// "other axis" delta.
static void run_alternating_curve_to(T2Interp *t, bool horiz) {
    const double *args = t->stack.items;
    const size_t n = t->stack.len;
    size_t i = 0;
    while (i + 4 <= n) {
        const bool last = (i + 4 == n - 1);
        const double d0 = args[i], d1 = args[i + 1], d2 = args[i + 2], d3 = args[i + 3];
        const double dlast = last ? args[i + 4] : 0.0;
        if (horiz) t2_curve_to(t, F(d0), 0, F(d1), F(d2), F(dlast), F(d3));
        else t2_curve_to(t, 0, F(d0), F(d1), F(d2), F(d3), F(dlast));
        i += 4;
        horiz = !horiz;
    }
}

static void run_charstring(const unsigned char *data, size_t len, T2Interp *t) {
    if (t->depth > 10 || t->done) return;  // guard against a malformed self-referential subr chain
    ++t->depth;
    size_t i = 0;
    while (i < len && !t->done) {
        const uint8_t b0 = data[i];
        if (b0 >= 32 || b0 == 28) {
            const double v = read_t2_number(data, &i);
            array_push(&t->stack, v);
            continue;
        }
        ++i;
        const double *s = t->stack.items;
        switch (b0) {
            case 1:   // hstemhm
            case 3:   // vstem
            case 18:  // hstemhm
            case 23:  // vstemhm
                consume_width_if_present(t, t->stack.len % 2 == 0 ? t->stack.len : t->stack.len - 1);
                t->stem_count += (int)(t->stack.len / 2);
                array_clear(&t->stack);
                break;
            case 19:    // hintmask
            case 20: {  // cntrmask
                if (t->stack.len != 0) {
                    consume_width_if_present(t, t->stack.len % 2 == 0 ? t->stack.len : t->stack.len - 1);
                    t->stem_count += (int)(t->stack.len / 2);
                }
                array_clear(&t->stack);
                const size_t mask_bytes = (size_t)((t->stem_count + 7) / 8);
                i += mask_bytes;
                break;
            }
            case 21:  // rmoveto
                consume_width_if_present(t, 2);
                if (t->stack.len >= 2) t2_move_to(t, F(t->stack.items[0]), F(t->stack.items[1]));
                array_clear(&t->stack);
                break;
            case 22:  // hmoveto
                consume_width_if_present(t, 1);
                if (t->stack.len != 0) t2_move_to(t, F(t->stack.items[0]), 0);
                array_clear(&t->stack);
                break;
            case 4:  // vmoveto
                consume_width_if_present(t, 1);
                if (t->stack.len != 0) t2_move_to(t, 0, F(t->stack.items[0]));
                array_clear(&t->stack);
                break;
            case 5:  // rlineto
                for (size_t k = 0; k + 2 <= t->stack.len; k += 2) t2_line_to(t, F(s[k]), F(s[k + 1]));
                array_clear(&t->stack);
                break;
            case 6:    // hlineto
            case 7: {  // vlineto
                bool horiz = (b0 == 6);
                for (size_t k = 0; k < t->stack.len; k++) {
                    if (horiz) t2_line_to(t, F(s[k]), 0);
                    else t2_line_to(t, 0, F(s[k]));
                    horiz = !horiz;
                }
                array_clear(&t->stack);
                break;
            }
            case 8:  // rrcurveto
                for (size_t k = 0; k + 6 <= t->stack.len; k += 6) {
                    t2_curve_to(t, F(s[k]), F(s[k + 1]), F(s[k + 2]), F(s[k + 3]), F(s[k + 4]), F(s[k + 5]));
                }
                array_clear(&t->stack);
                break;
            case 24: {  // rcurveline
                size_t k = 0;
                // (k + 8 <= len, not HEAD's k + 6 <= len - 2: that underflowed
                // on a stack shorter than 2 and read past it.)
                for (; k + 8 <= t->stack.len; k += 6) {
                    t2_curve_to(t, F(s[k]), F(s[k + 1]), F(s[k + 2]), F(s[k + 3]), F(s[k + 4]), F(s[k + 5]));
                }
                if (k + 2 <= t->stack.len) t2_line_to(t, F(s[k]), F(s[k + 1]));
                array_clear(&t->stack);
                break;
            }
            case 25: {  // rlinecurve
                size_t k = 0;
                for (; k + 8 <= t->stack.len; k += 2)  // (same underflow fix as rcurveline)
                    t2_line_to(t, F(s[k]), F(s[k + 1]));
                if (k + 6 <= t->stack.len) t2_curve_to(t, F(s[k]), F(s[k + 1]), F(s[k + 2]), F(s[k + 3]), F(s[k + 4]), F(s[k + 5]));
                array_clear(&t->stack);
                break;
            }
            case 26:  // vvcurveto
                run_vv_curve_to(t);
                array_clear(&t->stack);
                break;
            case 27:  // hhcurveto
                run_hh_curve_to(t);
                array_clear(&t->stack);
                break;
            case 30:  // vhcurveto
                run_alternating_curve_to(t, false);
                array_clear(&t->stack);
                break;
            case 31:  // hvcurveto
                run_alternating_curve_to(t, true);
                array_clear(&t->stack);
                break;
            case 10:    // callsubr
            case 29: {  // callgsubr
                const CffIndex *subrs = b0 == 10 ? t->local_subrs : t->global_subrs;
                if (t->stack.len == 0 || !subrs) break;
                const int idx = (int)array_last(&t->stack) + (b0 == 10 ? t->local_bias : t->global_bias);
                t->stack.len--;
                const unsigned char *sp = NULL;
                uint32_t slen = 0;
                if (cff_get_index_item(subrs, idx, &sp, &slen)) run_charstring(sp, slen, t);
                break;
            }
            case 11:  // return
                --t->depth;
                return;
            case 14:  // endchar
                consume_width_if_present(t, t->stack.len == 4 ? 4 : 0);
                // 4 remaining operands: the deprecated seac-like accent-
                // composition form (adx ady bchar achar, Standard
                // Encoding codes) -- recorded here, composed by
                // build_glyph_contours, since it needs whole-font state
                // (charset, other charstrings) this interpreter doesn't.
                if (t->stack.len >= 4) {
                    const size_t n = t->stack.len;
                    t->has_seac = true;
                    t->seac_adx = F(t->stack.items[n - 4]);
                    t->seac_ady = F(t->stack.items[n - 3]);
                    t->seac_bchar = (int)t->stack.items[n - 2];
                    t->seac_achar = (int)t->stack.items[n - 1];
                }
                array_clear(&t->stack);
                t->done = true;
                break;
            case 12: {  // escape: 2-byte operators
                if (i >= len) {
                    array_clear(&t->stack);
                    break;
                }
                const uint8_t b1 = data[i];
                ++i;
                if (b1 == 35 && t->stack.len >= 13) {  // flex
                    t2_curve_to(t, F(s[0]), F(s[1]), F(s[2]), F(s[3]), F(s[4]), F(s[5]));
                    t2_curve_to(t, F(s[6]), F(s[7]), F(s[8]), F(s[9]), F(s[10]), F(s[11]));
                } else if (b1 == 34 && t->stack.len >= 7) {  // hflex
                    const float dy2 = F(s[2]);
                    t2_curve_to(t, F(s[0]), 0, F(s[1]), dy2, F(s[3]), 0);
                    t2_curve_to(t, F(s[4]), 0, F(s[5]), -dy2, F(s[6]), 0);
                } else if (b1 == 36 && t->stack.len >= 9) {  // hflex1
                    const float dy1 = F(s[1]), dy2 = F(s[3]), dy5 = F(s[7]);
                    t2_curve_to(t, F(s[0]), dy1, F(s[2]), dy2, F(s[4]), 0);
                    t2_curve_to(t, F(s[5]), 0, F(s[6]), dy5, F(s[8]), -(dy1 + dy2 + dy5));
                } else if (b1 == 37 && t->stack.len >= 11) {  // flex1
                    const double dx = s[0] + s[2] + s[4] + s[6] + s[8];
                    const double dy = s[1] + s[3] + s[5] + s[7] + s[9];
                    t2_curve_to(t, F(s[0]), F(s[1]), F(s[2]), F(s[3]), F(s[4]), F(s[5]));
                    if (fabs(dx) > fabs(dy)) t2_curve_to(t, F(s[6]), F(s[7]), F(s[8]), F(s[9]), F(s[10]), F(-dy));
                    else t2_curve_to(t, F(s[6]), F(s[7]), F(s[8]), F(s[9]), F(-dx), F(s[10]));
                }
                // Any other escape operator (the arithmetic/logical/
                // storage set, see this file's own top comment): tolerated,
                // stack simply cleared below.
                array_clear(&t->stack);
                break;
            }
            default:
                // Unrecognized operator: tolerate, matching this
                // codebase's "skip bad content" convention.
                array_clear(&t->stack);
                break;
        }
    }
    --t->depth;
}

#undef F

// Parses the Private DICT [size, offset] pair `priv` names into `subrs`
// (its local Subrs INDEX), tolerating any part of it being malformed.
static void parse_private_subrs(const unsigned char *data, int data_size, const double *priv, CffIndex *subrs_out) {
    const uint32_t priv_size = (uint32_t)priv[0];
    const uint32_t priv_off = (uint32_t)priv[1];
    if (!(priv_off < (uint32_t)data_size && priv_off + priv_size <= (uint32_t)data_size)) return;
    Dict priv_dict;
    memset(&priv_dict, 0, sizeof priv_dict);
    if (parse_dict(data + priv_off, priv_size, &priv_dict)) {
        size_t n = 0;
        const double *subrs = dict_get(&priv_dict, 19, &n);
        if (subrs && n != 0) {
            const uint32_t subrs_off = priv_off + (uint32_t)subrs[0];
            size_t subrs_consumed = 0;
            if (subrs_off < (uint32_t)data_size) parse_index(data + subrs_off, (size_t)data_size - subrs_off, subrs_out, &subrs_consumed);
        }
    }
    dict_free(&priv_dict);
}

static bool init_font(CffFontInfo *info, const unsigned char *data, int data_size, Dict *top_dict, CffIndex *name_index,
                      CffIndex *top_dict_index, CffIndex *fd_array_index) {
    const uint8_t hdr_size = data[2];
    if (hdr_size >= (uint8_t)data_size) return false;
    size_t pos = hdr_size;
    size_t remaining = (size_t)data_size - pos;

    size_t consumed = 0;
    if (!parse_index(data + pos, remaining, name_index, &consumed)) return false;
    pos += consumed;
    remaining -= consumed;
    if (!parse_index(data + pos, remaining, top_dict_index, &consumed)) return false;
    pos += consumed;
    remaining -= consumed;
    if (!parse_index(data + pos, remaining, &info->strings, &consumed)) return false;
    pos += consumed;
    remaining -= consumed;
    if (!parse_index(data + pos, remaining, &info->global_subrs, &consumed)) return false;

    const unsigned char *top_dict_data = NULL;
    uint32_t top_dict_len = 0;
    if (!cff_get_index_item(top_dict_index, 0, &top_dict_data, &top_dict_len)) return false;
    if (!parse_dict(top_dict_data, top_dict_len, top_dict)) return false;

    size_t n = 0;
    const double *v = dict_get(top_dict, 1206, &n);  // CharstringType, default 2
    if (v && n != 0 && v[0] != 2) return false;      // Type 1 charstrings: out of scope
    v = dict_get(top_dict, 1207, &n);                // FontMatrix
    if (v && n == 6) {
        for (int k = 0; k < 6; ++k) info->font_matrix[k] = v[k];
    }

    v = dict_get(top_dict, 17, &n);  // CharStrings
    if (!v || n == 0) return false;
    const uint32_t charstrings_off = (uint32_t)v[0];
    if (charstrings_off >= (uint32_t)data_size) return false;
    size_t cs_consumed = 0;
    if (!parse_index(data + charstrings_off, (size_t)data_size - charstrings_off, &info->charstrings, &cs_consumed)) return false;
    info->num_glyphs = info->charstrings.count;

    info->is_cid = dict_get(top_dict, 1230, &n) != NULL;  // ROS

    v = dict_get(top_dict, 15, &n);
    if (v && n != 0) parse_charset(data, data_size, (uint32_t)v[0], info->num_glyphs, info);

    if (!info->is_cid) {
        // Encoding offset 0 (or absent) = Standard Encoding, 1 = Expert
        // (treated as Standard: vanishingly rare, and harmless), else a
        // custom table at that offset. CID-keyed fonts have no encoding
        // at all (codes map to CIDs via the PDF's own CMap).
        v = dict_get(top_dict, 16, &n);
        if (v && n != 0) {
            const uint32_t off = (uint32_t)v[0];
            if (off > 1) parse_encoding(data, data_size, off, info->num_glyphs, info);
        }
    }

    if (info->is_cid) {
        size_t nfda = 0, nfds = 0;
        const double *fda = dict_get(top_dict, 1236, &nfda);  // FDArray
        const double *fds = dict_get(top_dict, 1237, &nfds);  // FDSelect
        if (!fda || nfda == 0 || !fds || nfds == 0) return false;
        const uint32_t fdarray_off = (uint32_t)fda[0];
        if (fdarray_off >= (uint32_t)data_size) return false;
        size_t fd_consumed = 0;
        if (!parse_index(data + fdarray_off, (size_t)data_size - fdarray_off, fd_array_index, &fd_consumed)) return false;
        for (int i = 0; i < fd_array_index->count; ++i) {
            const unsigned char *fd_data = NULL;
            uint32_t fd_len = 0;
            CffFdEntry entry;
            memset(&entry, 0, sizeof entry);
            if (cff_get_index_item(fd_array_index, i, &fd_data, &fd_len)) {
                Dict fd_dict;
                memset(&fd_dict, 0, sizeof fd_dict);
                if (parse_dict(fd_data, fd_len, &fd_dict)) {
                    const double *priv = dict_get(&fd_dict, 18, &n);
                    if (priv && n == 2) parse_private_subrs(data, data_size, priv, &entry.local_subrs);
                }
                dict_free(&fd_dict);
            }
            array_push(&info->fd_array, entry);
        }
        parse_fd_select(data, data_size, (uint32_t)fds[0], info->num_glyphs, info);
    } else {
        const double *priv = dict_get(top_dict, 18, &n);
        if (priv && n == 2) parse_private_subrs(data, data_size, priv, &info->local_subrs);
    }

    return info->num_glyphs > 0;
}

bool cff_init_font(CffFontInfo *info, const unsigned char *data, int data_size) {
    if (!data || data_size < 4) return false;
    cff_font_info_free(info);
    info->data = data;
    info->data_size = data_size;
    Dict top_dict;
    memset(&top_dict, 0, sizeof top_dict);
    CffIndex name_index = {0, NULL, NULL}, top_dict_index = {0, NULL, NULL}, fd_array_index = {0, NULL, NULL};
    const bool ok = init_font(info, data, data_size, &top_dict, &name_index, &top_dict_index, &fd_array_index);
    dict_free(&top_dict);
    index_free(&name_index);
    index_free(&top_dict_index);
    index_free(&fd_array_index);
    return ok;
}

int cff_standard_encoding_sid(int code) { return code >= 0 && code < 256 ? kStandardEncodingSid[code] : 0; }

int cff_gid_for_sid(const CffFontInfo *info, int sid) {
    if (info->is_cid) return -1;
    if (sid == 0) return 0;
    if (info->charset.len == 0) {
        // Predefined ISOAdobe charset: SIDs 0..228 in GID order.
        return sid < info->num_glyphs ? sid : -1;
    }
    for (int gid = 1; gid < (int)info->charset.len; ++gid) {
        if (info->charset.items[gid] == sid) return gid;
    }
    return -1;
}

int cff_builtin_encoding_gid(const CffFontInfo *info, int code) {
    if (code < 0 || code > 255 || info->is_cid) return -1;
    if (!info->encoding_standard) return info->builtin_encoding.len == 256 ? info->builtin_encoding.items[code] : -1;
    const int sid = kStandardEncodingSid[code];
    return sid == 0 ? -1 : cff_gid_for_sid(info, sid);
}

// Runs `glyph_index`'s charstring and appends its contours (font units)
// to `out`, composing a seac-style accented character (base glyph plus
// accent glyph offset by (adx, ady)) recursively when `endchar` asked
// for one. `depth` guards a malformed self-referential seac chain.
static void build_glyph_contours(const CffFontInfo *info, int glyph_index, Outline *out, float dx, float dy, int depth) {
    if (depth > 4 || glyph_index < 0 || glyph_index >= info->num_glyphs) return;
    const unsigned char *cs_data = NULL;
    uint32_t cs_len = 0;
    if (!cff_get_index_item(&info->charstrings, glyph_index, &cs_data, &cs_len)) return;

    T2Interp t;
    memset(&t, 0, sizeof t);
    t.global_subrs = &info->global_subrs;
    t.global_bias = subr_bias(info->global_subrs.count);
    if (info->is_cid) {
        const int fd = glyph_index < (int)info->fd_select.len ? info->fd_select.items[glyph_index] : 0;
        if (fd >= 0 && fd < (int)info->fd_array.len) t.local_subrs = &info->fd_array.items[fd].local_subrs;
    } else {
        t.local_subrs = &info->local_subrs;
    }
    t.local_bias = t.local_subrs ? subr_bias(t.local_subrs->count) : 0;

    run_charstring(cs_data, cs_len, &t);

    for (size_t k = 0; k < t.outline.contours.len; k++) {
        OutlineContour c = t.outline.contours.items[k];
        const size_t first = out->segs.len;
        for (size_t j = 0; j < c.n; j++) {
            RasterSegment e = t.outline.segs.items[c.first + j];
            if (dx != 0 || dy != 0) {
                e.x += dx;
                e.y += dy;
                e.c1x += dx;
                e.c1y += dy;
                e.c2x += dx;
                e.c2y += dy;
            }
            array_push(&out->segs, e);
        }
        if (dx != 0 || dy != 0) {
            c.start_x += dx;
            c.start_y += dy;
        }
        c.first = first;
        array_push(&out->contours, c);
    }
    const bool has_seac = t.has_seac;
    const float adx = t.seac_adx, ady = t.seac_ady;
    const int bchar = t.seac_bchar, achar = t.seac_achar;
    array_free(&t.stack);
    outline_free(&t.outline);
    if (has_seac) {
        const int base = cff_gid_for_sid(info, cff_standard_encoding_sid(bchar));
        const int accent = cff_gid_for_sid(info, cff_standard_encoding_sid(achar));
        if (base >= 0) build_glyph_contours(info, base, out, dx, dy, depth + 1);
        if (accent >= 0) build_glyph_contours(info, accent, out, dx + adx, dy + ady, depth + 1);
    }
}

unsigned char *cff_get_glyph_bitmap_matrix(const CffFontInfo *info, float a, float b, float c, float d, int glyph_index,
                                           int *width, int *height, int *xoff, int *yoff, float dx, float dy) {
    *width = *height = *xoff = *yoff = 0;
    if (glyph_index < 0 || glyph_index >= info->num_glyphs) return NULL;
    Outline o;
    memset(&o, 0, sizeof o);
    build_glyph_contours(info, glyph_index, &o, 0, 0, 0);
    RasterContour *cs = (RasterContour *)xmalloc(xmul(o.contours.len + 1, sizeof *cs));
    for (size_t k = 0; k < o.contours.len; k++) {
        const OutlineContour *oc = &o.contours.items[k];
        const RasterContour rc = {oc->start_x, oc->start_y, o.segs.items + oc->first, oc->n};
        cs[k] = rc;
    }
    unsigned char *out = raster_outline(cs, o.contours.len, a, b, c, d, width, height, xoff, yoff, dx, dy);
    free(cs);
    outline_free(&o);
    return out;
}

unsigned char *cff_get_glyph_bitmap(const CffFontInfo *info, float scale_x, float scale_y, int glyph_index, int *width,
                                    int *height, int *xoff, int *yoff) {
    return cff_get_glyph_bitmap_matrix(info, scale_x, 0, 0, -scale_y, glyph_index, width, height, xoff, yoff, 0.0f, 0.0f);
}

void cff_free_bitmap(unsigned char *bitmap) { free(bitmap); }
