// gfx/type1.h/.c coverage: a synthetic Type 1 font program is built
// here (cleartext header, a real eexec-encrypted private portion with
// lenIV-encrypted charstrings, Subrs, CharStrings, custom /Encoding) in
// each of the three layouts t1_init_font accepts -- PDF-embedded/PFB-style
// binary eexec, PFB segmented container, and hex-encoded PFA -- and
// its glyphs rasterized through the shared gfx/rasterizer outline
// rasterizer. Real-font behavior (Latin Modern / Computer Modern from
// pdflatex output) was verified live against poppler's rendering of
// the same pages.

#include "gfx/type1.h"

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

static void push_byte(Str *s, uint32_t v) { str_push(s, (char)(unsigned char)(v & 0xFF)); }

// Type 1 charstring number encoding (spec 6.2): the 32-bit form for
// everything, for builder simplicity.
static void num(Str *s, int v) {
    uint32_t u = (uint32_t)v;
    push_byte(s, 255);
    push_byte(s, u >> 24);
    push_byte(s, u >> 16);
    push_byte(s, u >> 8);
    push_byte(s, u);
}
static void op(Str *s, int o) { push_byte(s, (uint32_t)o); }
static void esc(Str *s, int o) {
    op(s, 12);
    op(s, o);
}

// Spec chapter 7 encryption, prefixing `lead` throwaway bytes; appended to `out`.
static void encrypt(Str *out, StrView plain, uint16_t r, int lead) {
    const uint16_t c1 = 52845, c2 = 22719;
    for (size_t i = 0; i < (size_t)lead + plain.len; i++) {
        unsigned char p = i < (size_t)lead ? (unsigned char)'X' : (unsigned char)plain.ptr[i - (size_t)lead];
        unsigned char c = (unsigned char)(p ^ (r >> 8));
        // unsigned arithmetic: (c + r) * c1 overflows int (the old C++ test
        // relied on that signed overflow; the low 16 bits are the same).
        r = (uint16_t)(((uint32_t)c + r) * c1 + c2);
        push_byte(out, c);
    }
}

// The declared length counts the 4 lenIV lead bytes, as in a real font.
static void blob(Str *out, const Str *cs) {
    Str enc = STR_INIT;
    encrypt(&enc, str_view(cs), 4330, 4);
    str_appendf(out, "%zu RD ", enc.len);
    str_append(out, str_view(&enc));
    str_free(&enc);
}

typedef struct Glyph {
    const char *name;
    Str charstring;
} Glyph;

// A square with its lower-left at the current point, `size` on a side.
static void square(Str *s, int size) {
    num(s, size);
    op(s, 6);
    num(s, size);
    op(s, 7);
    num(s, -size);
    op(s, 6);
    op(s, 9);
}

static void build_private_portion(Str *p, const Glyph *glyphs, size_t nglyphs, const StrList *subrs) {
    str_append_cstr(p, "dup /Private 8 dict dup begin\n/lenIV 4 def\n");
    if (subrs->len != 0) {
        str_appendf(p, "/Subrs %zu array\n", subrs->len);
        for (size_t i = 0; i < subrs->len; ++i) {
            str_appendf(p, "dup %zu ", i);
            blob(p, &subrs->items[i]);
            str_append_cstr(p, " NP\n");
        }
        str_append_cstr(p, "ND\n");
    }
    str_appendf(p, "end\n/CharStrings %zu dict dup begin\n", nglyphs);
    for (size_t i = 0; i < nglyphs; i++) {
        str_appendf(p, "/%s ", glyphs[i].name);
        blob(p, &glyphs[i].charstring);
        str_append_cstr(p, " ND\n");
    }
    str_append_cstr(p, "end\nend\nmark currentfile closefile\n");
}

static const char kClearText[] = "%!PS-AdobeFont-1.0: SynthFont 001.000\n"
                                 "/FontName /SynthFont def\n"
                                 "/FontMatrix [0.001 0 0 0.001 0 0] readonly def\n"
                                 "/Encoding 256 array\n"
                                 "0 1 255 {1 index exch /.notdef put} for\n"
                                 "dup 65 /A put\n"
                                 "dup 66 /B put\n"
                                 "dup 200 /C put\n"
                                 "readonly def\n"
                                 "currentdict end\ncurrentfile eexec\n";

enum { kNumGlyphs = 6 };

