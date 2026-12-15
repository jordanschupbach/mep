#include "cad_tessellate.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "cad_pcurve.h"
#include "cad_predicates.h"

// (int)q as HEAD's static_cast gave it on x86-64: a NaN or out-of-range
// value (a NaN tolerance or extent, a negative triangle budget) is
// undefined in C and converted to INT_MIN there, which the clamps around
// it then pin.
static int int_like_x86(double q) { return (q > -2147483649.0 && q < 2147483648.0) ? (int)q : INT_MIN; }

static double unwrap_toward(double value, double reference, double period) {
    if (period <= 0.0) return value;
    return value - period * round((value - reference) / period);
}

static void reverse_doubles(CadDoubles *a) {
    for (size_t i = 0, j = a->len; i + 1 < j; i++, j--) {
        const double t = a->items[i];
        a->items[i] = a->items[j - 1];
        a->items[j - 1] = t;
    }
}

static void reverse_points(CadVec3s *a) {
    for (size_t i = 0, j = a->len; i + 1 < j; i++, j--) {
        const CadVec3 t = a->items[i];
        a->items[i] = a->items[j - 1];
        a->items[j - 1] = t;
    }
}

// One edge tessellated once. The 3D points are what makes the mesh
// watertight: every face using this edge takes these exact numbers.
typedef struct EdgeSamples {
    CadDoubles parameters;  // along the edge's own curve
    CadVec3s points;
} EdgeSamples;

static void edge_samples_free(EdgeSamples *s) {
    array_free(&s->parameters);
    array_free(&s->points);
}

// The samples of each edge, by edge id (what std::map<EntityId,
// EdgeSamples> was).
typedef struct EdgeSampleMap {
    IntMap index;  // edge id -> position in `samples`
    EdgeSamples *items;
    size_t len, cap;
} EdgeSampleMap;

static const EdgeSamples *find_samples(const EdgeSampleMap *map, CadEntityId edge) {
    const size_t *at = (const size_t *)intmap_get(&map->index, (uint64_t)(int64_t)edge);
    return at == NULL ? NULL : &map->items[*at];
}

static void edge_sample_map_free(EdgeSampleMap *map) {
    for (size_t i = 0; i < map->len; i++) edge_samples_free(&map->items[i]);
    free(map->items);
    intmap_free(&map->index);
}

static EdgeSamples tessellate_edge(const CadModel *model, CadEntityId edge_id, const CadTessellationOptions *options) {
    EdgeSamples samples;
    memset(&samples, 0, sizeof samples);
    const CadEdge *edge = cad_model_edge(model, edge_id);
    if (edge == NULL) return samples;
    const CadCurve3 *curve = cad_model_curve_at(model, edge->curve);
    if (curve == NULL) return samples;

    // cad_curve3_tessellate works over the curve's whole domain; an edge
    // may be a sub-range of it, so the samples are filtered and the
    // endpoints forced to be exactly the edge's own.
    CadDoubles parameters = {NULL, 0, 0};
    CadVec3s points = {NULL, 0, 0};
    cad_curve3_tessellate(curve, &parameters, &points, options->chord_tolerance, options->angle_tolerance, 10000);

    const double lo = edge->t_end < edge->t_start ? edge->t_end : edge->t_start;
    const double hi = edge->t_start < edge->t_end ? edge->t_end : edge->t_start;
    double domain_lo = 0.0;
    double domain_hi = 0.0;
    cad_curve3_domain(curve, &domain_lo, &domain_hi);

    // AN EDGE'S RANGE IS NOT ITS CURVE'S DOMAIN, and on a periodic curve
    // it need not even be inside it: an arc of a circle whose domain is
    // [0, 2pi] may perfectly legally run from 3pi/2 to 5pi/2, because an
    // angle only means anything modulo a turn. Filtering the curve's own
    // tessellation to the edge then keeps samples for the part that
    // overlaps and none at all for the part that does not, leaving half
    // the edge as one straight chord -- which is how a sphere read back
    // from a STEP file came out a percent short of the one it was
    // written from, while validating perfectly and being watertight.
    const bool inside = lo >= domain_lo - 1e-12 && hi <= domain_hi + 1e-12;
    if (inside) {
        array_push(&samples.parameters, lo);
        for (size_t i = 0; i < parameters.len; ++i) {
            if (parameters.items[i] > lo + 1e-12 && parameters.items[i] < hi - 1e-12) {
                array_push(&samples.parameters, parameters.items[i]);
            }
        }
        array_push(&samples.parameters, hi);
    } else {
        // Outside, the curve's breakpoints say nothing about where this
        // edge needs them, so it is sampled at the density the curve
        // asked for over its own domain. That density is what the chord
        // and angle tolerances worked out, so it carries them across.
        const double span = domain_hi - domain_lo;
        const double step = parameters.len > 1 && span > 0.0 ? span / (double)(parameters.len - 1) : (hi - lo);
        int count = 2;
        if (step > 0.0) {
            const int c = int_like_x86(ceil((hi - lo) / step));
            count = c > 2 ? c : 2;
        }
        for (int i = 0; i <= count; ++i) {
            array_push(&samples.parameters, lo + (hi - lo) * (double)i / (double)count);
        }
    }
    array_free(&parameters);
    array_free(&points);
    // A sub-range can end up with too few samples to follow a curved
    // edge; ensure a floor so a short arc is not one straight chord.
    if (samples.parameters.len < 4 && curve->kind != CAD_CURVE_LINE) {
        array_clear(&samples.parameters);
        const int count = 16;
        for (int i = 0; i <= count; ++i) {
            array_push(&samples.parameters, lo + (hi - lo) * (double)i / (double)count);
        }
    }
    for (size_t i = 0; i < samples.parameters.len; i++) {
        array_push(&samples.points, cad_curve3_point(curve, samples.parameters.items[i]));
    }

    // The samples were gathered in ascending curve parameter, but an
    // edge may run the other way along its curve (t_start > t_end) --
    // a boolean's imprinted edges routinely do, where cad_make_box's
    // never did. Every consumer reads this array as "the edge from its
    // start vertex to its end vertex", and cad_build_loop_pcurves builds
    // the matching p-curve by walking t_start -> t_end, so the two only
    // agree if the samples carry the edge's own direction.
    if (edge->t_end < edge->t_start) {
        reverse_doubles(&samples.parameters);
        reverse_points(&samples.points);
    }
    // Snap the two ends onto the edge's own vertices. Evaluating the
    // curve gets within its own tolerance of them, which is not the same
    // as landing on them: at a corner where three edges meet, each edge
    // reaches the shared vertex along a different curve and therefore
    // misses it by a different ~1e-9. The faces then no longer meet in
    // space, and a solid that is watertight by construction tessellates
    // into one that is not -- which is exactly how a box/box intersection
    // came out with 27 vertices where 8 would do. The vertex is the
    // single authority for where that point is, so the samples defer to
    // it and every face arrives bit-identically.
    const CadVertex *v = cad_model_vertex(model, edge->start_vertex);
    if (v != NULL) samples.points.items[0] = v->point;
    v = cad_model_vertex(model, edge->end_vertex);
    if (v != NULL) samples.points.items[samples.points.len - 1] = v->point;
    return samples;
}

