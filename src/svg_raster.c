#include "svg_raster.h"

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "gfx/rasterizer.h"
#include "gfx/truetype.h"
#include "html_doc.h"
#include "svg_doc.h"

#define K_PI 3.14159265358979323846f

static float min_f(float a, float b) { return (b < a) ? b : a; }
static float max_f(float a, float b) { return (a < b) ? b : a; }
static int min_i(int a, int b) { return (b < a) ? b : a; }
static int max_i(int a, int b) { return (a < b) ? b : a; }

// static_cast<int>(float): out of int's range (or NaN) the C++ was UB; x86
// gave INT_MIN, which this keeps.
static int float_to_int(float v) { return (v >= -2147483648.0f && v < 2147483648.0f) ? (int)v : INT_MIN; }

static const DomNode *find_svg(const DomNode *node) {
    if (node->type == DOM_ELEMENT && sv_eq_cstr(str_view(&node->tag), "svg")) return node;
    for (size_t i = 0; i < node->children.len; i++) {
        const DomNode *found = find_svg(node->children.items[i]);
        if (found) return found;
    }
    return NULL;
}

bool svg_raster_looks_like_svg(const unsigned char *bytes, size_t len) {
    if (!bytes || len == 0) return false;
    // The first kilobytes, lowercased: enough to see the root element past an
    // XML declaration, a doctype and a licence comment.
    const size_t n = len < 4096 ? len : 4096;
    char *head = xmalloc(n);
    for (size_t i = 0; i < n; i++) head[i] = (char)tolower(bytes[i]);
    const StrView h = sv_make(head, n);
    const size_t svg = sv_find(h, SV_LIT("<svg"), 0);
    // Nothing but a prolog before it: the XML declaration, a doctype,
    // comments, whitespace (an HTML page that merely contains an <svg>
    // is not an SVG file).
    const size_t html = svg == SV_NPOS ? SV_NPOS : sv_find(h, SV_LIT("<html"), 0);
    free(head);
    if (svg == SV_NPOS) return false;
    return html == SV_NPOS || html > svg;
}

// The parsed document and its <svg> root, or NULL.
static const DomNode *parse_svg(const unsigned char *bytes, size_t len, HtmlDoc *doc) {
    if (!svg_raster_looks_like_svg(bytes, len)) return NULL;
    html_parse(sv_make((const char *)bytes, len), doc, /*full_document=*/true, /*compute_styles=*/false);
    return doc->root ? find_svg(doc->root) : NULL;
}

// A premultiplied-alpha float canvas the shapes are composited onto with
// source-over, one coverage mask at a time.
typedef struct Canvas {
    int w, h;
    float *px;  // r, g, b, a premultiplied, row-major
} Canvas;

static void canvas_alloc(Canvas *c, int w, int h) {
    c->w = w;
    c->h = h;
    c->px = xcalloc((size_t)w * (size_t)h * 4, sizeof(float));
}

static void canvas_paint(Canvas *canvas, const unsigned char *coverage, int x0, int y0, int cw, int ch, const SvgPaint *paint) {
    const float a = (float)paint->a / 255.0f;
    const float r = (float)paint->r / 255.0f, g = (float)paint->g / 255.0f, b = (float)paint->b / 255.0f;
    float alpha[256];
    for (int c = 0; c < 256; ++c) alpha[c] = a * (float)c / 255.0f;
    const int xlo = max_i(0, -x0), xhi = min_i(cw, canvas->w - x0);
    for (int y = 0; y < ch; ++y) {
        const int py = y0 + y;
        if (py < 0 || py >= canvas->h) continue;
        const unsigned char *row = coverage + (size_t)y * (size_t)cw;
        float *const line = &canvas->px[(size_t)py * (size_t)canvas->w * 4];
        for (int x = xlo; x < xhi; ++x) {
            const unsigned char c = row[x];
            if (!c) {
                uint64_t word;
                while (x + 9 <= xhi && (memcpy(&word, row + x + 1, 8), word == 0)) x += 8;
                continue;
            }
            const float sa = alpha[c];
            float *d = line + (size_t)(x0 + x) * 4;
            if (sa >= 1.0f) {  // opaque: nothing underneath shows
                d[0] = r;
                d[1] = g;
                d[2] = b;
                d[3] = 1.0f;
                continue;
            }
            d[0] = r * sa + d[0] * (1.0f - sa);
            d[1] = g * sa + d[1] * (1.0f - sa);
            d[2] = b * sa + d[2] * (1.0f - sa);
            d[3] = sa + d[3] * (1.0f - sa);
        }
    }
}

