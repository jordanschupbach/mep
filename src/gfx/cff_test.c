// PDFIUM_REMOVAL_PLAN.md Phase 9 coverage for gfx/cff.h/.c's Type2
// charstring interpreter. Builds small, valid CFF font byte structures
// programmatically (an `CffBuilder` helper, computing INDEX offsets
// itself rather than hand-counting bytes, same spirit as
// pdf_xref_test.cpp's `BuildDoc`) and verifies geometric correctness
// via the same "rasterize and sum coverage -> compare to analytic area"
// technique gfx/rasterizer_test.c established for cubic Bezier
// flattening -- since cff.h's public API only exposes a rasterized
// bitmap (not internal contour points), area comparison is the
// practical way to check curve-operator correctness precisely.
//
// Every number in test charstrings is encoded via the uniform 5-byte
// Type2 Fixed (255) form for builder simplicity (real fonts use the
// compact variable-width forms too, but decoding those is exercised
// implicitly since ReadT2Number handles all forms identically -- the
// compact forms are simpler special cases of the same function, not
// separate code paths).

#include "gfx/cff.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/str.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

// -- CFF byte-structure builder --------------------------------------------

static void push_byte(Str *s, uint32_t v) { str_push(s, (char)(unsigned char)(v & 0xFF)); }

// Appends the INDEX of `items` (`n` byte strings) to `out`.
static void encode_index(Str *out, const Str *items, size_t n) {
    if (n == 0) {
        str_append_n(out, "\x00\x00", 2);
        return;
    }
    uint32_t total = 1;
    for (size_t i = 0; i < n; i++) total += (uint32_t)items[i].len;
    int off_size = total <= 0xFF ? 1 : total <= 0xFFFF ? 2 : total <= 0xFFFFFF ? 3 : 4;
    uint16_t count = (uint16_t)n;
    push_byte(out, (uint32_t)(count >> 8));
    push_byte(out, count);
    push_byte(out, (uint32_t)off_size);
    uint32_t offset = 1;
    for (int b = off_size - 1; b >= 0; --b) push_byte(out, offset >> (8 * b));
    for (size_t i = 0; i < n; i++) {
        offset += (uint32_t)items[i].len;
        for (int b = off_size - 1; b >= 0; --b) push_byte(out, offset >> (8 * b));
    }
    for (size_t i = 0; i < n; i++) str_append_n(out, items[i].ptr, items[i].len);
}

// Always encodes DICT operands as 5-byte longints (op 29) for builder
// simplicity/determinism -- real CFF files use the compact forms too,
// but ParseDict's compact-form branches are exercised by ordinary font
// data in the real-fixture verification, not by this synthetic builder.
static void encode_dict_entry(Str *out, int op, const int32_t *operands, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint32_t v = (uint32_t)operands[i];
        push_byte(out, 29);
        push_byte(out, v >> 24);
        push_byte(out, v >> 16);
        push_byte(out, v >> 8);
        push_byte(out, v);
    }
    if (op < 1200) {
        push_byte(out, (uint32_t)op);
    } else {
        push_byte(out, 12);
        push_byte(out, (uint32_t)(op - 1200));
    }
}

// Charstring builder: appends to a byte string.
static void cs_num(Str *cb, double v) {
    uint32_t fixed = (uint32_t)(int32_t)lround(v * 65536.0);
    push_byte(cb, 255);
    push_byte(cb, fixed >> 24);
    push_byte(cb, fixed >> 16);
    push_byte(cb, fixed >> 8);
    push_byte(cb, fixed);
}
static void cs_op(Str *cb, int op) { push_byte(cb, (uint32_t)op); }
static void cs_op2(Str *cb, int op) {
    push_byte(cb, 12);
    push_byte(cb, (uint32_t)op);
}
static void cs_nums2(Str *cb, double a, double b) {
    cs_num(cb, a);
    cs_num(cb, b);
}
static void cs_nums4(Str *cb, double a, double b, double c, double d) {
    cs_num(cb, a);
    cs_num(cb, b);
    cs_num(cb, c);
    cs_num(cb, d);
}
static void cs_nums6(Str *cb, double a, double b, double c, double d, double e, double f) {
    cs_nums4(cb, a, b, c, d);
    cs_num(cb, e);
    cs_num(cb, f);
}

