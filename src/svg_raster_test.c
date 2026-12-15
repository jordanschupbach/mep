// svg_raster: an SVG file drawn into pixels, checked pixel by pixel.
#include "svg_raster.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "embedded_fonts.h"
#include "svg_doc.h"

static int g_failures = 0;

static void check(bool ok, const char *expression, int line) {
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    ++g_failures;
}
#define CHECK(x) check((x), #x, __LINE__)

static const unsigned char *bytes(const char *s) { return (const unsigned char *)s; }

typedef struct Picture {
    unsigned char *rgba;  // malloc'd, w*h*4 (NULL when !ok)
    int w, h;
    bool ok;
} Picture;

static const unsigned char *at(const Picture *p, int x, int y) {
    return &p->rgba[((size_t)y * (size_t)p->w + (size_t)x) * 4];
}

static bool near(int v, int want) { return v >= want - 2 && v <= want + 2; }

static bool is_rgba(const Picture *p, int x, int y, int r, int g, int b, int a) {
    const unsigned char *px = at(p, x, y);
    return near(px[0], r) && near(px[1], g) && near(px[2], b) && near(px[3], a);
}
static bool is_rgb(const Picture *p, int x, int y, int r, int g, int b) { return is_rgba(p, x, y, r, g, b, 255); }

static Picture draw(const char *svg, bool font, int max_side) {
    Picture p = {NULL, 0, 0, false};
    Str err = STR_INIT;
    p.ok = svg_raster_rasterize(bytes(svg), strlen(svg), &p.rgba, &p.w, &p.h, &err,
                                font ? kJetBrainsMonoRegularBytes.data : NULL, font ? kJetBrainsMonoRegularBytes.size : 0,
                                max_side, 0);
    if (!p.ok) {
        free(p.rgba);
        p.rgba = NULL;
    }
    str_free(&err);
    return p;
}

static void picture_free(Picture *p) {
    free(p->rgba);
    p->rgba = NULL;
}