// The boundary of one loop, in the face's parameter space, with the 3D
// position of each point carried alongside. The pairing is the whole
// point: (u,v) decides the triangulation, the 3D position goes into the
// mesh, and the two need not be consistent to round-off for the result to
// be watertight -- only the 3D positions need to be shared.
typedef struct BoundaryPoint {
    CadVec2 uv;
    CadVec3 position;
} BoundaryPoint;

typedef struct BoundaryPoints {
    BoundaryPoint *items;
    size_t len, cap;
} BoundaryPoints;

typedef struct BoundaryLoops {
    BoundaryPoints *items;
    size_t len, cap;
} BoundaryLoops;

// Appends the loop's boundary to `out` (empty on entry).
static bool build_loop_boundary(const CadModel *model, CadEntityId loop_id, const EdgeSampleMap *edge_samples,
                                const CadTessellationOptions *options, BoundaryPoints *out, Str *error) {
    const CadLoop *loop = cad_model_loop(model, loop_id);
    if (loop == NULL) {
        str_set(error, SV_LIT("no such loop"));
        return false;
    }
    const CadFace *face = cad_model_face(model, loop->face);
    if (face == NULL) return false;
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    if (surface == NULL) return false;
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    const double period_u = cad_surface_is_closed_u(surface, &options->tolerance) ? (u_hi - u_lo) : 0.0;
    const double period_v = cad_surface_is_closed_v(surface, &options->tolerance) ? (v_hi - v_lo) : 0.0;

    CadVec3s ders = {NULL, 0, 0};
    for (size_t c = 0; c < loop->coedges.len; c++) {
        const CadEntityId coedge_id = loop->coedges.items[c];
        const CadCoEdge *coedge = cad_model_coedge(model, coedge_id);
        if (coedge == NULL) continue;
        const CadEdge *edge = cad_model_edge(model, coedge->edge);
        if (edge == NULL) continue;
        const CadCurve3 *pcurve = cad_model_pcurve_at(model, coedge->pcurve);
        if (pcurve == NULL) {
            str_clear(error);
            str_appendf(error, "coedge %d has no p-curve; build them before tessellating", coedge_id);
            array_free(&ders);
            return false;
        }
        const EdgeSamples *samples = find_samples(edge_samples, coedge->edge);
        if (samples == NULL) continue;
        if (samples->points.len < 2) continue;

        double pcurve_lo = 0.0;
        double pcurve_hi = 0.0;
        cad_curve3_domain(pcurve, &pcurve_lo, &pcurve_hi);

        const size_t count = samples->points.len;
        for (size_t i = 0; i < count; ++i) {
            // Every point, including the last. Deduplication happens
            // afterwards and in *parameter* space, which is the only
            // place it can be decided correctly.
            //
            // The tempting shortcut -- drop each coedge's last point
            // because the next one supplies it -- is right for an
            // ordinary edge and wrong at a pole. There the next coedge
            // does start at the same 3D point, but at a different (u,v):
            // a sphere's seam ends at (2*pi, pi/2) and the next use
            // begins at (0, pi/2), both being the north pole. Dropping
            // the last point means the polygon never reaches the pole at
            // all, the degenerate-boundary bridge below never fires, and
            // the face collapses to a sliver.
            const size_t index = coedge->orientation == CAD_FORWARD ? i : (count - 1 - i);
            const CadVec3 position = samples->points.items[index];

            // The parameter-space coordinate. Projecting gives the right
            // answer up to the seam ambiguity, which is resolved by
            // unwrapping toward the p-curve -- the p-curve already made
            // that choice for this coedge, and re-deriving it here would
            // risk disagreeing with it.
            const double fraction = (double)i / (double)(count - 1);
            const CadVec2 reference = cad_pcurve_point(pcurve, pcurve_lo + fraction * (pcurve_hi - pcurve_lo));
            double u = 0.0;
            double v = 0.0;
            cad_surface_closest_point(surface, position, &u, &v, NULL, &options->tolerance, 24);
            BoundaryPoint point;
            point.uv = cad_v2(unwrap_toward(u, reference.x, period_u), unwrap_toward(v, reference.y, period_v));
            point.position = position;
            // At a degenerate point (a pole) the projected u means
            // nothing; the p-curve's own value is the only sensible one.
            //
            // Degenerate means the area element vanishes, which is not
            // the same as the two derivatives being parallel. At a
            // sphere's pole they stay exactly perpendicular; it is dS/du
            // alone that shrinks to nothing. Comparing the cross product
            // against |Su|*|Sv| therefore measures the angle between
            // them, which is 90 degrees right up to the pole, and the
            // pole is never recognised. It has to be compared against
            // the area element a non-degenerate point would have.
            cad_surface_derivatives(surface, point.uv.x, point.uv.y, 1, &ders);
            const CadVec3 su = ders.items[2], sv = ders.items[1];  // (1,0) and (0,1)
            const double lu = cad_v3_length(su), lv = cad_v3_length(sv);
            const double scale = lu < lv ? lv : lu;
            if (cad_v3_length(cad_v3_cross(su, sv)) <= scale * scale * 1e-9) {
                point.uv = reference;
            }
            array_push(out, point);
        }
    }
    array_free(&ders);
    if (out->len < 3) return false;

    // Remove consecutive points that repeat the same parameter
    // coordinate -- an ordinary shared corner, contributed once by each
    // of the two coedges meeting there. Done in parameter space, so a
    // pole (same 3D point, two different parameters) is correctly *not*
    // merged: those two points are distinct corners of the parameter
    // rectangle and the face needs both.
    {
        size_t kept = 0;
        for (size_t i = 0; i < out->len; i++) {
            const BoundaryPoint point = out->items[i];
            if (kept != 0 && cad_v2_length(cad_v2_sub(out->items[kept - 1].uv, point.uv)) <= 1e-12) continue;
            out->items[kept++] = point;
        }
        while (kept > 1 && cad_v2_length(cad_v2_sub(out->items[0].uv, out->items[kept - 1].uv)) <= 1e-12) {
            --kept;
        }
        out->len = kept;
    }
    if (out->len < 3) return false;

    // Bridge the gaps left by degenerate boundaries.
    //
    // A sphere's face is bounded in parameter space by the rectangle
    // [0,2pi] x [-pi/2,pi/2], but only its two vertical sides are edges:
    // the top and bottom collapse to the poles, so there is nothing to
    // make a coedge from. The boundary collected above is therefore two
    // parallel line segments -- a polygon of zero area that no
    // triangulator can do anything with.
    //
    // The fix is to walk the boundary and, wherever consecutive points
    // jump in parameter space, insert points along the straight parameter
    // segment between them. Their 3D positions come from the surface,
    // which at a pole gives the same point for every u -- exactly right,
    // since that is what being a pole means.
    {
        const double diagonal = sqrt((u_hi - u_lo) * (u_hi - u_lo) + (v_hi - v_lo) * (v_hi - v_lo));
        const double max_step = diagonal / 16.0;
        BoundaryPoints bridged = {NULL, 0, 0};
        for (size_t i = 0; i < out->len; ++i) {
            const BoundaryPoint current = out->items[i];
            const BoundaryPoint next = out->items[(i + 1) % out->len];
            array_push(&bridged, current);
            const double gap = cad_v2_length(cad_v2_sub(next.uv, current.uv));
            if (gap <= max_step) continue;
            // Only bridge a *degenerate* boundary -- one where the two
            // parameter points are far apart and yet name the same 3D
            // point, which is exactly what a pole is. A long parameter
            // segment between two genuinely different points is an
            // ordinary edge and must not be subdivided here: the face on
            // the other side of it would subdivide independently, place
            // its points at different parameters, and the two would no
            // longer meet. That is a crack, and it is how this condition
            // came to be written -- a box tessellated with the
            // unconditional version had exactly correct volume and was
            // not watertight.
            if (!cad_tol_same_point3(&options->tolerance, current.position, next.position)) continue;
            const int c = int_like_x86(ceil(gap / max_step));
            const int steps = c < 64 ? c : 64;
            for (int k = 1; k < steps; ++k) {
                const double fraction = (double)k / (double)steps;
                BoundaryPoint inserted;
                inserted.uv = cad_v2_add(current.uv, cad_v2_scale(cad_v2_sub(next.uv, current.uv), fraction));
                inserted.position = cad_surface_point(surface, inserted.uv.x, inserted.uv.y);
                array_push(&bridged, inserted);
            }
        }
        array_free(out);
        *out = bridged;
    }
    return out->len >= 3;
}