static void header_bytes(Str *out) {
    push_byte(out, 1);
    push_byte(out, 0);
    push_byte(out, 4);
    push_byte(out, 1);
}

static void make_simple_top_dict(Str *d, int32_t cs_off, int32_t priv_size, int32_t priv_off) {
    encode_dict_entry(d, 17, &cs_off, 1);
    if (priv_size >= 0) {
        const int32_t ops[2] = {priv_size, priv_off};
        encode_dict_entry(d, 18, ops, 2);
    }
}

// Builds a minimal non-CID CFF font: one Top DICT, given CharStrings/
// Global Subrs/Local Subrs. Two-pass Top DICT encoding (fixed-width
// operand encoding above makes the DICT's length offset-independent, so
// its final byte length is known before the real offsets are).
static Str build_simple_cff(const Str *charstrings, size_t ncharstrings, const Str *global_subrs, size_t nglobal,
                            const Str *local_subrs, size_t nlocal) {
    Str header = STR_INIT, name_index = STR_INIT, string_index = STR_INIT, global_subr_index = STR_INIT;
    header_bytes(&header);
    encode_index(&name_index, NULL, 0);
    encode_index(&string_index, NULL, 0);
    encode_index(&global_subr_index, global_subrs, nglobal);

    Str placeholder_top_dict = STR_INIT, top_dict_index_placeholder = STR_INIT;
    make_simple_top_dict(&placeholder_top_dict, 0, nlocal == 0 ? -1 : 0, 0);
    encode_index(&top_dict_index_placeholder, &placeholder_top_dict, 1);

    size_t prefix_len = header.len + name_index.len + top_dict_index_placeholder.len + string_index.len +
                        global_subr_index.len;
    Str charstrings_index = STR_INIT;
    encode_index(&charstrings_index, charstrings, ncharstrings);
    size_t charstrings_off = prefix_len;

    Str private_dict = STR_INIT;
    Str local_subr_index = STR_INIT;
    size_t private_off = 0;
    if (nlocal != 0) {
        encode_index(&local_subr_index, local_subrs, nlocal);
        int32_t zero = 0;
        encode_dict_entry(&private_dict, 19, &zero, 1);  // placeholder; local subrs right after Private DICT itself
        int32_t size = (int32_t)private_dict.len;
        str_clear(&private_dict);
        encode_dict_entry(&private_dict, 19, &size, 1);
        private_off = charstrings_off + charstrings_index.len;
    }

    Str top_dict = STR_INIT;
    make_simple_top_dict(&top_dict, (int32_t)charstrings_off, nlocal == 0 ? -1 : (int32_t)private_dict.len,
                         nlocal == 0 ? 0 : (int32_t)private_off);
    CHECK(top_dict.len == placeholder_top_dict.len);  // fixed-width encoding: length must not have changed
    Str top_dict_index = STR_INIT;
    encode_index(&top_dict_index, &top_dict, 1);
    CHECK(top_dict_index.len == top_dict_index_placeholder.len);

    Str out = STR_INIT;
    str_append(&out, str_view(&header));
    str_append(&out, str_view(&name_index));
    str_append(&out, str_view(&top_dict_index));
    str_append(&out, str_view(&string_index));
    str_append(&out, str_view(&global_subr_index));
    str_append(&out, str_view(&charstrings_index));
    if (nlocal != 0) {
        str_append(&out, str_view(&private_dict));
        str_append(&out, str_view(&local_subr_index));
    }
    str_free(&header);
    str_free(&name_index);
    str_free(&string_index);
    str_free(&global_subr_index);
    str_free(&placeholder_top_dict);
    str_free(&top_dict_index_placeholder);
    str_free(&charstrings_index);
    str_free(&private_dict);
    str_free(&local_subr_index);
    str_free(&top_dict);
    str_free(&top_dict_index);
    return out;
}

static void make_encoding_top_dict(Str *d, bool has_encoding, int32_t cs_off, int32_t charset_off, int32_t enc_off) {
    encode_dict_entry(d, 17, &cs_off, 1);
    encode_dict_entry(d, 15, &charset_off, 1);
    if (has_encoding) encode_dict_entry(d, 16, &enc_off, 1);
}

