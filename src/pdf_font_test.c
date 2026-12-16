// PDFIUM_REMOVAL_PLAN.md Phase 10 coverage for pdf_font.h/.c's font-
// dict wiring. A `build_doc`-style helper (same "compute offsets from
// actual string positions" approach as pdf_xref_test/
// pdf_document_test/pdf_content_test) builds synthetic simple
// and composite font dicts to test /Widths, /W, /Differences,
// /CIDToGIDMap, and standard-14 substitution in isolation. Real
// embedded-font behavior (actual glyph outlines resolving correctly
// through a real CFF/TrueType program) is verified separately via
// pdf_content_test's end-to-end text-rendering tests against real
// fixture fonts, since that needs the full pdf_render_content_stream pipeline
// to be meaningful (a bitmap in isolation proves little without seeing
// it drawn at the right place).

#include "pdf_font.h"

#include "base/str.h"
#include "gfx/cff.h"
#include "gfx/type1.h"
#include "pdf_encodings.h"
#include "pdf_object.h"
#include "pdf_xref.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static const unsigned char *B(const Str *s) { return (const unsigned char *)s->ptr; }

typedef struct DocObj {
    int num;
    StrView body;
} DocObj;

#define OBJ(n, lit) {(n), SV_LIT(lit)}

static void xref_line(Str *doc, long long offset, int gen, char kind) {
    str_appendf(doc, "%010lld %05d %c \n", offset, gen, kind);
}

static Str build_doc(const DocObj *objects, size_t count, int root_num) {
    Str doc = str_from_cstr("%PDF-1.4\n");
    size_t *offsets = calloc(count ? count : 1, sizeof *offsets);
    if (!offsets) abort();
    int max_num = 0;
    for (size_t i = 0; i < count; ++i) {
        offsets[i] = doc.len;
        str_appendf(&doc, "%d 0 obj\n", objects[i].num);
        str_append(&doc, objects[i].body);
        str_append_cstr(&doc, "\nendobj\n");
        if (objects[i].num > max_num) max_num = objects[i].num;
    }
    size_t xref_off = doc.len;
    str_appendf(&doc, "xref\n0 %d\n", max_num + 1);
    xref_line(&doc, 0, 65535, 'f');
    for (int n = 1; n <= max_num; ++n) {
        size_t found = count;
        for (size_t i = 0; i < count; ++i) {
            if (objects[i].num == n) {
                found = i;
                break;
            }
        }
        if (found == count)
            xref_line(&doc, 0, 0, 'f');
        else
            xref_line(&doc, (long long)offsets[found], 0, 'n');
    }
    str_appendf(&doc, "trailer\n<< /Size %d /Root %d 0 R >>\n", max_num + 1, root_num);
    str_appendf(&doc, "startxref\n%zu\n%%%%EOF\n", xref_off);
    free(offsets);
    return doc;
}

#define BUILD_DOC(arr, root) build_doc((arr), sizeof(arr) / sizeof((arr)[0]), (root))

// Loads `doc`'s xref into `table` (already initialized) and resolves
// `font_obj_num` into `*out` (initialized).
static void load_font_dict(const Str *doc, PdfXref *table, int font_obj_num, PdfObj *out) {
    pdf_xref_load(table, B(doc), doc->len);
    pdf_xref_resolve_object(B(doc), doc->len, table, font_obj_num, 0, out);
}

// A font loaded from `doc`'s object `font_obj_num`, with everything it
// needed; release with font_fixture_free.
typedef struct FontFixture {
    Str doc;
    PdfXref table;
    PdfObj dict;
    PdfFont *font;
} FontFixture;

static void font_fixture_load(FontFixture *f, Str doc, int font_obj_num) {
    f->doc = doc;
    pdf_xref_init(&f->table);
    pdf_obj_init(&f->dict);
    load_font_dict(&f->doc, &f->table, font_obj_num, &f->dict);
    f->font = pdf_font_new();
    pdf_font_load(f->font, B(&f->doc), f->doc.len, &f->table, &f->dict);
}

