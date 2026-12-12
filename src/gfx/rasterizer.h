#ifndef MEP_GFX_RASTERIZER_H
#define MEP_GFX_RASTERIZER_H

// mep's own in-house 2D scanline polygon rasterizer -- see
// PDFIUM_REMOVAL_PLAN.md Phase 6. Factored out of gfx/truetype.cpp's
// glyph-fill code (STB_TRUETYPE_REMOVAL_PLAN.md Phase 4's own writeup
// covers the algorithm choice: horizontal coverage computed exactly from
// real edge x-intersections, vertical antialiasing via a fixed
// supersample per pixel row -- see kSupersample in the .cpp for how many
// and why) so PDF content-stream path filling (Phase 7
// onward) can reuse the exact same tested rasterizer instead of a second
// implementation. truetype.cpp itself is unchanged in behavior -- this
// is a pure extraction, verified by exact-output comparison before any
// new caller (or new capability below) is added.
//
// Two additions on top of what glyph fill alone needed: an even-odd
// winding rule (PDF's `f*`/`W*` path-painting operators, vs. `f`/`W`'s
// nonzero rule -- TrueType glyph outlines are always nonzero-wound, so
// truetype.cpp itself never needed this), and cubic Bezier flattening
// (PDF's `c`/`v`/`y` path-construction operators, and CFF/Type2
// charstrings' own curve type -- TrueType only needed quadratic).

#include <stdbool.h>
#include <stddef.h>

#include "base/defaults.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum RasterFillRule { RASTER_FILL_NONZERO, RASTER_FILL_EVENODD } RasterFillRule;

// One polygon edge, already in the rasterizer's own pixel/raster space
// (y increasing downward, matching how GetCodepointBitmap and PDF page
// rendering both orient their output buffers). `winding` is +1 if the
// original segment's y increased (went downward), -1 if it decreased --
// used by the nonzero fill rule; ignored (every crossing just toggles
// in/out) under the even-odd rule.
typedef struct RasterEdge {
    float x_at_ymin MEP_DEFAULT(0), dxdy MEP_DEFAULT(0);
    float ymin MEP_DEFAULT(0), ymax MEP_DEFAULT(0);
    int winding MEP_DEFAULT(0);
} RasterEdge;

typedef struct RasterEdges {
    RasterEdge *items;
    size_t len, cap;
} RasterEdges;

// Appends one line segment as an edge, in raster space. A no-op for a
// horizontal segment (y0 == y1), which never crosses a scanline.
void raster_add_line(RasterEdges *edges, float x0, float y0, float x1, float y1);
// Flattens one quadratic Bezier (p0 on-curve, c control, p1 on-curve --
// TrueType's own curve type) into line-segment edges via recursive
// subdivision, stopping once the control point's deviation from the
// p0-p1 chord is below a fixed ~0.3px tolerance (or a depth guard is
// hit). All points already in raster space.
void raster_flatten_quadratic(RasterEdges *edges, float x0, float y0, float cx, float cy, float x1, float y1);
// Flattens one cubic Bezier (p0 on-curve, c1/c2 control, p1 on-curve --
// PDF's `c`/`v`/`y` operators and CFF/Type2 charstrings' curve type)
// into line-segment edges via De Casteljau subdivision, same tolerance/
// depth-guard bar as raster_flatten_quadratic (deviation measured from both
// control points to the p0-p1 chord, not just one, since a cubic has
// two). All points already in raster space.
void raster_flatten_cubic(RasterEdges *edges, float x0, float y0, float c1x, float c1y, float c2x, float c2y, float x1,
                          float y1);
// Rasterizes `edges` (already in raster space) into a `width`x`height`
// single-channel (0-255) antialiased coverage buffer, using `rule` to
// decide which spans between edge crossings count as "inside". Returns
// an all-zero buffer (not a null/empty vector) for an empty edge list or
// a non-positive width/height, so callers can always index it safely.
// The buffer is malloc'd (free it), width * height bytes (NULL for an empty
// size); `edges` is sorted in place.
unsigned char *raster_fill(RasterEdge *edges, size_t nedges, int width, int height, RasterFillRule rule);
// Same, but for just the `width`x`height` window of raster space whose
// top-left is (x0, y0): the returned buffer's (0, 0) is raster (x0, y0).
// Cost scales with that window and the edges' own y extent, not with
// the whole target -- a PDF path touching a few pixels of a page
// rasterizes just those. Reorders `edges` (sorted by ymin).
unsigned char *raster_fill_region(RasterEdge *edges, size_t nedges, int x0, int y0, int width, int height,
                                  RasterFillRule rule);

