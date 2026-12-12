#include "gfx/truetype.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "gfx/rasterizer.h"

// -- Big-endian primitive readers -------------------------------------
// Every multi-byte field in an sfnt font is big-endian ("network byte
// order"); no bounds checking beyond what InitFont's own table-length
// checks already establish -- matches stb_truetype's own "trust the
// buffer" contract (see backend_native_text.cpp's LoadFontData comment
// on stbtt_InitFont).

static uint8_t u8(const unsigned char *p) { return p[0]; }
static int8_t s8(const unsigned char *p) { return (int8_t)p[0]; }
static uint16_t u16(const unsigned char *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static int16_t s16(const unsigned char *p) { return (int16_t)u16(p); }
static uint32_t u32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
// F2Dot14: 2's-complement 2.14 fixed point, used by composite-glyph transforms.
static float f2dot14(const unsigned char *p) { return (float)s16(p) / 16384.0f; }

// -- Table directory ----------------------------------------------------

typedef struct RawTable {
    uint32_t off, len;
} RawTable;

static RawTable find_table(const unsigned char *data, int data_size, const char *tag) {
    RawTable none = {0, 0};
    if (data_size < 12) return none;
    const uint16_t num_tables = u16(data + 4);
    for (int i = 0; i < num_tables; i++) {
        const unsigned char *rec = data + 12 + i * 16;
        if (rec + 16 > data + data_size) break;
        if (memcmp(rec, tag, 4) == 0) {
            RawTable t = {u32(rec + 8), u32(rec + 12)};
            return t;
        }
    }
    return none;
}

// -- cmap: codepoint -> glyph index -------------------------------------
// Only formats 4 (BMP, used by every embedded font as a fallback) and 12
// (full Unicode incl. supplementary planes -- needed for the icon font's
// and JetBrains Mono's Private-Use-Area icon codepoints above U+FFFF,
// confirmed via this plan's own Phase 1 cmap-format inventory) are
// implemented; every shipped font has one of these, so no fallback to
// the legacy format 0/6 subtables is needed.

static int lookup_format4(const unsigned char *sub, int codepoint) {
    if (codepoint > 0xFFFF) return 0;
    const uint16_t seg_count_x2 = u16(sub + 6);
    const int seg_count = seg_count_x2 / 2;
    const unsigned char *end_codes = sub + 14;
    const unsigned char *start_codes = end_codes + seg_count_x2 + 2;  // +2 skips reservedPad
    const unsigned char *id_deltas = start_codes + seg_count_x2;
    const unsigned char *id_range_offsets = id_deltas + seg_count_x2;
    for (int i = 0; i < seg_count; i++) {
        const uint16_t end_code = u16(end_codes + i * 2);
        if (codepoint > end_code) continue;
        const uint16_t start_code = u16(start_codes + i * 2);
        if (codepoint < start_code) return 0;
        const int16_t id_delta = s16(id_deltas + i * 2);
        const uint16_t id_range_offset = u16(id_range_offsets + i * 2);
        if (id_range_offset == 0) return (codepoint + id_delta) & 0xFFFF;
        const unsigned char *glyph_id_addr = id_range_offsets + i * 2 + id_range_offset + (uint32_t)(codepoint - start_code) * 2;
        const uint16_t glyph_id = u16(glyph_id_addr);
        if (glyph_id == 0) return 0;
        return (glyph_id + id_delta) & 0xFFFF;
    }
    return 0;
}

static int lookup_format12(const unsigned char *sub, int codepoint) {
    const uint32_t num_groups = u32(sub + 12);
    const unsigned char *groups = sub + 16;
    // Groups are sorted by startCharCode; binary search.
    uint32_t lo = 0, hi = num_groups;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        const unsigned char *g = groups + mid * 12;
        const uint32_t start = u32(g), end = u32(g + 4);
        if ((uint32_t)codepoint < start) {
            hi = mid;
        } else if ((uint32_t)codepoint > end) {
            lo = mid + 1;
        } else {
            const uint32_t start_glyph_id = u32(g + 8);
            return (int)(start_glyph_id + ((uint32_t)codepoint - start));
        }
    }
    return 0;
}

int tt_find_glyph_index(const TtFontInfo *info, int codepoint) {
    if (info->cmap_format == 0 || info->cmap_subtable_off == 0) return 0;
    const unsigned char *sub = info->data + info->cmap_subtable_off;
    if (info->cmap_format == 4) return lookup_format4(sub, codepoint);
    if (info->cmap_format == 12) return lookup_format12(sub, codepoint);
    return 0;
}