static void font_fixture_free(FontFixture *f) {
    pdf_font_free(f->font);
    pdf_obj_free(&f->dict);
    pdf_xref_free(&f->table);
    str_free(&f->doc);
}

// pdf_font_unicode_text(font, code) == expected.
static bool unicode_text_is(const PdfFont *font, uint32_t code, const char *expected) {
    Str s = STR_INIT;
    pdf_font_unicode_text(font, code, &s);
    bool eq = sv_eq_cstr(str_view(&s), expected);
    str_free(&s);
    return eq;
}

static bool unicode_text_empty(const PdfFont *font, uint32_t code) {
    Str s = STR_INIT;
    pdf_font_unicode_text(font, code, &s);
    bool empty = s.len == 0;
    str_free(&s);
    return empty;
}

static void TestStandard14SubstitutionResolvesGlyphs(void) {
    // No FontFile at all -> standard-14 (Helvetica) substitution via
    // mep's own vendored Liberation Sans.
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 65 /LastChar 65 /Widths [700] >>"),
    };
    FontFixture f;
    f.doc = BUILD_DOC(objs, 1);
    pdf_xref_init(&f.table);
    pdf_obj_init(&f.dict);
    load_font_dict(&f.doc, &f.table, 3, &f.dict);
    CHECK(pdf_obj_is_dict(&f.dict));

    f.font = pdf_font_new();
    pdf_font_load(f.font, B(&f.doc), f.doc.len, &f.table, &f.dict);
    CHECK(pdf_font_bytes_per_code(f.font) == 1);
    CHECK(pdf_font_width(f.font, 'A') == 700);  // from /Widths, not a substitute-derived fallback

    int w, h, xoff, yoff;
    unsigned char *bmp = pdf_font_glyph_bitmap(f.font, 'A', 20.0f, 20.0f, &w, &h, &xoff, &yoff);
    CHECK(bmp != NULL);  // Liberation Sans has a real 'A' glyph
    CHECK(w > 0 && h > 0);
    pdf_font_free_glyph_bitmap(f.font, bmp);
    font_fixture_free(&f);
}

