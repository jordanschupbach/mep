// PDFIUM_REMOVAL_PLAN.md Phase 6 coverage for gfx/rasterizer.h/.c's
// two additions beyond the pure extraction from truetype.cpp (which
// itself is verified by live glyph-rendering screenshots, not this
// test, per the plan's own Phase 6 note -- glyph rendering only ever
// exercises the nonzero rule + quadratic flattening, neither of which
// changed): the even-odd fill rule, and cubic Bezier flattening.

#include "gfx/rasterizer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static void add_rect_clockwise(RasterEdges *edges, float x0, float y0, float x1, float y1) {
    // top-left -> top-right -> bottom-right -> bottom-left -> back to top-left.
    raster_add_line(edges, x0, y0, x1, y0);
    raster_add_line(edges, x1, y0, x1, y1);
    raster_add_line(edges, x1, y1, x0, y1);
    raster_add_line(edges, x0, y1, x0, y0);
}

static unsigned char coverage_at(const unsigned char *buf, int width, int x, int y) {
    return buf[(size_t)y * (size_t)width + (size_t)x];
}

// raster_fill / raster_fill_region return NULL only for an empty size;
// treat that as the all-zero buffer the old vector wrapper returned.
static double sum_coverage(const unsigned char *buf, size_t n) {
    double area = 0;
    if (!buf) return 0;
    for (size_t i = 0; i < n; i++) area += (double)buf[i] / 255.0;
    return area;
}

static void test_non_zero_fills_overlap_of_same_winding_rects(void) {
    // Two same-direction (clockwise) rectangles overlapping in [3,6]x[3,6]
    // -- nonzero winding there is 2 (still "inside").
    RasterEdges edges = {NULL, 0, 0};
    add_rect_clockwise(&edges, 0, 0, 6, 6);
    add_rect_clockwise(&edges, 3, 3, 9, 9);
    unsigned char *buf = raster_fill(edges.items, edges.len, 9, 9, RASTER_FILL_NONZERO);
    CHECK(coverage_at(buf, 9, 1, 1) > 200);  // inside A only
    CHECK(coverage_at(buf, 9, 7, 7) > 200);  // inside B only
    CHECK(coverage_at(buf, 9, 4, 4) > 200);  // overlap: winding 2, still filled under nonzero
    free(buf);
    free(edges.items);
}

static void test_even_odd_punches_hole_in_overlap(void) {
    // Same two rectangles, even-odd rule: the overlap is crossed an even
    // number of times (once entering/leaving each rectangle's boundary)
    // -> a hole, not filled.
    RasterEdges edges = {NULL, 0, 0};
    add_rect_clockwise(&edges, 0, 0, 6, 6);
    add_rect_clockwise(&edges, 3, 3, 9, 9);
    unsigned char *buf = raster_fill(edges.items, edges.len, 9, 9, RASTER_FILL_EVENODD);
    CHECK(coverage_at(buf, 9, 1, 1) > 200);  // inside A only: still filled
    CHECK(coverage_at(buf, 9, 7, 7) > 200);  // inside B only: still filled
    CHECK(coverage_at(buf, 9, 4, 4) == 0);   // overlap: even crossings -> hole
    free(buf);
    free(edges.items);
}

static void test_cubic_degenerate_straight_line_matches_rect_area(void) {
    // Control points collinear with (and between) each edge's endpoints
    // -- a cubic that's geometrically just a straight line -- should
    // flatten to (approximately) the same filled area as a plain
    // rectangle, not something visibly smaller/larger from spurious
    // curvature.
    const float W = 40, H = 20;
    RasterEdges edges = {NULL, 0, 0};
    raster_flatten_cubic(&edges, 0, 0, W / 3, 0, 2 * W / 3, 0, W, 0);
    raster_flatten_cubic(&edges, W, 0, W, H / 3, W, 2 * H / 3, W, H);
    raster_flatten_cubic(&edges, W, H, 2 * W / 3, H, W / 3, H, 0, H);
    raster_flatten_cubic(&edges, 0, H, 0, 2 * H / 3, 0, H / 3, 0, 0);
    unsigned char *buf = raster_fill(edges.items, edges.len, (int)W, (int)H, RASTER_FILL_NONZERO);
    double area = sum_coverage(buf, (size_t)W * (size_t)H);
    double expected = (double)W * (double)H;
    CHECK(fabs(area - expected) < 1.0);  // within ~1px^2 of exact (antialiasing rounding only)
    free(buf);
    free(edges.items);
}

typedef struct Pt {
    float x, y;
} Pt;