// Fills `edges` (raster space) with `paint`, rasterizing only the
// window their bounds cover.
static void canvas_fill(Canvas *canvas, RasterEdges *edges, const SvgPaint *paint, RasterFillRule rule) {
    if (edges->len == 0 || !paint->present || paint->a == 0) return;
    float minx = 1e30f, maxx = -1e30f, miny = 1e30f, maxy = -1e30f;
    for (size_t i = 0; i < edges->len; i++) {
        const RasterEdge *e = &edges->items[i];
        const float xa = e->x_at_ymin, xb = e->x_at_ymin + e->dxdy * (e->ymax - e->ymin);
        // std::min({minx, xa, xb}) / std::max({...}): first smallest/largest.
        if (xa < minx) minx = xa;
        if (xb < minx) minx = xb;
        if (maxx < xa) maxx = xa;
        if (maxx < xb) maxx = xb;
        miny = min_f(miny, e->ymin);
        maxy = max_f(maxy, e->ymax);
    }
    const int x0 = max_i(0, float_to_int(floorf(minx)));
    const int y0 = max_i(0, float_to_int(floorf(miny)));
    const int x1 = min_i(canvas->w, float_to_int(ceilf(maxx)) + 1);
    const int y1 = min_i(canvas->h, float_to_int(ceilf(maxy)) + 1);
    if (x1 <= x0 || y1 <= y0) return;
    unsigned char *cov = raster_fill_region(edges->items, edges->len, x0, y0, x1 - x0, y1 - y0, rule);
    if (!cov) cov = xcalloc((size_t)(x1 - x0) * (size_t)(y1 - y0), 1);
    canvas_paint(canvas, cov, x0, y0, x1 - x0, y1 - y0, paint);
    free(cov);
}

// Appends a closed polygon's edges wound clockwise on screen (negative
// shoelace area in y-down space), so pieces added together -- a stroke's
// segments and joins -- union under the nonzero rule instead of a
// reversed piece cancelling an overlap out. `pts` is reordered.
static void add_polygon(RasterEdges *edges, float *pts, size_t count) {
    const size_t n = count / 2;
    if (n < 3) return;
    float area = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        const size_t j = (i + 1) % n;
        area += pts[2 * i] * pts[2 * j + 1] - pts[2 * j] * pts[2 * i + 1];
    }
    if (area > 0.0f)
        for (size_t i = 0; i < n / 2; ++i) {
            float t = pts[2 * i];
            pts[2 * i] = pts[2 * (n - 1 - i)];
            pts[2 * (n - 1 - i)] = t;
            t = pts[2 * i + 1];
            pts[2 * i + 1] = pts[2 * (n - 1 - i) + 1];
            pts[2 * (n - 1 - i) + 1] = t;
        }
    for (size_t i = 0; i < n; ++i) {
        const size_t j = (i + 1) % n;
        raster_add_line(edges, pts[2 * i], pts[2 * i + 1], pts[2 * j], pts[2 * j + 1]);
    }
}

