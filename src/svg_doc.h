#ifndef MEP_SVG_DOC_H
#define MEP_SVG_DOC_H

#include <stdbool.h>
#include <stddef.h>

#include "base/defaults.h"
#include "base/str.h"
#include "html_doc.h"

// Renderer-independent SVG geometry. svg_build_display_list walks an inline
// <svg> DOM subtree (parsed by html_parse, so element/attribute names are the
// usual lowercase strings) and flattens every shape into already-transformed
// polylines, triangulated fills, and positioned text runs in the target
// viewport's own pixel space. main.cpp then replays the list with raylib
// primitives, exactly the way it replays a <canvas> element's command list --
// keeping the SVG grammar (path data, transforms, viewBox, inheritance)
// entirely out of the draw pass so it can be unit tested without a window.
//
// Deliberately not covered yet (WEBKIT_PARITY_PLAN.md Part VII, SVG):
// - holes in the triangulated fill (`triangles`): each subpath is
//   triangulated on its own, so a consumer drawing triangles fills a ring
//   solid. svg_raster honors `fill-rule` (nonzero/evenodd) through
//   `contour_starts` and cuts holes correctly;
// - real gradients/patterns -- a `url(#id)` paint resolves to the average of
//   the referenced gradient's stops, a flat approximation;
// - clip paths, masks, markers, filters, and <style>-sheet selectors that
//   target SVG elements (presentation attributes and style="" are honored).
//
// One struct for both languages (C_MIGRATION_PLAN.md), as html_doc.h's
// DOM: C++ callers read a display list field by field and build shapes of
// their own (svg_raster_test), so SvgShape/SvgDisplayList/SvgSubpath are
// the C structs, seen by C++ through base/cxx_fields.h wrappers
// (MEP_HTML_FIELD) with C++ special members calling the C init/copy/free.

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SvgPaint {
    bool present MEP_DEFAULT(false);  // false = "none" / not painted
    unsigned char r MEP_DEFAULT(0), g MEP_DEFAULT(0), b MEP_DEFAULT(0), a MEP_DEFAULT(255);
} SvgPaint;

typedef enum SvgShapeKind { SVG_SHAPE_POLYLINE, SVG_SHAPE_POLYGON, SVG_SHAPE_TEXT } SvgShapeKind;

typedef struct SvgShape {
#ifdef __cplusplus
    enum class Kind : int { Polyline, Polygon, Text };
    SvgShape();
    SvgShape(const SvgShape &o);
    SvgShape &operator=(const SvgShape &o);
    ~SvgShape();
#endif
    MEP_HTML_FIELD(Kind, SvgShapeKind) kind;
    // Flattened outline as x,y pairs in target space. A Polygon's outline is
    // implicitly closed; a Polyline is open unless `closed` is set (a closed
    // path that only strokes still records its geometry as a Polyline).
    MEP_HTML_FIELD(mep_cxx::ListField<float>, HtmlFloatList) points;
    bool closed;
    // Polygon fills, as index triples into `points`. Every triangle is
    // wound counter-clockwise on screen (negative cross product in y-down
    // coordinates), which is the order raylib's DrawTriangle requires.
    MEP_HTML_FIELD(mep_cxx::ListField<unsigned>, HtmlUintList) triangles;
    // A filled <path> with several subpaths is one Polygon whose `points`
    // hold every subpath back to back; contour_starts[k] is the index (in
    // x,y pairs) where subpath k begins. They fill together under the fill
    // rule, so an inner subpath can cut a hole (a glyph's counter, a ring).
    // Empty for a single outline. Such a shape never carries a stroke; its
    // subpaths are stroked as separate Polyline shapes.
    MEP_HTML_FIELD(mep_cxx::ListField<unsigned>, HtmlUintList) contour_starts;
    bool even_odd;  // fill-rule="evenodd" (else nonzero)
    SvgPaint fill, stroke;
    float stroke_width;  // already scaled into target space
    // Text: `points` holds the single anchor position (x, y = baseline).
    MEP_HTML_FIELD(mep_cxx::StrField, Str) text;
    float font_size;
    MEP_HTML_FIELD(mep_cxx::StrField, Str) text_anchor;  // start | middle | end
    // The baseline's angle in radians, clockwise on screen (a y-axis label's
    // `transform="rotate(-90 ...)"` is -pi/2); 0 for upright text.
    float rotation;
} SvgShape;

