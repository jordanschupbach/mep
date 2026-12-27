#include "gfx/rasterizer.h"

#include <limits.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort_typed.h"

void raster_add_line(RasterEdges *edges, float x0, float y0, float x1, float y1) {
    if (y0 == y1) return;  // horizontal edges never cross a scanline
    RasterEdge e;
    e.winding = y1 > y0 ? 1 : -1;
    if (y0 < y1) {
        e.ymin = y0;
        e.ymax = y1;
        e.x_at_ymin = x0;
        e.dxdy = (x1 - x0) / (y1 - y0);
    } else {
        e.ymin = y1;
        e.ymax = y0;
        e.x_at_ymin = x1;
        e.dxdy = (x0 - x1) / (y0 - y1);
    }
    array_push(edges, e);
}

#define TOLERANCE_SQ 0.09f  // ~0.3px chord deviation, same bar as this module's own doc comment
#define MAX_DEPTH 10

static void flatten_quadratic_rec(RasterEdges *edges, float x0, float y0, float cx, float cy, float x1, float y1, int depth) {
    const float dx = x1 - x0, dy = y1 - y0;
    const float d = (cx - x1) * dy - (cy - y1) * dx;
    if (depth >= MAX_DEPTH || d * d < TOLERANCE_SQ * (dx * dx + dy * dy)) {
        raster_add_line(edges, x0, y0, x1, y1);
        return;
    }
    const float x01 = (x0 + cx) * 0.5f, y01 = (y0 + cy) * 0.5f;
    const float x12 = (cx + x1) * 0.5f, y12 = (cy + y1) * 0.5f;
    const float x012 = (x01 + x12) * 0.5f, y012 = (y01 + y12) * 0.5f;
    flatten_quadratic_rec(edges, x0, y0, x01, y01, x012, y012, depth + 1);
    flatten_quadratic_rec(edges, x012, y012, x12, y12, x1, y1, depth + 1);
}

static void flatten_cubic_rec(RasterEdges *edges, float x0, float y0, float c1x, float c1y, float c2x, float c2y, float x1,
                              float y1, int depth) {
    const float dx = x1 - x0, dy = y1 - y0;
    const float d1 = (c1x - x1) * dy - (c1y - y1) * dx;
    const float d2 = (c2x - x1) * dy - (c2y - y1) * dx;
    const float d = d1 * d1 < d2 * d2 ? d2 * d2 : d1 * d1;  // std::max(a, b): b only when a < b
    if (depth >= MAX_DEPTH || d < TOLERANCE_SQ * (dx * dx + dy * dy)) {
        raster_add_line(edges, x0, y0, x1, y1);
        return;
    }
    const float x01 = (x0 + c1x) * 0.5f, y01 = (y0 + c1y) * 0.5f;
    const float x12 = (c1x + c2x) * 0.5f, y12 = (c1y + c2y) * 0.5f;
    const float x23 = (c2x + x1) * 0.5f, y23 = (c2y + y1) * 0.5f;
    const float x012 = (x01 + x12) * 0.5f, y012 = (y01 + y12) * 0.5f;
    const float x123 = (x12 + x23) * 0.5f, y123 = (y12 + y23) * 0.5f;
    const float x0123 = (x012 + x123) * 0.5f, y0123 = (y012 + y123) * 0.5f;
    flatten_cubic_rec(edges, x0, y0, x01, y01, x012, y012, x0123, y0123, depth + 1);
    flatten_cubic_rec(edges, x0123, y0123, x123, y123, x23, y23, x1, y1, depth + 1);
}

void raster_flatten_quadratic(RasterEdges *edges, float x0, float y0, float cx, float cy, float x1, float y1) {
    flatten_quadratic_rec(edges, x0, y0, cx, cy, x1, y1, 0);
}

void raster_flatten_cubic(RasterEdges *edges, float x0, float y0, float c1x, float c1y, float c2x, float c2y, float x1,
                          float y1) {
    flatten_cubic_rec(edges, x0, y0, c1x, c1y, c2x, c2y, x1, y1, 0);
}