// A stroke's outline: a rectangle per segment and a round join at each
// vertex between two (and all around a closed outline). Open ends are
// butt, SVG's default cap.
static void stroke_edges(RasterEdges *edges, const float *pts, size_t count, bool closed, float width) {
    const size_t n = count / 2;
    const float hw = max_f(width, 0.0f) * 0.5f;
    if (n < 2 || hw <= 0.0f) return;
    const size_t segs = closed ? n : n - 1;
    for (size_t i = 0; i < segs; ++i) {
        const size_t j = (i + 1) % n;
        const float x0 = pts[2 * i], y0 = pts[2 * i + 1], x1 = pts[2 * j], y1 = pts[2 * j + 1];
        const float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
        if (len <= 0.0f) continue;
        const float nx = -dy / len * hw, ny = dx / len * hw;
        float quad[8] = {x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny};
        add_polygon(edges, quad, 8);
    }
    // Joins only where they show: a hairline's joins are below a pixel.
    if (hw >= 0.75f) {
        const int sides = max_i(8, min_i(32, float_to_int(hw * 4.0f)));
        float *disc = xmalloc((size_t)sides * 2 * sizeof(float));
        for (size_t i = 0; i < n; ++i) {
            if (!closed && (i == 0 || i == n - 1)) continue;
            for (int k = 0; k < sides; ++k) {
                const float t = 2.0f * K_PI * (float)k / (float)sides;
                disc[2 * k] = pts[2 * i] + hw * cosf(t);
                disc[2 * k + 1] = pts[2 * i + 1] + hw * sinf(t);
            }
            add_polygon(edges, disc, (size_t)sides * 2);
        }
        free(disc);
    }
}

typedef struct IntList {
    int *items;
    size_t len, cap;
} IntList;

// UTF-8 to codepoints; a malformed byte stands for itself.
static void codepoints(StrView s, IntList *out) {
    for (size_t i = 0; i < s.len;) {
        const unsigned char c = (unsigned char)s.ptr[i];
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (i + (size_t)len > s.len) len = 1;
        int cp = len == 1 ? c : c & (0x7f >> len);
        for (int k = 1; k < len; ++k) cp = (cp << 6) | ((unsigned char)s.ptr[i + (size_t)k] & 0x3f);
        array_push(out, cp);
        i += (size_t)len;
    }
}

// One glyph of a text shape, rasterized: its coverage and where its top-left
// lands, relative to the shape's anchor point.
typedef struct PlacedGlyph {
    unsigned char *coverage;  // malloc'd by the font code
    int x, y, w, h;
} PlacedGlyph;

typedef struct PlacedGlyphs {
    PlacedGlyph *items;
    size_t len, cap;
} PlacedGlyphs;

static void glyphs_free(PlacedGlyphs *g) {
    for (size_t i = 0; i < g->len; i++) tt_free_bitmap(g->items[i].coverage);
    array_free(g);
}

// Sets `shape`'s text along its baseline (rotated by shape->rotation),
// glyph by glyph, relative to its anchor point.
static void layout_text(const TtFontInfo *font, const SvgShape *shape, PlacedGlyphs *out) {
    if (shape->font_size <= 0.0f) return;
    const float scale = shape->font_size / (float)max_i(1, font->units_per_em);
    IntList cps = {NULL, 0, 0};
    codepoints(str_view(&shape->text), &cps);
    float advance = 0.0f;
    for (size_t i = 0; i < cps.len; i++) {
        int aw = 0, lsb = 0;
        tt_get_codepoint_h_metrics(font, cps.items[i], &aw, &lsb);
        advance += (float)aw * scale;
    }
    float pen = 0.0f;
    const StrView anchor = str_view(&shape->text_anchor);
    if (sv_eq_cstr(anchor, "middle")) pen -= advance * 0.5f;
    else if (sv_eq_cstr(anchor, "end")) pen -= advance;
    const float cs = cosf(shape->rotation), sn = sinf(shape->rotation);
    for (size_t i = 0; i < cps.len; i++) {
        const int cp = cps.items[i];
        int gw = 0, gh = 0, xoff = 0, yoff = 0;
        // Font units (y up) to screen pixels (y down), turned by the rotation.
        unsigned char *bitmap = shape->rotation == 0.0f
                                    ? tt_get_codepoint_bitmap(font, scale, scale, cp, &gw, &gh, &xoff, &yoff)
                                    : tt_get_glyph_bitmap_matrix(font, scale * cs, scale * sn, scale * sn, -scale * cs,
                                                                 tt_find_glyph_index(font, cp), &gw, &gh, &xoff, &yoff, 0.0f, 0.0f);
        if (bitmap) {
            PlacedGlyph g;
            g.coverage = bitmap;
            g.x = (int)lroundf(pen * cs) + xoff;
            g.y = (int)lroundf(pen * sn) + yoff;
            g.w = gw;
            g.h = gh;
            array_push(out, g);
        }
        int aw = 0, lsb = 0;
        tt_get_codepoint_h_metrics(font, cp, &aw, &lsb);
        pen += (float)aw * scale;
    }
    array_free(&cps);
}