// -- glyf/loca: glyph outlines -------------------------------------------

static uint32_t glyph_offset(const TtFontInfo *info, int glyph_index, uint32_t *out_len) {
    if (glyph_index < 0 || glyph_index >= info->num_glyphs) {
        *out_len = 0;
        return 0;
    }
    // A malformed font's loca/glyf may point anywhere: entries and the
    // glyph they give must lie inside the font data, or it is no glyph.
    const uint64_t entry = info->loca_long ? 4 : 2;
    if ((uint64_t)info->loca_off + ((uint64_t)glyph_index + 2) * entry > (uint64_t)(info->data_size > 0 ? info->data_size : 0)) {
        *out_len = 0;
        return 0;
    }
    const unsigned char *loca = info->data + info->loca_off;
    uint32_t off0, off1;
    if (info->loca_long) {
        off0 = u32(loca + (uint32_t)glyph_index * 4);
        off1 = u32(loca + (uint32_t)(glyph_index + 1) * 4);
    } else {
        off0 = (uint32_t)u16(loca + (uint32_t)glyph_index * 2) * 2;
        off1 = (uint32_t)u16(loca + (uint32_t)(glyph_index + 1) * 2) * 2;
    }
    if (off1 < off0 || (uint64_t)info->glyf_off + off1 > (uint64_t)info->data_size) {
        *out_len = 0;
        return 0;
    }
    *out_len = off1 - off0;
    return info->glyf_off + off0;
}

typedef struct GlyphPoint {
    float x, y;
    bool on_curve;
} GlyphPoint;

// All of a glyph's contours: their points back to back, `ends` each
// contour's one-past-last index.
typedef struct Contours {
    struct {
        GlyphPoint *items;
        size_t len, cap;
    } pts;
    struct {
        size_t *items;
        size_t len, cap;
    } ends;
} Contours;

static void contours_free(Contours *c) {
    array_free(&c->pts);
    array_free(&c->ends);
}

// Reads a simple-glyph's contours (flags + delta-encoded x/y coordinates
// per the glyf table spec) into `out`, in font units, un-transformed.
// Every read is checked against the glyph's end (`len` bytes from `g`):
// a glyph that would read past it, or whose contour ends do not increase,
// is dropped whole rather than read out of bounds.
#define TT_NEED(n)                            \
    do {                                      \
        if ((size_t)(end - p) < (size_t)(n)) goto bad; \
    } while (0)
static void read_simple_glyph(const unsigned char *g, uint32_t len, int16_t num_contours, Contours *out) {
    const unsigned char *p = g + 10;
    const unsigned char *const end = g + len;
    int *xs = NULL, *ys = NULL;
    uint8_t *flags = NULL;
    int *end_pts = (int *)xmalloc(xmul((size_t)(num_contours > 0 ? num_contours : 1), sizeof(int)));
    for (int i = 0; i < num_contours; i++) {
        TT_NEED(2);
        end_pts[i] = u16(p);
        p += 2;
        if (i > 0 && end_pts[i] < end_pts[i - 1]) goto bad;
    }
    const int num_points = num_contours > 0 ? end_pts[num_contours - 1] + 1 : 0;
    TT_NEED(2);
    const uint16_t instruction_len = u16(p);
    p += 2;
    TT_NEED(instruction_len);
    p += instruction_len;
    flags = (uint8_t *)xcalloc((size_t)(num_points > 0 ? num_points : 1), 1);
    for (int i = 0; i < num_points;) {
        TT_NEED(1);
        const uint8_t flag = u8(p++);
        flags[i++] = flag;
        if (flag & 0x08) {  // REPEAT_FLAG
            TT_NEED(1);
            const uint8_t repeat = u8(p++);
            for (int r = 0; r < repeat && i < num_points; r++) flags[i++] = flag;
        }
    }
    xs = (int *)xmalloc(xmul((size_t)(num_points > 0 ? num_points : 1), sizeof(int)));
    ys = (int *)xmalloc(xmul((size_t)(num_points > 0 ? num_points : 1), sizeof(int)));
    int x = 0;
    for (int i = 0; i < num_points; i++) {
        const uint8_t flag = flags[i];
        if (flag & 0x02) {  // X_SHORT_VECTOR
            TT_NEED(1);
            const uint8_t dx = u8(p++);
            x += (flag & 0x10) ? dx : -(int)dx;  // SAME_OR_POSITIVE_X
        } else if (!(flag & 0x10)) {  // not short, not "same" -> a full int16 delta follows
            TT_NEED(2);
            x += s16(p);
            p += 2;
        }
        xs[i] = x;
    }
    int y = 0;
    for (int i = 0; i < num_points; i++) {
        const uint8_t flag = flags[i];
        if (flag & 0x04) {  // Y_SHORT_VECTOR
            TT_NEED(1);
            const uint8_t dy = u8(p++);
            y += (flag & 0x20) ? dy : -(int)dy;  // SAME_OR_POSITIVE_Y
        } else if (!(flag & 0x20)) {
            TT_NEED(2);
            y += s16(p);
            p += 2;
        }
        ys[i] = y;
    }
    int start = 0;
    for (int c = 0; c < num_contours; c++) {
        const int last = end_pts[c];
        for (int i = start; i <= last; i++) {
            const GlyphPoint gp = {(float)xs[i], (float)ys[i], (flags[i] & 0x01) != 0};
            array_push(&out->pts, gp);
        }
        array_push(&out->ends, out->pts.len);
        start = last + 1;
    }
bad:
    free(end_pts);
    free(flags);
    free(xs);
    free(ys);
}

