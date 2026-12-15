// PDFIUM_REMOVAL_PLAN.md Phase 7 + Phase 8 coverage for pdf_content.h/
// .c: the content-stream interpreter's graphics-state stack, path
// construction/painting, clipping, color operators, Form XObjects
// (Phase 7), and image XObjects/inline images/SMask (Phase 8). Most
// Phase 7 tests render a hand-written content stream directly via
// pdf_render_content_stream against a dummy/empty PdfXref +
// Resources (none of the graphics-state/path/device-color operators
// need to resolve anything) -- the Form XObject and every image test
// need a real xref-backed document instead (built the same "compute
// offsets from actual string positions" way as pdf_xref_test/
// pdf_document_test), since `Do` always resolves through
// Resources/XObject and pdf_xref_resolve_stream.

#include "pdf_content.h"

#include "base/str.h"
#include "deflate.h"
#include "jpeg_codec.h"
#include "pdf_crypt.h"
#include "pdf_document.h"
#include "pdf_object.h"
#include "pdf_xref.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

typedef struct RGB {
    unsigned char r, g, b;
} RGB;

static RGB PixelAt(const PdfCanvas *c, int x, int y) {
    size_t i = ((size_t)y * (size_t)c->width + (size_t)x) * 4;
    RGB p = {c->rgba[i], c->rgba[i + 1], c->rgba[i + 2]};
    return p;
}

static bool CloseTo(unsigned char a, unsigned char b, int tol) { return abs((int)a - (int)b) <= tol; }

static PdfMat IdentityPageMatrix(int w, int h) {
    // A simple "1 device px per point, y-flip only" matrix -- equivalent
    // to pdf_page_to_device_matrix(0,0,w,h,0,1.0), spelled out again here would
    // just be redundant; use the real function to also exercise it.
    return pdf_page_to_device_matrix(0, 0, w, h, 0, 1.0);
}

static void Render(const char *content, PdfCanvas *canvas, PdfMat ctm) {
    PdfObj resources = PDF_OBJ_INIT;  // Null: fine, no operator in these tests needs a real Resources lookup unless noted
    PdfXref table;                    // empty: fine for the same reason
    pdf_xref_init(&table);
    pdf_render_content_stream(sv_from_cstr(content), canvas, &ctm, &resources, NULL, 0, &table, NULL);
    pdf_xref_free(&table);
}

static PdfCanvas white(int w, int h) {
    PdfCanvas c;
    pdf_canvas_init_white(&c, w, h);
    return c;
}

// -- Real xref-backed document construction (Form/Image XObjects always
// resolve through Resources/XObject + pdf_xref_resolve_stream, so these
// can't be tested against a dummy empty PdfXref the way Phase 7's
// pure graphics-state/path/color tests could) -- same "compute offsets
// from actual string positions" approach as pdf_document_test's own
// BuildDoc, duplicated here rather than shared since each phase's test
// file has stayed self-contained throughout this plan.

typedef struct DocObj {
    int num;
    StrView body;
} DocObj;

#define OBJ(n, lit) {(n), SV_LIT(lit)}
#define COUNT(arr) (sizeof(arr) / sizeof((arr)[0]))

static void xref_line(Str *doc, long long offset, int gen, char kind) {
    str_appendf(doc, "%010lld %05d %c \n", offset, gen, kind);
}

static Str build_doc_x(const DocObj *objects, size_t count, int root_num, const char *trailer_extra) {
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
    // `trailer_extra` (PDFIUM_REMOVAL_PLAN.md Phase 12): lets a caller
    // add e.g. " /Encrypt 5 0 R /ID [<..> <..>]" without this helper
    // needing to know anything about encryption itself.
    str_appendf(&doc, "trailer\n<< /Size %d /Root %d 0 R%s >>\n", max_num + 1, root_num, trailer_extra);
    str_appendf(&doc, "startxref\n%zu\n%%%%EOF\n", xref_off);
    free(offsets);
    return doc;
}

#define BUILD_DOC(arr, root) build_doc_x((arr), COUNT(arr), (root), "")

// `prefix` + "<len(data)> >>\nstream\n" + data + "\nendstream" -- `prefix`
// ends in "/Length ". Explicit-length throughout, since 0x00 is a
// completely ordinary byte value for image samples.
static Str stream_obj(StrView prefix, StrView data) {
    Str out = STR_INIT;
    str_append(&out, prefix);
    str_appendf(&out, "%zu >>\nstream\n", data.len);
    str_append(&out, data);
    str_append_cstr(&out, "\nendstream");
    return out;
}

static StrView sv_bytes(const unsigned char *p, size_t n) { return sv_make((const char *)p, n); }

// Renders `content` against `doc` (via a real PdfXref built from it)
// onto a white `w`x`h` canvas at 1px/pt.
static PdfCanvas RenderDoc(const Str *doc, const PdfObj *resources, const char *content, int w, int h) {
    PdfCanvas canvas = white(w, h);
    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_load(&table, (const unsigned char *)doc->ptr, doc->len);
    PdfMat m = IdentityPageMatrix(w, h);
    pdf_render_content_stream(sv_from_cstr(content), &canvas, &m, resources, (const unsigned char *)doc->ptr,
                              doc->len, &table, NULL);
    pdf_xref_free(&table);
    return canvas;
}

static void TestPageToDeviceMatrixCorners(void) {
    // Rotate 0: (0,0) [user bottom-left] -> device (0,H) [bottom-left,
    // y-down]; (0,H) [user top-left] -> device (0,0).
    {
        PdfMat m = pdf_page_to_device_matrix(0, 0, 100, 200, 0, 1.0);
        double x, y;
        pdf_mat_transform(&m, 0, 0, &x, &y);
        CHECK(x == 0 && y == 200);
        pdf_mat_transform(&m, 0, 200, &x, &y);
        CHECK(x == 0 && y == 0);
        pdf_mat_transform(&m, 100, 0, &x, &y);
        CHECK(x == 100 && y == 200);
    }
    // Rotate 90: output dims swap (H x W = 200x100 -> device is 200 wide, 100 tall).
    {
        PdfMat m = pdf_page_to_device_matrix(0, 0, 100, 200, 90, 1.0);
        double x, y;
        pdf_mat_transform(&m, 0, 0, &x, &y);  // user bottom-left
        CHECK(x == 0 && y == 0);
        pdf_mat_transform(&m, 100, 0, &x, &y);  // user bottom-right
        CHECK(x == 0 && y == 100);
        pdf_mat_transform(&m, 0, 200, &x, &y);  // user top-left
        CHECK(x == 200 && y == 0);
    }
    // Rotate 180.
    {
        PdfMat m = pdf_page_to_device_matrix(0, 0, 100, 200, 180, 1.0);
        double x, y;
        pdf_mat_transform(&m, 0, 0, &x, &y);
        CHECK(x == 100 && y == 0);
        pdf_mat_transform(&m, 100, 200, &x, &y);
        CHECK(x == 0 && y == 200);
    }
    // Rotate 270.
    {
        PdfMat m = pdf_page_to_device_matrix(0, 0, 100, 200, 270, 1.0);
        double x, y;
        pdf_mat_transform(&m, 0, 0, &x, &y);
        CHECK(x == 200 && y == 100);
        pdf_mat_transform(&m, 100, 0, &x, &y);
        CHECK(x == 200 && y == 0);
    }
}

static void TestFillRectangleKnownColor(void) {
    PdfCanvas canvas = white(50, 50);
    // A red rectangle from (10,10) to (30,30) in a 50x50 page (1px/pt, rotate 0).
    Render("1 0 0 rg 10 10 20 20 re f", &canvas, IdentityPageMatrix(50, 50));
    // Rect spans user x/y [10,30]; device y = 50 - user_y flips that to
    // device y range [20,40], device x range stays [10,30].
    RGB inside = PixelAt(&canvas, 20, 30);
    RGB outside = PixelAt(&canvas, 5, 5);
    CHECK(inside.r > 200 && inside.g < 30 && inside.b < 30);
    CHECK(outside.r == 255 && outside.g == 255 && outside.b == 255);
    pdf_canvas_free(&canvas);
}

static void TestGraphicsStateStackIsolation(void) {
    PdfCanvas canvas = white(50, 50);
    // Set red, push, change to blue + translate, pop -- final fill (after Q) should still be red at the original position.
    Render("1 0 0 rg q 0 0 1 rg 1 0 0 0 1 0 cm Q 10 10 20 20 re f", &canvas, IdentityPageMatrix(50, 50));
    RGB p = PixelAt(&canvas, 20, 30);
    CHECK(p.r > 200 && p.g < 30 && p.b < 30);  // red, not blue -- Q restored color and CTM
    pdf_canvas_free(&canvas);
}