static double polygon_signed_area(const BoundaryPoints *polygon) {
    double twice = 0.0;
    for (size_t i = 0; i < polygon->len; ++i) {
        const CadVec2 a = polygon->items[i].uv;
        const CadVec2 b = polygon->items[(i + 1) % polygon->len].uv;
        twice += cad_v2_cross(a, b);
    }
    return 0.5 * twice;
}

// Point-in-polygon by ray crossing, in parameter space. Used to decide
// which candidate interior points are inside the face and which
// triangles of the Delaunay belong to it.
static bool point_in_polygon(CadVec2 p, const BoundaryPoints *polygon) {
    bool inside = false;
    const size_t n = polygon->len;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const CadVec2 a = polygon->items[i].uv;
        const CadVec2 b = polygon->items[j].uv;
        if ((a.y > p.y) != (b.y > p.y)) {
            const double x = (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x;
            if (p.x < x) inside = !inside;
        }
    }
    return inside;
}

// Delaunay triangulation of a point set in parameter space, by
// Bowyer-Watson insertion, over the exact predicates from Part 0.2.
//
// This replaces an ear clipper, and the reason is worth recording because
// the failure was not obvious. Ear clipping triangulates a polygon using
// only its boundary vertices, which is exactly right for a flat region
// and exactly wrong for a curved one. A cylinder's tube is a rectangle in
// parameter space whose bottom and top sides each carry one point per
// sample of a circular edge -- dozens of points, collinear in (u,v). A
// clipper either stalls on them (they form no convex ear) or, if
// collinear ears are allowed, emits triangles whose three corners are all
// on the bottom rim. Those have zero area in parameter space and are
// perfectly real in 3D: flat triangles lying inside the end disc, nowhere
// near the surface they claim to approximate. They cancel in pairs, which
// is why the tube's computed volume came out as exactly zero.
//
// Delaunay over boundary *and interior* points has neither problem. It
// never produces a triangle from three collinear points, it fills the
// interior with the structure a curved face needs, and the interior
// points are free to be placed wherever the curvature demands.
//
// LIMITATION: this is unconstrained. Boundary edges are respected as long
// as the region is convex or nearly so, which covers every face this part
// of the plan produces, and triangles straying outside are removed by the
// centroid test below. Genuinely non-convex faces arrive with Part C's
// booleans and want constrained Delaunay with edge recovery -- the same
// machinery Part G.3 needs for volume meshing, built once there.
typedef struct Triangle {
    int a, b, c;
    bool alive;
} Triangle;