static void standard_glyphs(Glyph g[kNumGlyphs]) {
    static const char *const names[kNumGlyphs] = {".notdef", "A", "B", "C", "D", "E"};
    for (int i = 0; i < kNumGlyphs; i++) {
        g[i].name = names[i];
        str_init(&g[i].charstring);
    }
    Str *s = &g[0].charstring;
    num(s, 0);
    num(s, 250);
    op(s, 13);
    op(s, 14);
    // A: sidebearing 10, width 600, a 100-unit square at (10,0).
    s = &g[1].charstring;
    num(s, 10);
    num(s, 600);
    op(s, 13);
    num(s, 0);
    num(s, 0);
    op(s, 21);
    square(s, 100);
    op(s, 14);
    // B: same square drawn via Subrs[3] (sidebearing 20, width 700).
    s = &g[2].charstring;
    num(s, 20);
    num(s, 700);
    op(s, 13);
    num(s, 0);
    num(s, 0);
    op(s, 21);
    num(s, 3);
    op(s, 10);
    op(s, 9);
    op(s, 14);
    // C: seac composite -- base A, accent B displaced by (adx 50, ady 150), asb = B's own sidebearing 20.
    s = &g[3].charstring;
    num(s, 10);
    num(s, 600);
    op(s, 13);
    num(s, 20);
    num(s, 50);
    num(s, 150);
    num(s, 65);
    num(s, 66);
    esc(s, 6);
    // D: flex bump from (0,0) to (100,0) via the standard OtherSubrs protocol, then a box beneath.
    s = &g[4].charstring;
    num(s, 0);
    num(s, 500);
    op(s, 13);
    num(s, 0);
    num(s, 40);
    op(s, 21);
    num(s, 1);
    op(s, 10);  // Subrs[1]: flex start
    static const int flex_pts[7][2] = {
        {0, 0},    // reference point
        {10, 20},  // c1
        {20, 10},  // c2
        {20, 0},   // p1 (50,70)
        {20, 0},   // c3
        {20, -10}, // c4
        {10, -20}, // p2 (100,40)
    };
    for (int i = 0; i < 7; i++) {
        num(s, flex_pts[i][0]);
        num(s, flex_pts[i][1]);
        op(s, 21);
        num(s, 2);
        op(s, 10);
    }
    num(s, 50);
    num(s, 100);
    num(s, 40);
    num(s, 0);
    op(s, 10);  // Subrs[0]: flex end (fd, end x, end y)
    num(s, -40);
    op(s, 7);
    num(s, -100);
    op(s, 6);
    op(s, 9);
    op(s, 14);
    // E: fractional width via div (spec: `a b div`): 900/2 = 450.
    s = &g[5].charstring;
    num(s, 0);
    num(s, 900);
    num(s, 2);
    esc(s, 12);
    op(s, 13);
    op(s, 14);
}

static StrList standard_subrs(void) {
    StrList out = STRLIST_INIT;
    Str s = STR_INIT;
    num(&s, 3);
    num(&s, 0);
    esc(&s, 16);
    esc(&s, 17);
    esc(&s, 17);
    esc(&s, 33);
    op(&s, 11);  // 3 0 callothersubr pop pop setcurrentpoint
    strlist_push(&out, str_view(&s));
    str_clear(&s);
    num(&s, 0);
    num(&s, 1);
    esc(&s, 16);
    op(&s, 11);  // 0 1 callothersubr
    strlist_push(&out, str_view(&s));
    str_clear(&s);
    num(&s, 0);
    num(&s, 2);
    esc(&s, 16);
    op(&s, 11);  // 0 2 callothersubr
    strlist_push(&out, str_view(&s));
    str_clear(&s);
    square(&s, 100);
    op(&s, 11);
    strlist_push(&out, str_view(&s));
    str_free(&s);
    return out;
}

// The eexec-encrypted private portion, appended to `out`.
static void encrypted_private(Str *out) {
    Glyph glyphs[kNumGlyphs];
    standard_glyphs(glyphs);
    StrList subrs = standard_subrs();
    Str priv = STR_INIT;
    build_private_portion(&priv, glyphs, kNumGlyphs, &subrs);
    encrypt(out, str_view(&priv), 55665, 4);
    str_free(&priv);
    strlist_free(&subrs);
    for (int i = 0; i < kNumGlyphs; i++) str_free(&glyphs[i].charstring);
}

static void append_trailer(Str *out) {
    for (int i = 0; i < 512; i++) str_push(out, '0');
    str_append_cstr(out, "\ncleartomark\n");
}

static Str build_binary_font(void) {
    Str out = STR_INIT;
    str_append_cstr(&out, kClearText);
    encrypted_private(&out);
    append_trailer(&out);
    return out;
}