static void draw_text(Canvas *canvas, const TtFontInfo *font, const SvgShape *shape) {
    if (shape->points.len < 2) return;
    const int ax = (int)lroundf(shape->points.items[0]), ay = (int)lroundf(shape->points.items[1]);
    PlacedGlyphs glyphs = {NULL, 0, 0};
    layout_text(font, shape, &glyphs);
    for (size_t i = 0; i < glyphs.len; i++) {
        const PlacedGlyph *g = &glyphs.items[i];
        canvas_paint(canvas, g->coverage, ax + g->x, ay + g->y, g->w, g->h, &shape->fill);
    }
    glyphs_free(&glyphs);
}

static unsigned char clamp_px(float v) { return (unsigned char)((v < 0.0f) ? 0.0f : (255.0f < v) ? 255.0f : v); }

// The canvas's premultiplied floats as straight-alpha RGBA8.
static unsigned char *to_rgba(const Canvas *canvas) {
    const size_t n = (size_t)canvas->w * (size_t)canvas->h * 4;
    unsigned char *rgba = xcalloc(n ? n : 1, 1);
    for (size_t i = 0; i < n; i += 4) {
        const float a = canvas->px[i + 3];
        if (a <= 0.0f) continue;
        for (size_t c = 0; c < 3; ++c) rgba[i + c] = clamp_px(canvas->px[i + c] / a * 255.0f + 0.5f);
        rgba[i + 3] = clamp_px(a * 255.0f + 0.5f);
    }
    return rgba;
}

static void tt_font_defaults(TtFontInfo *font) {
    memset(font, 0, sizeof *font);
    font->units_per_em = 1000;
}

bool svg_raster_dimensions(const unsigned char *bytes, size_t len, int *width, int *height) {
    HtmlDoc doc;
    html_doc_init(&doc);
    const DomNode *svg = parse_svg(bytes, len, &doc);
    float w = 0.0f, h = 0.0f;
    bool ok = svg && svg_intrinsic_size(svg, &w, &h) && !(w < 1.0f || h < 1.0f);
    if (ok) {
        *width = (int)lroundf(w);
        *height = (int)lroundf(h);
    }
    html_doc_free(&doc);
    return ok;
}