typedef struct Triangles {
    Triangle *items;
    size_t len, cap;
} Triangles;

static Triangle triangle(int a, int b, int c) {
    Triangle t = {a, b, c, true};
    return t;
}

typedef struct DirectedEdge {
    int first, second;
} DirectedEdge;

typedef struct DirectedEdges {
    DirectedEdge *items;
    size_t len, cap;
} DirectedEdges;

// Whether point `p` lies in triangle `t`'s conflict region (its
// circumcircle, or for a ghost the open half-plane beyond its hull edge).
static bool conflicts(const CadVec2 *points, int infinity, const Triangle *t, int p) {
    const double point[2] = {points[p].x, points[p].y};
    if (t->c != infinity) {
        const double a[2] = {points[t->a].x, points[t->a].y};
        const double b[2] = {points[t->b].x, points[t->b].y};
        const double c[2] = {points[t->c].x, points[t->c].y};
        return cad_incircle(a, b, c, point) > 0;
    }
    const double a[2] = {points[t->a].x, points[t->a].y};
    const double b[2] = {points[t->b].x, points[t->b].y};
    const int side = cad_orient2d(a, b, point);
    if (side != 0) return side > 0;
    // Exactly on the hull edge's line. It belongs to this ghost only
    // if it falls within the edge, in which case the real triangle on
    // the other side conflicts too and the shared edge cancels --
    // which is what keeps a point landing on an existing edge from
    // producing a triangle of zero area.
    const double along_x = b[0] - a[0];
    const double along_y = b[1] - a[1];
    return (point[0] - a[0]) * along_x + (point[1] - a[1]) * along_y > 0.0 &&
           (point[0] - b[0]) * along_x + (point[1] - b[1]) * along_y < 0.0;
}