// Vertical sub-scanlines per pixel row. Horizontal coverage is computed
// exactly from the edges' own x-intersections, so this is the only
// quantized axis -- which makes a *near-horizontal* edge the worst case,
// and near-horizontal thin features are what mathematics is full of:
// fraction bars, radical overbars, \overline, matrix and table rules.
//
// Measured on a page of 80 thin rules swept across eight sub-pixel
// phases, against the same rasterizer's own 8x render box-downsampled
// (so the comparison isolates this quantization rather than differences
// with another implementation): RMSE against that analytic coverage was
// 0.0096 at 4 sub-scanlines, 0.0064 at 8 and 0.0026 at 16 -- a 73%
// reduction -- and 32 gained nothing further. Cost is linear in this
// number: about +55% rasterization time at 16 over 4, which a render
// worker absorbs and which the shared glyph cache amortizes, since a
// given glyph at a given size is rasterized once per document.
#define SUPERSAMPLE 16

unsigned char *raster_fill(RasterEdge *edges, size_t nedges, int width, int height, RasterFillRule rule) {
    return raster_fill_region(edges, nedges, 0, 0, width, height, rule);
}

// std::sort with the comparison inlined (base/sort_typed.h): the crossing
// sort runs once per sub-scanline, and through sort_like_std's indirect
// comparator it was most of a glyph's rasterization time.
#define EDGE_LESS(a, b) ((a)->ymin < (b)->ymin)
SORT_LIKE_STD_DEFINE(sort_edges, RasterEdge, EDGE_LESS)

typedef struct Crossing {
    float x;
    int winding;
} Crossing;

#define CROSSING_LESS(a, b) ((a)->x < (b)->x)
SORT_LIKE_STD_DEFINE(sort_crossings, Crossing, CROSSING_LESS)

// Nearly every scanline has a handful of crossings, mostly in order already
// (`active` keeps the order the edges came in). Up to 16 elements std::sort is
// a stable insertion sort, so this gives the very same order.
static void order_crossings(Crossing *c, size_t n) {
    if (n > 16) {
        sort_crossings(c, n);
        return;
    }
    for (size_t i = 1; i < n; i++) {
        const Crossing v = c[i];
        size_t k = i;
        for (; k > 0 && v.x < c[k - 1].x; k--) c[k] = c[k - 1];
        c[k] = v;
    }
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : hi < v ? hi : v; }

// Scanline fill with an active-edge list: edges sorted by ymin enter the
// list as the sub-scanline reaches them and leave once it passes their
// ymax, so each sub-scanline only tests the edges that actually span it
// -- and only rows between the edges' own y extent are visited at all.
// (Testing every edge on every sub-scanline of the whole output made a
// PDF figure with thousands of path segments take minutes to render.)
// `v` as an int row index, NaN as INT_MIN and out of range saturated.
static int clamp_row(double v) {
    if (!(v >= (double)INT_MIN)) return INT_MIN;
    if (v > (double)INT_MAX) return INT_MAX;
    return (int)v;
}

// One stretch of a sub-scanline inside the shape, clipped to the output; `lo`
// to `hi` are the pixels it covers completely.
typedef struct Span {
    float x0, x1;
    int lo, hi;
} Span;

typedef struct SpanList {
    Span *items;
    size_t len, cap;
} SpanList;

