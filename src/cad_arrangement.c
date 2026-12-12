#include "cad_arrangement.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"
#include "cad_intersect.h"

// std::min / std::max / std::clamp, NaN handling included.
static double min_d(double a, double b) { return (b < a) ? b : a; }
static double max_d(double a, double b) { return (a < b) ? b : a; }
static double clamp_d(double v, double lo, double hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }

static CadVec2 at(const CadCurve3 *curve, double t) {
    const CadVec3 p = cad_curve3_point(curve, t);
    return cad_v2(p.x, p.y);
}

// --- Polygon helpers ---------------------------------------------------

bool cad_point_in_polygon2(CadVec2 p, const CadVec2 *polygon, size_t n) {
    bool inside = false;
    if (n < 3) return false;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const CadVec2 a = polygon[i];
        const CadVec2 b = polygon[j];
        if ((a.y > p.y) != (b.y > p.y)) {
            const double x = (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x;
            if (p.x < x) inside = !inside;
        }
    }
    return inside;
}

double cad_distance_to_polygon(CadVec2 p, const CadVec2 *polygon, size_t n) {
    double best = HUGE_VAL;
    for (size_t i = 0; i < n; ++i) {
        const CadVec2 a = polygon[i];
        const CadVec2 b = polygon[(i + 1) % n];
        const CadVec2 ab = cad_v2_sub(b, a);
        const double len2 = cad_v2_dot(ab, ab);
        double t = 0.0;
        if (len2 > 0.0) t = clamp_d(cad_v2_dot(cad_v2_sub(p, a), ab) / len2, 0.0, 1.0);
        best = min_d(best, cad_v2_length(cad_v2_sub(p, cad_v2_add(a, cad_v2_scale(ab, t)))));
    }
    return best;
}

typedef struct Ranked {
    double depth;
    CadVec2 point;
} Ranked;

// Deepest first (std::sort with `x.depth > y.depth`).
static int ranked_deeper(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const double a = ((const Ranked *)x)->depth, b = ((const Ranked *)y)->depth;
    return a > b ? -1 : (b > a ? 1 : 0);
}

bool cad_interior_points(const CadVec2 *outer, size_t outer_count, const CadVec2s *holes, size_t hole_count,
                         int wanted, CadVec2s *out) {
    CadBox3 extent = cad_box3_empty();
    for (size_t i = 0; i < outer_count; ++i) cad_box3_expand(&extent, cad_v3(outer[i].x, outer[i].y, 0.0));
    if (cad_box3_is_empty(&extent)) return false;
    struct {
        Ranked *items;
        size_t len, cap;
    } ranked = {NULL, 0, 0};
    bool found = false;
    for (int resolution = 8; resolution <= 256 && !found; resolution *= 2) {
        array_clear(&ranked);
        for (int i = 1; i < resolution; ++i) {
            for (int j = 1; j < resolution; ++j) {
                const CadVec2 candidate =
                    cad_v2(extent.x.lo + cad_interval_width(extent.x) * (double)i / (double)resolution,
                           extent.y.lo + cad_interval_width(extent.y) * (double)j / (double)resolution);
                if (!cad_point_in_polygon2(candidate, outer, outer_count)) continue;
                bool in_hole = false;
                for (size_t h = 0; h < hole_count; ++h) {
                    if (cad_point_in_polygon2(candidate, holes[h].items, holes[h].len)) in_hole = true;
                }
                if (in_hole) continue;
                double depth = cad_distance_to_polygon(candidate, outer, outer_count);
                for (size_t h = 0; h < hole_count; ++h) {
                    depth = min_d(depth, cad_distance_to_polygon(candidate, holes[h].items, holes[h].len));
                }
                const Ranked r = {depth, candidate};
                array_push(&ranked, r);
            }
        }
        // A point that is merely "inside" by parity but sits on an edge
        // has a depth of nearly nothing, and "nearly nothing" has to be
        // measured against the region rather than against zero. A grid
        // laid over an area several units across lands exactly on the
        // edges of a region whose arms are half a unit wide, and the
        // distance from such a point to the polygon comes back as a
        // rounding error -- small, but not zero, so a test against zero
        // accepts it. The grid is refined until a point is found that is
        // inside by a margin worth believing.
        sort_like_std(ranked.items, ranked.len, sizeof *ranked.items, ranked_deeper, NULL);
        const double floor_depth =
            1e-6 * max_d(cad_interval_width(extent.x), cad_interval_width(extent.y));
        if (ranked.len == 0 || ranked.items[0].depth <= floor_depth) continue;
        // Candidates are spread relative to how deep the region is, not
        // to how big it is: a thin arm has no two points far apart by the
        // region's overall standard, and would yield a single candidate.
        const double spread = 0.5 * ranked.items[0].depth;
        array_clear(out);
        for (size_t k = 0; k < ranked.len; ++k) {
            const Ranked *entry = &ranked.items[k];
            if (entry->depth <= floor_depth) break;
            bool too_close = false;
            for (size_t c = 0; c < out->len; ++c) {
                if (cad_v2_length(cad_v2_sub(out->items[c], entry->point)) < spread) too_close = true;
            }
            if (too_close) continue;
            array_push(out, entry->point);
            if ((int)out->len >= wanted) break;
        }
        if (out->len == 0) array_push(out, ranked.items[0].point);
        found = true;
    }
    array_free(&ranked);
    return found;
}