// Delaunay triangulation by Bowyer-Watson, with one vertex at infinity.
//
// WHY THERE IS NO SUPER-TRIANGLE. The usual way to start this algorithm
// is to wrap the points in a triangle big enough to contain them, then
// throw away everything still touching it at the end. That is wrong, and
// not by a little: what has to be contained is not the points but the
// *circumcircles*, and a triangulation's circumcircles are unbounded
// relative to its extent. A single sliver -- two points a hair apart and
// a third far away -- has a circumradius of (distance)^2 / (4 * hair),
// so no fixed multiple of the point set's size is enough. When the super
// triangle is too close, the algorithm quite correctly builds triangles
// onto it, and the final "throw away anything touching it" step then
// punches holes in the middle of the result.
//
// That is not hypothetical here. A cylinder's seam is a straight line,
// so it is sampled at its two ends, while the face's interior is gridded
// by curvature into a hundred rows. The strip between the seam and the
// first interior column is therefore spanned by slivers whose
// circumradii are a hundred times the face's own size, and a super
// triangle at twenty times the extent sat inside them. The mesh came
// apart along the seam, and -- the tell -- it came apart *more* as the
// tolerance was tightened.
//
// The fix is the standard one and has no constant to get wrong. There is
// one extra vertex, and it is at infinity. A ghost triangle (a, b, INF)
// stands for the half-plane beyond hull edge a->b; a point conflicts
// with it when it lies on the far side of that edge, which is an
// Orient2D test rather than an InCircle one. Every triangle, ghost or
// real, is stored with its own region on its left, which is what makes
// the cavity's edges cancel in pairs the same way for both.
// `out` is cleared first.
static void delaunay_triangulate(const CadVec2 *points, size_t point_count, Triangles *out) {
    array_clear(out);
    const int count = (int)point_count;
    if (count < 3) return;
    const int infinity = count;

    // Seed: the first three points that are not collinear. A point set
    // with no such triple bounds no area and has no triangulation, which
    // the caller reports as a face with no triangles.
    int second = -1;
    for (int i = 1; i < count && second < 0; ++i) {
        if (points[i].x != points[0].x || points[i].y != points[0].y) second = i;
    }
    if (second < 0) return;
    int third = -1;
    const double p0[2] = {points[0].x, points[0].y};
    const double p1[2] = {points[second].x, points[second].y};
    for (int i = second + 1; i < count && third < 0; ++i) {
        const double pi[2] = {points[i].x, points[i].y};
        if (cad_orient2d(p0, p1, pi) != 0) third = i;
    }
    if (third < 0) return;

    Triangles triangles = {NULL, 0, 0};
    Triangle seed = triangle(0, second, third);
    {
        const double a[2] = {points[seed.a].x, points[seed.a].y};
        const double b[2] = {points[seed.b].x, points[seed.b].y};
        const double c[2] = {points[seed.c].x, points[seed.c].y};
        if (cad_orient2d(a, b, c) < 0) {
            const int t = seed.b;
            seed.b = seed.c;
            seed.c = t;
        }
    }
    array_push(&triangles, seed);
    // The three ghosts, each reversed against the hull edge it covers so
    // that its own half-plane is on its left.
    array_push(&triangles, triangle(seed.b, seed.a, infinity));
    array_push(&triangles, triangle(seed.c, seed.b, infinity));
    array_push(&triangles, triangle(seed.a, seed.c, infinity));

    // Dead triangles are compacted away once they outnumber the live
    // ones. The scan below is over every entry, so leaving them in place
    // means re-reading the whole history of the triangulation at every
    // insertion; clearing them out amortises to nothing and cannot change
    // the result, since a dead triangle is skipped either way.
    size_t dead = 0;
    DirectedEdges cavity = {NULL, 0, 0};
    for (int i = 0; i < count; ++i) {
        if (i == 0 || i == second || i == third) continue;
        if (dead * 2 > triangles.len) {
            size_t kept = 0;
            for (size_t k = 0; k < triangles.len; k++) {
                if (triangles.items[k].alive) triangles.items[kept++] = triangles.items[k];
            }
            triangles.len = kept;
            dead = 0;
        }
        array_clear(&cavity);
        for (size_t k = 0; k < triangles.len; k++) {
            Triangle *t = &triangles.items[k];
            if (!t->alive || !conflicts(points, infinity, t, i)) continue;
            t->alive = false;
            ++dead;
            const DirectedEdge ab = {t->a, t->b}, bc = {t->b, t->c}, ca = {t->c, t->a};
            array_push(&cavity, ab);
            array_push(&cavity, bc);
            array_push(&cavity, ca);
        }
        // The cavity's boundary is every directed edge that appears once.
        for (size_t e = 0; e < cavity.len; ++e) {
            bool shared = false;
            for (size_t f = 0; f < cavity.len && !shared; ++f) {
                if (e == f) continue;
                if (cavity.items[e].first == cavity.items[f].second && cavity.items[e].second == cavity.items[f].first) {
                    shared = true;
                }
            }
            if (shared) continue;
            const int from = cavity.items[e].first;
            const int to = cavity.items[e].second;
            // The new triangle is (from, to, i) as a cycle; a ghost one is
            // rotated so that infinity lands last, which is where the rest
            // of this function expects to find it.
            if (from == infinity) {
                array_push(&triangles, triangle(to, i, infinity));
            } else if (to == infinity) {
                array_push(&triangles, triangle(i, from, infinity));
            } else {
                array_push(&triangles, triangle(from, to, i));
            }
        }
    }
    array_free(&cavity);

    for (size_t k = 0; k < triangles.len; k++) {
        const Triangle t = triangles.items[k];
        if (!t.alive || t.c == infinity) continue;
        array_push(out, t);
    }
    array_free(&triangles);
}

// Bridges each hole into the outer polygon with a doubled-back seam, so
// the whole face becomes one simple polygon that ear clipping can handle.
// The standard construction: find the hole's rightmost vertex, find a
// visible outer vertex, and splice. The holes are freed.
static void bridge_holes(BoundaryPoints *outer, BoundaryLoops *holes) {
    for (size_t h = 0; h < holes->len; h++) {
        BoundaryPoints *hole = &holes->items[h];
        if (hole->len < 3 || outer->len < 3) continue;
        // A hole must run opposite to the outer loop for the bridge to
        // produce a simple polygon.
        if (polygon_signed_area(hole) > 0.0) {
            for (size_t i = 0, j = hole->len; i + 1 < j; i++, j--) {
                const BoundaryPoint t = hole->items[i];
                hole->items[i] = hole->items[j - 1];
                hole->items[j - 1] = t;
            }
        }
        size_t hole_index = 0;
        for (size_t i = 1; i < hole->len; ++i) {
            if (hole->items[i].uv.x > hole->items[hole_index].uv.x) hole_index = i;
        }
        // The nearest outer vertex to the right of it. Nearest rather
        // than strictly-visible: the faces this pass builds have convex
        // or near-convex outer boundaries, and the full visibility test
        // is only needed for deeply non-convex ones, which arrive with
        // Part C's booleans.
        size_t outer_index = 0;
        double best = 1e300;
        for (size_t i = 0; i < outer->len; ++i) {
            const double distance = cad_v2_length_squared(cad_v2_sub(outer->items[i].uv, hole->items[hole_index].uv));
            if (distance < best) {
                best = distance;
                outer_index = i;
            }
        }
        BoundaryPoints merged = {NULL, 0, 0};
        for (size_t i = 0; i <= outer_index; i++) array_push(&merged, outer->items[i]);
        for (size_t i = 0; i <= hole->len; ++i) array_push(&merged, hole->items[(hole_index + i) % hole->len]);
        array_push(&merged, outer->items[outer_index]);
        for (size_t i = outer_index + 1; i < outer->len; i++) array_push(&merged, outer->items[i]);
        array_free(outer);
        *outer = merged;
    }
    for (size_t h = 0; h < holes->len; h++) array_free(&holes->items[h]);
    array_free(holes);
}