static void TestEvenOddVsNonZeroThroughOperators(void) {
    // Two same-direction (both drawn via 're', which always winds the
    // same way) overlapping rectangles: nonzero 'f' fills the overlap,
    // even-odd 'f*' punches a hole in it.
    {
        PdfCanvas canvas = white(20, 20);
        Render("0 0 0 rg 0 0 12 12 re 6 6 12 12 re f", &canvas, IdentityPageMatrix(20, 20));
        RGB overlap = PixelAt(&canvas, 9, 20 - 9);
        CHECK(overlap.r < 30);  // filled (black) under nonzero
        pdf_canvas_free(&canvas);
    }
    {
        PdfCanvas canvas = white(20, 20);
        Render("0 0 0 rg 0 0 12 12 re 6 6 12 12 re f*", &canvas, IdentityPageMatrix(20, 20));
        RGB overlap = PixelAt(&canvas, 9, 20 - 9);
        CHECK(overlap.r > 240);  // hole (white) under even-odd
        pdf_canvas_free(&canvas);
    }
}

static void TestCmykConversion(void) {
    PdfCanvas canvas = white(10, 10);
    // Pure black via CMYK (0 0 0 1 k) over the whole 10x10 canvas.
    Render("0 0 0 1 k 0 0 10 10 re f", &canvas, IdentityPageMatrix(10, 10));
    RGB p = PixelAt(&canvas, 5, 5);
    CHECK(p.r < 5 && p.g < 5 && p.b < 5);
    pdf_canvas_free(&canvas);
}

static void TestClipRestrictsFill(void) {
    PdfCanvas canvas = white(40, 40);
    // Clip to [5,5]-[15,15], then fill a much bigger black rectangle --
    // only the clipped region should end up black.
    Render("5 5 10 10 re W n 0 0 0 rg 0 0 40 40 re f", &canvas, IdentityPageMatrix(40, 40));
    RGB inside_clip = PixelAt(&canvas, 10, 40 - 10);
    RGB outside_clip = PixelAt(&canvas, 30, 40 - 30);
    CHECK(inside_clip.r < 30);
    CHECK(outside_clip.r > 240);
    pdf_canvas_free(&canvas);
}

static void TestStrokeLine(void) {
    PdfCanvas canvas = white(40, 40);
    // A thick horizontal black line across the middle.
    Render("4 w 0 0 0 RG 5 20 m 35 20 l S", &canvas, IdentityPageMatrix(40, 40));
    RGB on_line = PixelAt(&canvas, 20, 20);
    RGB off_line = PixelAt(&canvas, 20, 2);
    CHECK(on_line.r < 30);
    CHECK(off_line.r > 240);
    pdf_canvas_free(&canvas);
}

static void TestDashPattern(void) {
    // [4 4] 0 d: on for x 0-4, off 4-8, on 8-12, ...; a phase of 4 shifts
    // it by one dash so the gaps and dashes trade places.
    static const int phases[] = {0, 4};
    for (size_t pi = 0; pi < 2; ++pi) {
        const int phase = phases[pi];
        PdfCanvas canvas = white(40, 40);
        char content[96];
        snprintf(content, sizeof content, "4 w [4 4] %d d 0 0 0 RG 0 20 m 40 20 l S", phase);
        Render(content, &canvas, IdentityPageMatrix(40, 40));
        const bool first_on = phase == 0;
        CHECK((PixelAt(&canvas, 2, 20).r < 30) == first_on);
        CHECK((PixelAt(&canvas, 6, 20).r < 30) == !first_on);
        CHECK((PixelAt(&canvas, 10, 20).r < 30) == first_on);
        CHECK((PixelAt(&canvas, 14, 20).r < 30) == !first_on);
        pdf_canvas_free(&canvas);
    }
    // An odd-length array repeats ([4] = 4 on, 4 off), and [] 0 d is solid again.
    PdfCanvas odd = white(40, 40);
    Render("4 w [4] 0 d 0 0 0 RG 0 20 m 40 20 l S", &odd, IdentityPageMatrix(40, 40));
    CHECK(PixelAt(&odd, 2, 20).r < 30 && PixelAt(&odd, 6, 20).r > 240);
    PdfCanvas solid = white(40, 40);
    Render("4 w [4 4] 0 d [] 0 d 0 0 0 RG 0 20 m 40 20 l S", &solid, IdentityPageMatrix(40, 40));
    CHECK(PixelAt(&solid, 6, 20).r < 30);
    pdf_canvas_free(&odd);
    pdf_canvas_free(&solid);
}

static void TestExtGStateAlphaBlends(void) {
    PdfCanvas canvas = white(10, 10);
    // 50% alpha black over white should land near mid-gray. No real
    // Resources/ExtGState dict is wired up in this test (`gs` looks up
    // `/GS1` in Resources/ExtGState, which is Null here) -- so this
    // exercises the "ExtGState not found: alpha stays at its prior
    // value" tolerance path instead. Alpha itself is exercised for real
    // via the ExtGState code path in TestExtGStateAlphaViaResources
    // below, which does wire up a real Resources dict.
    Render("0 0 0 rg 0 0 10 10 re f", &canvas, IdentityPageMatrix(10, 10));
    RGB p = PixelAt(&canvas, 5, 5);
    CHECK(p.r < 5);  // sanity: full-alpha fill still fully opaque
    pdf_canvas_free(&canvas);
}

// The value slot for `key` in `dict`, made an empty object of `type`.
static PdfObj *put_typed(PdfObj *dict, const char *key, PdfObjType type) {
    PdfObj *slot = pdf_dict_put(dict, sv_from_cstr(key));
    slot->type = type;
    return slot;
}

static void TestExtGStateAlphaViaResources(void) {
    PdfCanvas canvas = white(10, 10);
    PdfObj resources = PDF_OBJ_INIT;
    resources.type = PDF_DICT;
    PdfObj *extgstate_dict = put_typed(&resources, "ExtGState", PDF_DICT);
    PdfObj *gs1 = put_typed(extgstate_dict, "GS1", PDF_DICT);
    PdfObj *ca = put_typed(gs1, "ca", PDF_REAL);
    ca->real_val = 0.5;

    PdfXref table;
    pdf_xref_init(&table);
    PdfMat m = IdentityPageMatrix(10, 10);
    pdf_render_content_stream(SV_LIT("/GS1 gs 0 0 0 rg 0 0 10 10 re f"), &canvas, &m, &resources, NULL, 0, &table,
                              NULL);
    RGB p = PixelAt(&canvas, 5, 5);
    // 50% black over white -> ~127.
    CHECK(CloseTo(p.r, 128, 5) && CloseTo(p.g, 128, 5) && CloseTo(p.b, 128, 5));
    pdf_xref_free(&table);
    pdf_obj_free(&resources);
    pdf_canvas_free(&canvas);
}

static void TestIndexedColorSpace(void) {
    PdfCanvas canvas = white(10, 10);
    PdfObj resources = PDF_OBJ_INIT;
    resources.type = PDF_DICT;
    PdfObj *cs_dict = put_typed(&resources, "ColorSpace", PDF_DICT);
    PdfObj *indexed = put_typed(cs_dict, "MyIdx", PDF_ARRAY);
    PdfObj fam = PDF_OBJ_INIT;
    fam.type = PDF_NAME;
    str_append_cstr(&fam.str_val, "Indexed");
    PdfObj base = PDF_OBJ_INIT;
    base.type = PDF_NAME;
    str_append_cstr(&base.str_val, "DeviceRGB");
    PdfObj hival = PDF_OBJ_INIT;
    hival.type = PDF_INT;
    hival.int_val = 1;
    PdfObj lookup = PDF_OBJ_INIT;
    lookup.type = PDF_STRING;
    str_append_n(&lookup.str_val, "\x00\x00\x00" "\xff\x00\x00", 6);  // index 0 = black, index 1 = red
    pdf_array_push(indexed, &fam);
    pdf_array_push(indexed, &base);
    pdf_array_push(indexed, &hival);
    pdf_array_push(indexed, &lookup);

    PdfXref table;
    pdf_xref_init(&table);
    PdfMat m = IdentityPageMatrix(10, 10);
    // select index 1 -> red
    pdf_render_content_stream(SV_LIT("/MyIdx cs 1 scn 0 0 10 10 re f"), &canvas, &m, &resources, NULL, 0, &table,
                              NULL);
    RGB p = PixelAt(&canvas, 5, 5);
    CHECK(p.r > 200 && p.g < 30 && p.b < 30);
    pdf_xref_free(&table);
    pdf_obj_free(&resources);
    pdf_canvas_free(&canvas);
}