bool cad_interior_point(const CadVec2 *outer, size_t outer_count, const CadVec2s *holes, size_t hole_count,
                        CadVec2 *out) {
    CadVec2s points = {NULL, 0, 0};
    const bool ok = cad_interior_points(outer, outer_count, holes, hole_count, 1, &points) && points.len > 0;
    if (ok) *out = points.items[0];
    array_free(&points);
    return ok;
}

double cad_polygon_signed_area(const CadVec2 *polygon, size_t n) {
    double twice = 0.0;
    for (size_t i = 0; i < n; ++i) twice += cad_v2_cross(polygon[i], polygon[(i + 1) % n]);
    return 0.5 * twice;
}

// --- Arrangement -------------------------------------------------------

void cad_arrangement_init(CadArrangement *a) {
    memset(a, 0, sizeof *a);
    a->vertex_tolerance = 1e-9;
}

void cad_arrangement_free(CadArrangement *a) {
    array_free(&a->input);
    array_free(&a->pieces);
    array_free(&a->vertices);
    array_free(&a->half_edges);
    for (size_t i = 0; i < a->cycles.len; ++i) array_free(&a->cycles.items[i].half_edges);
    array_free(&a->cycles);
    cad_arrangement_init(a);
}

void cad_arrangement_add_segment(CadArrangement *a, const CadArrangementSegment *segment) {
    array_push(&a->input, *segment);
}

void cad_arrangement_add_curve(CadArrangement *a, const CadCurve3 *curve, int tag) {
    CadArrangementSegment segment = {curve, 0.0, 1.0, tag};
    cad_curve3_domain(curve, &segment.t0, &segment.t1);
    array_push(&a->input, segment);
}

static int vertex_for(CadArrangement *a, CadVec2 p) {
    for (size_t i = 0; i < a->vertices.len; ++i) {
        if (cad_v2_length(cad_v2_sub(a->vertices.items[i].position, p)) <= a->vertex_tolerance) return (int)i;
    }
    const CadArrangementVertex v = {p};
    array_push(&a->vertices, v);
    return (int)a->vertices.len - 1;
}

static int double_less(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const double a = *(const double *)x, b = *(const double *)y;
    return a < b ? -1 : (b < a ? 1 : 0);
}