static void read_glyph_contours(const TtFontInfo *info, int glyph_index, Contours *out, int depth);

// Composite glyph: each component references another glyph by index plus
// an (dx, dy) offset and an optional 2x2 transform; components are
// unioned into the outer glyph's contour list. Point-matching (args
// interpreted as point indices rather than an xy offset -- rare in
// practice) is skipped rather than crashing, since no font mep ships is
// known to use it, matching stb_truetype's own "best effort" contract.
static void read_composite_glyph(const TtFontInfo *info, const unsigned char *g, uint32_t len, Contours *out, int depth) {
    if (depth > 8) return;  // guard against a malformed self-referential chain
    const unsigned char *p = g + 10;
    const unsigned char *const end = g + len;
    for (;;) {
        TT_NEED(4);
        const uint16_t flags = u16(p);
        const uint16_t glyph_index = u16(p + 2);
        p += 4;
        float dx = 0, dy = 0;
        const bool args_are_xy = (flags & 0x0002) != 0;  // ARGS_ARE_XY_VALUES
        if (flags & 0x0001) {                          // ARG_1_AND_2_ARE_WORDS
            TT_NEED(4);
            if (args_are_xy) {
                dx = (float)s16(p);
                dy = (float)s16(p + 2);
            }
            p += 4;
        } else {
            TT_NEED(2);
            if (args_are_xy) {
                dx = (float)s8(p);
                dy = (float)s8(p + 1);
            }
            p += 2;
        }
        float a = 1, b = 0, c = 0, d = 1;
        if (flags & 0x0008) {  // WE_HAVE_A_SCALE
            TT_NEED(2);
            a = d = f2dot14(p);
            p += 2;
        } else if (flags & 0x0040) {  // WE_HAVE_AN_X_AND_Y_SCALE
            TT_NEED(4);
            a = f2dot14(p);
            d = f2dot14(p + 2);
            p += 4;
        } else if (flags & 0x0080) {  // WE_HAVE_A_TWO_BY_TWO
            TT_NEED(8);
            a = f2dot14(p);
            b = f2dot14(p + 2);
            c = f2dot14(p + 4);
            d = f2dot14(p + 6);
            p += 8;
        }
        if (args_are_xy) {
            Contours sub;
            memset(&sub, 0, sizeof sub);
            read_glyph_contours(info, glyph_index, &sub, depth + 1);
            const size_t base = out->pts.len;
            for (size_t i = 0; i < sub.pts.len; i++) {
                GlyphPoint pt = sub.pts.items[i];
                const float nx = a * pt.x + c * pt.y + dx;
                const float ny = b * pt.x + d * pt.y + dy;
                pt.x = nx;
                pt.y = ny;
                array_push(&out->pts, pt);
            }
            for (size_t i = 0; i < sub.ends.len; i++) array_push(&out->ends, base + sub.ends.items[i]);
            contours_free(&sub);
        }
        if (!(flags & 0x0020)) break;  // MORE_COMPONENTS
    }
bad:;  // (a truncated component list keeps the components read so far)
}
#undef TT_NEED