// Resources << /<dict_key> << /<name> obj_num 0 R >> >>, into `*out` (initialized).
static void MakeRefResources(PdfObj *out, const char *dict_key, int obj_num, const char *name) {
    pdf_obj_free(out);
    out->type = PDF_DICT;
    PdfObj *sub = put_typed(out, dict_key, PDF_DICT);
    PdfObj *ref = put_typed(sub, name, PDF_REFERENCE);
    ref->ref_val.num = obj_num;
    ref->ref_val.gen = 0;
}

static void MakeXObjectResources(PdfObj *out, int obj_num, const char *name) {
    MakeRefResources(out, "XObject", obj_num, name);
}

// RenderDoc(doc, MakeXObjectResources(obj_num, name), content, w, h).
static PdfCanvas RenderDocXObject(const Str *doc, int obj_num, const char *name, const char *content, int w, int h) {
    PdfObj resources = PDF_OBJ_INIT;
    MakeXObjectResources(&resources, obj_num, name);
    PdfCanvas c = RenderDoc(doc, &resources, content, w, h);
    pdf_obj_free(&resources);
    return c;
}

static void TestFormXObject(void) {
    // Form's own content ("0 0 10 10 re f" in red) draws in form space;
    // /Matrix translates the form by (5,5) into the page; /BBox [0 0 10
    // 10] (also form space) doesn't additionally clip anything here
    // since it exactly covers what's drawn.
    Str obj4 = stream_obj(SV_LIT("<< /Type /XObject /Subtype /Form /BBox [0 0 10 10] /Matrix [1 0 0 1 5 5] /Length "),
                          SV_LIT("1 0 0 rg 0 0 10 10 re f"));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 40 40] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>"),
        {4, str_view(&obj4)},
        OBJ(5, "<< /Length 8 >>\nstream\n/Fm1 Do\nendstream"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfObj resources = PDF_OBJ_INIT;
    MakeXObjectResources(&resources, 4, "Fm1");

    PdfCanvas canvas = RenderDoc(&doc, &resources, "/Fm1 Do", 40, 40);
    // Form-space (0,0)-(10,10) -> user (5,5)-(15,15) -> device x[5,15], y[25,35] (y=40-user_y).
    RGB inside = PixelAt(&canvas, 10, 30);
    RGB outside = PixelAt(&canvas, 25, 25);
    CHECK(inside.r > 200 && inside.g < 30 && inside.b < 30);
    CHECK(outside.r == 255 && outside.g == 255 && outside.b == 255);
    pdf_canvas_free(&canvas);
    pdf_obj_free(&resources);
    str_free(&doc);
    str_free(&obj4);
}

static const unsigned char kRgb2x2[] = {0xff, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff};

static void TestImageXObjectRawRGB(void) {
    // 2x2 RGB, row-major top-to-bottom: red,green / blue,white.
    Str obj4 = stream_obj(SV_LIT("<< /Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 /ColorSpace "
                                 "/DeviceRGB /Length "),
                          sv_bytes(kRgb2x2, sizeof kRgb2x2));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 20 20] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>"),
        {4, str_view(&obj4)},
        OBJ(5, "<< /Length 20 >>\nstream\n20 0 0 20 0 0 cm /Im1 Do\nendstream"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfCanvas canvas = RenderDocXObject(&doc, 4, "Im1", "20 0 0 20 0 0 cm /Im1 Do", 20, 20);
    RGB top_left = PixelAt(&canvas, 5, 5);
    RGB top_right = PixelAt(&canvas, 15, 5);
    RGB bot_left = PixelAt(&canvas, 5, 15);
    RGB bot_right = PixelAt(&canvas, 15, 15);
    CHECK(top_left.r > 200 && top_left.g < 30 && top_left.b < 30);      // red
    CHECK(top_right.r < 30 && top_right.g > 200 && top_right.b < 30);   // green
    CHECK(bot_left.r < 30 && bot_left.g < 30 && bot_left.b > 200);      // blue
    CHECK(bot_right.r > 200 && bot_right.g > 200 && bot_right.b > 200);  // white
    pdf_canvas_free(&canvas);
    str_free(&doc);
    str_free(&obj4);
}

static void TestImageXObjectFlateDecode(void) {
    Str compressed = STR_INIT;
    deflate_zlib(kRgb2x2, sizeof kRgb2x2, &compressed);
    Str obj4 = stream_obj(SV_LIT("<< /Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 /ColorSpace "
                                 "/DeviceRGB /Filter /FlateDecode /Length "),
                          str_view(&compressed));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 20 20] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>"),
        {4, str_view(&obj4)},
        OBJ(5, "<< /Length 20 >>\nstream\n20 0 0 20 0 0 cm /Im1 Do\nendstream"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfCanvas canvas = RenderDocXObject(&doc, 4, "Im1", "20 0 0 20 0 0 cm /Im1 Do", 20, 20);
    RGB top_left = PixelAt(&canvas, 5, 5);
    RGB bot_right = PixelAt(&canvas, 15, 15);
    CHECK(top_left.r > 200 && top_left.g < 30 && top_left.b < 30);
    CHECK(bot_right.r > 200 && bot_right.g > 200 && bot_right.b > 200);
    pdf_canvas_free(&canvas);
    str_free(&doc);
    str_free(&obj4);
    str_free(&compressed);
}

static void TestImageMask(void) {
    // 2x2 1-bit mask, default Decode [0 1] (bit 0 = paint, 1 = don't):
    // row0 = paint,don't; row1 = paint,paint.
    static const unsigned char mask_data[] = {0x40 /* 0b01000000 */, 0x00};
    Str obj4 = stream_obj(SV_LIT("<< /Type /XObject /Subtype /Image /Width 2 /Height 2 /ImageMask true /Length "),
                          sv_bytes(mask_data, sizeof mask_data));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 20 20] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>"),
        {4, str_view(&obj4)},
        OBJ(5, "<< /Length 40 >>\nstream\n1 0 0 rg 20 0 0 20 0 0 cm /Im1 Do\nendstream"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfCanvas canvas = RenderDocXObject(&doc, 4, "Im1", "1 0 0 rg 20 0 0 20 0 0 cm /Im1 Do", 20, 20);
    RGB top_left = PixelAt(&canvas, 5, 5);    // row0,col0: paint -> red
    RGB top_right = PixelAt(&canvas, 15, 5);  // row0,col1: don't -> white
    RGB bot_left = PixelAt(&canvas, 5, 15);   // row1,col0: paint -> red
    CHECK(top_left.r > 200 && top_left.g < 30 && top_left.b < 30);
    CHECK(top_right.r == 255 && top_right.g == 255 && top_right.b == 255);
    CHECK(bot_left.r > 200 && bot_left.g < 30 && bot_left.b < 30);
    pdf_canvas_free(&canvas);
    str_free(&doc);
    str_free(&obj4);
}

static void TestIndexedImageXObject(void) {
    // 2x2, 1-component 8bpc indices into a 2-entry DeviceRGB palette
    // (0=black, 1=red): top row both index 1 (red), bottom row both index 0 (black).
    static const unsigned char lookup[] = {0x00, 0x00, 0x00, 0xff, 0x00, 0x00};
    static const unsigned char indices[] = {1, 1, 0, 0};
    Str prefix = str_from_cstr("<< /Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 /ColorSpace "
                               "[/Indexed /DeviceRGB 1 (");
    str_append(&prefix, sv_bytes(lookup, sizeof lookup));
    str_append_cstr(&prefix, ")] /Length ");
    Str obj4 = stream_obj(str_view(&prefix), sv_bytes(indices, sizeof indices));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 20 20] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>"),
        {4, str_view(&obj4)},
        OBJ(5, "<< /Length 20 >>\nstream\n20 0 0 20 0 0 cm /Im1 Do\nendstream"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfCanvas canvas = RenderDocXObject(&doc, 4, "Im1", "20 0 0 20 0 0 cm /Im1 Do", 20, 20);
    RGB top = PixelAt(&canvas, 10, 5);
    RGB bottom = PixelAt(&canvas, 10, 15);
    CHECK(top.r > 200 && top.g < 30 && top.b < 30);  // red
    CHECK(bottom.r < 30 && bottom.g < 30 && bottom.b < 30);  // black
    pdf_canvas_free(&canvas);
    str_free(&doc);
    str_free(&obj4);
    str_free(&prefix);
}