// Writes one pixel row from its sub-scanlines' spans (`count[s]` of them for
// sub-scanline s, in order). `sums` is zeroed scratch, `width` long, and is
// left zeroed.
static void write_row(unsigned char *out, float *sums, int width, SpanList *spans, const size_t count[SUPERSAMPLE]) {
    if (spans->len == 0) return;
    // Where every sub-scanline has the same number of spans, the pixels the
    // i-th ones all cover are solid: no need to add them up 16 times. What is
    // left of a wide shape is then little more than its outline.
    size_t per_line = count[0];
    for (int s = 1; s < SUPERSAMPLE; s++)
        if (count[s] != per_line) per_line = 0;
    // (With per_line 0 there is one empty solid range, which every span uses.)
    enum { MAX_SOLID = 32 };
    int solid_lo[MAX_SOLID] = {0}, solid_hi[MAX_SOLID] = {0};
    if (per_line > MAX_SOLID) per_line = 0;
    for (size_t i = 0; i < per_line; i++) {
        int lo = 0, hi = width;
        for (size_t k = i; k < spans->len; k += per_line) {
            if (spans->items[k].lo > lo) lo = spans->items[k].lo;
            if (spans->items[k].hi < hi) hi = spans->items[k].hi;
        }
        if (hi - lo < 8) lo = hi = 0;  // not worth splitting around
        solid_lo[i] = lo;
        solid_hi[i] = hi;
    }
    int touched_lo = width, touched_hi = 0;
    for (size_t k = 0; k < spans->len; k++) {
        const Span *sp = &spans->items[k];
        const int ix0 = sp->lo - 1, ix1 = sp->hi;
        if (ix0 < touched_lo) touched_lo = ix0;
        const int end = ix1 + 1 < width ? ix1 + 1 : width;
        if (end > touched_hi) touched_hi = end;
        if (ix0 == ix1) {
            sums[ix0] += (sp->x1 - sp->x0);
            continue;
        }
        sums[ix0] += ((float)(ix0 + 1) - sp->x0);
        const size_t i = per_line ? k % per_line : 0;
        if (solid_hi[i] > solid_lo[i]) {
            for (int px = ix0 + 1; px < solid_lo[i]; px++) sums[px] += 1.0f;
            for (int px = solid_hi[i]; px < ix1; px++) sums[px] += 1.0f;
        } else {
            for (int px = ix0 + 1; px < ix1; px++) sums[px] += 1.0f;
        }
        if (ix1 < width) sums[ix1] += (sp->x1 - (float)ix1);
    }
    int x = touched_lo;
    for (size_t i = 0; i <= per_line; i++) {
        const bool solid = i < per_line;
        if (solid && solid_hi[i] <= solid_lo[i]) continue;
        const int stop = solid ? solid_lo[i] : touched_hi;
        for (; x < stop; x++) {
            const float coverage = clampf(sums[x] / (float)SUPERSAMPLE, 0.0f, 1.0f);
            out[x] = (unsigned char)(coverage * 255.0f + 0.5f);
            sums[x] = 0.0f;
        }
        if (solid) {
            memset(out + solid_lo[i], 255, (size_t)(solid_hi[i] - solid_lo[i]));
            x = solid_hi[i];
        }
    }
}