static void test_sniffing(void) {
    CHECK(svg_raster_looks_like_svg(bytes("<svg xmlns='http://www.w3.org/2000/svg'/>"), 41));
    const char *prolog = "<?xml version=\"1.0\"?>\n<!DOCTYPE svg>\n<!-- licence -->\n<svg width=\"10\" height=\"10\"></svg>";
    CHECK(svg_raster_looks_like_svg(bytes(prolog), strlen(prolog)));
    const char *page = "<html><body><svg width=\"10\" height=\"10\"></svg></body></html>";
    CHECK(!svg_raster_looks_like_svg(bytes(page), strlen(page)));
    const unsigned char png[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    CHECK(!svg_raster_looks_like_svg(png, sizeof png));

    int w = 0, h = 0;
    CHECK(svg_raster_dimensions(bytes(prolog), strlen(prolog), &w, &h) && w == 10 && h == 10);
    const char *boxed = "<svg viewBox=\"0 0 960 640\"></svg>";
    CHECK(svg_raster_dimensions(bytes(boxed), strlen(boxed), &w, &h) && w == 960 && h == 640);
    CHECK(!svg_raster_dimensions(bytes(page), strlen(page), &w, &h));
}

static void test_shapes(void) {
    // A full-size background given as 100%, a red square, a stroked line
    // and a filled circle -- the vocabulary of a generated plot.
    Picture p = draw("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\" height=\"100\" viewBox=\"0 0 100 100\">"
                     "<rect width=\"100%\" height=\"100%\" fill=\"rgb(255,255,255)\"/>"
                     "<rect x=\"10\" y=\"10\" width=\"20\" height=\"20\" fill=\"#ff0000\"/>"
                     "<line x1=\"40\" y1=\"50\" x2=\"90\" y2=\"50\" stroke=\"rgb(0,0,255)\" stroke-width=\"4\"/>"
                     "<circle cx=\"70\" cy=\"80\" r=\"8\" fill=\"rgb(0,128,0)\"/>"
                     "</svg>",
                     false, 4096);
    CHECK(p.ok && p.w == 100 && p.h == 100);
    if (!p.ok) return;
    CHECK(is_rgb(&p, 95, 95, 255, 255, 255));  // the 100% background reaches the far corner
    CHECK(is_rgb(&p, 5, 5, 255, 255, 255));
    CHECK(is_rgb(&p, 20, 20, 255, 0, 0));      // inside the square
    CHECK(is_rgb(&p, 65, 50, 0, 0, 255));      // on the line
    CHECK(is_rgb(&p, 65, 45, 255, 255, 255));  // clear of its 4px width
    CHECK(is_rgb(&p, 70, 80, 0, 128, 0));      // the circle's centre
    CHECK(is_rgb(&p, 70, 92, 255, 255, 255));  // outside it
    picture_free(&p);
}

static void test_transparency(void) {
    Picture p = draw("<svg width=\"20\" height=\"20\"><rect x=\"0\" y=\"0\" width=\"10\" height=\"20\" fill=\"black\"/></svg>",
                     false, 4096);
    CHECK(p.ok);
    if (!p.ok) return;
    CHECK(is_rgba(&p, 5, 10, 0, 0, 0, 255));
    CHECK(at(&p, 15, 10)[3] == 0);  // nothing drawn there: transparent
    picture_free(&p);
}

static void test_style_sheet(void) {
    // A sheet rule beats a presentation attribute; inline style beats both;
    // a class rule beats a bare tag rule.
    Picture p = draw("<svg width=\"30\" height=\"10\">"
                     "<style>rect{fill:rgb(0,0,255);} .hot{fill:rgb(255,0,0)}</style>"
                     "<rect x=\"0\" width=\"10\" height=\"10\" fill=\"black\"/>"
                     "<rect x=\"10\" width=\"10\" height=\"10\" fill=\"black\" style=\"fill:rgb(0,255,0)\"/>"
                     "<rect x=\"20\" width=\"10\" height=\"10\" class=\"hot\"/>"
                     "</svg>",
                     false, 4096);
    CHECK(p.ok);
    if (!p.ok) return;
    CHECK(is_rgb(&p, 5, 5, 0, 0, 255));
    CHECK(is_rgb(&p, 15, 5, 0, 255, 0));
    CHECK(is_rgb(&p, 25, 5, 255, 0, 0));
    picture_free(&p);
}

static int dark_pixels(const Picture *p, int x0, int y0, int x1, int y1) {
    int n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            if (at(p, x, y)[3] > 128 && at(p, x, y)[0] < 100) ++n;
    return n;
}

static void test_text(void) {
    const char *svg =
        "<svg width=\"120\" height=\"60\"><text x=\"60\" y=\"45\" font-size=\"40\" text-anchor=\"middle\">MW</text></svg>";
    Picture with = draw(svg, true, 4096);
    CHECK(with.ok);
    if (!with.ok) return;
    // Glyph ink, centred on x = 60: on both sides of it, above the baseline.
    CHECK(dark_pixels(&with, 30, 10, 60, 46) > 40);
    CHECK(dark_pixels(&with, 60, 10, 90, 46) > 40);
    CHECK(dark_pixels(&with, 0, 0, 120, 8) == 0);
    // No font: the text is left out, the rest still draws.
    Picture without = draw(svg, false, 4096);
    CHECK(without.ok && dark_pixels(&without, 0, 0, 120, 60) == 0);
    picture_free(&with);
    picture_free(&without);
}

// A y-axis label (`rotate(-90 x y)`): the display list carries the angle,
// the page rasterizer sets the text running upward, and svg_raster_text gives
// the same text as a tight, tall image left of and above its anchor.
static void test_rotated_text(void) {
    const char *svg = "<svg width=\"60\" height=\"120\"><text x=\"40\" y=\"60\" font-size=\"30\" "
                      "text-anchor=\"middle\" transform=\"rotate(-90 40 60)\">MW</text></svg>";
    Picture p = draw(svg, true, 4096);
    CHECK(p.ok);
    if (!p.ok) return;
    // Ink above and below y = 60 (the text runs along the column), and none
    // right of the baseline at x = 40.
    CHECK(dark_pixels(&p, 0, 20, 42, 60) > 40);
    CHECK(dark_pixels(&p, 0, 60, 42, 100) > 40);
    CHECK(dark_pixels(&p, 44, 0, 60, 120) == 0);
    picture_free(&p);

    SvgShape shape;
    svg_shape_init(&shape);
    shape.kind = SVG_SHAPE_TEXT;
    array_push(&shape.points, 0.0f);
    array_push(&shape.points, 0.0f);
    str_set(&shape.text, SV_LIT("MW"));
    shape.font_size = 30.0f;
    str_set(&shape.text_anchor, SV_LIT("middle"));
    shape.rotation = -1.5707964f;
    const SvgPaint black = {true, 0, 0, 0, 255};
    shape.fill = black;
    unsigned char *rgba = NULL;
    int w = 0, h = 0, left = 0, top = 0;
    CHECK(svg_raster_text(&shape, kJetBrainsMonoRegularBytes.data, kJetBrainsMonoRegularBytes.size, &rgba, &w, &h, &left, &top));
    free(rgba);
    rgba = NULL;
    CHECK(h > w && left < 0 && left + w <= 2 && top < 0 && top + h > 0);
    CHECK(!svg_raster_text(&shape, NULL, 0, &rgba, &w, &h, &left, &top));
    free(rgba);
    svg_shape_free(&shape);
}

static void test_max_side(void) {
    Picture p = draw("<svg width=\"2000\" height=\"1000\"><rect width=\"100%\" height=\"100%\" fill=\"red\"/></svg>", false,
                     500);
    CHECK(p.ok && p.w == 500 && p.h == 250);
    if (p.ok) CHECK(is_rgb(&p, 499, 249, 255, 0, 0));
    picture_free(&p);
    Str err = STR_INIT;
    unsigned char *rgba = NULL;
    int w = 0, h = 0;
    CHECK(!svg_raster_rasterize(bytes("hello"), 5, &rgba, &w, &h, &err, NULL, 0, 4096, 0) && err.len != 0);
    free(rgba);
    str_free(&err);
}

static void test_holes(void) {
    // Two subpaths of one path fill together: an inner contour wound the
    // other way (nonzero) or any inner contour (evenodd) cuts a hole, the
    // way a glyph's counter (the bowl of "p", "o") is drawn -- here reached
    // through <use>, as a plot's outlined text does.
    Picture p = draw("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\" height=\"50\">"
                     "<defs><path id=\"ring\" d=\"M0 0 L40 0 L40 40 L0 40 Z M10 10 L10 30 L30 30 L30 10 Z\"/></defs>"
                     "<g fill=\"#0000ff\"><use href=\"#ring\" transform=\"translate(5 5)\"/></g>"
                     "<path fill-rule=\"evenodd\" fill=\"#ff0000\" d=\"M55 5 L95 5 L95 45 L55 45 Z M65 15 L85 15 L85 35 L65 35 Z\"/>"
                     "<path fill=\"#00ff00\" d=\"M0 0 L4 0 L4 4 L0 4 Z M0 46 L4 46 L4 50 L0 50 Z\"/>"
                     "</svg>",
                     false, 4096);
    CHECK(p.ok);
    if (!p.ok) return;
    CHECK(is_rgb(&p, 8, 25, 0, 0, 255));       // ring
    CHECK(is_rgba(&p, 25, 25, 0, 0, 0, 0));    // its hole is empty
    CHECK(is_rgb(&p, 58, 25, 255, 0, 0));
    CHECK(is_rgba(&p, 75, 25, 0, 0, 0, 0));
    CHECK(is_rgb(&p, 2, 2, 0, 255, 0));        // disjoint subpaths both fill
    CHECK(is_rgb(&p, 2, 48, 0, 255, 0));
    picture_free(&p);
}

static void test_nested_view_box(void) {
    // A nested <svg> fits its viewBox into its width/height, as a plot
    // layout's panels do: a 200x200 panel drawn into a 50x50 slot at (50, 0).
    Picture p = draw("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\" height=\"50\">"
                     "<svg x=\"50\" y=\"0\" width=\"50\" height=\"50\" viewBox=\"0 0 200 200\">"
                     "<rect x=\"0\" y=\"0\" width=\"100\" height=\"100\" fill=\"#ff0000\"/>"
                     "<circle cx=\"180\" cy=\"180\" r=\"16\" fill=\"#0000ff\"/>"
                     "</svg></svg>",
                     false, 4096);
    CHECK(p.ok);
    if (!p.ok) return;
    CHECK(is_rgb(&p, 60, 12, 255, 0, 0));     // the rect fills the panel's top-left quarter
    CHECK(is_rgba(&p, 85, 12, 0, 0, 0, 0));   // and no more
    CHECK(is_rgb(&p, 95, 45, 0, 0, 255));     // a far corner stays inside the slot
    CHECK(is_rgba(&p, 25, 25, 0, 0, 0, 0));   // nothing lands left of the slot
    picture_free(&p);
}

int main(void) {
    test_sniffing();
    test_shapes();
    test_transparency();
    test_style_sheet();
    test_text();
    test_rotated_text();
    test_max_side();
    test_holes();
    test_nested_view_box();
    if (g_failures) {
        fprintf(stderr, "svg_raster_test: %d check(s) failed\n", g_failures);
        return EXIT_FAILURE;
    }
    printf("svg_raster_test: all checks passed\n");
    return EXIT_SUCCESS;
}
