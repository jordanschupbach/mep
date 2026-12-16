#ifndef MEP_SVG_DOC_H
#define MEP_SVG_DOC_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "html_doc.h"

// Renderer-independent SVG geometry. svg_build_display_list walks an inline
// <svg> DOM subtree (parsed by html_parse, so element/attribute names are the
// usual lowercase strings) and flattens every shape into already-transformed
// polylines, triangulated fills, and positioned text runs in the target
// viewport's own pixel space. The UI then replays the list with raylib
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
// Callers read a display list field by field and build shapes of their
// own (svg_raster_test), so SvgShape/SvgDisplayList/SvgSubpath are plain C
// structs.

typedef struct SvgPaint {
    bool present /* default: false */;  // false = "none" / not painted
    unsigned char r /* default: 0 */, g /* default: 0 */, b /* default: 0 */, a /* default: 255 */;
} SvgPaint;

typedef enum SvgShapeKind { SVG_SHAPE_POLYLINE, SVG_SHAPE_POLYGON, SVG_SHAPE_TEXT } SvgShapeKind;

typedef struct SvgShape {
    SvgShapeKind kind;
    // Flattened outline as x,y pairs in target space. A Polygon's outline is
    // implicitly closed; a Polyline is open unless `closed` is set (a closed
    // path that only strokes still records its geometry as a Polyline).
    HtmlFloatList points;
    bool closed;
    // Polygon fills, as index triples into `points`. Every triangle is
    // wound counter-clockwise on screen (negative cross product in y-down
    // coordinates), which is the order raylib's DrawTriangle requires.
    HtmlUintList triangles;
    // A filled <path> with several subpaths is one Polygon whose `points`
    // hold every subpath back to back; contour_starts[k] is the index (in
    // x,y pairs) where subpath k begins. They fill together under the fill
    // rule, so an inner subpath can cut a hole (a glyph's counter, a ring).
    // Empty for a single outline. Such a shape never carries a stroke; its
    // subpaths are stroked as separate Polyline shapes.
    HtmlUintList contour_starts;
    bool even_odd;  // fill-rule="evenodd" (else nonzero)
    SvgPaint fill, stroke;
    float stroke_width;  // already scaled into target space
    // Text: `points` holds the single anchor position (x, y = baseline).
    Str text;
    float font_size;
    Str text_anchor;  // start | middle | end
    // The baseline's angle in radians, clockwise on screen (a y-axis label's
    // `transform="rotate(-90 ...)"` is -pi/2); 0 for upright text.
    float rotation;
} SvgShape;

typedef struct SvgShapeList {
    SvgShape *items;
    size_t len, cap;
} SvgShapeList;

typedef struct SvgDisplayList {
    float width, height;  // the target viewport it was built for
    SvgShapeList shapes;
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
    HtmlFloatList points;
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

#endif