static void read_glyph_contours(const TtFontInfo *info, int glyph_index, Contours *out, int depth) {
    uint32_t len = 0;
    const uint32_t off = glyph_offset(info, glyph_index, &len);
    if (len == 0) return;  // empty glyph (e.g. space) -- no contours
    const unsigned char *g = info->data + off;
    if (len < 10) return;  // not even a glyph header
    const int16_t num_contours = s16(g);
    if (num_contours >= 0) read_simple_glyph(g, len, num_contours, out);
    else read_composite_glyph(info, g, len, out, depth);
}

// -- Scanline rasterization ----------------------------------------------
// The actual polygon-fill rasterizer (nonzero-winding, exact horizontal
// coverage + 4x vertical supersample -- see STB_TRUETYPE_REMOVAL_PLAN.md's
// Phase 4 for why this hybrid approach was chosen over full 2D analytic
// coverage) now lives in gfx/rasterizer.h/.c, shared with PDF content-
// stream path filling (PDFIUM_REMOVAL_PLAN.md Phase 6) -- this file keeps
// only what's genuinely TrueType-specific: turning a glyf-table contour
// (with its implied-on-curve-midpoint quadratic convention) into the
// shared module's edge list.

// Builds the edge list for every contour, applying the "expand implied
// on-curve midpoints, then rotate to start on an on-curve point" TrueType
// contour convention (see STB_TRUETYPE_REMOVAL_PLAN.md's Phase 3 note on
// this being the one genuinely fiddly spec detail here) before walking
// the result as alternating line/quadratic segments.
static void build_edges_for_contour(RasterEdges *edges, const GlyphPoint *raw, int n) {
    if (n < 2) return;
    struct {
        GlyphPoint *items;
        size_t len, cap;
    } pts = {NULL, 0, 0};
    array_reserve(&pts, (size_t)n * 2 + 1);
    for (int i = 0; i < n; i++) {
        array_push(&pts, raw[i]);
        const GlyphPoint *a = &raw[i];
        const GlyphPoint *b = &raw[(i + 1) % n];
        if (!a->on_curve && !b->on_curve) {
            const GlyphPoint mid = {(a->x + b->x) * 0.5f, (a->y + b->y) * 0.5f, true};
            array_push(&pts, mid);
        }
    }
    int m = (int)pts.len;
    int start = -1;
    for (int i = 0; i < m; i++) {
        if (pts.items[i].on_curve) {
            start = i;
            break;
        }
    }
    if (start < 0) {
        // Degenerate: every point off-curve (a contour made entirely of
        // implied midpoints never occurs after the expansion above
        // unless the original contour itself was empty of on-curve
        // points at every vertex -- synthesize a start the same way.
        const GlyphPoint mid = {(pts.items[0].x + pts.items[m - 1].x) * 0.5f, (pts.items[0].y + pts.items[m - 1].y) * 0.5f, true};
        array_insert(&pts, 0, mid);
        m++;
        start = 0;
    }
    // std::rotate: pts[start] first.
    GlyphPoint *rotated = (GlyphPoint *)xmalloc(xmul((size_t)m, sizeof *rotated));
    for (int i = 0; i < m; i++) rotated[i] = pts.items[(start + i) % m];
    GlyphPoint current = rotated[0];
    const GlyphPoint contour_start = current;
    int i = 1;
    while (i <= m) {
        const GlyphPoint *p = &rotated[i % m];
        if (p->on_curve) {
            raster_add_line(edges, current.x, current.y, p->x, p->y);
            current = *p;
        } else {
            const GlyphPoint *next = &rotated[(i + 1) % m];  // guaranteed on-curve by the expansion above
            raster_flatten_quadratic(edges, current.x, current.y, p->x, p->y, next->x, next->y);
            current = *next;
            i++;
        }
        i++;
    }
    // Close the contour back to its own start (a no-op AddLine if the
    // walk above already landed exactly on it).
    raster_add_line(edges, current.x, current.y, contour_start.x, contour_start.y);
    free(rotated);
    array_free(&pts);
}