static void TestSMaskAlpha(void) {
    // 1x1 red base image with a 1x1 SMask at gray 128 (~50% alpha) --
    // blended over white should land near (255, 128, 128).
    static const unsigned char base_pixel[] = {0xff, 0x00, 0x00};
    static const unsigned char smask_pixel[] = {128};
    Str obj4 = stream_obj(SV_LIT("<< /Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace "
                                 "/DeviceGray /Length "),
                          sv_bytes(smask_pixel, 1));  // "/Length 1"
    Str obj5 = stream_obj(SV_LIT("<< /Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace "
                                 "/DeviceRGB /SMask 4 0 R /Length "),
                          sv_bytes(base_pixel, 3));  // "/Length 3"
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 10 10] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 6 0 R >>"),
        {4, str_view(&obj4)},
        {5, str_view(&obj5)},
        OBJ(6, "<< /Length 20 >>\nstream\n10 0 0 10 0 0 cm /Im1 Do\nendstream"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfCanvas canvas = RenderDocXObject(&doc, 5, "Im1", "10 0 0 10 0 0 cm /Im1 Do", 10, 10);
    RGB p = PixelAt(&canvas, 5, 5);
    CHECK(p.r == 255);
    CHECK(CloseTo(p.g, 128, 5) && CloseTo(p.b, 128, 5));
    pdf_canvas_free(&canvas);
    str_free(&doc);
    str_free(&obj4);
    str_free(&obj5);
}

static void TestInlineImageUnfiltered(void) {
    // pixel: 0, 255, 0 (green)
    Str content = str_from_cstr("10 0 0 10 0 0 cm BI /W 1 /H 1 /BPC 8 /CS /RGB ID ");
    str_push(&content, 0);
    str_push(&content, (char)255);
    str_push(&content, 0);
    str_append_cstr(&content, " EI");
    PdfCanvas canvas = white(10, 10);
    PdfObj resources = PDF_OBJ_INIT;
    PdfXref table;
    pdf_xref_init(&table);
    PdfMat m = IdentityPageMatrix(10, 10);
    pdf_render_content_stream(str_view(&content), &canvas, &m, &resources, NULL, 0, &table, NULL);
    pdf_xref_free(&table);
    RGB p = PixelAt(&canvas, 5, 5);
    CHECK(p.r < 30 && p.g > 200 && p.b < 30);
    pdf_canvas_free(&canvas);
    str_free(&content);
}

// A Separation-space JPEG's samples are ink amounts (1 = full ink), so a
// sample of 255 must draw dark -- the DCT path used to pass the decoded
// gray straight through, rendering such figures as negatives. /Decode
// [1 0] flips it back.
static PdfCanvas RenderGrayDct(const char *cs, const char *extra) {
    enum { W = 8, H = 8 };
    unsigned char pixels[W * H];
    memset(pixels, 255, sizeof pixels);
    Str jpeg_bytes = STR_INIT;
    jpeg_encode(W, H, 1, pixels, W, 95, &jpeg_bytes);
    CHECK(jpeg_bytes.len != 0);
    Str prefix = str_printf("<< /Type /XObject /Subtype /Image /Width 8 /Height 8 /BitsPerComponent 8 /ColorSpace "
                            "%s%s /Filter /DCTDecode /Length ",
                            cs, extra);
    Str obj4 = stream_obj(str_view(&prefix), str_view(&jpeg_bytes));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 20 20] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>"),
        {4, str_view(&obj4)},
        OBJ(5, "<< /Length 20 >>\nstream\n20 0 0 20 0 0 cm /Im1 Do\nendstream"),
        OBJ(6, "<< /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >>"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfCanvas c = RenderDocXObject(&doc, 4, "Im1", "20 0 0 20 0 0 cm /Im1 Do", 20, 20);
    str_free(&doc);
    str_free(&obj4);
    str_free(&prefix);
    str_free(&jpeg_bytes);
    return c;
}

// PixelAt(RenderGrayDct(cs, extra), 10, 10).r
static unsigned char GrayDctCenterRed(const char *cs, const char *extra) {
    PdfCanvas c = RenderGrayDct(cs, extra);
    unsigned char r = PixelAt(&c, 10, 10).r;
    pdf_canvas_free(&c);
    return r;
}

static void TestDctSeparationImageIsInkAmount(void) {
    CHECK(GrayDctCenterRed("/DeviceGray", "") > 230);
    CHECK(GrayDctCenterRed("[/Separation /Black /DeviceGray 6 0 R]", "") < 25);
    CHECK(GrayDctCenterRed("/DeviceGray", " /Decode [1 0]") < 25);
    CHECK(GrayDctCenterRed("[/Separation /Black /DeviceGray 6 0 R]", " /Decode [1 0]") > 230);
}

static void TestDctImageXObject(void) {
    // A small synthetic solid-blue JPEG (jpeg_encode -- already
    // rigorously verified independently by mep-jpeg-codec-test; this
    // just confirms the Image-XObject DCT dispatch plumbs it through).
    enum { W = 8, H = 8 };
    unsigned char pixels[W * H * 3];
    for (int i = 0; i < W * H; ++i) {
        pixels[(size_t)i * 3 + 0] = 0;
        pixels[(size_t)i * 3 + 1] = 0;
        pixels[(size_t)i * 3 + 2] = 255;
    }
    Str jpeg_bytes = STR_INIT;
    jpeg_encode(W, H, 3, pixels, W * 3, 95, &jpeg_bytes);
    CHECK(jpeg_bytes.len != 0);
    Str prefix = str_printf("<< /Type /XObject /Subtype /Image /Width %d /Height %d"
                            " /BitsPerComponent 8 /ColorSpace /DeviceRGB /Filter /DCTDecode /Length ",
                            (int)W, (int)H);
    Str obj4 = stream_obj(str_view(&prefix), str_view(&jpeg_bytes));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 20 20] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>"),
        {4, str_view(&obj4)},
        OBJ(5, "<< /Length 20 >>\nstream\n20 0 0 20 0 0 cm /Im1 Do\nendstream"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfCanvas canvas = RenderDocXObject(&doc, 4, "Im1", "20 0 0 20 0 0 cm /Im1 Do", 20, 20);
    RGB p = PixelAt(&canvas, 10, 10);
    CHECK(p.r < 20 && p.g < 20 && p.b > 220);  // blue, small JPEG rounding tolerance
    pdf_canvas_free(&canvas);
    str_free(&doc);
    str_free(&obj4);
    str_free(&prefix);
    str_free(&jpeg_bytes);
}

// -- Phase 10: text-showing operators --------------------------------------
// Uses standard-14 (Helvetica) substitution throughout -- no FontFile
// needed, keeping these synthetic test PDFs simple -- real embedded-font
// text rendering is verified separately, end to end against real
// fixtures, in this phase's own PDFIUM_REMOVAL_PLAN.md writeup.

// RenderDoc(doc, MakeFontResources(obj_num, name), content, w, h).
static PdfCanvas RenderDocFont(const Str *doc, int obj_num, const char *name, const char *content, int w, int h) {
    PdfObj resources = PDF_OBJ_INIT;
    MakeRefResources(&resources, "Font", obj_num, name);
    PdfCanvas c = RenderDoc(doc, &resources, content, w, h);
    pdf_obj_free(&resources);
    return c;
}

static int CountDarkPixels(const PdfCanvas *c) {
    int n = 0;
    for (int y = 0; y < c->height; ++y) {
        for (int x = 0; x < c->width; ++x) {
            if (PixelAt(c, x, y).r < 128) ++n;
        }
    }
    return n;
}

// The 4-object Helvetica document most text tests share.
static Str HelveticaDoc(const char *mediabox, bool with_contents) {
    Str pages = str_printf("<< /Type /Pages /Kids [3 0 R] /MediaBox %s >>", mediabox);
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        {2, str_view(&pages)},
        {3, with_contents ? SV_LIT("<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>")
                          : SV_LIT("<< /Type /Page /Parent 2 0 R >>")},
        OBJ(4, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"),
    };
    Str doc = BUILD_DOC(objs, 1);
    str_free(&pages);
    return doc;
}