static void test_cubic_circle_approximation_area(void) {
    // A full circle built from 4 cubic arcs using the standard
    // kappa = 4/3*(sqrt(2)-1) control-point-distance constant -- a
    // well-known, independently-verifiable circle approximation (max
    // radial error ~0.027% of radius). Rasterized area should match the
    // analytic pi*r^2 within a few percent (antialiasing + the
    // approximation's own tiny error), a real quantitative check rather
    // than just "didn't crash".
    const float R = 30, PAD = 4;
    const float CX = R + PAD, CY = R + PAD;
    const float K = 0.5522847498f;
    RasterEdges edges = {NULL, 0, 0};
    // Start at (CX+R, CY), sweep clockwise (raster space, y-down) through
    // 4 quarter-arcs back to the start.
    float x0 = CX + R, y0 = CY;
    Pt points[4] = {{CX, CY + R}, {CX - R, CY}, {CX, CY - R}, {CX + R, CY}};
    Pt ctrl_out[4] = {{CX + R, CY + R * K}, {CX - R * K, CY + R}, {CX - R, CY - R * K}, {CX + R * K, CY - R}};
    Pt ctrl_in[4] = {{CX + R * K, CY + R}, {CX - R, CY + R * K}, {CX - R * K, CY - R}, {CX + R, CY - R * K}};
    float cx = x0, cy = y0;
    for (int i = 0; i < 4; ++i) {
        raster_flatten_cubic(&edges, cx, cy, ctrl_out[i].x, ctrl_out[i].y, ctrl_in[i].x, ctrl_in[i].y, points[i].x,
                             points[i].y);
        cx = points[i].x;
        cy = points[i].y;
    }
    int dim = (int)(2 * R + 2 * PAD);
    unsigned char *buf = raster_fill(edges.items, edges.len, dim, dim, RASTER_FILL_NONZERO);
    double area = sum_coverage(buf, (size_t)dim * (size_t)dim);
    double expected = 3.14159265358979 * (double)R * (double)R;
    double rel_error = fabs(area - expected) / expected;
    CHECK(rel_error < 0.03);  // within 3% of the analytic circle area
    free(buf);
    free(edges.items);
}

static RasterEdges region_shape(void) {
    RasterEdges edges = {NULL, 0, 0};
    add_rect_clockwise(&edges, 5.3f, 4.7f, 40.2f, 30.6f);
    add_rect_clockwise(&edges, 20.5f, 12.25f, 58.8f, 44.1f);
    raster_flatten_cubic(&edges, 10.0f, 40.0f, 30.0f, 2.0f, 50.0f, 60.0f, 62.0f, 20.0f);
    raster_flatten_cubic(&edges, 62.0f, 20.0f, 40.0f, 10.0f, 20.0f, 30.0f, 10.0f, 40.0f);
    return edges;
}

// raster_fill_region must give exactly the matching window of a full
// raster_fill (the PDF renderer rasterizes each path over just its own
// bounding box and relies on that), including windows that cut through
// the shape and ones that miss it entirely.
static void test_region_matches_full_raster_window(void) {
    enum { W = 64, H = 48 };
    const RasterFillRule rules[2] = {RASTER_FILL_NONZERO, RASTER_FILL_EVENODD};
    for (int r = 0; r < 2; r++) {
        RasterFillRule rule = rules[r];
        RasterEdges full_edges = region_shape();
        unsigned char *full = raster_fill(full_edges.items, full_edges.len, W, H, rule);
        const int windows[][4] = {{0, 0, W, H}, {7, 3, 30, 20}, {30, 25, 34, 23}, {0, 40, 10, 8}, {60, 0, 4, 48}};
        for (size_t w = 0; w < sizeof windows / sizeof windows[0]; w++) {
            const int *win = windows[w];
            RasterEdges edges = region_shape();
            unsigned char *part = raster_fill_region(edges.items, edges.len, win[0], win[1], win[2], win[3], rule);
            // The buffer is win[2] * win[3] bytes by contract (the old
            // vector wrapper's size() check).
            size_t part_size = (size_t)(win[2] > 0 ? win[2] : 0) * (size_t)(win[3] > 0 ? win[3] : 0);
            CHECK(part_size == (size_t)(win[2] * win[3]));
            for (int y = 0; y < win[3]; ++y) {
                for (int x = 0; x < win[2]; ++x) {
                    CHECK(part[(size_t)(y * win[2] + x)] == full[(size_t)((win[1] + y) * W + win[0] + x)]);
                }
            }
            free(part);
            free(edges.items);
        }
        free(full);
        free(full_edges.items);
    }
}

int main(void) {
    test_non_zero_fills_overlap_of_same_winding_rects();
    test_even_odd_punches_hole_in_overlap();
    test_cubic_degenerate_straight_line_matches_rect_area();
    test_cubic_circle_approximation_area();
    test_region_matches_full_raster_window();
    printf("rasterizer_test: all checks passed\n");
    return 0;
}