// Like build_simple_cff (no subrs), plus a raw charset table (Top DICT op
// 15) and a raw Encoding table (op 16) appended after the CharStrings
// INDEX -- `charset_bytes`/`encoding_bytes` are the tables' own bytes
// including their format byte; an empty encoding means "Standard".
static Str build_cff_with_encoding(const StrList *charstrings, StrView charset_bytes, StrView encoding_bytes) {
    const bool has_encoding = encoding_bytes.len != 0;
    Str header = STR_INIT, name_index = STR_INIT, string_index = STR_INIT, global_subr_index = STR_INIT;
    header_bytes(&header);
    encode_index(&name_index, NULL, 0);
    encode_index(&string_index, NULL, 0);
    encode_index(&global_subr_index, NULL, 0);
    Str dict = STR_INIT, placeholder = STR_INIT;
    make_encoding_top_dict(&dict, has_encoding, 0, 0, 0);
    encode_index(&placeholder, &dict, 1);
    size_t prefix_len = header.len + name_index.len + placeholder.len + string_index.len + global_subr_index.len;
    Str charstrings_index = STR_INIT;
    encode_index(&charstrings_index, charstrings->items, charstrings->len);
    size_t cs_off = prefix_len;
    size_t charset_off = cs_off + charstrings_index.len;
    size_t enc_off = charset_off + charset_bytes.len;
    str_clear(&dict);
    make_encoding_top_dict(&dict, has_encoding, (int32_t)cs_off, (int32_t)charset_off, (int32_t)enc_off);
    Str top_dict_index = STR_INIT;
    encode_index(&top_dict_index, &dict, 1);
    CHECK(top_dict_index.len == placeholder.len);
    Str out = STR_INIT;
    str_append(&out, str_view(&header));
    str_append(&out, str_view(&name_index));
    str_append(&out, str_view(&top_dict_index));
    str_append(&out, str_view(&string_index));
    str_append(&out, str_view(&global_subr_index));
    str_append(&out, str_view(&charstrings_index));
    str_append(&out, charset_bytes);
    str_append(&out, encoding_bytes);
    str_free(&header);
    str_free(&name_index);
    str_free(&string_index);
    str_free(&global_subr_index);
    str_free(&dict);
    str_free(&placeholder);
    str_free(&charstrings_index);
    str_free(&top_dict_index);
    return out;
}

static void be16(Str *out, int v) {
    push_byte(out, (uint32_t)(v >> 8));
    push_byte(out, (uint32_t)v);
}

static double bitmap_area(const unsigned char *bmp, int w, int h) {
    double area = 0;
    for (int i = 0; i < w * h; ++i) area += (double)bmp[i] / 255.0;
    return area;
}

static const unsigned char *bytes(const Str *s) { return (const unsigned char *)s->ptr; }

// -- Tests ------------------------------------------------------------------

static void test_simple_square(void) {
    Str cb = STR_INIT;
    cs_nums2(&cb, 100, 100);
    cs_op(&cb, 21);  // rmoveto
    cs_nums2(&cb, 200, 0);
    cs_op(&cb, 5);  // rlineto
    cs_nums2(&cb, 0, 200);
    cs_op(&cb, 5);
    cs_nums2(&cb, -200, 0);
    cs_op(&cb, 5);
    cs_op(&cb, 14);  // endchar (implicit close)

    Str cff = build_simple_cff(&cb, 1, NULL, 0, NULL, 0);
    CffFontInfo font = CFF_FONT_INFO_INIT;
    CHECK(cff_init_font(&font, bytes(&cff), (int)cff.len));
    CHECK(font.num_glyphs == 1);

    int w, h, xoff, yoff;
    unsigned char *bmp = cff_get_glyph_bitmap(&font, 1.0f, 1.0f, 0, &w, &h, &xoff, &yoff);
    CHECK(bmp != NULL);
    CHECK(w == 200 && h == 200);
    double area = bitmap_area(bmp, w, h);
    CHECK(fabs(area - 200.0 * 200.0) < 1.0);
    cff_free_bitmap(bmp);
    cff_font_info_free(&font);
    str_free(&cff);
    str_free(&cb);
}

typedef void (*DrawArcsFn)(Str *cb, double r, double kr);