// Splits every input segment wherever another crosses it. Without this
// the arrangement has edges passing through each other with no vertex,
// and the face walk runs straight past the crossing.
static void split_at_intersections(CadArrangement *a, int samples) {
    CadBox3 extent = cad_box3_empty();
    for (size_t s = 0; s < a->input.len; ++s) {
        const CadArrangementSegment *segment = &a->input.items[s];
        for (int i = 0; i <= 8; ++i) {
            const CadVec2 p = at(segment->curve, segment->t0 + (segment->t1 - segment->t0) * (double)i / 8.0);
            cad_box3_expand(&extent, cad_v3(p.x, p.y, 0.0));
        }
    }
    a->vertex_tolerance = max_d(1e-12, cad_v3_length(cad_box3_extent(&extent)) * 1e-7);

    const size_t n = a->input.len;
    CadDoubles *cuts = calloc(n > 0 ? n : 1, sizeof *cuts);
    for (size_t i = 0; i < n; ++i) {
        const CadArrangementSegment *in = &a->input.items[i];
        array_push(&cuts[i], in->t0);
        array_push(&cuts[i], in->t1);
        // A segment that closes on itself -- a circle with nothing to
        // cross -- has only one endpoint, so it cannot become a half-edge
        // and the face walk never sees it. It is cut in half so that it
        // has two vertices like every other segment, and the circle then
        // bounds a region the way it should. A drilled hole is exactly
        // this case, and without the cut the plate came out solid.
        const CadVec2 start = at(in->curve, in->t0);
        const CadVec2 end = at(in->curve, in->t1);
        if (cad_v2_length(cad_v2_sub(end, start)) <= max_d(1e-12, (in->t1 - in->t0) * 1e-6)) {
            array_push(&cuts[i], 0.5 * (in->t0 + in->t1));
        }
    }
    CadIntersectOptions options = CAD_INTERSECT_OPTIONS_INIT;
    options.samples = samples;
    options.tolerance.linear = a->vertex_tolerance * 10.0;
    CadCurveCurveHits hits = {NULL, 0, 0};
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = i + 1; j < n; ++j) {
            const CadArrangementSegment *si = &a->input.items[i], *sj = &a->input.items[j];
            cad_intersect_curves(si->curve, sj->curve, &options, &hits);
            for (size_t k = 0; k < hits.len; ++k) {
                const CadCurveCurveHit *hit = &hits.items[k];
                if (hit->kind == CAD_CONTACT_COINCIDENT) continue;
                if (hit->t1 > si->t0 && hit->t1 < si->t1) array_push(&cuts[i], hit->t1);
                if (hit->t2 > sj->t0 && hit->t2 < sj->t1) array_push(&cuts[j], hit->t2);
            }
        }
    }
    array_free(&hits);
    for (size_t i = 0; i < n; ++i) {
        sort_like_std(cuts[i].items, cuts[i].len, sizeof(double), double_less, NULL);
        for (size_t k = 0; k + 1 < cuts[i].len; ++k) {
            if (cuts[i].items[k + 1] - cuts[i].items[k] <= 1e-12) continue;
            CadArrangementSegment piece = a->input.items[i];
            piece.t0 = cuts[i].items[k];
            piece.t1 = cuts[i].items[k + 1];
            array_push(&a->pieces, piece);
        }
        array_free(&cuts[i]);
    }
    free(cuts);
}

static bool build_half_edges(CadArrangement *a) {
    for (size_t p = 0; p < a->pieces.len; ++p) {
        const CadArrangementSegment piece = a->pieces.items[p];
        const int va = vertex_for(a, at(piece.curve, piece.t0));
        const int vb = vertex_for(a, at(piece.curve, piece.t1));
        if (va == vb) continue;  // collapsed by merging; carries no area

        const int index = (int)a->half_edges.len;
        CadArrangementHalfEdge forward = {va, index + 1, -1, piece, false};
        CadArrangementHalfEdge backward = {vb, index, -1, piece, false};
        backward.segment.t0 = piece.t1;
        backward.segment.t1 = piece.t0;
        array_push(&a->half_edges, forward);
        array_push(&a->half_edges, backward);
    }
    return a->half_edges.len > 0;
}