static void segment(Str *out, int type, const Str *data) {
    push_byte(out, 0x80);
    push_byte(out, (uint32_t)type);
    uint32_t n = (uint32_t)data->len;
    for (int b = 0; b < 4; ++b) push_byte(out, n >> (8 * b));
    str_append(out, str_view(data));
}

static Str build_pfb_font(void) {
    Str clear = STR_INIT, bin = STR_INIT, trailer = STR_INIT, out = STR_INIT;
    str_append_cstr(&clear, kClearText);
    encrypted_private(&bin);
    append_trailer(&trailer);
    segment(&out, 1, &clear);
    segment(&out, 2, &bin);
    segment(&out, 1, &trailer);
    str_append_n(&out, "\x80\x03", 2);
    str_free(&clear);
    str_free(&bin);
    str_free(&trailer);
    return out;
}

static Str build_hex_font(void) {
    Str bin = STR_INIT;
    encrypted_private(&bin);
    Str out = STR_INIT;
    str_append_cstr(&out, kClearText);
    const char *digits = "0123456789abcdef";
    for (size_t i = 0; i < bin.len; ++i) {
        unsigned char c = (unsigned char)bin.ptr[i];
        str_push(&out, digits[c >> 4]);
        str_push(&out, digits[c & 15]);
        if (i % 32 == 31) str_push(&out, '\n');
    }
    str_push(&out, '\n');
    append_trailer(&out);
    str_free(&bin);
    return out;
}

static const unsigned char *B(const Str *s) { return (const unsigned char *)s->ptr; }

static void check_common_structure(const T1FontInfo *fi) {
    CHECK(fi->num_glyphs == 6);
    CHECK(fi->subrs.len == 4);
    CHECK(fi->font_matrix[0] == 0.001);
    CHECK(!fi->encoding_standard);
    CHECK(t1_gid_for_name(fi, "A", 1) == 1);
    CHECK(t1_gid_for_name(fi, "zzz", 3) == -1);
    CHECK(fi->builtin_encoding[65] == 1);
    CHECK(fi->builtin_encoding[66] == 2);
    CHECK(fi->builtin_encoding[200] == 3);
    CHECK(fi->builtin_encoding[67] == -1);
    CHECK(t1_get_glyph_advance(fi, 1) == 600);
    CHECK(t1_get_glyph_advance(fi, 5) == 450);  // div
}

static void test_binary_eexec_font(void) {
    Str font = build_binary_font();
    T1FontInfo fi;
    t1_font_info_init(&fi);
    CHECK(t1_init_font(&fi, B(&font), (int)font.len));
    check_common_structure(&fi);

    int w, h, xo, yo;
    unsigned char *bmp = t1_get_glyph_bitmap(&fi, 1.0f, 1.0f, 1, &w, &h, &xo, &yo);
    CHECK(bmp != NULL);
    CHECK(w == 100 && h == 100 && xo == 10 && yo == -100);  // square at (10..110, 0..100), y-down output
    CHECK(bmp[50 * 100 + 50] == 255);
    t1_free_bitmap(bmp);

    // B draws its square through a Subr; the outline is identical apart from the sidebearing.
    bmp = t1_get_glyph_bitmap(&fi, 1.0f, 1.0f, 2, &w, &h, &xo, &yo);
    CHECK(bmp != NULL);
    CHECK(w == 100 && h == 100 && xo == 20 && yo == -100);
    t1_free_bitmap(bmp);

    // Empty outline (.notdef here) -> NULL, like the other engines.
    CHECK(t1_get_glyph_bitmap(&fi, 1.0f, 1.0f, 0, &w, &h, &xo, &yo) == NULL);
    t1_font_info_free(&fi);
    str_free(&font);
}

static void test_seac_composition(void) {
    Str font = build_binary_font();
    T1FontInfo fi;
    t1_font_info_init(&fi);
    CHECK(t1_init_font(&fi, B(&font), (int)font.len));
    int w, h, xo, yo;
    unsigned char *bmp = t1_get_glyph_bitmap(&fi, 1.0f, 1.0f, 3, &w, &h, &xo, &yo);
    CHECK(bmp != NULL);
    // Base A: x 10..110, y 0..100. Accent B's sidebearing point lands at
    // (sbx + adx - asb, ady) = (10 + 50 - 20, 150) relative to B's own
    // sidebearing (20): square at x 60..160, y 150..250.
    CHECK(xo == 10 && w == 150);
    CHECK(yo == -250 && h == 250);
    CHECK(bmp[(250 - 50) * 150 + (50 - 10)] == 255);    // inside base
    CHECK(bmp[(250 - 200) * 150 + (100 - 10)] == 255);  // inside accent
    CHECK(bmp[(250 - 125) * 150 + (50 - 10)] == 0);     // gap between them
    t1_free_bitmap(bmp);
    t1_font_info_free(&fi);
    str_free(&font);
}