void cad_tessellation_mesh_init(CadTessellationMesh *mesh) { memset(mesh, 0, sizeof *mesh); }

#define MESH_COPY_ARRAY(dst, src)                                                    \
    do {                                                                             \
        (dst)->items = NULL;                                                         \
        (dst)->len = (dst)->cap = 0;                                                 \
        if ((src)->len > 0) {                                                        \
            array_reserve((dst), (src)->len);                                        \
            memcpy((dst)->items, (src)->items, (src)->len * sizeof *(src)->items);   \
            (dst)->len = (src)->len;                                                 \
        }                                                                            \
    } while (0)

void cad_tessellation_mesh_copy(CadTessellationMesh *dst, const CadTessellationMesh *src) {
    MESH_COPY_ARRAY(&dst->positions, &src->positions);
    MESH_COPY_ARRAY(&dst->normals, &src->normals);
    MESH_COPY_ARRAY(&dst->indices, &src->indices);
    MESH_COPY_ARRAY(&dst->triangle_face, &src->triangle_face);
}

void cad_tessellation_mesh_append(CadTessellationMesh *dst, const CadTessellationMesh *src) {
    const int base = (int)dst->positions.len;
    for (size_t i = 0; i < src->positions.len; i++) array_push(&dst->positions, src->positions.items[i]);
    for (size_t i = 0; i < src->normals.len; i++) array_push(&dst->normals, src->normals.items[i]);
    for (size_t i = 0; i < src->indices.len; i++) array_push(&dst->indices, base + src->indices.items[i]);
    for (size_t i = 0; i < src->triangle_face.len; i++) array_push(&dst->triangle_face, src->triangle_face.items[i]);
}

void cad_tessellation_mesh_free(CadTessellationMesh *mesh) {
    array_free(&mesh->positions);
    array_free(&mesh->normals);
    array_free(&mesh->indices);
    array_free(&mesh->triangle_face);
}

int cad_tessellation_mesh_vertex_count(const CadTessellationMesh *mesh) { return (int)mesh->positions.len; }
int cad_tessellation_mesh_triangle_count(const CadTessellationMesh *mesh) { return (int)(mesh->indices.len / 3); }

double cad_tessellation_mesh_signed_volume(const CadTessellationMesh *mesh) {
    // The divergence theorem on a triangle mesh: each triangle
    // contributes a tetrahedron with the origin.
    double total = 0.0;
    for (size_t t = 0; t + 2 < mesh->indices.len; t += 3) {
        const CadVec3 a = mesh->positions.items[mesh->indices.items[t]];
        const CadVec3 b = mesh->positions.items[mesh->indices.items[t + 1]];
        const CadVec3 c = mesh->positions.items[mesh->indices.items[t + 2]];
        total += cad_v3_dot(a, cad_v3_cross(b, c));
    }
    return total / 6.0;
}

static uint64_t edge_key(int a, int b) { return ((uint64_t)(uint32_t)a << 32) | (uint32_t)b; }

bool cad_tessellation_mesh_is_closed(const CadTessellationMesh *mesh) {
    // Every directed edge must appear exactly once, and its reverse
    // exactly once. A crack shows up as an unmatched edge; a flipped
    // triangle as a duplicate running the same way.
    //
    // The comparison is by *position*, not by vertex index. Each face is
    // emitted with its own range of vertices so that it can carry its own
    // normals -- two faces meeting along an edge therefore have separate
    // indices for the same point, and an index-based test would call even
    // a perfectly watertight mesh open. Welding by position is also the
    // more honest test: it asks whether the faces actually meet in space,
    // which is what watertight means.
    StrMap welded;  // the three quantised coordinates' bytes -> welded index
    strmap_init(&welded, sizeof(int));
    int *vertex_key = (int *)calloc(mesh->positions.len + 1, sizeof(int));
    // A quantisation fine enough to separate genuinely distinct points and
    // coarse enough to merge the same point arrived at from two faces.
    // Shared edge samples are bit-identical by construction, so this only
    // has to survive that, not bridge a real gap.
    const double quantum = 1e9;
    for (size_t i = 0; i < mesh->positions.len; ++i) {
        const long long key[3] = {llround(mesh->positions.items[i].x * quantum),
                                  llround(mesh->positions.items[i].y * quantum),
                                  llround(mesh->positions.items[i].z * quantum)};
        const int next = (int)strmap_len(&welded);
        bool added = false;
        int *slot = (int *)strmap_put(&welded, sv_make((const char *)key, sizeof key), &added);
        if (added) *slot = next;
        vertex_key[i] = *slot;
    }
    strmap_free(&welded);

    IntMap directed;  // edge_key(from, to) -> count
    intmap_init(&directed, sizeof(int));
    for (size_t t = 0; t + 2 < mesh->indices.len; t += 3) {
        const int v[3] = {vertex_key[mesh->indices.items[t]], vertex_key[mesh->indices.items[t + 1]],
                          vertex_key[mesh->indices.items[t + 2]]};
        // Degenerate triangles (two corners welded together) carry no
        // area and no boundary; skipping them is correct rather than
        // lenient, and they are produced deliberately at poles.
        if (v[0] == v[1] || v[1] == v[2] || v[2] == v[0]) continue;
        for (int k = 0; k < 3; ++k) ++*(int *)intmap_put(&directed, edge_key(v[k], v[(k + 1) % 3]), NULL);
    }
    free(vertex_key);
    bool closed = intmap_len(&directed) != 0;
    for (size_t i = 0; i < intmap_len(&directed) && closed; i++) {
        const uint64_t key = intmap_key_at(&directed, i);
        if (*(const int *)intmap_value_at(&directed, i) != 1) closed = false;
        const int *reverse = (const int *)intmap_get(&directed, (key >> 32) | (key << 32));
        if (reverse == NULL || *reverse != 1) closed = false;
    }
    intmap_free(&directed);
    return closed;
}