static double outgoing_angle(const CadArrangementHalfEdge *edge) {
    const CadArrangementSegment *s = &edge->segment;
    const CadVec2 origin = at(s->curve, s->t0);
    // A short step along the segment rather than the analytic tangent:
    // the curve's parameterization can be uneven, and what the walk needs
    // is the direction the edge actually leaves in.
    const double step = 1e-6 * (s->t1 - s->t0);
    const CadVec2 ahead = at(s->curve, s->t0 + step);
    CadVec2 direction = cad_v2_sub(ahead, origin);
    if (cad_v2_length_squared(direction) <= 0.0) direction = cad_v2_sub(at(s->curve, s->t1), origin);
    return atan2(direction.y, direction.x);
}

static int angle_less(const void *x, const void *y, void *ctx) {
    const CadArrangement *a = ctx;
    const double ax = outgoing_angle(&a->half_edges.items[*(const int *)x]);
    const double ay = outgoing_angle(&a->half_edges.items[*(const int *)y]);
    return ax < ay ? -1 : (ay < ax ? 1 : 0);
}

// The face-traversal links. From a half-edge arriving at a vertex, the
// next one is whichever leaves that vertex immediately clockwise of the
// way we came in -- which is what keeps the face's interior on the left
// and makes bounded faces come out counter-clockwise.
static void link_faces(CadArrangement *a) {
    const size_t nv = a->vertices.len;
    CadInts *outgoing = calloc(nv > 0 ? nv : 1, sizeof *outgoing);
    for (size_t i = 0; i < a->half_edges.len; ++i) array_push(&outgoing[a->half_edges.items[i].origin], (int)i);
    for (size_t v = 0; v < nv; ++v) sort_like_std(outgoing[v].items, outgoing[v].len, sizeof(int), angle_less, a);
    for (size_t i = 0; i < a->half_edges.len; ++i) {
        const int twin = a->half_edges.items[i].twin;
        const int vertex = a->half_edges.items[twin].origin;
        const CadInts *edges = &outgoing[vertex];
        size_t position = edges->len;
        for (size_t k = 0; k < edges->len; ++k) {
            if (edges->items[k] == twin) {
                position = k;
                break;
            }
        }
        if (position == edges->len) continue;
        // One step backwards in counter-clockwise order is one step
        // clockwise.
        const size_t previous = (position + edges->len - 1) % edges->len;
        a->half_edges.items[i].next = edges->items[previous];
    }
    for (size_t v = 0; v < nv; ++v) array_free(&outgoing[v]);
    free(outgoing);
}

static void extract_cycles(CadArrangement *a) {
    const int count = (int)a->half_edges.len;
    for (int i = 0; i < count; ++i) {
        if (a->half_edges.items[i].visited) continue;
        CadArrangementCycle cycle = {{NULL, 0, 0}, 0.0};
        int current = i;
        bool ok = true;
        for (int guard = 0; guard < count + 2; ++guard) {
            if (current < 0 || a->half_edges.items[current].visited) {
                ok = (current == i);
                break;
            }
            a->half_edges.items[current].visited = true;
            array_push(&cycle.half_edges, current);
            current = a->half_edges.items[current].next;
            if (current == i) break;
        }
        if (!ok || cycle.half_edges.len < 2) {
            array_free(&cycle.half_edges);
            continue;
        }
        CadVec2s polygon = {NULL, 0, 0};
        cad_arrangement_cycle_polygon(a, &cycle, 8, &polygon);
        cycle.signed_area = cad_polygon_signed_area(polygon.items, polygon.len);
        array_free(&polygon);
        array_push(&a->cycles, cycle);
    }
}

bool cad_arrangement_build(CadArrangement *a, int samples) {
    split_at_intersections(a, samples);
    if (!build_half_edges(a)) return false;
    link_faces(a);
    extract_cycles(a);
    return a->cycles.len > 0;
}