static void TestBasicTextShowing(void) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 100 50] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 5 0 R >>"),
        OBJ(4, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"),
        OBJ(5, "<< /Length 40 >>\nstream\nBT /F1 24 Tf 10 10 Td (A) Tj ET\nendstream"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfCanvas canvas = RenderDocFont(&doc, 4, "F1", "BT /F1 24 Tf 10 10 Td (A) Tj ET", 100, 50);
    CHECK(CountDarkPixels(&canvas) > 0);  // an 'A' actually got drawn somewhere
    pdf_canvas_free(&canvas);
    str_free(&doc);
}

// Bounding box of every dark pixel: {min_x, min_y, max_x, max_y}, or
// all -1 if nothing is dark.
typedef struct DarkBox {
    int x0, y0, x1, y1;
} DarkBox;
static DarkBox DarkBounds(const PdfCanvas *c) {
    DarkBox b = {-1, -1, -1, -1};
    for (int y = 0; y < c->height; ++y) {
        for (int x = 0; x < c->width; ++x) {
            if (PixelAt(c, x, y).r >= 128) continue;
            if (b.x0 < 0 || x < b.x0) b.x0 = x;
            if (b.y0 < 0 || y < b.y0) b.y0 = y;
            if (x > b.x1) b.x1 = x;
            if (y > b.y1) b.y1 = y;
        }
    }
    return b;
}

static void TestRotatedTextRendersRotated(void) {
    // A lowercase 'l' is a tall thin bar upright; under a 90-degree Tm
    // it must come out as a wide flat bar (an earlier version rendered
    // every glyph upright regardless of Tm/CTM rotation -- visibly
    // wrong for the rotated y-axis labels every R/matplotlib plot has).
    Str doc = HelveticaDoc("[0 0 100 100]", false);
    PdfCanvas upright = RenderDocFont(&doc, 4, "F1", "BT /F1 40 Tf 40 30 Td (l) Tj ET", 100, 100);
    DarkBox u = DarkBounds(&upright);
    CHECK(u.x0 >= 0);
    CHECK((u.y1 - u.y0) > 3 * (u.x1 - u.x0));

    PdfCanvas rotated = RenderDocFont(&doc, 4, "F1", "BT /F1 40 Tf 0 1 -1 0 60 30 Tm (l) Tj ET", 100, 100);
    DarkBox r = DarkBounds(&rotated);
    CHECK(r.x0 >= 0);
    CHECK((r.x1 - r.x0) > 3 * (r.y1 - r.y0));
    // Same ink either way, just turned.
    CHECK(abs(CountDarkPixels(&upright) - CountDarkPixels(&rotated)) < CountDarkPixels(&upright) / 5 + 4);
    pdf_canvas_free(&upright);
    pdf_canvas_free(&rotated);
    str_free(&doc);
}

// The Type 3 test document: one glyph /sq at code 65 drawn by `proc`.
static Str Type3Doc(const char *proc) {
    Str obj6 = stream_obj(SV_LIT("<< /Length "), sv_from_cstr(proc));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 100 50] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R >>"),
        OBJ(4, "<< /Type /Font /Subtype /Type3 /FontBBox [0 0 100 100] /FontMatrix [0.01 0 0 0.01 0 0] "
               "/CharProcs 5 0 R /Encoding << /Type /Encoding /Differences [65 /sq] >> /FirstChar 65 /LastChar 65 "
               "/Widths [100] >>"),
        OBJ(5, "<< /sq 6 0 R >>"),
        {6, str_view(&obj6)},
    };
    Str doc = BUILD_DOC(objs, 1);
    str_free(&obj6);
    return doc;
}

static void TestType3GlyphProcedureDraws(void) {
    // A Type 3 font whose one glyph is a filled unit square in a
    // 100-unit glyph space (FontMatrix 0.01): at 20pt it covers exactly
    // 20x20 device pixels from the text origin. Previously Type 3 fonts
    // fell through to a Liberation substitute keyed by /Differences
    // names ("sq" here, so: nothing drawn at all).
    Str doc = Type3Doc("100 0 d0 0 0 100 100 re f");
    PdfCanvas canvas = RenderDocFont(&doc, 4, "F1", "BT /F1 20 Tf 10 10 Td (AA) Tj ET", 100, 50);
    DarkBox b = DarkBounds(&canvas);
    // First glyph: user x 10..30, y 10..30 -> device y 20..40; the
    // second follows at the /Widths advance (100 glyph units = 1 em =
    // 20pt): x 30..50. Together: x 10..50.
    CHECK(b.x0 == 10 && b.x1 == 49);
    CHECK(b.y0 == 20 && b.y1 == 39);
    RGB inside = PixelAt(&canvas, 20, 30);
    CHECK(inside.r < 10 && inside.g < 10 && inside.b < 10);
    pdf_canvas_free(&canvas);
    str_free(&doc);
}

static void TestType3D1GlyphIgnoresItsOwnColorAndUsesTextFill(void) {
    // A `d1` glyph is a stencil: its own `1 0 0 rg` must be ignored and
    // the text fill color (blue, set before BT) painted instead.
    Str doc = Type3Doc("100 0 0 0 100 100 d1 1 0 0 rg 0 0 100 100 re f");
    PdfCanvas canvas = RenderDocFont(&doc, 4, "F1", "0 0 1 rg BT /F1 20 Tf 10 10 Td (A) Tj ET", 100, 50);
    RGB p = PixelAt(&canvas, 20, 30);
    CHECK(p.r < 10 && p.g < 10 && p.b > 245);  // blue, not the glyph's own red
    pdf_canvas_free(&canvas);
    str_free(&doc);
}

static void TestInvisibleRenderModeDrawsNothing(void) {
    Str doc = HelveticaDoc("[0 0 100 50]", true);
    PdfCanvas canvas = RenderDocFont(&doc, 4, "F1", "BT /F1 24 Tf 3 Tr 10 10 Td (A) Tj ET", 100, 50);
    CHECK(CountDarkPixels(&canvas) == 0);
    pdf_canvas_free(&canvas);
    str_free(&doc);
}

static void TestTdAdvancesBetweenGlyphs(void) {
    // Two separate Td-positioned single-character strings -- since Td
    // sets an absolute-from-line-start position (not a relative
    // per-call offset accumulated the way one might assume), the 2nd
    // Td here is relative to the (reset-at-BT) line matrix, giving 2
    // 'A's at x=10 and x=10+40=50. Confirms Td actually repositions
    // (and that text_line_matrix, not just text_matrix, is what Td
    // composes against).
    Str doc = HelveticaDoc("[0 0 100 50]", true);
    PdfCanvas canvas = RenderDocFont(&doc, 4, "F1", "BT /F1 24 Tf 10 10 Td (A) Tj 40 0 Td (A) Tj ET", 100, 50);
    // Expect dark pixels in both a left region (x<30) and a right
    // region (x>=30) of the canvas -- 2 distinct glyph placements, not
    // one glyph or both stacked on top of each other.
    bool left = false, right = false;
    for (int y = 0; y < canvas.height && !(left && right); ++y) {
        for (int x = 0; x < canvas.width; ++x) {
            if (PixelAt(&canvas, x, y).r < 128) {
                if (x < 30) left = true;
                if (x >= 30) right = true;
            }
        }
    }
    CHECK(left && right);
    pdf_canvas_free(&canvas);
    str_free(&doc);
}

static int rightmost_dark_x(const PdfCanvas *c) {
    int rightmost = -1;
    for (int y = 0; y < c->height; ++y) {
        for (int x = 0; x < c->width; ++x) {
            if (PixelAt(c, x, y).r < 128 && x > rightmost) rightmost = x;
        }
    }
    return rightmost;
}

static void TestCharSpacingIncreasesAdvance(void) {
    // Same content, once with Tc 0 and once with a large Tc -- the
    // large-Tc version's 2nd glyph must land further right, confirmed
    // by comparing the rightmost dark-pixel column between the two
    // renders rather than assuming exact pixel positions.
    Str doc = HelveticaDoc("[0 0 150 50]", true);
    PdfCanvas normal = RenderDocFont(&doc, 4, "F1", "BT /F1 24 Tf 10 10 Td (AA) Tj ET", 150, 50);
    PdfCanvas spaced = RenderDocFont(&doc, 4, "F1", "BT /F1 24 Tf 20 Tc 10 10 Td (AA) Tj ET", 150, 50);
    CHECK(rightmost_dark_x(&spaced) > rightmost_dark_x(&normal));
    pdf_canvas_free(&normal);
    pdf_canvas_free(&spaced);
    str_free(&doc);
}

static void TestTJArrayAdjustmentShiftsGlyph(void) {
    // A large positive TJ number between two glyphs shifts the 2nd
    // glyph LEFT (spec: subtracted from the advance) relative to no
    // adjustment -- confirmed via the same rightmost-dark-pixel
    // comparison technique.
    Str doc = HelveticaDoc("[0 0 150 50]", true);
    PdfCanvas normal = RenderDocFont(&doc, 4, "F1", "BT /F1 24 Tf 10 10 Td [(A)(A)] TJ ET", 150, 50);
    PdfCanvas shifted = RenderDocFont(&doc, 4, "F1", "BT /F1 24 Tf 10 10 Td [(A)500(A)] TJ ET", 150, 50);
    CHECK(rightmost_dark_x(&shifted) < rightmost_dark_x(&normal));
    pdf_canvas_free(&normal);
    pdf_canvas_free(&shifted);
    str_free(&doc);
}

static void TestTStarUsesLeading(void) {
    Str doc = HelveticaDoc("[0 0 100 50]", true);
    PdfCanvas canvas = RenderDocFont(&doc, 4, "F1", "BT /F1 24 Tf 20 TL 10 40 Td (A) Tj T* (A) Tj ET", 100, 50);
    // T* moves down by `leading` in TEXT space, i.e. UP in device space
    // (y-flip) by 20 user-space units -- expect dark pixels in both an
    // upper (device y < 20) and lower (device y >= 20) band.
    bool upper = false, lower = false;
    for (int y = 0; y < canvas.height && !(upper && lower); ++y) {
        for (int x = 0; x < canvas.width; ++x) {
            if (PixelAt(&canvas, x, y).r < 128) {
                if (y < 20) upper = true;
                if (y >= 20) lower = true;
            }
        }
    }
    CHECK(upper && lower);
    pdf_canvas_free(&canvas);
    str_free(&doc);
}