bool tt_init_font(TtFontInfo *info, const unsigned char *data, int data_size, int offset) {
    if (!data || data_size < 12 || offset < 0 || offset + 12 > data_size) return false;
    const unsigned char *base = data + offset;
    const int remaining = data_size - offset;
    const uint32_t sfnt_tag = u32(base);
    // 0x00010000 = TrueType, 'true'/'typ1' = older Apple variants,
    // 'OTTO' would mean CFF-flavored (deliberately not supported --
    // every embedded font is glyf-flavored, see this file's own top
    // comment).
    if (sfnt_tag != 0x00010000 && sfnt_tag != 0x74727565) return false;
    const RawTable head = find_table(base, remaining, "head");
    const RawTable hhea = find_table(base, remaining, "hhea");
    const RawTable maxp = find_table(base, remaining, "maxp");
    const RawTable hmtx = find_table(base, remaining, "hmtx");
    const RawTable cmap = find_table(base, remaining, "cmap");
    const RawTable loca = find_table(base, remaining, "loca");
    const RawTable glyf = find_table(base, remaining, "glyf");
    // `cmap` is deliberately NOT required here (PDFIUM_REMOVAL_PLAN.md
    // Phase 9 finding): PDF-embedded, subsetted TrueType fonts routinely
    // omit it entirely -- PDF's own font-dict encoding (/Differences, a
    // /CIDToGIDMap) addresses glyphs directly and has no use for a
    // Unicode cmap, confirmed via a real font extracted from
    // `test/pdf_fixtures/libreoffice_test.pdf` during this phase's own
    // verification. A cmap-less font simply can't answer
    // tt_get_codepoint_bitmap (cmap_format stays 0, tt_find_glyph_index already
    // returns 0 for that) -- tt_get_glyph_bitmap's GID-direct path, this
    // phase's whole reason for existing, needs no cmap at all.
    if (head.len == 0 || hhea.len == 0 || maxp.len == 0 || hmtx.len == 0 || loca.len == 0 || glyf.len == 0) return false;
    info->data = base;
    info->data_size = remaining;
    info->head_off = head.off;
    info->hhea_off = hhea.off;
    info->maxp_off = maxp.off;
    info->hmtx_off = hmtx.off;
    info->hmtx_len = hmtx.len;
    info->loca_off = loca.off;
    info->loca_len = loca.len;
    info->glyf_off = glyf.off;
    info->glyf_len = glyf.len;
    info->units_per_em = u16(base + head.off + 18);
    info->loca_long = u16(base + head.off + 50) != 0;
    info->num_h_metrics = u16(base + hhea.off + 34);
    info->num_glyphs = u16(base + maxp.off + 4);
    // cmap subtable selection: prefer format 12 (full Unicode, needed for
    // supplementary-plane PUA icon codepoints), fall back to format 4
    // (BMP-only) -- see this file's own top comment. Mep's own UI fonts
    // always have one of these (confirmed by STB_TRUETYPE_REMOVAL_PLAN.md's
    // Phase 1 cmap inventory); PDF-embedded fonts routinely have neither
    // (or no cmap at all, see this function's own comment above) --
    // cmap_format simply stays 0 in that case, tolerated throughout
    // (tt_find_glyph_index/tt_get_codepoint_bitmap), not a load failure.
    const uint16_t num_subtables = cmap.len != 0 ? u16(base + cmap.off + 2) : 0;
    const unsigned char *cmap_base = base + cmap.off;
    uint32_t best_off = 0;
    int best_format = 0;
    for (int i = 0; i < num_subtables; i++) {
        const unsigned char *rec = cmap_base + 4 + i * 8;
        const uint32_t sub_off = u32(rec + 4);
        const int format = u16(cmap_base + sub_off);
        if (format == 12 && best_format != 12) {
            best_off = cmap.off + sub_off;
            best_format = 12;
        } else if (format == 4 && best_format == 0) {
            best_off = cmap.off + sub_off;
            best_format = 4;
        }
    }
    info->cmap_subtable_off = best_off;
    info->cmap_format = best_format;
    return true;
}

float tt_scale_for_pixel_height(const TtFontInfo *info, float pixel_height) {
    int ascent = 0, descent = 0, line_gap = 0;
    tt_get_font_v_metrics(info, &ascent, &descent, &line_gap);
    const int span = ascent - descent;
    if (span <= 0) return 0.0f;
    return pixel_height / (float)span;
}

void tt_get_font_v_metrics(const TtFontInfo *info, int *ascent, int *descent, int *line_gap) {
    const unsigned char *h = info->data + info->hhea_off;
    *ascent = s16(h + 4);
    *descent = s16(h + 6);
    *line_gap = s16(h + 8);
}