void cad_arrangement_cycle_polygon(const CadArrangement *a, const CadArrangementCycle *cycle,
                                   int samples_per_edge, CadVec2s *out) {
    array_clear(out);
    for (size_t k = 0; k < cycle->half_edges.len; ++k) {
        const CadArrangementHalfEdge *edge = &a->half_edges.items[cycle->half_edges.items[k]];
        for (int i = 0; i < samples_per_edge; ++i) {
            const double f = (double)i / (double)samples_per_edge;
            array_push(out, at(edge->segment.curve, edge->segment.t0 + f * (edge->segment.t1 - edge->segment.t0)));
        }
    }
}

void cad_arrangement_cycle_polygon_at(const CadArrangement *a, int cycle, int samples_per_edge, CadVec2s *out) {
    if (cycle < 0 || (size_t)cycle >= a->cycles.len) {
        array_clear(out);
        return;
    }
    cad_arrangement_cycle_polygon(a, &a->cycles.items[cycle], samples_per_edge, out);
}

void cad_arrangement_cycle_segments(const CadArrangement *a, int cycle, CadArrangementSegments *out) {
    array_clear(out);
    if (cycle < 0 || (size_t)cycle >= a->cycles.len) return;
    const CadInts *edges = &a->cycles.items[cycle].half_edges;
    for (size_t k = 0; k < edges->len; ++k) array_push(out, a->half_edges.items[edges->items[k]].segment);
}

static int int_less(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const int a = *(const int *)x, b = *(const int *)y;
    return a < b ? -1 : (b < a ? 1 : 0);
}

bool cad_arrangement_is_twin_cycle(const CadArrangement *a, const CadArrangementCycle *x,
                                   const CadArrangementCycle *y) {
    if (x->half_edges.len != y->half_edges.len) return false;
    // The set of x's twins, sorted for lookup.
    CadInts twins = {NULL, 0, 0};
    for (size_t k = 0; k < x->half_edges.len; ++k) array_push(&twins, a->half_edges.items[x->half_edges.items[k]].twin);
    sort_stable(twins.items, twins.len, sizeof(int), int_less, NULL);
    bool all = true;
    for (size_t k = 0; k < y->half_edges.len && all; ++k) {
        const int h = y->half_edges.items[k];
        size_t lo = 0, hi = twins.len;
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (twins.items[mid] < h) lo = mid + 1;
            else hi = mid;
        }
        if (lo == twins.len || twins.items[lo] != h) all = false;
    }
    array_free(&twins);
    return all;
}

void cad_arrangement_regions_free(CadArrangementRegions *regions) {
    for (size_t i = 0; i < regions->len; ++i) {
        array_free(&regions->items[i].hole_cycles);
        array_free(&regions->items[i].interior);
    }
    array_free(regions);
}