bool svg_raster_rasterize(const unsigned char *bytes, size_t len, unsigned char **rgba, int *width, int *height, Str *error,
                          const unsigned char *font_ttf, size_t font_len, int max_side, int min_side) {
    HtmlDoc doc;
    html_doc_init(&doc);
    const DomNode *svg = parse_svg(bytes, len, &doc);
    if (!svg) {
        if (error) str_set(error, SV_LIT("not an SVG document"));
        html_doc_free(&doc);
        return false;
    }
    float w = 0.0f, h = 0.0f;
    if (!svg_intrinsic_size(svg, &w, &h)) {
        w = 300.0f;  // the replaced-element default svg_doc.h names
        h = 150.0f;
    }
    if (w < 1.0f || h < 1.0f) {
        if (error) str_set(error, SV_LIT("the SVG has no size"));
        html_doc_free(&doc);
        return false;
    }
    const float longer = max_f(w, h);
    const float fit = min_f(max_f(1.0f, (float)min_side / longer), (float)max_i(1, max_side) / longer);
    Canvas canvas;
    canvas_alloc(&canvas, max_i(1, (int)lroundf(w * fit)), max_i(1, (int)lroundf(h * fit)));

    TtFontInfo font;
    tt_font_defaults(&font);
    const bool have_font = font_ttf && font_len > 0 && tt_init_font(&font, font_ttf, (int)font_len, 0);

    SvgDisplayList list;
    svg_display_list_init(&list);
    const SvgPaint black = {true, 0, 0, 0, 255};
    svg_build_display_list(svg, (float)canvas.w, (float)canvas.h, &black, &list);
    for (size_t s = 0; s < list.shapes.len; s++) {
        const SvgShape *shape = &list.shapes.items[s];
        if (shape->kind == SVG_SHAPE_TEXT) {
            if (have_font) draw_text(&canvas, &font, shape);
            continue;
        }
        if (shape->kind == SVG_SHAPE_POLYGON && shape->fill.present) {
            // Each contour closes on itself; all of them fill together so the
            // fill rule can cut holes (a glyph's counter, a ring).
            RasterEdges edges = {NULL, 0, 0};
            const size_t total = shape->points.len / 2;
            const size_t nstarts = shape->contour_starts.len ? shape->contour_starts.len : 1;
            for (size_t k = 0; k < nstarts; ++k) {
                const size_t begin = shape->contour_starts.len ? shape->contour_starts.items[k] : 0;
                const size_t end = k + 1 < nstarts ? shape->contour_starts.items[k + 1] : total;
                const size_t n = end > begin ? end - begin : 0;
                for (size_t i = 0; i < n; ++i) {
                    const size_t a = begin + i, b = begin + (i + 1) % n;
                    raster_add_line(&edges, shape->points.items[2 * a], shape->points.items[2 * a + 1], shape->points.items[2 * b],
                                    shape->points.items[2 * b + 1]);
                }
            }
            canvas_fill(&canvas, &edges, &shape->fill, shape->even_odd ? RASTER_FILL_EVENODD : RASTER_FILL_NONZERO);
            array_free(&edges);
        }
        if (shape->stroke.present) {
            const bool closed = shape->kind == SVG_SHAPE_POLYGON || shape->closed;
            RasterEdges edges = {NULL, 0, 0};
            stroke_edges(&edges, shape->points.items, shape->points.len, closed, shape->stroke_width);
            canvas_fill(&canvas, &edges, &shape->stroke, RASTER_FILL_NONZERO);
            array_free(&edges);
        }
    }
    svg_display_list_free(&list);
    html_doc_free(&doc);

    *rgba = to_rgba(&canvas);
    *width = canvas.w;
    *height = canvas.h;
    free(canvas.px);
    return true;
}

bool svg_raster_text(const SvgShape *shape, const unsigned char *font_ttf, size_t font_len, unsigned char **rgba, int *width,
                     int *height, int *left, int *top) {
    TtFontInfo font;
    tt_font_defaults(&font);
    if (!font_ttf || font_len == 0 || !tt_init_font(&font, font_ttf, (int)font_len, 0)) return false;
    PlacedGlyphs glyphs = {NULL, 0, 0};
    layout_text(&font, shape, &glyphs);
    if (glyphs.len == 0) {
        glyphs_free(&glyphs);
        return false;
    }
    int x0 = glyphs.items[0].x, y0 = glyphs.items[0].y, x1 = x0, y1 = y0;
    for (size_t i = 0; i < glyphs.len; i++) {
        const PlacedGlyph *g = &glyphs.items[i];
        x0 = min_i(x0, g->x);
        y0 = min_i(y0, g->y);
        x1 = max_i(x1, g->x + g->w);
        y1 = max_i(y1, g->y + g->h);
    }
    Canvas canvas;
    canvas_alloc(&canvas, max_i(1, x1 - x0), max_i(1, y1 - y0));
    for (size_t i = 0; i < glyphs.len; i++) {
        const PlacedGlyph *g = &glyphs.items[i];
        canvas_paint(&canvas, g->coverage, g->x - x0, g->y - y0, g->w, g->h, &shape->fill);
    }
    glyphs_free(&glyphs);
    *rgba = to_rgba(&canvas);
    *width = canvas.w;
    *height = canvas.h;
    *left = x0;
    *top = y0;
    free(canvas.px);
    return true;
}