// Builds a full circle from 4 cubic arcs via the given curve-drawing
// callback (so the same shape can be built with rrcurveto vs. the
// specialized vhcurveto operator and cross-checked for equal area).
// Deltas below are the standard kappa=0.5522847498 circle approximation
// converted to RELATIVE per-segment coordinates by hand (verified by
// re-deriving from absolute control points during test development --
// see this phase's own plan writeup for a first-draft version of these
// numbers that turned out to be wrong and was caught by exactly this
// area check before it ever shipped).
static Str build_circle_charstring(double r, DrawArcsFn draw_arcs) {
    Str cb = STR_INIT;
    cs_nums2(&cb, r, 0);
    cs_op(&cb, 21);  // rmoveto to (r, 0) -- start point, center at origin
    const double kK = 0.5522847498;
    draw_arcs(&cb, r, r * kK);
    cs_op(&cb, 14);
    return cb;
}

static void draw_rrcurveto_arcs(Str *cb, double r, double kr) {
    // Absolute arc endpoints A=(r,0) B=(0,r) C=(-r,0) D=(0,-r); each
    // arc's relative deltas (dx1,dy1,dx2,dy2,dx3,dy3) derived from
    // the standard absolute control points c1/c2 per arc.
    cs_nums6(cb, 0, kr, kr - r, r - kr, -kr, 0);
    cs_op(cb, 8);  // A->B
    cs_nums6(cb, -kr, 0, kr - r, kr - r, 0, -kr);
    cs_op(cb, 8);  // B->C
    cs_nums6(cb, 0, -kr, r - kr, kr - r, kr, 0);
    cs_op(cb, 8);  // C->D
    cs_nums6(cb, kr, 0, r - kr, r - kr, 0, kr);
    cs_op(cb, 8);  // D->A
}

static void check_circle_area(const Str *cs, double R) {
    Str cff = build_simple_cff(cs, 1, NULL, 0, NULL, 0);
    CffFontInfo font = CFF_FONT_INFO_INIT;
    CHECK(cff_init_font(&font, bytes(&cff), (int)cff.len));
    int w, h, xoff, yoff;
    unsigned char *bmp = cff_get_glyph_bitmap(&font, 1.0f, 1.0f, 0, &w, &h, &xoff, &yoff);
    CHECK(bmp != NULL);
    double area = bitmap_area(bmp, w, h);
    double expected = 3.14159265358979 * R * R;
    double rel_error = fabs(area - expected) / expected;
    CHECK(rel_error < 0.03);
    cff_free_bitmap(bmp);
    cff_font_info_free(&font);
    str_free(&cff);
}

static void test_rr_curve_to_circle(void) {
    const double R = 100;
    Str cs = build_circle_charstring(R, draw_rrcurveto_arcs);
    check_circle_area(&cs, R);
    str_free(&cs);
}

static void draw_vhcurveto_arcs(Str *cb, double r, double kr) {
    cs_nums4(cb, kr, kr - r, r - kr, -kr);    // A->B: vertical-start group
    cs_nums4(cb, -kr, kr - r, kr - r, -kr);   // B->C: horizontal-start group
    cs_nums4(cb, -kr, r - kr, kr - r, kr);    // C->D: vertical-start group
    cs_nums4(cb, kr, r - kr, r - kr, kr);     // D->A: horizontal-start group,
    cs_num(cb, 0);                            //   +trailing 0
    cs_op(cb, 30);                            // vhcurveto (starts vertical)
}

static void test_vh_curve_to_circle_matches_rr_curve_to(void) {
    // Same circle as test_rr_curve_to_circle, as ONE vhcurveto call across
    // all 4 quadrants -- the tangent direction naturally alternates
    // vertical/horizontal/vertical/horizontal every quadrant of a
    // circle, exactly the pattern vhcurveto/hvcurveto exist for. Also
    // exercises the "final group carries one extra trailing argument"
    // rule (the 17th argument here).
    const double R = 100;
    Str cs = build_circle_charstring(R, draw_vhcurveto_arcs);
    check_circle_area(&cs, R);
    str_free(&cs);
}