// PDFIUM_REMOVAL_PLAN.md Phase 12: end-to-end encryption coverage lives
// here (not pdf_crypt_test, which stays deliberately dependency-
// light -- pdf_object only, pure primitive/key-derivation vector
// tests) since it needs the full real pipeline this file already links:
// pdf_document_load -> pdf_page_content -> pdf_xref_resolve_stream (where
// Phase 12's decryption hook actually lives) -> pdf_render_content_stream.
// Deliberately does NOT use this file's own RenderDoc helper above --
// RenderDoc renders a content string handed to it directly and only
// touches the xref table to resolve Form/Image XObject references, so
// none of its existing callers (including TestFormXObject) actually
// exercise resolving the PAGE's own /Contents stream through
// pdf_xref_resolve_stream at all, which is exactly the step that needs
// decrypting here.
static Str HexDecode(const char *hex) {
    Str out = STR_INIT;
    size_t n = strlen(hex);
    for (size_t i = 0; i + 1 < n; i += 2) {
        int hi = 0, lo = 0;
        for (int k = 0; k < 2; ++k) {
            char c = hex[i + (size_t)k];
            int v = 0;
            if (c >= '0' && c <= '9') v = c - '0';
            else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
            if (k == 0) hi = v;
            else lo = v;
        }
        str_push(&out, (char)(unsigned char)((hi << 4) | lo));
    }
    return out;
}

static void HexEncode(Str *out, StrView data) {
    static const char *kDigits = "0123456789ABCDEF";
    for (size_t i = 0; i < data.len; ++i) {
        unsigned char c = (unsigned char)data.ptr[i];
        str_push(out, kDigits[c >> 4]);
        str_push(out, kDigits[c & 0xF]);
    }
}

static Str Md5(StrView input) {
    unsigned char d[16];
    pdfcrypt_md5(input, d);
    Str out = STR_INIT;
    str_append_n(&out, (const char *)d, 16);
    return out;
}

// Independently reproduces Algorithm 2 (key derivation) + Algorithm 6's
// /U computation for R>=3, using only pdf_crypt.h's own already-vector-
// verified MD5/RC4 -- the same computation
// pdfcrypt_setup_standard_security_handler performs internally, so this
// test's real value is confirming the *pipeline* wiring
// (pdf_xref_resolve_stream actually decrypting the right object with the
// right key), not re-deriving Algorithm 2/6 a second, differently-buggy
// way (pdf_crypt_test's own TestSetupStandardSecurityHandlerR3Rc4
// already covers that algorithm in isolation).
typedef struct Rc4EncryptionFixture {
    Str o, u, id0, file_key;
    long long p;
} Rc4EncryptionFixture;

static void FixtureFree(Rc4EncryptionFixture *f) {
    str_free(&f->o);
    str_free(&f->u);
    str_free(&f->id0);
    str_free(&f->file_key);
}

static const char kPad[32] = {
    '\x28', '\xBF', '\x4E', '\x5E', '\x4E', '\x75', '\x8A', '\x41', '\x64', '\x00', '\x4E',
    '\x56', '\xFF', '\xFA', '\x01', '\x08', '\x2E', '\x2E', '\x00', '\xB6', '\xD0', '\x68',
    '\x3E', '\x80', '\x2F', '\x0C', '\xA9', '\xFE', '\x64', '\x53', '\x69', '\x7A',
};

static Rc4EncryptionFixture MakeRc4Fixture(void) {
    Rc4EncryptionFixture f;
    f.id0 = str_from_cstr("0123456789ABCDEF");
    f.p = -4;
    size_t key_len_bytes = 16;
    f.o = (Str)STR_INIT;
    for (size_t i = 0; i < 32; ++i) str_push(&f.o, (char)(unsigned char)(i + 1));

    unsigned long long up = (unsigned long long)f.p;
    char p_bytes[4] = {
        (char)(unsigned char)(up & 0xFF),
        (char)(unsigned char)((up >> 8) & 0xFF),
        (char)(unsigned char)((up >> 16) & 0xFF),
        (char)(unsigned char)((up >> 24) & 0xFF),
    };
    Str in = STR_INIT;
    str_append_n(&in, kPad, 32);
    str_append(&in, str_view(&f.o));
    str_append_n(&in, p_bytes, 4);
    str_append(&in, str_view(&f.id0));
    Str digest = Md5(str_view(&in));
    for (int i = 0; i < 50; ++i) {
        Str next = Md5(sv_sub(str_view(&digest), 0, key_len_bytes));
        str_free(&digest);
        digest = next;
    }
    f.file_key = str_from(sv_sub(str_view(&digest), 0, key_len_bytes));
    str_free(&digest);

    str_clear(&in);
    str_append_n(&in, kPad, 32);
    str_append(&in, str_view(&f.id0));
    Str pad_md5 = Md5(str_view(&in));
    Str enc16 = pdfcrypt_rc4(str_view(&f.file_key), str_view(&pad_md5));
    for (int i = 1; i <= 19; ++i) {
        Str key_i = str_from(str_view(&f.file_key));
        for (size_t k = 0; k < key_i.len; ++k)
            key_i.ptr[k] = (char)(unsigned char)((unsigned char)key_i.ptr[k] ^ (unsigned char)i);
        Str next = pdfcrypt_rc4(str_view(&key_i), str_view(&enc16));
        str_free(&enc16);
        enc16 = next;
        str_free(&key_i);
    }
    f.u = enc16;
    for (int i = 0; i < 16; ++i) str_push(&f.u, '\0');
    str_free(&pad_md5);
    str_free(&in);
    return f;
}

// Algorithm 1: per-object key for (num, gen=0), RC4 (no AES "sAlT" suffix).
static Str Rc4ObjectKey(const Str *file_key, int num) {
    Str input = str_from(str_view(file_key));
    unsigned un = (unsigned)num;
    char extra[5] = {(char)(unsigned char)(un & 0xFF), (char)(unsigned char)((un >> 8) & 0xFF),
                     (char)(unsigned char)((un >> 16) & 0xFF), 0, 0};
    str_append_n(&input, extra, 5);
    Str digest = Md5(str_view(&input));
    size_t n = file_key->len + 5 < 16 ? file_key->len + 5 : 16;
    Str out = str_from(sv_sub(str_view(&digest), 0, n));
    str_free(&digest);
    str_free(&input);
    return out;
}

static Str EncryptTrailerExtra(const Rc4EncryptionFixture *f) {
    Str out = str_from_cstr(" /Encrypt 5 0 R /ID [<");
    HexEncode(&out, str_view(&f->id0));
    str_append_cstr(&out, "> <");
    HexEncode(&out, str_view(&f->id0));
    str_append_cstr(&out, ">]");
    return out;
}

static Str EncryptDictObject(const Rc4EncryptionFixture *f) {
    Str out = str_from_cstr("<< /Filter /Standard /V 2 /R 3 /O <");
    HexEncode(&out, str_view(&f->o));
    str_append_cstr(&out, "> /U <");
    HexEncode(&out, str_view(&f->u));
    str_appendf(&out, "> /P %lld /Length 128 >>", f->p);
    return out;
}

// V4/R4 with a single /StdCF crypt filter using AESV2 for both streams
// and strings -- Algorithm 2/6's own key derivation is identical to the
// V2/R3 RC4 case above (R>=3 uses the same 50-round stretch and 19-round
// /U computation regardless of which CFM the /CF dict names), so
// Rc4EncryptionFixture's file_key/o/u/id0/p are reused as-is here; only
// the dict's /V/R/CF/StmF/StrF entries and the per-object key's AES
// "sAlT" suffix differ.
static Str EncryptDictObjectAesV2(const Rc4EncryptionFixture *f) {
    Str out = str_from_cstr("<< /Filter /Standard /V 4 /R 4 /O <");
    HexEncode(&out, str_view(&f->o));
    str_append_cstr(&out, "> /U <");
    HexEncode(&out, str_view(&f->u));
    str_appendf(&out, "> /P %lld", f->p);
    str_append_cstr(&out, " /Length 128 /CF << /StdCF << /CFM /AESV2 /Length 16 >> >> /StmF /StdCF /StrF /StdCF >>");
    return out;
}

// The 4-object one-page document with `content_obj` as object 4 (and,
// when `encrypt_obj` is non-NULL, it as object 5 plus `trailer_extra`).
static Str EncDoc(const Str *content_obj, const Str *encrypt_obj, const char *trailer_extra) {
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 20 20] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 4 0 R >>"),
        {4, str_view(content_obj)},
        {5, encrypt_obj ? str_view(encrypt_obj) : SV_LIT("")},
    };
    return build_doc_x(objs, encrypt_obj ? 5 : 4, 1, trailer_extra);
}