typedef struct SvgShapeList {
    SvgShape *items;
    size_t len, cap;
} SvgShapeList;

typedef struct SvgDisplayList {
#ifdef __cplusplus
    SvgDisplayList();
    SvgDisplayList(const SvgDisplayList &o);
    SvgDisplayList(SvgDisplayList &&o) noexcept;
    SvgDisplayList &operator=(const SvgDisplayList &o);
    SvgDisplayList &operator=(SvgDisplayList &&o) noexcept;
    ~SvgDisplayList();
#endif
    float width, height;  // the target viewport it was built for
    MEP_HTML_FIELD(mep_cxx::ListField<SvgShape>, SvgShapeList) shapes;
} SvgDisplayList;

/** @brief An empty Polyline: no paint, stroke width 1, font size 16, anchor "start". */
void svg_shape_init(SvgShape *s);
void svg_shape_free(SvgShape *s);
/** @brief Deep copy of `src` into `dst` (initialised). */
void svg_shape_assign(SvgShape *dst, const SvgShape *src);
void svg_display_list_init(SvgDisplayList *l);
void svg_display_list_free(SvgDisplayList *l);
void svg_display_list_assign(SvgDisplayList *dst, const SvgDisplayList *src);

// Intrinsic size from `width`/`height` attributes, falling back to the
// viewBox's own dimensions. Returns false when neither is usable, in which
// case callers apply the HTML replaced-element default (300x150).
bool svg_intrinsic_size(const DomNode *svg, float *width, float *height);

// Flattens `svg` (an <svg> element) into a display list sized to
// `target_width` x `target_height` CSS pixels, replacing what `out`
// (initialised) held. `current_color` is used for `fill="currentColor"`
// (a real UA's initial value is opaque black).
void svg_build_display_list(const DomNode *svg, float target_width, float target_height, const SvgPaint *current_color,
                            SvgDisplayList *out);

// Spec-accurate CSS color parsing (#rgb[a], #rrggbb[aa], rgb()/rgba(),
// named colors, "transparent"); shared with the <canvas> binding. Unlike
// html_css.c's parse_color, named colors are the real sRGB values rather
// than the softened reading-mode palette used for page text.
bool svg_parse_css_color(StrView text, unsigned char *r, unsigned char *g, unsigned char *b, unsigned char *a);

// Exposed for tests: an SVG path data string parsed into flattened
// subpaths (each a list of x,y pairs; `closed` marks a trailing Z).
typedef struct SvgSubpath {
#ifdef __cplusplus
    SvgSubpath();
    SvgSubpath(const SvgSubpath &o);
    SvgSubpath &operator=(const SvgSubpath &o);
    ~SvgSubpath();
#endif
    MEP_HTML_FIELD(mep_cxx::ListField<float>, HtmlFloatList) points;
    bool closed;
} SvgSubpath;

typedef struct SvgSubpathList {
    SvgSubpath *items;
    size_t len, cap;
} SvgSubpathList;

/** @brief Appends the subpaths of `data` to `out`. */
void svg_parse_path_data(StrView data, SvgSubpathList *out);
void svg_subpath_list_free(SvgSubpathList *list);

// Exposed for tests: triangulates a simple polygon (`len` floats, x,y
// pairs) by ear clipping into `out` (its old contents replaced). Falls
// back to a fan for degenerate/self-intersecting input so something is
// still drawn. Output winding follows SvgShape::triangles.
void svg_triangulate_polygon(const float *points, size_t len, HtmlUintList *out);

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#ifdef __cplusplus
#include <cstring>
#include <string>
#include <vector>