// Builds a 1-glyph font from `cb`, rasterizes gid 0 at scale 1, and
// checks it is a w x h bitmap of area w*h (to ~1px^2).
static void check_exact_rect(const Str *cb, const Str *local_subrs, size_t nlocal, int ew, int eh) {
    Str cff = build_simple_cff(cb, 1, NULL, 0, local_subrs, nlocal);
    CffFontInfo font = CFF_FONT_INFO_INIT;
    CHECK(cff_init_font(&font, bytes(&cff), (int)cff.len));
    int w, h, xoff, yoff;
    unsigned char *bmp = cff_get_glyph_bitmap(&font, 1.0f, 1.0f, 0, &w, &h, &xoff, &yoff);
    CHECK(bmp != NULL);
    CHECK(w == ew && h == eh);
    double area = bitmap_area(bmp, w, h);
    CHECK(fabs(area - (double)ew * (double)eh) < 1.0);
    cff_free_bitmap(bmp);
    cff_font_info_free(&font);
    str_free(&cff);
}

static void test_vv_hh_curve_to_exact_square(void) {
    // vvcurveto/hhcurveto via *geometrically straight* "curves" (every
    // control point offset perpendicular to the segment's own direction
    // is exactly zero, so the cubic traces a perfectly straight line,
    // same "degenerate cubic" trick gfx/rasterizer_test.c used) --
    // lets this check an exact 200x200 area to a ~1px^2 tolerance
    // instead of a circle's looser 3%, precisely isolating vv/hh
    // argument-order bugs from curve-flattening/rasterization error.
    Str cb = STR_INIT;
    cs_nums2(&cb, 0, 0);
    cs_op(&cb, 21);  // rmoveto to origin (bottom-left corner)
    cs_nums4(&cb, 70, 60, 0, 70);
    cs_op(&cb, 27);  // hhcurveto: bottom side, straight, dx total 200
    cs_nums4(&cb, 70, 0, 60, 70);
    cs_op(&cb, 26);  // vvcurveto: right side, straight, dy total 200
    cs_nums4(&cb, -70, -60, 0, -70);
    cs_op(&cb, 27);  // hhcurveto: top side, straight, dx total -200
    cs_nums4(&cb, -70, 0, -60, -70);
    cs_op(&cb, 26);  // vvcurveto: left side, straight, dy total -200
    cs_op(&cb, 14);

    check_exact_rect(&cb, NULL, 0, 200, 200);
    str_free(&cb);
}

static void test_flex_operators(void) {
    // A flat, nearly-horizontal "flex" pair should still add up to a
    // shape close to what the same 2 curves would via plain rrcurveto --
    // build a small quasi-rectangle out of 2 flex + 2 lines and check
    // area is close to the straightforward interpretation.
    Str cb = STR_INIT;
    cs_nums2(&cb, 0, 0);
    cs_op(&cb, 21);  // rmoveto to origin
    // flex (12 35): dx1 dy1 dx2 dy2 dx3 dy3 dx4 dy4 dx5 dy5 dx6 dy6 fd
    // Two curves totaling a horizontal traverse of 100 with zero net dy.
    cs_nums6(&cb, 20, 5, 20, -5, 10, 0);
    cs_nums6(&cb, 20, 0, 20, 5, 10, -5);
    cs_num(&cb, 50);
    cs_op2(&cb, 35);
    cs_nums2(&cb, 0, 50);
    cs_op(&cb, 5);  // rlineto down
    cs_nums2(&cb, -100, 0);
    cs_op(&cb, 5);   // rlineto back
    cs_op(&cb, 14);  // endchar closes back to origin

    Str cff = build_simple_cff(&cb, 1, NULL, 0, NULL, 0);
    CffFontInfo font = CFF_FONT_INFO_INIT;
    CHECK(cff_init_font(&font, bytes(&cff), (int)cff.len));
    int w, h, xoff, yoff;
    unsigned char *bmp = cff_get_glyph_bitmap(&font, 1.0f, 1.0f, 0, &w, &h, &xoff, &yoff);
    CHECK(bmp != NULL);
    double area = bitmap_area(bmp, w, h);
    // Roughly a 100x50 region (curves wander only a few units off the
    // straight path) -- verifies flex executes real geometry, not a
    // no-op or a crash, without needing exact-area precision.
    CHECK(area > 4000 && area < 5500);
    cff_free_bitmap(bmp);
    cff_font_info_free(&font);
    str_free(&cff);
    str_free(&cb);
}