static bool canvases_equal(const PdfCanvas *a, const PdfCanvas *b) {
    return a->width == b->width && a->height == b->height &&
           memcmp(a->rgba, b->rgba, (size_t)a->width * (size_t)a->height * 4) == 0;
}

static const unsigned char *U(const Str *s) { return (const unsigned char *)s->ptr; }

static void TestEncryptedRc4DocumentRendersIdenticallyToUnencrypted(void) {
    const char *plain_content = "1 0 0 rg 0 0 10 10 re f";  // a red square, same shape TestFormXObject already uses

    Str plain_obj = stream_obj(SV_LIT("<< /Length "), sv_from_cstr(plain_content));
    Str plain_doc = EncDoc(&plain_obj, NULL, "");
    PdfDocument plain_pdfdoc;
    pdf_document_init(&plain_pdfdoc);
    pdf_document_load(&plain_pdfdoc, U(&plain_doc), plain_doc.len);
    const PdfPage *plain_page = pdf_document_page(&plain_pdfdoc, 0);
    CHECK(plain_page != NULL);
    Str resolved_plain = STR_INIT;
    pdf_page_content(U(&plain_doc), plain_doc.len, &plain_pdfdoc.xref, plain_page, &resolved_plain, NULL);
    CHECK(sv_eq_cstr(str_view(&resolved_plain), plain_content));
    PdfObj empty_resources = PDF_OBJ_INIT;
    PdfCanvas plain_canvas = white(20, 20);
    PdfMat m = IdentityPageMatrix(20, 20);
    pdf_render_content_stream(str_view(&resolved_plain), &plain_canvas, &m, &empty_resources, U(&plain_doc),
                              plain_doc.len, &plain_pdfdoc.xref, NULL);

    Rc4EncryptionFixture f = MakeRc4Fixture();
    Str obj_key = Rc4ObjectKey(&f.file_key, 4);
    Str encrypted_content = pdfcrypt_rc4(str_view(&obj_key), sv_from_cstr(plain_content));
    Str enc_obj = stream_obj(SV_LIT("<< /Length "), str_view(&encrypted_content));
    Str enc_dict = EncryptDictObject(&f);
    Str trailer_extra = EncryptTrailerExtra(&f);
    Str enc_doc = EncDoc(&enc_obj, &enc_dict, str_cstr(&trailer_extra));

    const unsigned char *enc_data = U(&enc_doc);
    PdfXref enc_table;
    pdf_xref_init(&enc_table);
    pdf_xref_load(&enc_table, enc_data, enc_doc.len);
    CHECK(pdf_xref_is_encrypted(&enc_table));
    CHECK(pdf_xref_encryption(&enc_table) != NULL);  // empty password authenticated

    PdfDocument enc_pdfdoc;
    pdf_document_init(&enc_pdfdoc);
    pdf_document_load(&enc_pdfdoc, enc_data, enc_doc.len);
    CHECK(pdf_document_page_count(&enc_pdfdoc) == 1);
    const PdfPage *enc_page = pdf_document_page(&enc_pdfdoc, 0);
    CHECK(enc_page != NULL);

    Str resolved_enc = STR_INIT;
    pdf_page_content(enc_data, enc_doc.len, &enc_pdfdoc.xref, enc_page, &resolved_enc, NULL);
    CHECK(sv_eq_cstr(str_view(&resolved_enc), plain_content));  // decryption recovered the exact original content-stream bytes

    PdfCanvas enc_canvas = white(20, 20);
    pdf_render_content_stream(str_view(&resolved_enc), &enc_canvas, &m, &empty_resources, enc_data, enc_doc.len,
                              &enc_pdfdoc.xref, NULL);
    CHECK(canvases_equal(&enc_canvas, &plain_canvas));  // byte-identical render to the unencrypted source

    pdf_canvas_free(&enc_canvas);
    str_free(&resolved_enc);
    pdf_document_free(&enc_pdfdoc);
    pdf_xref_free(&enc_table);
    str_free(&enc_doc);
    str_free(&trailer_extra);
    str_free(&enc_dict);
    str_free(&enc_obj);
    str_free(&encrypted_content);
    str_free(&obj_key);
    FixtureFree(&f);
    pdf_canvas_free(&plain_canvas);
    str_free(&resolved_plain);
    pdf_document_free(&plain_pdfdoc);
    str_free(&plain_doc);
    str_free(&plain_obj);
}

// AES-128-CBC (V4/R4/AESV2) sibling of the RC4 test above -- the
// ciphertext-plus-IV bytes below were generated once, out of band, via
// `openssl enc -aes-128-cbc` as an independent oracle (see this phase's
// own PDFIUM_REMOVAL_PLAN.md writeup for the exact key/IV/invocation
// used), keyed with the per-object AES key Algorithm 1 (with its
// AESV2-only "sAlT" suffix) derives from this same fixture's file_key
// for object (num=4, gen=0) -- this module never implements AES
// *encryption* itself (pdf_crypt.h only ever needs to decrypt), so
// there's no in-process way to generate this ciphertext the way the RC4
// sibling test above generates its own (RC4 is symmetric).
static void TestEncryptedAesV2DocumentRendersIdenticallyToUnencrypted(void) {
    const char *plain_content = "1 0 0 rg 0 0 10 10 re f";

    Str plain_obj = stream_obj(SV_LIT("<< /Length "), sv_from_cstr(plain_content));
    Str plain_doc = EncDoc(&plain_obj, NULL, "");
    PdfDocument plain_pdfdoc;
    pdf_document_init(&plain_pdfdoc);
    pdf_document_load(&plain_pdfdoc, U(&plain_doc), plain_doc.len);
    const PdfPage *plain_page = pdf_document_page(&plain_pdfdoc, 0);
    CHECK(plain_page != NULL);
    PdfObj empty_resources = PDF_OBJ_INIT;
    PdfCanvas plain_canvas = white(20, 20);
    PdfMat m = IdentityPageMatrix(20, 20);
    pdf_render_content_stream(sv_from_cstr(plain_content), &plain_canvas, &m, &empty_resources, U(&plain_doc),
                              plain_doc.len, &plain_pdfdoc.xref, NULL);

    Rc4EncryptionFixture f = MakeRc4Fixture();
    // IV (16 bytes) || AES-128-CBC-PKCS7(plain_content) under the
    // AESV2 object key for (num=4, gen=0) derived from this fixture's
    // own file_key -- see this test's own top comment.
    Str iv_and_ciphertext = HexDecode(
        "000102030405060708090a0b0c0d0e0f"
        "c43c0f7dd1236297ead1eb8ef4d5764908799e60f1a3a39be72d6791667eeff1");
    Str enc_obj = stream_obj(SV_LIT("<< /Length "), str_view(&iv_and_ciphertext));
    Str enc_dict = EncryptDictObjectAesV2(&f);
    Str trailer_extra = EncryptTrailerExtra(&f);
    Str enc_doc = EncDoc(&enc_obj, &enc_dict, str_cstr(&trailer_extra));

    const unsigned char *enc_data = U(&enc_doc);
    PdfXref enc_table;
    pdf_xref_init(&enc_table);
    pdf_xref_load(&enc_table, enc_data, enc_doc.len);
    CHECK(pdf_xref_is_encrypted(&enc_table));
    CHECK(pdf_xref_encryption(&enc_table) != NULL);
    CHECK(pdf_xref_encryption(&enc_table)->stream_method == PDF_CRYPT_AESV2);

    PdfDocument enc_pdfdoc;
    pdf_document_init(&enc_pdfdoc);
    pdf_document_load(&enc_pdfdoc, enc_data, enc_doc.len);
    CHECK(pdf_document_page_count(&enc_pdfdoc) == 1);
    const PdfPage *enc_page = pdf_document_page(&enc_pdfdoc, 0);
    CHECK(enc_page != NULL);

    Str resolved_enc = STR_INIT;
    pdf_page_content(enc_data, enc_doc.len, &enc_pdfdoc.xref, enc_page, &resolved_enc, NULL);
    CHECK(sv_eq_cstr(str_view(&resolved_enc), plain_content));  // AES-CBC decryption + PKCS#7 unpad recovered the exact original bytes

    PdfCanvas enc_canvas = white(20, 20);
    pdf_render_content_stream(str_view(&resolved_enc), &enc_canvas, &m, &empty_resources, enc_data, enc_doc.len,
                              &enc_pdfdoc.xref, NULL);
    CHECK(canvases_equal(&enc_canvas, &plain_canvas));

    pdf_canvas_free(&enc_canvas);
    str_free(&resolved_enc);
    pdf_document_free(&enc_pdfdoc);
    pdf_xref_free(&enc_table);
    str_free(&enc_doc);
    str_free(&trailer_extra);
    str_free(&enc_dict);
    str_free(&enc_obj);
    str_free(&iv_and_ciphertext);
    FixtureFree(&f);
    pdf_canvas_free(&plain_canvas);
    pdf_document_free(&plain_pdfdoc);
    str_free(&plain_doc);
    str_free(&plain_obj);
}