static_assert(sizeof(SvgShape::Kind) == sizeof(SvgShapeKind) && static_cast<int>(SvgShape::Kind::Text) == SVG_SHAPE_TEXT,
              "SvgShape::Kind must match SvgShapeKind");
static_assert(sizeof(mep_cxx::ListField<SvgShape>) == sizeof(SvgShapeList), "ListField must match SvgShapeList");

inline SvgShape::SvgShape() { svg_shape_init(this); }
inline SvgShape::SvgShape(const SvgShape &o) {
    svg_shape_init(this);
    svg_shape_assign(this, &o);
}
inline SvgShape &SvgShape::operator=(const SvgShape &o) {
    svg_shape_assign(this, &o);
    return *this;
}
inline SvgShape::~SvgShape() { svg_shape_free(this); }

inline SvgDisplayList::SvgDisplayList() { svg_display_list_init(this); }
inline SvgDisplayList::SvgDisplayList(const SvgDisplayList &o) {
    svg_display_list_init(this);
    svg_display_list_assign(this, &o);
}
inline SvgDisplayList::SvgDisplayList(SvgDisplayList &&o) noexcept {
    std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(SvgDisplayList));
    svg_display_list_init(&o);
}
inline SvgDisplayList &SvgDisplayList::operator=(const SvgDisplayList &o) {
    svg_display_list_assign(this, &o);
    return *this;
}
inline SvgDisplayList &SvgDisplayList::operator=(SvgDisplayList &&o) noexcept {
    if (this != &o) {
        svg_display_list_free(this);
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(SvgDisplayList));
        svg_display_list_init(&o);
    }
    return *this;
}
inline SvgDisplayList::~SvgDisplayList() { svg_display_list_free(this); }

inline SvgSubpath::SvgSubpath() {
    std::memset(static_cast<void *>(this), 0, sizeof(SvgSubpath));
}
inline SvgSubpath::SvgSubpath(const SvgSubpath &o) {
    std::memset(static_cast<void *>(this), 0, sizeof(SvgSubpath));
    *this = o;
}
inline SvgSubpath &SvgSubpath::operator=(const SvgSubpath &o) {
    points = o.points;
    closed = o.closed;
    return *this;
}
inline SvgSubpath::~SvgSubpath() { std::free(points.items); }

inline bool SvgIntrinsicSize(const DomNode &svg, float &width, float &height) { return svg_intrinsic_size(&svg, &width, &height); }
inline SvgDisplayList BuildSvgDisplayList(const DomNode &svg, float target_width, float target_height,
                                          SvgPaint current_color = SvgPaint{true, 0, 0, 0, 255}) {
    SvgDisplayList out;
    svg_build_display_list(&svg, target_width, target_height, &current_color, &out);
    return out;
}
inline bool ParseCssColor(const std::string &text, unsigned char &r, unsigned char &g, unsigned char &b, unsigned char &a) {
    return svg_parse_css_color(sv_make(text.data(), text.size()), &r, &g, &b, &a);
}
inline std::vector<SvgSubpath> ParseSvgPathData(const std::string &data) {
    SvgSubpathList l = {nullptr, 0, 0};
    svg_parse_path_data(sv_make(data.data(), data.size()), &l);
    std::vector<SvgSubpath> out(l.items, l.items + l.len);
    svg_subpath_list_free(&l);
    return out;
}
inline std::vector<unsigned> TriangulateSvgPolygon(const std::vector<float> &points) {
    HtmlUintList t = {nullptr, 0, 0};
    svg_triangulate_polygon(points.data(), points.size(), &t);
    std::vector<unsigned> out(t.items, t.items + t.len);
    std::free(t.items);
    return out;
}
#endif

#endif