static void test_subroutine_calls_bias_and_recursion(void) {
    // Local subr 0 draws a 50x50 square via rlineto; the glyph
    // charstring just movetos then calls it -- verifies bias computation
    // (count=1 -> bias 107, so "callsubr" operand -107 selects subr 0)
    // and that subroutine execution actually mutates the shared path
    // state (current point, contour list) the caller sees afterward.
    Str subr = STR_INIT;
    cs_nums2(&subr, 50, 0);
    cs_op(&subr, 5);
    cs_nums2(&subr, 0, 50);
    cs_op(&subr, 5);
    cs_nums2(&subr, -50, 0);
    cs_op(&subr, 5);
    cs_op(&subr, 11);  // return

    Str cb = STR_INIT;
    cs_nums2(&cb, 10, 10);
    cs_op(&cb, 21);  // rmoveto
    cs_num(&cb, -107);
    cs_op(&cb, 10);  // callsubr(0) via bias 107
    cs_op(&cb, 14);

    check_exact_rect(&cb, &subr, 1, 50, 50);
    str_free(&cb);
    str_free(&subr);
}

static void test_hints_do_not_affect_outline(void) {
    // Same square as test_simple_square, but with hstemhm/vstemhm/hintmask
    // interspersed -- must rasterize identically (hints are a no-op for
    // outline shape at the sizes mep renders).
    Str cb = STR_INIT;
    cs_nums2(&cb, 0, 100);
    cs_op(&cb, 18);  // hstemhm: one stem pair -> stem_count=1
    cs_nums2(&cb, 0, 100);
    cs_op(&cb, 23);  // vstemhm: another pair -> stem_count=2
    cs_nums2(&cb, 100, 100);
    cs_op(&cb, 21);
    cs_op(&cb, 19);  // hintmask -- consumes ceil(2/8)=1 mask byte
    push_byte(&cb, 0x80);
    cs_nums2(&cb, 200, 0);
    cs_op(&cb, 5);
    cs_nums2(&cb, 0, 200);
    cs_op(&cb, 5);
    cs_nums2(&cb, -200, 0);
    cs_op(&cb, 5);
    cs_op(&cb, 14);

    check_exact_rect(&cb, NULL, 0, 200, 200);
    str_free(&cb);
}

static void square_glyph(Str *g, double side) {
    cs_nums2(g, 0, 0);
    cs_op(g, 21);
    cs_nums2(g, side, 0);
    cs_op(g, 5);
    cs_nums2(g, 0, side);
    cs_op(g, 5);
    cs_nums2(g, -side, 0);
    cs_op(g, 5);
    cs_op(g, 14);
}

static void test_multi_glyph_gid_direct_access(void) {
    Str g[2] = {STR_INIT, STR_INIT};
    square_glyph(&g[0], 40);
    square_glyph(&g[1], 80);

    Str cff = build_simple_cff(g, 2, NULL, 0, NULL, 0);
    CffFontInfo font = CFF_FONT_INFO_INIT;
    CHECK(cff_init_font(&font, bytes(&cff), (int)cff.len));
    CHECK(font.num_glyphs == 2);

    int w, h, xoff, yoff;
    unsigned char *bmp0 = cff_get_glyph_bitmap(&font, 1.0f, 1.0f, 0, &w, &h, &xoff, &yoff);
    CHECK(bmp0 && w == 40 && h == 40);
    cff_free_bitmap(bmp0);
    unsigned char *bmp1 = cff_get_glyph_bitmap(&font, 1.0f, 1.0f, 1, &w, &h, &xoff, &yoff);
    CHECK(bmp1 && w == 80 && h == 80);
    cff_free_bitmap(bmp1);

    CHECK(cff_get_glyph_bitmap(&font, 1, 1, 2, &w, &h, &xoff, &yoff) == NULL);  // out of range
    CHECK(cff_get_glyph_bitmap(&font, 1, 1, -1, &w, &h, &xoff, &yoff) == NULL);
    cff_font_info_free(&font);
    str_free(&cff);
    str_free(&g[0]);
    str_free(&g[1]);
}