void cad_arrangement_regions(const CadArrangement *a, int interior_candidates, CadArrangementRegions *out) {
    cad_arrangement_regions_free(out);
    // A positive-area cycle bounds a region; a negative one is either a
    // hole in some region or the arrangement's unbounded outer face.
    CadInts outers = {NULL, 0, 0};
    CadInts inners = {NULL, 0, 0};
    int unbounded = -1;
    const CadArrangementCycle *cycles = a->cycles.items;
    for (size_t i = 0; i < a->cycles.len; ++i) {
        if (cycles[i].signed_area > 0.0) {
            array_push(&outers, (int)i);
            continue;
        }
        // The unbounded face is a negative cycle as well, and it is not a
        // hole in anything. Telling the two apart matters: mistaking it
        // for a hole makes the whole area a hole in itself, so no
        // interior point exists and the region is silently dropped --
        // which is exactly what happened to every L-shaped piece of one
        // of two solids while the other's came out fine.
        //
        // It is identified as the negative cycle of largest area. That is
        // sound rather than a heuristic: a hole always lies inside the
        // region it is a hole of, so it is always smaller than that
        // region's boundary, while the unbounded face's cycle traces the
        // whole arrangement's outer boundary.
        if (unbounded < 0 || fabs(cycles[i].signed_area) > fabs(cycles[unbounded].signed_area)) {
            if (unbounded >= 0) array_push(&inners, unbounded);
            unbounded = (int)i;
            continue;
        }
        array_push(&inners, (int)i);
    }

    CadVec2s outer_polygon = {NULL, 0, 0};
    CadVec2s polygon = {NULL, 0, 0};
    CadVec2s candidate_polygon = {NULL, 0, 0};
    struct {
        CadVec2s *items;
        size_t len, cap;
    } hole_polygons = {NULL, 0, 0};
    for (size_t o = 0; o < outers.len; ++o) {
        const int outer = outers.items[o];
        cad_arrangement_cycle_polygon_at(a, outer, 8, &outer_polygon);
        CadArrangementRegion region = {outer, {NULL, 0, 0}, {NULL, 0, 0}, 0.0};
        for (size_t k = 0; k < hole_polygons.len; ++k) array_free(&hole_polygons.items[k]);
        array_clear(&hole_polygons);
        for (size_t n = 0; n < inners.len; ++n) {
            const int inner = inners.items[n];
            // A hole is never a hole in the region its own twin bounds:
            // those two cycles run along the same edges, so every point
            // of one is inside the other and the region would be declared
            // a hole in itself, leaving it with no interior point at all.
            if (cad_arrangement_is_twin_cycle(a, &cycles[inner], &cycles[outer])) continue;
            cad_arrangement_cycle_polygon_at(a, inner, 8, &polygon);
            if (polygon.len == 0) continue;
            // Containment is tested with a point in the hole's own
            // interior, not with a point on its boundary. A boundary
            // point is shared with whatever the hole touches, and a
            // crossing test on it answers by round-off.
            CadVec2 probe;
            if (!cad_interior_point(polygon.items, polygon.len, NULL, 0, &probe)) continue;
            if (!cad_point_in_polygon2(probe, outer_polygon.items, outer_polygon.len)) continue;
            // A hole belongs to the smallest region containing it -- but
            // not to its own twin. A closed curve lying inside a region
            // gives two cycles along the same edges in opposite
            // directions: the area it encloses, and the hole it leaves in
            // the area around it. A point in the hole is trivially inside
            // the enclosed area, so a plain containment test hands the
            // hole to its own twin and the surrounding region never
            // learns it has a hole -- a drilled plate came out solid that
            // way.
            bool inside_smaller = false;
            for (size_t c = 0; c < outers.len; ++c) {
                const int candidate = outers.items[c];
                if (candidate == outer) continue;
                if (fabs(cycles[candidate].signed_area) >= fabs(cycles[outer].signed_area)) continue;
                if (cad_arrangement_is_twin_cycle(a, &cycles[inner], &cycles[candidate])) continue;
                cad_arrangement_cycle_polygon_at(a, candidate, 8, &candidate_polygon);
                if (cad_point_in_polygon2(probe, candidate_polygon.items, candidate_polygon.len)) inside_smaller = true;
            }
            if (inside_smaller) continue;
            array_push(&region.hole_cycles, inner);
            array_push(&hole_polygons, polygon);
            polygon = (CadVec2s){NULL, 0, 0};
        }
        if (!cad_interior_points(outer_polygon.items, outer_polygon.len, hole_polygons.items, hole_polygons.len,
                                 interior_candidates, &region.interior) ||
            region.interior.len == 0) {
            array_free(&region.hole_cycles);
            array_free(&region.interior);
            continue;
        }
        region.area = cycles[outer].signed_area;
        for (size_t h = 0; h < region.hole_cycles.len; ++h) region.area -= fabs(cycles[region.hole_cycles.items[h]].signed_area);
        array_push(out, region);
    }
    for (size_t k = 0; k < hole_polygons.len; ++k) array_free(&hole_polygons.items[k]);
    array_free(&hole_polygons);
    array_free(&outer_polygon);
    array_free(&polygon);
    array_free(&candidate_polygon);
    array_free(&outers);
    array_free(&inners);
}