unsigned char *raster_fill_region(RasterEdge *edges, size_t nedges, int x0, int y0, int width, int height,
                                  RasterFillRule rule) {
    const size_t total = (size_t)(width > 0 ? width : 0) * (size_t)(height > 0 ? height : 0);
    unsigned char *out = (unsigned char *)xcalloc(total ? total : 1, 1);
    if (nedges == 0 || width <= 0 || height <= 0) return out;
    // (std::sort's own algorithm: equal ymins keep the order it gave them.)
    sort_edges(edges, nedges);
    float edge_ymax = edges[0].ymax;
    for (size_t i = 0; i < nedges; i++) edge_ymax = edge_ymax < edges[i].ymax ? edges[i].ymax : edge_ymax;
    // (Clamped: a non-finite or huge coordinate converted straight to int
    // was undefined.)
    const int lo = clamp_row((double)floorf(edges[0].ymin) - y0);
    const int hi = clamp_row((double)ceilf(edge_ymax) - y0 + 1);
    const int row_lo = lo > 0 ? lo : 0;
    const int row_hi = hi < height ? hi : height;
    const float fx0 = (float)x0;
    float *row_coverage = (float *)xcalloc((size_t)width, sizeof(float));
    struct {
        Crossing *items;
        size_t len, cap;
    } crossings = {NULL, 0, 0};
    struct {
        const RasterEdge **items;
        size_t len, cap;
    } active = {NULL, 0, 0};
    SpanList spans = {NULL, 0, 0};
    size_t next_edge = 0;
    for (int y = row_lo; y < row_hi; y++) {
        size_t span_count[SUPERSAMPLE] = {0};
        spans.len = 0;
        for (int s = 0; s < SUPERSAMPLE; s++) {
            const float sy = (float)(y + y0) + ((float)s + 0.5f) / (float)SUPERSAMPLE;
            while (next_edge < nedges && edges[next_edge].ymin <= sy) array_push(&active, &edges[next_edge++]);
            size_t keep = 0;
            for (size_t i = 0; i < active.len; i++)
                if (!(active.items[i]->ymax <= sy)) active.items[keep++] = active.items[i];
            active.len = keep;
            crossings.len = 0;
            for (size_t i = 0; i < active.len; i++) {
                const RasterEdge *e = active.items[i];
                if (sy < e->ymin) continue;
                const Crossing c = {e->x_at_ymin + (sy - e->ymin) * e->dxdy - fx0, e->winding};
                array_push(&crossings, c);
            }
            if (crossings.len == 0) continue;
            order_crossings(crossings.items, crossings.len);
            // Walk spans between consecutive crossings where the
            // "inside" test (nonzero accumulated winding, or even-odd
            // crossing parity) holds, adding exact fractional horizontal
            // coverage (clipped to [0, width)) for this sub-scanline.
            int winding = 0;
            bool inside_evenodd = false;
            float span_start = 0.0f;
            bool in_span = false;
            for (size_t i = 0; i < crossings.len; i++) {
                const Crossing *cr = &crossings.items[i];
                bool inside_before, inside_after;
                if (rule == RASTER_FILL_NONZERO) {
                    const int before = winding;
                    winding += cr->winding;
                    inside_before = before != 0;
                    inside_after = winding != 0;
                } else {
                    inside_before = inside_evenodd;
                    inside_evenodd = !inside_evenodd;
                    inside_after = inside_evenodd;
                }
                if (!inside_before && inside_after) {
                    span_start = cr->x;
                    in_span = true;
                } else if (inside_before && !inside_after && in_span) {
                    const float sx0 = clampf(span_start, 0.0f, (float)width);
                    const float sx1 = clampf(cr->x, 0.0f, (float)width);
                    if (sx1 > sx0) {
                        // (Neither is negative, so converting rounds down.)
                        const Span sp = {sx0, sx1, (int)sx0 + 1, (int)sx1};
                        array_push(&spans, sp);
                        span_count[s]++;
                    }
                    in_span = false;
                }
            }
        }
        write_row(out + (size_t)y * (size_t)width, row_coverage, width, &spans, span_count);
    }
    free(row_coverage);
    array_free(&spans);
    array_free(&crossings);
    array_free(&active);
    return out;
}

typedef struct Affine {
    float a, b, c, d, dx, dy;
} Affine;

static float tx(const Affine *m, float x, float y) { return m->a * x + m->c * y + m->dx; }
static float ty(const Affine *m, float x, float y) { return m->b * x + m->d * y + m->dy; }

typedef struct Box {
    float xmin, ymin, xmax, ymax;
} Box;

static void consider(Box *box, const Affine *m, float x, float y) {
    const float px = tx(m, x, y), py = ty(m, x, y);
    // std::min(a, b) / std::max(a, b): the second only when strictly better.
    if (px < box->xmin) box->xmin = px;
    if (box->xmax < px) box->xmax = px;
    if (py < box->ymin) box->ymin = py;
    if (box->ymax < py) box->ymax = py;
}