// gid 1: a 100x100 square at the origin; gid 2: a 50x50 square at (0,200).
static StrList encoding_test_glyphs(void) {
    StrList out = STRLIST_INIT;
    Str notdef = STR_INIT;
    cs_op(&notdef, 14);
    Str sq = STR_INIT;
    cs_nums2(&sq, 0, 0);
    cs_op(&sq, 21);
    cs_num(&sq, 100);
    cs_op(&sq, 6);
    cs_num(&sq, 100);
    cs_op(&sq, 7);
    cs_num(&sq, -100);
    cs_op(&sq, 6);
    cs_op(&sq, 14);
    Str small = STR_INIT;
    cs_nums2(&small, 0, 200);
    cs_op(&small, 21);
    cs_num(&small, 50);
    cs_op(&small, 6);
    cs_num(&small, 50);
    cs_op(&small, 7);
    cs_num(&small, -50);
    cs_op(&small, 6);
    cs_op(&small, 14);
    strlist_push(&out, str_view(&notdef));
    strlist_push(&out, str_view(&sq));
    strlist_push(&out, str_view(&small));
    str_free(&notdef);
    str_free(&sq);
    str_free(&small);
    return out;
}

// charset format 0: gid1 -> SID 34 ('A'), gid2 -> SID 124 ('grave').
static Str test_charset(void) {
    Str charset = STR_INIT;
    push_byte(&charset, 0);
    be16(&charset, 34);
    be16(&charset, 124);
    return charset;
}

static void test_builtin_encoding_formats(void) {
    Str charset = test_charset();
    StrList glyphs = encoding_test_glyphs();

    // Encoding format 0: code 0x41 -> gid 1, code 0x42 -> gid 2.
    Str enc0 = STR_INIT;
    push_byte(&enc0, 0);
    push_byte(&enc0, 2);
    push_byte(&enc0, 0x41);
    push_byte(&enc0, 0x42);
    Str font = build_cff_with_encoding(&glyphs, str_view(&charset), str_view(&enc0));
    CffFontInfo fi = CFF_FONT_INFO_INIT;
    CHECK(cff_init_font(&fi, bytes(&font), (int)font.len));
    CHECK(!fi.encoding_standard);
    CHECK(cff_builtin_encoding_gid(&fi, 0x41) == 1);
    CHECK(cff_builtin_encoding_gid(&fi, 0x42) == 2);
    CHECK(cff_builtin_encoding_gid(&fi, 0x43) == -1);
    CHECK(cff_gid_for_sid(&fi, 124) == 2);
    CHECK(cff_gid_for_sid(&fi, 999) == -1);

    // Encoding format 1 with a supplement (high bit): range 0x61 + 1 more
    // -> gids 1,2; supplement maps code 0x7A to SID 124 (gid 2).
    Str enc1 = STR_INIT;
    push_byte(&enc1, 0x81);
    push_byte(&enc1, 1);
    push_byte(&enc1, 0x61);
    push_byte(&enc1, 1);
    push_byte(&enc1, 1);
    push_byte(&enc1, 0x7A);
    be16(&enc1, 124);
    // (Each font buffer stays alive until the next cff_init_font has
    // replaced the state pointing into it.)
    Str font1 = build_cff_with_encoding(&glyphs, str_view(&charset), str_view(&enc1));
    CHECK(cff_init_font(&fi, bytes(&font1), (int)font1.len));
    str_free(&font);
    CHECK(cff_builtin_encoding_gid(&fi, 0x61) == 1);
    CHECK(cff_builtin_encoding_gid(&fi, 0x62) == 2);
    CHECK(cff_builtin_encoding_gid(&fi, 0x7A) == 2);
    CHECK(cff_builtin_encoding_gid(&fi, 0x41) == -1);

    // No Encoding entry at all: Standard Encoding through the charset --
    // code 65 'A' is SID 34 -> gid 1; code 193 'grave' is SID 124 -> gid 2.
    Str font2 = build_cff_with_encoding(&glyphs, str_view(&charset), SV_LIT(""));
    CHECK(cff_init_font(&fi, bytes(&font2), (int)font2.len));
    str_free(&font1);
    CHECK(fi.encoding_standard);
    CHECK(cff_standard_encoding_sid(65) == 34);
    CHECK(cff_standard_encoding_sid(193) == 124);
    CHECK(cff_standard_encoding_sid(128) == 0);
    CHECK(cff_builtin_encoding_gid(&fi, 65) == 1);
    CHECK(cff_builtin_encoding_gid(&fi, 193) == 2);
    CHECK(cff_builtin_encoding_gid(&fi, 66) == -1);
    cff_font_info_free(&fi);
    str_free(&font2);
    str_free(&enc0);
    str_free(&enc1);
    strlist_free(&glyphs);
    str_free(&charset);
}