static bool tessellate_face_with_samples(const CadModel *model, CadEntityId face_id, const EdgeSampleMap *edge_samples,
                                         const CadTessellationOptions *options, CadTessellationMesh *out,
                                         Str *error) {
    const CadFace *face = cad_model_face(model, face_id);
    if (face == NULL) {
        str_set(error, SV_LIT("no such face"));
        return false;
    }
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    if (surface == NULL) {
        str_clear(error);
        str_appendf(error, "face %d has no surface", face_id);
        return false;
    }

    BoundaryPoints outer = {NULL, 0, 0};
    BoundaryLoops holes = {NULL, 0, 0};
    for (size_t l = 0; l < face->loops.len; l++) {
        const CadEntityId loop_id = face->loops.items[l];
        const CadLoop *loop = cad_model_loop(model, loop_id);
        if (loop == NULL) continue;
        BoundaryPoints boundary = {NULL, 0, 0};
        if (!build_loop_boundary(model, loop_id, edge_samples, options, &boundary, error)) {
            array_free(&boundary);
            if (loop->is_outer) {
                array_free(&outer);
                for (size_t h = 0; h < holes.len; h++) array_free(&holes.items[h]);
                array_free(&holes);
                return false;
            }
            continue;
        }
        if (loop->is_outer) {
            array_free(&outer);
            outer = boundary;
        } else {
            array_push(&holes, boundary);
        }
    }
    if (outer.len < 3) {
        str_clear(error);
        str_appendf(error, "face %d has no usable outer boundary", face_id);
        array_free(&outer);
        for (size_t h = 0; h < holes.len; h++) array_free(&holes.items[h]);
        array_free(&holes);
        return false;
    }
    bridge_holes(&outer, &holes);

    // Interior points, on a grid fine enough that each cell's 3D chord
    // error is within tolerance. The grid resolution comes from the
    // surface's own curvature rather than from a fixed number: a plane
    // needs none at all, a tightly-curved torus needs many.
    BoundaryPoints points = outer;
    // Captured before any interior point is added: the region test below
    // must use the face's actual boundary, not the augmented point set.
    BoundaryPoints boundary_polygon = {NULL, 0, 0};
    array_reserve(&boundary_polygon, points.len);
    memcpy(boundary_polygon.items, points.items, points.len * sizeof(BoundaryPoint));
    boundary_polygon.len = points.len;
    {
        CadBox3 parameter_extent = cad_box3_empty();
        for (size_t i = 0; i < points.len; i++) {
            cad_box3_expand(&parameter_extent, cad_v3(points.items[i].uv.x, points.items[i].uv.y, 0.0));
        }
        const double span_u = cad_interval_width(parameter_extent.x);
        const double span_v = cad_interval_width(parameter_extent.y);
        // Sagitta of one cell, estimated from the largest principal
        // curvature over a coarse probe of the region.
        double max_curvature = 0.0;
        for (int i = 0; i <= 4; ++i) {
            for (int j = 0; j <= 4; ++j) {
                const double u = parameter_extent.x.lo + span_u * (double)i / 4.0;
                const double v = parameter_extent.y.lo + span_v * (double)j / 4.0;
                double k1 = 0.0;
                double k2 = 0.0;
                cad_surface_principal_curvatures(surface, u, v, &k1, &k2);
                if (isfinite(k1) && max_curvature < fabs(k1)) max_curvature = fabs(k1);
            }
        }
        int cells_u = 1;
        int cells_v = 1;
        if (max_curvature > 0.0) {
            // For a cell of 3D size h on a surface of curvature k, the
            // sagitta is about k*h^2/8, so h = sqrt(8*tol/k).
            const double allowed = sqrt(8.0 * options->chord_tolerance / max_curvature);
            // Convert that 3D size back into parameter steps through the
            // metric -- the first fundamental form, which is exactly what
            // it is for.
            double e = 0.0, f = 0.0, g = 0.0;
            cad_surface_first_fundamental_form(surface, cad_interval_mid(parameter_extent.x),
                                               cad_interval_mid(parameter_extent.y), &e, &f, &g);
            const double scale_u = sqrt(1e-30 < e ? e : 1e-30);
            const double scale_v = sqrt(1e-30 < g ? g : 1e-30);
            const int cu = int_like_x86(ceil(span_u * scale_u / allowed));
            const int cv = int_like_x86(ceil(span_v * scale_v / allowed));
            cells_u = cu > 1 ? cu : 1;
            cells_v = cv > 1 ? cv : 1;
            const int root = int_like_x86(sqrt((double)options->max_triangles_per_face));
            const int limit = root > 4 ? root : 4;
            if (limit < cells_u) cells_u = limit;
            if (limit < cells_v) cells_v = limit;
        }
        for (int i = 1; i < cells_u; ++i) {
            for (int j = 1; j < cells_v; ++j) {
                const CadVec2 uv = cad_v2(parameter_extent.x.lo + span_u * (double)i / (double)cells_u,
                                          parameter_extent.y.lo + span_v * (double)j / (double)cells_v);
                // Against the *boundary*, not against `points` -- which
                // is being appended to inside this very loop, so testing
                // against it would ask whether each candidate is inside a
                // polygon that already contains the previous candidates.
                if (!point_in_polygon(uv, &boundary_polygon)) continue;
                BoundaryPoint interior;
                interior.uv = uv;
                interior.position = cad_surface_point(surface, uv.x, uv.y);
                array_push(&points, interior);
            }
        }
    }

    CadVec2 *parameter_points = (CadVec2 *)malloc((points.len + 1) * sizeof(CadVec2));
    for (size_t i = 0; i < points.len; i++) parameter_points[i] = points.items[i].uv;
    Triangles delaunay = {NULL, 0, 0};
    delaunay_triangulate(parameter_points, points.len, &delaunay);
    free(parameter_points);

    // Keep only the triangles inside the face. The boundary polygon is
    // the first `boundary_count` points, in order.
    CadInts triangles = {NULL, 0, 0};
    for (size_t k = 0; k < delaunay.len; k++) {
        const Triangle t = delaunay.items[k];
        const CadVec2 centroid = cad_v2_div(
            cad_v2_add(cad_v2_add(points.items[t.a].uv, points.items[t.b].uv), points.items[t.c].uv), 3.0);
        if (!point_in_polygon(centroid, &boundary_polygon)) continue;
        array_push(&triangles, t.a);
        array_push(&triangles, t.b);
        array_push(&triangles, t.c);
    }
    array_free(&delaunay);
    array_free(&boundary_polygon);
    if (triangles.len == 0) {
        str_clear(error);
        str_appendf(error, "face %d produced no triangles", face_id);
        array_free(&points);
        return false;
    }

    // Emit. Normals come from the *surface*, not from the triangles, so a
    // coarse tessellation of a curved face still shades smoothly -- and
    // they are flipped for a reversed face, which is the only place the
    // face's orientation reaches the output.
    const int base = cad_tessellation_mesh_vertex_count(out);
    for (size_t i = 0; i < points.len; i++) {
        array_push(&out->positions, points.items[i].position);
        CadVec3 normal = cad_surface_normal(surface, points.items[i].uv.x, points.items[i].uv.y);
        if (cad_v3_length_squared(normal) <= 0.0) normal = cad_v3(0.0, 0.0, 1.0);
        array_push(&out->normals, face->orientation == CAD_FORWARD ? normal : cad_v3_neg(normal));
    }
    array_free(&points);
    for (size_t t = 0; t + 2 < triangles.len; t += 3) {
        // A reversed face's triangles must wind the other way, or the
        // mesh's outward normal disagrees with the solid's.
        if (face->orientation == CAD_FORWARD) {
            array_push(&out->indices, base + triangles.items[t]);
            array_push(&out->indices, base + triangles.items[t + 1]);
            array_push(&out->indices, base + triangles.items[t + 2]);
        } else {
            array_push(&out->indices, base + triangles.items[t]);
            array_push(&out->indices, base + triangles.items[t + 2]);
            array_push(&out->indices, base + triangles.items[t + 1]);
        }
        array_push(&out->triangle_face, face_id);
    }
    array_free(&triangles);
    return true;
}