static void TestStandard14BoldItalicSelection(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type1 /BaseFont /Times-BoldItalic >>"),
        OBJ(4, "<< /Type /Font /Subtype /Type1 /BaseFont /Courier >>"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfXref table;
    pdf_xref_init(&table);
    // Both should resolve to SOME glyph for 'A' (Liberation Serif Bold
    // Italic / Liberation Mono Regular respectively) -- the exact
    // substitute chosen isn't independently observable through this
    // API, but a successful, differently-shaped bitmap for each
    // confirms distinct font data actually loaded (same font bytes
    // would still both "work"; the real point is neither silently
    // fails to resolve any glyph engine at all).
    static const int obj_nums[] = {3, 4};
    for (size_t i = 0; i < 2; ++i) {
        PdfObj font_dict = PDF_OBJ_INIT;
        load_font_dict(&doc, &table, obj_nums[i], &font_dict);
        PdfFont *font = pdf_font_new();
        pdf_font_load(font, B(&doc), doc.len, &table, &font_dict);
        int w, h, xoff, yoff;
        unsigned char *bmp = pdf_font_glyph_bitmap(font, 'A', 20.0f, 20.0f, &w, &h, &xoff, &yoff);
        CHECK(bmp != NULL);
        pdf_font_free_glyph_bitmap(font, bmp);
        pdf_font_free(font);
        pdf_obj_free(&font_dict);
    }
    pdf_xref_free(&table);
    str_free(&doc);
}

static void TestSymbolFontSkipsGlyphsButKeepsWidths(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type1 /BaseFont /Symbol /FirstChar 97 /LastChar 97 /Widths [500] >>"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    CHECK(pdf_font_width(f.font, 97) == 500);  // width tracked even with no glyph substitute
    int w, h, xoff, yoff;
    unsigned char *bmp = pdf_font_glyph_bitmap(f.font, 97, 20.0f, 20.0f, &w, &h, &xoff, &yoff);
    CHECK(bmp == NULL);  // no Liberation equivalent: glyph skipped, not drawn
    font_fixture_free(&f);
}

static void TestMissingWidthFallback(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 65 /LastChar 66 /Widths [700 0] "
               "/FontDescriptor 4 0 R >>"),
        OBJ(4, "<< /Type /FontDescriptor /MissingWidth 250 >>"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    CHECK(pdf_font_width(f.font, 'A') == 700);   // in range, from /Widths
    CHECK(pdf_font_width(f.font, 'Z') == 250);   // outside FirstChar..LastChar: MissingWidth via FontDescriptor (a real bug this phase fixed -- see PDFIUM_REMOVAL_PLAN.md)
    font_fixture_free(&f);
}

static void TestDifferencesOverridesBaseEncoding(void) {
    // WinAnsiEncoding base, with code 65 ('A') remapped to /space via
    // Differences -- confirms Differences actually overrides, not just
    // parses without effect.
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding 4 0 R >>"),
        OBJ(4, "<< /BaseEncoding /WinAnsiEncoding /Differences [65 /space] >>"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    int w, h, xoff, yoff;
    // Code 65 now maps to /space (an empty outline) -> NULL, not the
    // 'A' glyph WinAnsiEncoding alone would have given it.
    unsigned char *bmp = pdf_font_glyph_bitmap(f.font, 65, 20.0f, 20.0f, &w, &h, &xoff, &yoff);
    CHECK(bmp == NULL);
    if (bmp) pdf_font_free_glyph_bitmap(f.font, bmp);
    // Code 66 ('B'), untouched by Differences, still resolves normally.
    bmp = pdf_font_glyph_bitmap(f.font, 66, 20.0f, 20.0f, &w, &h, &xoff, &yoff);
    CHECK(bmp != NULL);
    pdf_font_free_glyph_bitmap(f.font, bmp);
    font_fixture_free(&f);
}

static void TestCompositeFontWArrayBothForms(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type0 /Encoding /Identity-H /DescendantFonts [4 0 R] >>"),
        OBJ(4, "<< /Type /Font /Subtype /CIDFontType0 /DW 1000 /W [10 [200 300] 20 25 400] >>"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    CHECK(pdf_font_bytes_per_code(f.font) == 2);
    CHECK(!pdf_font_word_spacing_applies(f.font, 32));  // never applies to a 2-byte composite font, even for the ASCII-32 CID value
    CHECK(pdf_font_width(f.font, 10) == 200);      // format 1: c [w1 w2 ...] grouped individual widths
    CHECK(pdf_font_width(f.font, 11) == 300);
    CHECK(pdf_font_width(f.font, 20) == 400);      // format 2: c_first c_last w uniform range
    CHECK(pdf_font_width(f.font, 25) == 400);
    CHECK(pdf_font_width(f.font, 999) == 1000);    // outside W entirely: falls back to DW
    font_fixture_free(&f);
}

// Every part of /W, and /DescendantFonts itself, may be an indirect
// reference -- and real producers write them that way.
//
// This is where a whole book's text went wrong. One had its entire /W
// as `[1 240 0 R]`: the width list behind a reference. The parser tested
// the raw element's type, saw something that was not an array, and
// broke out of the loop with no widths at all, so every CID fell back
// to /DW. Since the advance comes from the width, every glyph position
// after the first on a line was wrong -- and text that extracted
// perfectly in content-stream order scrambled when sorted into visual
// order: "The Singular Value Decomposition" became "ThSegi unVllaauDreeo
// cpmsoition", every glyph reporting the same width.
// A name that spells its own code beats a speculative name-table
// reading of it.
//
// These two rules collide head-on. TeX's size variants mean a trailing
// 1-4 can be stripped ("parenleft1" is a parenleft), and base-36 glyph
// names put real characters at /D1 /D2 /D3 /D4 -- codes 109-112, i.e.
// m n o p. Consulting the name table first stripped the digit off all
// four and resolved them to the letter "D", and because that *did*
// resolve, the code reading never ran to correct it: a book's
// bibliography came out as "self-cDDtaiDed textb D Dk DD real algebra".
static void TestType3CodeNameBeatsSuffixStripping(void) {
    // A Type 3 font whose /Differences uses base-36 names. 109 is "D1",
    // which must read as 'm', not as 'D'.
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type3 /FontBBox [0 0 1 1] /FontMatrix [0.001 0 0 0.001 0 0]"
               " /CharProcs << >> /Encoding 4 0 R /FirstChar 109 /LastChar 112 /Widths [1 1 1 1] >>"),
        OBJ(4, "<< /Type /Encoding /Differences [109 /D1 /D2 /D3 /D4] >>"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    CHECK(unicode_text_is(f.font, 109, "m"));
    CHECK(unicode_text_is(f.font, 110, "n"));
    CHECK(unicode_text_is(f.font, 111, "o"));
    CHECK(unicode_text_is(f.font, 112, "p"));
    font_fixture_free(&f);
}

static void TestCompositeFontWArrayIndirectParts(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        // /DescendantFonts behind a reference too.
        OBJ(3, "<< /Type /Font /Subtype /Type0 /Encoding /Identity-H /DescendantFonts 7 0 R >>"),
        // /W itself indirect, and inside it the grouped width list is
        // a reference, and the uniform range's own width is one.
        OBJ(4, "<< /Type /Font /Subtype /CIDFontType0 /DW 1000 /W 5 0 R >>"),
        OBJ(5, "[10 6 0 R 20 25 8 0 R]"),
        OBJ(6, "[200 300]"),
        OBJ(7, "[4 0 R]"),
        OBJ(8, "400"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    CHECK(pdf_font_bytes_per_code(f.font) == 2);
    CHECK(pdf_font_width(f.font, 10) == 200);   // grouped list, behind a reference
    CHECK(pdf_font_width(f.font, 11) == 300);
    CHECK(pdf_font_width(f.font, 20) == 400);   // uniform range whose width is a reference
    CHECK(pdf_font_width(f.font, 25) == 400);
    CHECK(pdf_font_width(f.font, 999) == 1000);  // still falls back to DW outside /W
    font_fixture_free(&f);
}

// A /W range running backwards, or spanning the whole CID space, must
// not be walked: it would allocate a map entry per integer in it.
static void TestCompositeFontWArrayRejectsAbsurdRange(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type0 /Encoding /Identity-H /DescendantFonts [4 0 R] >>"),
        OBJ(4, "<< /Type /Font /Subtype /CIDFontType0 /DW 777 /W [5 [100] 900 100 300] >>"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    CHECK(pdf_font_width(f.font, 5) == 100);     // the good entry before it still applies
    CHECK(pdf_font_width(f.font, 100) == 777);   // the backwards range was skipped, so DW
    CHECK(pdf_font_width(f.font, 900) == 777);
    font_fixture_free(&f);
}

static void TestCompositeFontDefaultWidthWithNoW(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type0 /Encoding /Identity-H /DescendantFonts [4 0 R] >>"),
        OBJ(4, "<< /Type /Font /Subtype /CIDFontType0 >>"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    CHECK(pdf_font_width(f.font, 5) == 1000);  // spec default DW when absent
    font_fixture_free(&f);
}

// "<< /Length N >>\nstream\n" + data + "\nendstream" appended to `out`.
static void append_stream_obj(Str *out, StrView data) {
    str_appendf(out, "<< /Length %zu >>\nstream\n", data.len);
    str_append(out, data);
    str_append_cstr(out, "\nendstream");
}

static void TestType3FontLoadsCharProcsAndScalesWidths(void) {
    const char *proc = "100 0 d0 0 0 100 100 re f";
    Str obj5 = STR_INIT;
    append_stream_obj(&obj5, sv_from_cstr(proc));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type3 /FontMatrix [0.01 0 0 0.01 0 0] /CharProcs 4 0 R "
               "/Encoding << /Differences [65 /sq] >> /FirstChar 65 /LastChar 66 /Widths [50 80] /Resources 6 0 R >>"),
        OBJ(4, "<< /sq 5 0 R >>"),
        {5, str_view(&obj5)},
        OBJ(6, "<< /ProcSet [/PDF] >>"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    str_free(&obj5);
    CHECK(pdf_font_is_type3(f.font));
    CHECK(pdf_font_bytes_per_code(f.font) == 1);
    // /Widths are in glyph space: 50 * FontMatrix.a (0.01) = 0.5 em = 500/1000.
    CHECK(pdf_font_width(f.font, 65) == 500);
    CHECK(pdf_font_width(f.font, 66) == 800);
    CHECK(pdf_font_type3_matrix(f.font)[0] == 0.01);
    CHECK(pdf_obj_is_dict(pdf_font_type3_resources(f.font)));
    StrView content = {NULL, 0};
    CHECK(pdf_font_type3_char_proc(f.font, 65, &content));
    CHECK(sv_eq_cstr(content, proc));
    CHECK(!pdf_font_type3_char_proc(f.font, 66, &content));  // no /Differences name -> no glyph procedure
    int w, h, xoff, yoff;
    CHECK(pdf_font_glyph_bitmap(f.font, 65, 20.0f, 20.0f, &w, &h, &xoff, &yoff) == NULL);  // no outline engine
    CHECK(unicode_text_empty(f.font, 65));  // "sq" is no AGL name; nothing to extract
    font_fixture_free(&f);
}

// The three copies of StandardEncoding (pdf_encodings.h's name table,
// gfx/cff.c's code -> SID table, gfx/type1.c's code -> name table)
// must agree, or a seac/"Builtin"-encoded glyph resolves differently
// depending on which engine happens to draw it.
static void TestStandardEncodingTablesAgree(void) {
    for (int c = 0; c < 256; ++c) {
        const char *name = pdfenc_encoding_name(PDF_ENC_STANDARD, c);
        int sid = cff_standard_encoding_sid(c);
        const char *t1_name = t1_standard_encoding_name(c);
        CHECK((name == NULL) == (sid == 0));
        CHECK((name == NULL) == (t1_name == NULL));
        if (!name) continue;
        CHECK(strcmp(pdfenc_cff_standard_string(sid), name) == 0);
        CHECK(strcmp(t1_name, name) == 0);
    }
}

// -- Minimal Type 1 font program builder (same scheme as gfx/type1_test) --
static void t1_num(Str *s, int v) {
    unsigned u = (unsigned)v;
    str_push(s, (char)255);
    str_push(s, (char)((u >> 24) & 0xFF));
    str_push(s, (char)((u >> 16) & 0xFF));
    str_push(s, (char)((u >> 8) & 0xFF));
    str_push(s, (char)(u & 0xFF));
}
static void t1_op(Str *s, int op) { str_push(s, (char)op); }
// T1Encrypt: 4 lead bytes of 'X' then `plain`, eexec/charstring-encrypted
// with seed `r`, appended to `out`.
static void t1_encrypt(Str *out, StrView plain, uint16_t r) {
    Str in = STR_INIT;
    str_append_cstr(&in, "XXXX");
    str_append(&in, plain);
    for (size_t i = 0; i < in.len; ++i) {
        unsigned char p = (unsigned char)in.ptr[i];
        unsigned char c = (unsigned char)(p ^ (r >> 8));
        // Unsigned: the C++ original's int arithmetic overflowed here (UB);
        // the low 16 bits, which are all that is kept, are the same.
        r = (uint16_t)(((unsigned)c + r) * 52845u + 22719u);
        str_push(out, (char)c);
    }
    str_free(&in);
}
static void t1_entry(Str *out, const char *name, const Str *cs) {
    Str enc = STR_INIT;
    t1_encrypt(&enc, str_view(cs), 4330);  // declared length includes the 4 lenIV lead bytes
    str_appendf(out, "/%s %zu RD ", name, enc.len);
    str_append(out, str_view(&enc));
    str_append_cstr(out, " ND\n");
    str_free(&enc);
}
static Str BuildType1Program(void) {
    // Glyph "box": sidebearing 0, width 600, a 100x100 square; glyph
    // "eacute" (a math-style name no substitute font could resolve): a
    // 50x50 square, at code 11 in the font's OWN encoding only.
    Str box = STR_INIT;
    t1_num(&box, 0), t1_num(&box, 600), t1_op(&box, 13), t1_num(&box, 0), t1_num(&box, 0), t1_op(&box, 21);
    t1_num(&box, 100), t1_op(&box, 6), t1_num(&box, 100), t1_op(&box, 7), t1_num(&box, -100), t1_op(&box, 6);
    t1_op(&box, 9), t1_op(&box, 14);
    Str alpha = STR_INIT;
    t1_num(&alpha, 0), t1_num(&alpha, 400), t1_op(&alpha, 13), t1_num(&alpha, 0), t1_num(&alpha, 0), t1_op(&alpha, 21);
    t1_num(&alpha, 50), t1_op(&alpha, 6), t1_num(&alpha, 50), t1_op(&alpha, 7), t1_num(&alpha, -50), t1_op(&alpha, 6);
    t1_op(&alpha, 9), t1_op(&alpha, 14);
    Str notdef = STR_INIT;
    t1_num(&notdef, 0), t1_num(&notdef, 250), t1_op(&notdef, 13), t1_op(&notdef, 14);
    Str priv = str_from_cstr("dup /Private 8 dict dup begin\n/lenIV 4 def\nend\n/CharStrings 3 dict dup begin\n");
    t1_entry(&priv, ".notdef", &notdef);
    t1_entry(&priv, "box", &box);
    t1_entry(&priv, "eacute", &alpha);
    str_append_cstr(&priv, "end\nend\n");
    Str out = str_from_cstr(
        "%!PS-AdobeFont-1.0: SynthT1\n/FontMatrix [0.001 0 0 0.001 0 0] readonly def\n/Encoding 256 array\n"
        "0 1 255 {1 index exch /.notdef put} for\ndup 65 /box put\ndup 11 /eacute put\nreadonly def\n"
        "currentdict end\ncurrentfile eexec\n");
    t1_encrypt(&out, str_view(&priv), 55665);
    for (int i = 0; i < 512; ++i) str_push(&out, '0');
    str_append_cstr(&out, "\ncleartomark\n");
    str_free(&box);
    str_free(&alpha);
    str_free(&notdef);
    str_free(&priv);
    return out;
}

static void TestEmbeddedType1FontFileUsesBuiltinEncoding(void) {
    Str program = BuildType1Program();
    Str obj5 = STR_INIT;
    append_stream_obj(&obj5, str_view(&program));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        // No /Encoding, symbolic flags: exactly how pdflatex embeds a
        // Computer Modern math font -- codes resolve through the
        // font program's own encoding.
        OBJ(3, "<< /Type /Font /Subtype /Type1 /BaseFont /ABCDEF+SynthT1 /FirstChar 11 /LastChar 11 /Widths [400] "
               "/FontDescriptor 4 0 R >>"),
        OBJ(4, "<< /Type /FontDescriptor /FontName /ABCDEF+SynthT1 /Flags 4 /FontFile 5 0 R >>"),
        {5, str_view(&obj5)},
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    CHECK(!pdf_font_is_type3(f.font));
    int w, h, xoff, yoff;
    unsigned char *bmp = pdf_font_glyph_bitmap(f.font, 11, 100.0f, 100.0f, &w, &h, &xoff, &yoff);  // 100px/em: 50 units -> 5px
    CHECK(bmp != NULL);
    CHECK(w == 5 && h == 5);
    pdf_font_free_glyph_bitmap(f.font, bmp);
    CHECK(pdf_font_width(f.font, 11) == 400);   // /Widths
    CHECK(pdf_font_width(f.font, 65) == 600);   // outside /Widths, no /MissingWidth: the glyph's own hsbw advance
    bmp = pdf_font_glyph_bitmap(f.font, 65, 100.0f, 100.0f, &w, &h, &xoff, &yoff);
    CHECK(bmp != NULL);
    CHECK(w == 10 && h == 10);
    pdf_font_free_glyph_bitmap(f.font, bmp);
    CHECK(pdf_font_glyph_bitmap(f.font, 66, 100.0f, 100.0f, &w, &h, &xoff, &yoff) == NULL);  // unencoded, symbolic: nothing
    CHECK(unicode_text_is(f.font, 11, "\xC3\xA9"));  // "eacute" via the Adobe Glyph List, no /ToUnicode needed

    // A /Differences override still wins over the built-in encoding.
    const DocObj objs2[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type1 /BaseFont /ABCDEF+SynthT1 /Encoding << /Differences [65 /eacute] >> "
               "/FontDescriptor 4 0 R >>"),
        OBJ(4, "<< /Type /FontDescriptor /FontName /ABCDEF+SynthT1 /Flags 4 /FontFile 5 0 R >>"),
        {5, str_view(&obj5)},
    };
    FontFixture f2;
    font_fixture_load(&f2, BUILD_DOC(objs2, 1), 3);
    bmp = pdf_font_glyph_bitmap(f2.font, 65, 100.0f, 100.0f, &w, &h, &xoff, &yoff);
    CHECK(bmp != NULL);
    CHECK(w == 5 && h == 5);  // alpha's 50-unit square, not box's 100
    pdf_font_free_glyph_bitmap(f2.font, bmp);
    font_fixture_free(&f2);
    font_fixture_free(&f);
    str_free(&obj5);
    str_free(&program);
}

// /Widths with indirect-reference elements, not only an indirect array.
// pdfeTeX writes repeated widths that way: the NixOS paper (SIGPLAN
// 2008) has `[... 722 217 0 R 217 0 R ...]`. Read raw, a Reference
// element is 0, so every glyph after an "R" was set one R too far left.
static void TestSimpleFontWidthsIndirectElements(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 65 /LastChar 67 /Widths 4 0 R >>"),
        OBJ(4, "[700 5 0 R 5 0 R]"),
        OBJ(5, "667"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    CHECK(pdf_font_width(f.font, 'A') == 700);
    CHECK(pdf_font_width(f.font, 'B') == 667);
    CHECK(pdf_font_width(f.font, 'C') == 667);
    font_fixture_free(&f);
}

// /FirstChar itself an indirect object (pdfeTeX does this; the NixOS
// paper's CMSS9 has `/FirstChar 140 0 R`). Read raw it was 0, shifting
// the whole /Widths table: every glyph got another code's width.
static void TestSimpleFontFirstCharIndirect(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [] >>"),
        OBJ(3, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 4 0 R /LastChar 66 /Widths [700 650] >>"),
        OBJ(4, "65"),
    };
    FontFixture f;
    font_fixture_load(&f, BUILD_DOC(objs, 1), 3);
    CHECK(pdf_font_width(f.font, 'A') == 700);
    CHECK(pdf_font_width(f.font, 'B') == 650);
    font_fixture_free(&f);
}

int main(void) {
    TestType3FontLoadsCharProcsAndScalesWidths();
    TestStandardEncodingTablesAgree();
    TestEmbeddedType1FontFileUsesBuiltinEncoding();
    TestStandard14SubstitutionResolvesGlyphs();
    TestStandard14BoldItalicSelection();
    TestSymbolFontSkipsGlyphsButKeepsWidths();
    TestMissingWidthFallback();
    TestDifferencesOverridesBaseEncoding();
    TestCompositeFontWArrayBothForms();
    TestType3CodeNameBeatsSuffixStripping();
    TestCompositeFontWArrayIndirectParts();
    TestCompositeFontWArrayRejectsAbsurdRange();
    TestCompositeFontDefaultWidthWithNoW();
    TestSimpleFontWidthsIndirectElements();
    TestSimpleFontFirstCharIndirect();
    printf("pdf_font_test: all checks passed\n");
    return 0;
}