void tt_get_glyph_h_metrics(const TtFontInfo *info, int glyph_index, int *advance_width, int *left_side_bearing) {
    if (glyph_index < 0 || glyph_index >= info->num_glyphs) {
        *advance_width = 0;
        *left_side_bearing = 0;
        return;
    }
    const unsigned char *hmtx = info->data + info->hmtx_off;
    if (glyph_index < info->num_h_metrics) {
        *advance_width = u16(hmtx + glyph_index * 4);
        *left_side_bearing = s16(hmtx + glyph_index * 4 + 2);
    } else {
        // Glyphs beyond numberOfHMetrics repeat the last entry's advance
        // (standard hmtx compaction); their own left-side-bearing follows
        // in a trailing array of lsb-only int16 entries.
        *advance_width = u16(hmtx + (info->num_h_metrics - 1) * 4);
        const int extra_index = glyph_index - info->num_h_metrics;
        *left_side_bearing = s16(hmtx + info->num_h_metrics * 4 + extra_index * 2);
    }
}

void tt_get_codepoint_h_metrics(const TtFontInfo *info, int codepoint, int *advance_width, int *left_side_bearing) {
    tt_get_glyph_h_metrics(info, tt_find_glyph_index(info, codepoint), advance_width, left_side_bearing);
}

unsigned char *tt_get_codepoint_bitmap(const TtFontInfo *info, float scale_x, float scale_y, int codepoint, int *width,
                                       int *height, int *xoff, int *yoff) {
    const int glyph_index = tt_find_glyph_index(info, codepoint);
    if (glyph_index <= 0) {
        *width = *height = *xoff = *yoff = 0;
        return NULL;
    }
    return tt_get_glyph_bitmap(info, scale_x, scale_y, glyph_index, width, height, xoff, yoff);
}

unsigned char *tt_get_glyph_bitmap_matrix(const TtFontInfo *info, float a, float b, float c, float d, int glyph_index,
                                          int *width, int *height, int *xoff, int *yoff, float dx, float dy) {
    *width = *height = *xoff = *yoff = 0;
    if (glyph_index < 0 || glyph_index >= info->num_glyphs) return NULL;
    Contours contours;
    memset(&contours, 0, sizeof contours);
    read_glyph_contours(info, glyph_index, &contours, 0);
    unsigned char *out = NULL;
    RasterEdges edges = {NULL, 0, 0};
    if (contours.ends.len == 0) goto done;
    // Transform every point (on- and off-curve alike -- an affine map
    // preserves the quadratic control-point relationship, so the
    // contour convention build_edges_for_contour relies on survives) into
    // device space first, then take the bounding box there.
    float xmin = 1e30f, ymin = 1e30f, xmax = -1e30f, ymax = -1e30f;
    for (size_t i = 0; i < contours.pts.len; i++) {
        GlyphPoint *p = &contours.pts.items[i];
            // dx/dy place the glyph on a fraction of a pixel; see
            // raster_outline, which does the same for the
            // outline-based engines.
        const float px = a * p->x + c * p->y + dx;
        const float py = b * p->x + d * p->y + dy;
        p->x = px;
        p->y = py;
        if (px < xmin) xmin = px;
        if (xmax < px) xmax = px;
        if (py < ymin) ymin = py;
        if (ymax < py) ymax = py;
    }
    if (!(xmax > xmin) || !(ymax > ymin)) goto done;
    if (xmax - xmin > 1e6f || ymax - ymin > 1e6f) goto done;
    {
        const int ix0 = (int)floorf(xmin);
        const int ix1 = (int)ceilf(xmax);
        const int iy0 = (int)floorf(ymin);
        const int iy1 = (int)ceilf(ymax);
        const int w = ix1 - ix0;
        const int h = iy1 - iy0;
        if (w <= 0 || h <= 0) goto done;
        for (size_t i = 0; i < contours.pts.len; i++) {
            contours.pts.items[i].x -= (float)ix0;
            contours.pts.items[i].y -= (float)iy0;
        }
        size_t from = 0;
        for (size_t k = 0; k < contours.ends.len; k++) {
            build_edges_for_contour(&edges, contours.pts.items + from, (int)(contours.ends.items[k] - from));
            from = contours.ends.items[k];
        }
        out = raster_fill(edges.items, edges.len, w, h, RASTER_FILL_NONZERO);
        *width = w;
        *height = h;
        *xoff = ix0;
        *yoff = iy0;
    }
done:
    array_free(&edges);
    contours_free(&contours);
    return out;
}

unsigned char *tt_get_glyph_bitmap(const TtFontInfo *info, float scale_x, float scale_y, int glyph_index, int *width,
                                   int *height, int *xoff, int *yoff) {
    return tt_get_glyph_bitmap_matrix(info, scale_x, 0, 0, -scale_y, glyph_index, width, height, xoff, yoff, 0.0f, 0.0f);
}

void tt_free_bitmap(unsigned char *bitmap) { free(bitmap); }