// Each edge tessellated once (a repeated id keeps its one entry).
static void sample_edges(const CadModel *model, const CadEntityIds *edges, const CadTessellationOptions *options,
                         EdgeSampleMap *out) {
    memset(out, 0, sizeof *out);
    intmap_init(&out->index, sizeof(size_t));
    for (size_t i = 0; i < edges->len; i++) {
        bool added = false;
        size_t *at = (size_t *)intmap_put(&out->index, (uint64_t)(int64_t)edges->items[i], &added);
        if (!added) continue;
        *at = out->len;
        array_push(out, tessellate_edge(model, edges->items[i], options));
    }
}

bool cad_tessellate_face(const CadModel *model, CadEntityId face_id, const CadTessellationOptions *options,
                         CadTessellationMesh *out, Str *error) {
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    cad_model_edges_of_face(model, face_id, &edges);
    EdgeSampleMap samples;
    sample_edges(model, &edges, options, &samples);
    array_free(&edges);
    const bool ok = tessellate_face_with_samples(model, face_id, &samples, options, out, error);
    edge_sample_map_free(&samples);
    return ok;
}

bool cad_tessellate_body(const CadModel *model, CadEntityId body_id, const CadTessellationOptions *options,
                         CadTessellationMesh *out, Str *error) {
    const CadBody *body = cad_model_body(model, body_id);
    if (body == NULL) {
        str_set(error, SV_LIT("no such body"));
        return false;
    }
    // Every edge of the body tessellated once, before any face is built.
    // This is what makes the result watertight, and it is the whole
    // reason cad_tessellate_body exists rather than a loop over
    // cad_tessellate_face.
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    CadEntityIds of_shell = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s < body->shells.len; s++) {
        array_clear(&of_shell);
        cad_model_edges_of_shell(model, body->shells.items[s], &of_shell);
        for (size_t i = 0; i < of_shell.len; i++) array_push(&edges, of_shell.items[i]);
    }
    array_free(&of_shell);
    EdgeSampleMap samples;
    sample_edges(model, &edges, options, &samples);
    array_free(&edges);

    bool ok = true;
    for (size_t s = 0; s < body->shells.len && ok; s++) {
        const CadShell *shell = cad_model_shell(model, body->shells.items[s]);
        if (shell == NULL) continue;
        for (size_t f = 0; f < shell->faces.len; f++) {
            if (!tessellate_face_with_samples(model, shell->faces.items[f], &samples, options, out, error)) {
                ok = false;
                break;
            }
        }
    }
    edge_sample_map_free(&samples);
    return ok;
}

bool cad_tessellate_model(const CadModel *model, const CadTessellationOptions *options, CadTessellationMesh *out,
                          Str *error) {
    for (size_t i = 0; i < model->bodies.len; i++) {
        if (!cad_tessellate_body(model, model->bodies.items[i].id, options, out, error)) return false;
    }
    return true;
}