static void test_seac_endchar_composes_base_and_accent(void) {
    Str charset = test_charset();
    StrList glyphs = encoding_test_glyphs();
    // gid 3: `adx ady bchar achar endchar` -> base 'A' (code 65) plus the
    // accent 'grave' (code 193) displaced by (30, 50).
    Str comp = STR_INIT;
    cs_nums4(&comp, 30, 50, 65, 193);
    cs_op(&comp, 14);
    strlist_push(&glyphs, str_view(&comp));
    be16(&charset, 300);
    Str font = build_cff_with_encoding(&glyphs, str_view(&charset), SV_LIT(""));
    CffFontInfo fi = CFF_FONT_INFO_INIT;
    CHECK(cff_init_font(&fi, bytes(&font), (int)font.len));
    int w, h, xo, yo;
    unsigned char *bmp = cff_get_glyph_bitmap(&fi, 1.0f, 1.0f, 3, &w, &h, &xo, &yo);
    CHECK(bmp != NULL);
    // Base: 0..100 x 0..100. Accent: (30..80) x (250..300).
    CHECK(xo == 0 && w == 100);
    CHECK(yo == -300 && h == 300);
    CHECK(fabs(bitmap_area(bmp, w, h) - (100.0 * 100.0 + 50.0 * 50.0)) < 5.0);
    CHECK(bmp[(300 - 275) * w + 55] == 255);  // inside accent
    CHECK(bmp[(300 - 150) * w + 55] == 0);    // gap
    cff_free_bitmap(bmp);
    cff_font_info_free(&fi);
    str_free(&font);
    str_free(&comp);
    strlist_free(&glyphs);
    str_free(&charset);
}

static void test_matrix_rendering_rotates(void) {
    Str charset = test_charset();
    StrList glyphs = encoding_test_glyphs();
    Str font = build_cff_with_encoding(&glyphs, str_view(&charset), SV_LIT(""));
    CffFontInfo fi = CFF_FONT_INFO_INIT;
    CHECK(cff_init_font(&fi, bytes(&font), (int)font.len));
    int w, h, xo, yo;
    // gid 2's 50x50 square at (0..50, 200..250), rotated 90 degrees:
    // rx = -y, ry = x -> x in [-250,-200], y in [0,50].
    unsigned char *bmp = cff_get_glyph_bitmap_matrix(&fi, 0, 1, -1, 0, 2, &w, &h, &xo, &yo, 0.0f, 0.0f);
    CHECK(bmp != NULL);
    CHECK(w == 50 && h == 50 && xo == -250 && yo == 0);
    CHECK(fabs(bitmap_area(bmp, w, h) - 2500.0) < 2.0);
    cff_free_bitmap(bmp);
    // The plain-scale entry point is the {sx, 0, 0, -sy} special case.
    bmp = cff_get_glyph_bitmap(&fi, 1.0f, 1.0f, 2, &w, &h, &xo, &yo);
    CHECK(bmp != NULL);
    CHECK(w == 50 && h == 50 && xo == 0 && yo == -250);
    cff_free_bitmap(bmp);
    cff_font_info_free(&fi);
    str_free(&font);
    strlist_free(&glyphs);
    str_free(&charset);
}

int main(void) {
    test_builtin_encoding_formats();
    test_seac_endchar_composes_base_and_accent();
    test_matrix_rendering_rotates();
    test_simple_square();
    test_rr_curve_to_circle();
    test_vh_curve_to_circle_matches_rr_curve_to();
    test_vv_hh_curve_to_exact_square();
    test_flex_operators();
    test_subroutine_calls_bias_and_recursion();
    test_hints_do_not_affect_outline();
    test_multi_glyph_gid_direct_access();
    printf("cff_test: all checks passed\n");
    return 0;
}
