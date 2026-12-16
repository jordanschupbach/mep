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


typedef enum RasterFillRule { RASTER_FILL_NONZERO, RASTER_FILL_EVENODD } RasterFillRule;

// One polygon edge, already in the rasterizer's own pixel/raster space
// (y increasing downward, matching how GetCodepointBitmap and PDF page
// rendering both orient their output buffers). `winding` is +1 if the
// original segment's y increased (went downward), -1 if it decreased --
// used by the nonzero fill rule; ignored (every crossing just toggles
// in/out) under the even-odd rule.
typedef struct RasterEdge {
    float x_at_ymin /* default: 0 */, dxdy /* default: 0 */;
    float ymin /* default: 0 */, ymax /* default: 0 */;
    int winding /* default: 0 */;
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
    bool is_curve /* default: false */;
    float x /* default: 0 */, y /* default: 0 */;                                        // end point
    float c1x /* default: 0 */, c1y /* default: 0 */, c2x /* default: 0 */, c2y /* default: 0 */;  // cubic control points (is_curve only)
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

#endif  // MEP_GFX_RASTERIZER_H