unsigned char *raster_outline(const RasterContour *contours, size_t ncontours, float a, float b, float c, float d, int *width,
                              int *height, int *xoff, int *yoff, float dx, float dy) {
    *width = *height = *xoff = *yoff = 0;
    if (ncontours == 0) return NULL;
    // `dx`/`dy` shift the outline before it is rasterized, which is how
    // a glyph lands on a fraction of a pixel. The alternative -- and
    // what happened without it -- is that the caller rounds the pen
    // position to whole pixels, so each glyph is displaced by up to half
    // a pixel horizontally and vertically, independently. Prose tolerates
    // that; stacked mathematics does not, because the displacement of a
    // fraction bar is unrelated to the displacement of the numerator
    // above it.
    const Affine m = {a, b, c, d, dx, dy};
    // Bounding box over every point including cubic control points: a
    // curve never leaves its control hull, so this can only over-cover,
    // whereas an endpoints-only box can crop a bulging curve segment.
    Box box = {1e30f, 1e30f, -1e30f, -1e30f};
    for (size_t i = 0; i < ncontours; i++) {
        const RasterContour *ct = &contours[i];
        consider(&box, &m, ct->start_x, ct->start_y);
        for (size_t k = 0; k < ct->nsegments; k++) {
            const RasterSegment *s = &ct->segments[k];
            consider(&box, &m, s->x, s->y);
            if (s->is_curve) {
                consider(&box, &m, s->c1x, s->c1y);
                consider(&box, &m, s->c2x, s->c2y);
            }
        }
    }
    if (!(box.xmax > box.xmin) || !(box.ymax > box.ymin)) return NULL;
    if (box.xmax - box.xmin > 1e6f || box.ymax - box.ymin > 1e6f) return NULL;  // absurd matrix/outline: refuse rather than allocate gigabytes
    // ... or one placed past int range (its pixel origin would not convert).
    if (fabsf(box.xmin) > 1e9f || fabsf(box.xmax) > 1e9f || fabsf(box.ymin) > 1e9f || fabsf(box.ymax) > 1e9f) return NULL;
    const int ix0 = (int)floorf(box.xmin);
    const int ix1 = (int)ceilf(box.xmax);
    const int iy0 = (int)floorf(box.ymin);
    const int iy1 = (int)ceilf(box.ymax);
    const int w = ix1 - ix0, h = iy1 - iy0;
    if (w <= 0 || h <= 0) return NULL;
    RasterEdges edges = {NULL, 0, 0};
#define RX(x, y) (tx(&m, (x), (y)) - (float)ix0)
#define RY(x, y) (ty(&m, (x), (y)) - (float)iy0)
    for (size_t i = 0; i < ncontours; i++) {
        const RasterContour *ct = &contours[i];
        float cur_x = RX(ct->start_x, ct->start_y), cur_y = RY(ct->start_x, ct->start_y);
        const float start_x = cur_x, start_y = cur_y;
        for (size_t k = 0; k < ct->nsegments; k++) {
            const RasterSegment *s = &ct->segments[k];
            const float ex = RX(s->x, s->y), ey = RY(s->x, s->y);
            if (s->is_curve) {
                raster_flatten_cubic(&edges, cur_x, cur_y, RX(s->c1x, s->c1y), RY(s->c1x, s->c1y), RX(s->c2x, s->c2y),
                                     RY(s->c2x, s->c2y), ex, ey);
            } else {
                raster_add_line(&edges, cur_x, cur_y, ex, ey);
            }
            cur_x = ex;
            cur_y = ey;
        }
        raster_add_line(&edges, cur_x, cur_y, start_x, start_y);  // implicit close (charstring closepath/endchar semantics)
    }
#undef RX
#undef RY
    unsigned char *pixels = raster_fill(edges.items, edges.len, w, h, RASTER_FILL_NONZERO);
    array_free(&edges);
    *width = w;
    *height = h;
    *xoff = ix0;
    *yoff = iy0;
    return pixels;
}