// A cubic-Bezier outline contour in font units (y-up): the shared output
// shape of the CFF/Type 2 (gfx/cff.cpp) and Type 1 (gfx/type1.cpp)
// charstring interpreters, so both feed the one RasterizeOutline below
// instead of each carrying its own bounding-box/edge-list/malloc
// boilerplate.
typedef struct RasterSegment {
    bool is_curve MEP_DEFAULT(false);
    float x MEP_DEFAULT(0), y MEP_DEFAULT(0);                                        // end point
    float c1x MEP_DEFAULT(0), c1y MEP_DEFAULT(0), c2x MEP_DEFAULT(0), c2y MEP_DEFAULT(0);  // cubic control points (is_curve only)
} RasterSegment;

typedef struct RasterContour {
    float start_x, start_y;
    const RasterSegment *segments;  // implicitly closed back to (start_x, start_y)
    size_t nsegments;
} RasterContour;

// Rasterizes `contours` through the 2x2 matrix [a b; c d] (font units ->
// device pixels, PDF's own row-vector convention: rx = a*x + c*y,
// ry = b*x + d*y). A y-down device space is expressed by the caller
// through the matrix itself (a plain "scale by sx/sy" is {sx, 0, 0,
// -sy}), which is what lets one function serve upright, rotated and
// skewed text alike. Returns a malloc'd width*height coverage bitmap
// (caller std::free()s it), or nullptr for an empty/degenerate outline;
// *xoff/*yoff are the bitmap's top-left offset from the glyph origin in
// device pixels (the same contract as gfx::tt::GetGlyphBitmap).
unsigned char *raster_outline(const RasterContour *contours, size_t ncontours, float a, float b, float c, float d, int *width,
                              int *height, int *xoff, int *yoff, float dx, float dy);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstdlib>
#include <vector>

namespace gfx {
namespace raster {

enum class FillRule { kNonZero, kEvenOdd };
using Edge = RasterEdge;
using OutlineSegment = RasterSegment;

struct OutlineContour {
    float start_x = 0, start_y = 0;
    std::vector<OutlineSegment> segments;  // implicitly closed back to (start_x, start_y)
};

namespace shim_detail {
inline void Take(RasterEdges &e, std::vector<Edge> &edges) {
    edges.insert(edges.end(), e.items, e.items + e.len);
    std::free(e.items);
}
inline std::vector<unsigned char> Buffer(unsigned char *px, int width, int height) {
    std::vector<unsigned char> out;
    const size_t n = static_cast<size_t>(width > 0 ? width : 0) * static_cast<size_t>(height > 0 ? height : 0);
    if (px) out.assign(px, px + n);
    else out.assign(n, 0);
    std::free(px);
    return out;
}
inline RasterFillRule C(FillRule rule) { return rule == FillRule::kNonZero ? RASTER_FILL_NONZERO : RASTER_FILL_EVENODD; }
}  // namespace shim_detail

inline void AddLine(std::vector<Edge> &edges, float x0, float y0, float x1, float y1) {
    RasterEdges e = {nullptr, 0, 0};
    raster_add_line(&e, x0, y0, x1, y1);
    shim_detail::Take(e, edges);
}
inline void FlattenQuadratic(std::vector<Edge> &edges, float x0, float y0, float cx, float cy, float x1, float y1) {
    RasterEdges e = {nullptr, 0, 0};
    raster_flatten_quadratic(&e, x0, y0, cx, cy, x1, y1);
    shim_detail::Take(e, edges);
}
inline void FlattenCubic(std::vector<Edge> &edges, float x0, float y0, float c1x, float c1y, float c2x, float c2y, float x1,
                         float y1) {
    RasterEdges e = {nullptr, 0, 0};
    raster_flatten_cubic(&e, x0, y0, c1x, c1y, c2x, c2y, x1, y1);
    shim_detail::Take(e, edges);
}
inline std::vector<unsigned char> Rasterize(std::vector<Edge> &edges, int width, int height,
                                            FillRule rule = FillRule::kNonZero) {
    return shim_detail::Buffer(raster_fill(edges.data(), edges.size(), width, height, shim_detail::C(rule)), width, height);
}
inline std::vector<unsigned char> RasterizeRegion(std::vector<Edge> &edges, int x0, int y0, int width, int height,
                                                  FillRule rule = FillRule::kNonZero) {
    return shim_detail::Buffer(raster_fill_region(edges.data(), edges.size(), x0, y0, width, height, shim_detail::C(rule)),
                               width, height);
}
inline unsigned char *RasterizeOutline(const std::vector<OutlineContour> &contours, float a, float b, float c, float d,
                                       int *width, int *height, int *xoff, int *yoff, float dx = 0.0f, float dy = 0.0f) {
    std::vector<RasterContour> cs;
    cs.reserve(contours.size());
    for (const OutlineContour &ct : contours) cs.push_back(RasterContour{ct.start_x, ct.start_y, ct.segments.data(), ct.segments.size()});
    return raster_outline(cs.data(), cs.size(), a, b, c, d, width, height, xoff, yoff, dx, dy);
}

}  // namespace raster
}  // namespace gfx
#endif

#endif  // MEP_GFX_RASTERIZER_H