static void test_flex_via_other_subrs(void) {
    Str font = build_binary_font();
    T1FontInfo fi;
    t1_font_info_init(&fi);
    CHECK(t1_init_font(&fi, B(&font), (int)font.len));
    int w, h, xo, yo;
    unsigned char *bmp = t1_get_glyph_bitmap(&fi, 1.0f, 1.0f, 4, &w, &h, &xo, &yo);
    CHECK(bmp != NULL);
    // Box 0..100 x 0..40 with a flex bump on top peaking near y=62.
    CHECK(w == 100 && xo == 0);
    CHECK(h >= 60 && h <= 71);
    CHECK(bmp[(h - 20) * w + 50] == 255);  // inside the box
    CHECK(bmp[(h - 58) * w + 50] > 0);     // inside the bump, near its peak
    CHECK(bmp[(h - 50) * w + 2] == 0);     // the bump is a curve: its ends are low
    t1_free_bitmap(bmp);
    t1_font_info_free(&fi);
    str_free(&font);
}

static void test_pfb_container_and_hex_eexec(void) {
    Str pfb = build_pfb_font();
    T1FontInfo fi;
    t1_font_info_init(&fi);
    CHECK(t1_init_font(&fi, B(&pfb), (int)pfb.len));
    check_common_structure(&fi);

    Str hex = build_hex_font();
    T1FontInfo fh;
    t1_font_info_init(&fh);
    CHECK(t1_init_font(&fh, B(&hex), (int)hex.len));
    check_common_structure(&fh);
    CHECK(fh.charstrings.items[1].len == fi.charstrings.items[1].len &&
          memcmp(fh.charstrings.items[1].data, fi.charstrings.items[1].data, fi.charstrings.items[1].len) == 0);
    t1_font_info_free(&fh);
    str_free(&hex);
    t1_font_info_free(&fi);
    str_free(&pfb);
}

static void test_rotation_matrix(void) {
    Str font = build_binary_font();
    T1FontInfo fi;
    t1_font_info_init(&fi);
    CHECK(t1_init_font(&fi, B(&font), (int)font.len));
    int w, h, xo, yo;
    // A's square (10..110 x 0..100) through a 90-degree rotation plus
    // half scale: rx = -y/2, ry = x/2.
    unsigned char *bmp = t1_get_glyph_bitmap_matrix(&fi, 0, 0.5f, -0.5f, 0, 1, &w, &h, &xo, &yo, 0.0f, 0.0f);
    CHECK(bmp != NULL);
    CHECK(w == 50 && h == 50 && xo == -50 && yo == 5);
    t1_free_bitmap(bmp);
    t1_font_info_free(&fi);
    str_free(&font);
}

static void test_standard_encoding_and_garbage(void) {
    CHECK(strcmp(t1_standard_encoding_name(65), "A") == 0);
    CHECK(strcmp(t1_standard_encoding_name(193), "grave") == 0);
    CHECK(strcmp(t1_standard_encoding_name(251), "germandbls") == 0);
    CHECK(t1_standard_encoding_name(0) == NULL);
    CHECK(t1_standard_encoding_name(128) == NULL);

    T1FontInfo fi;
    t1_font_info_init(&fi);
    Str junk = STR_INIT;
    str_append_cstr(&junk, "%!PS-AdobeFont-1.0: nothing here\n/FontMatrix [0.001 0 0 0.001 0 0] def\n");
    CHECK(!t1_init_font(&fi, B(&junk), (int)junk.len));
    Str truncated = build_binary_font();
    str_truncate(&truncated, 400);
    CHECK(!t1_init_font(&fi, B(&truncated), (int)truncated.len) || fi.num_glyphs <= 6);
    t1_font_info_free(&fi);
    str_free(&junk);
    str_free(&truncated);
}

int main(void) {
    test_binary_eexec_font();
    test_seac_composition();
    test_flex_via_other_subrs();
    test_pfb_container_and_hex_eexec();
    test_rotation_matrix();
    test_standard_encoding_and_garbage();
    printf("type1_test: all checks passed\n");
    return 0;
}