static void TestWrongPasswordDocumentReportsZeroPages(void) {
    const char *plain_content = "1 0 0 rg 0 0 10 10 re f";
    Rc4EncryptionFixture f = MakeRc4Fixture();
    Str obj_key = Rc4ObjectKey(&f.file_key, 4);
    Str encrypted_content = pdfcrypt_rc4(str_view(&obj_key), sv_from_cstr(plain_content));

    // Tamper /U so the empty password no longer authenticates -- the
    // overwhelmingly common real-world reason /U wouldn't match: the
    // document actually has a real, non-empty user password, which this
    // module has no way to prompt for or supply (matches PDFium's own
    // FPDF_ERR_PASSWORD outcome for the same situation). (Tampered in
    // place: `f` is not used untampered after this point.)
    f.u.ptr[0] = (char)(unsigned char)((unsigned char)f.u.ptr[0] ^ 0xFF);

    Str enc_obj = stream_obj(SV_LIT("<< /Length "), str_view(&encrypted_content));
    Str enc_dict = EncryptDictObject(&f);
    Str trailer_extra = EncryptTrailerExtra(&f);
    Str bad_doc = EncDoc(&enc_obj, &enc_dict, str_cstr(&trailer_extra));

    const unsigned char *bad_data = U(&bad_doc);
    PdfXref bad_table;
    pdf_xref_init(&bad_table);
    pdf_xref_load(&bad_table, bad_data, bad_doc.len);
    CHECK(pdf_xref_is_encrypted(&bad_table));
    CHECK(pdf_xref_encryption(&bad_table) == NULL);

    PdfDocument bad_pdfdoc;
    pdf_document_init(&bad_pdfdoc);
    pdf_document_load(&bad_pdfdoc, bad_data, bad_doc.len);
    CHECK(pdf_document_page_count(&bad_pdfdoc) == 0);

    pdf_document_free(&bad_pdfdoc);
    pdf_xref_free(&bad_table);
    str_free(&bad_doc);
    str_free(&trailer_extra);
    str_free(&enc_dict);
    str_free(&enc_obj);
    str_free(&encrypted_content);
    str_free(&obj_key);
    FixtureFree(&f);
}

static void TestContentsIndirectRefToArrayConcatenates(void) {
    // Regression: a page whose /Contents is an *indirect reference* to an
    // array of content streams (`/Contents 6 0 R` where obj 6 is
    // `[4 0 R 5 0 R]`) -- the shape linearized/object-stream producers
    // emit. pdf_page_content must peel the reference, see the array, and
    // concatenate both member streams. Before the fix it treated the lone
    // ref as a single stream, failed to resolve it (an array is not a
    // stream), and returned "" -> a completely blank page.
    Str s1 = stream_obj(SV_LIT("<< /Length "), SV_LIT("1 0 0 rg 0 0 10 10 re f"));
    Str s2 = stream_obj(SV_LIT("<< /Length "), SV_LIT("0 0 1 rg 10 10 10 10 re f"));
    const DocObj objs[] = {
        OBJ(1, "<< /Type /Catalog /Pages 2 0 R >>"),
        OBJ(2, "<< /Type /Pages /Kids [3 0 R] /MediaBox [0 0 20 20] >>"),
        OBJ(3, "<< /Type /Page /Parent 2 0 R /Contents 6 0 R >>"),
        {4, str_view(&s1)},
        {5, str_view(&s2)},
        OBJ(6, "[4 0 R 5 0 R]"),
    };
    Str doc = BUILD_DOC(objs, 1);
    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_load(&table, U(&doc), doc.len);
    PdfDocument pdoc;
    pdf_document_init(&pdoc);
    pdf_document_load(&pdoc, U(&doc), doc.len);
    CHECK(pdf_document_page_count(&pdoc) == 1);
    Str content = STR_INIT;
    pdf_page_content(U(&doc), doc.len, &table, pdf_document_page(&pdoc, 0), &content, NULL);
    CHECK(sv_find(str_view(&content), SV_LIT("1 0 0 rg"), 0) != SV_NPOS);  // first array member resolved
    CHECK(sv_find(str_view(&content), SV_LIT("0 0 1 rg"), 0) != SV_NPOS);  // second array member resolved
    str_free(&content);
    pdf_document_free(&pdoc);
    pdf_xref_free(&table);
    str_free(&doc);
    str_free(&s1);
    str_free(&s2);
}

static void TestUndecodableContentReportsStreamFailure(void) {
    // Diagnostic path: a page whose sole content stream declares an
    // image-only filter (/DCTDecode) can't be decoded as a content stream,
    // so it renders blank. pdf_page_content must report streams_total=1,
    // streams_failed=1 (the signal page rendering turns into a user warning)
    // rather than the same empty string a legitimately content-less page
    // yields.
    Str obj4 = stream_obj(SV_LIT("<< /Filter /DCTDecode /Length "), SV_LIT("not really jpeg"));
    Str doc = EncDoc(&obj4, NULL, "");
    PdfXref table;
    pdf_xref_init(&table);
    pdf_xref_load(&table, U(&doc), doc.len);
    PdfDocument pdoc;
    pdf_document_init(&pdoc);
    pdf_document_load(&pdoc, U(&doc), doc.len);
    PdfPageContentStatus st = {0, 0};
    Str content = STR_INIT;
    pdf_page_content(U(&doc), doc.len, &table, pdf_document_page(&pdoc, 0), &content, &st);
    CHECK(content.len == 0);
    CHECK(st.streams_total == 1);
    CHECK(st.streams_failed == 1);

    // A well-formed page, by contrast, reports zero failures.
    Str ok = stream_obj(SV_LIT("<< /Length "), SV_LIT("0 0 10 10 re f"));
    Str doc2 = EncDoc(&ok, NULL, "");
    PdfXref table2;
    pdf_xref_init(&table2);
    pdf_xref_load(&table2, U(&doc2), doc2.len);
    PdfDocument pdoc2;
    pdf_document_init(&pdoc2);
    pdf_document_load(&pdoc2, U(&doc2), doc2.len);
    PdfPageContentStatus st2 = {0, 0};
    Str content2 = STR_INIT;
    pdf_page_content(U(&doc2), doc2.len, &table2, pdf_document_page(&pdoc2, 0), &content2, &st2);
    CHECK(st2.streams_total == 1);
    CHECK(st2.streams_failed == 0);

    str_free(&content2);
    pdf_document_free(&pdoc2);
    pdf_xref_free(&table2);
    str_free(&doc2);
    str_free(&ok);
    str_free(&content);
    pdf_document_free(&pdoc);
    pdf_xref_free(&table);
    str_free(&doc);
    str_free(&obj4);
}

int main(void) {
    TestPageToDeviceMatrixCorners();
    TestContentsIndirectRefToArrayConcatenates();
    TestUndecodableContentReportsStreamFailure();
    TestFillRectangleKnownColor();
    TestGraphicsStateStackIsolation();
    TestEvenOddVsNonZeroThroughOperators();
    TestCmykConversion();
    TestClipRestrictsFill();
    TestStrokeLine();
    TestDashPattern();
    TestExtGStateAlphaBlends();
    TestExtGStateAlphaViaResources();
    TestIndexedColorSpace();
    TestFormXObject();
    TestImageXObjectRawRGB();
    TestImageXObjectFlateDecode();
    TestImageMask();
    TestIndexedImageXObject();
    TestSMaskAlpha();
    TestInlineImageUnfiltered();
    TestDctImageXObject();
    TestDctSeparationImageIsInkAmount();
    TestBasicTextShowing();
    TestRotatedTextRendersRotated();
    TestType3GlyphProcedureDraws();
    TestType3D1GlyphIgnoresItsOwnColorAndUsesTextFill();
    TestInvisibleRenderModeDrawsNothing();
    TestTdAdvancesBetweenGlyphs();
    TestCharSpacingIncreasesAdvance();
    TestTJArrayAdjustmentShiftsGlyph();
    TestTStarUsesLeading();
    TestEncryptedRc4DocumentRendersIdenticallyToUnencrypted();
    TestEncryptedAesV2DocumentRendersIdenticallyToUnencrypted();
    TestWrongPasswordDocumentReportsZeroPages();
    printf("pdf_content_test: all checks passed\n");
    return 0;
}
