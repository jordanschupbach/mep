#include "cad_boolean.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "cad_arrangement.h"
#include "cad_pcurve.h"
#include "cad_validate.h"

// std::max / std::min, NaN handling included.
static double dmax(double a, double b) { return a < b ? b : a; }
static double dmin(double a, double b) { return b < a ? b : a; }
static int imax(int a, int b) { return a < b ? b : a; }

static CadVec2 at2(const CadCurve3 *pcurve, double t) {
    const CadVec3 p = cad_curve3_point(pcurve, t);
    return cad_v2(p.x, p.y);
}

static const CadTolerance kDefaultTolerance = CAD_TOLERANCE_INIT;

// Curve3::ClosestPoint and Surface::ClosestPoint with their default sample
// counts.
static bool curve_closest(const CadCurve3 *c, CadVec3 p, double *t) {
    return cad_curve3_closest_point(c, p, t, NULL, &kDefaultTolerance, 64);
}
static bool surface_closest(const CadSurface *s, CadVec3 p, double *u, double *v, const CadTolerance *tolerance) {
    return cad_surface_closest_point(s, p, u, v, NULL, tolerance, 24);
}

// Curves made during the operation (intersection branches, p-curves),
// freed together at the end: segments and pieces borrow them.
typedef struct CurvePool {
    CadCurve3 **items;
    size_t len, cap;
} CurvePool;

static CadCurve3 *pool_take(CurvePool *pool, CadCurve3 curve) {
    CadCurve3 *heap = xmalloc(sizeof *heap);
    *heap = curve;
    array_push(pool, heap);
    return heap;
}
static void pool_free(CurvePool *pool) {
    for (size_t i = 0; i < pool->len; ++i) {
        cad_curve3_free(pool->items[i]);
        free(pool->items[i]);
    }
    array_free(pool);
}

// A piece of curve in one face's parameter space, together with the 3D
// curve it corresponds to. Both are carried because the arrangement
// reasons in parameter space while the edges it produces must be built
// from the exact 3D geometry.
typedef struct Segment {
    const CadCurve3 *pcurve;
    double p0;
    double p1;
    const CadCurve3 *curve3d;
    double c0;
    double c1;
    bool from_intersection;
} Segment;

typedef struct Segments {
    Segment *items;
    size_t len, cap;
} Segments;

// The 3D-curve parameter matching a parameter-space parameter.
//
// The two curves were fitted independently and do not share a
// parameterization -- the same problem Part A's ToNurbs note describes --
// so the correspondence is made through geometry rather than by pairing
// parameters. Evaluate the p-curve, map it onto the surface, and invert
// that point on the 3D curve.
static bool corresponding_parameter(const Segment *segment, const CadSurface *surface, double p, double *out_c) {
    const CadVec2 uv = at2(segment->pcurve, p);
    const CadVec3 point = cad_surface_point(surface, uv.x, uv.y);
    double t = 0.0;
    if (!curve_closest(segment->curve3d, point, &t)) return false;
    *out_c = t;
    return true;
}

// Whether a surface's parameterization has a pole: a parameter-space
// boundary that collapses to a single point in space (a sphere's two
// poles, a cone's apex, any surface of revolution meeting its axis).
//
// Such a face cannot yet be cut. The arrangement works in parameter
// space, and at a pole the face's own boundary there is not a curve but a
// degenerate line that carries no p-curve segment, so the parameter
// rectangle never closes and the cycles that would bound the pieces do
// not exist. Compounding it, an intersection curve crossing the seam is
// delivered unwrapped -- a sphere cut by a plane came back spanning u
// from pi/2 to pi/2 + 2*pi, half of it outside the face's own domain.
//
// Both are fixable, and neither is a small fix, so the case is detected
// and refused here rather than discovered as an unexplained invalid
// result several steps later.
static bool has_parameter_pole(const CadSurface *surface) {
    double u0 = 0.0;
    double u1 = 0.0;
    double v0 = 0.0;
    double v1 = 0.0;
    cad_surface_domain(surface, &u0, &u1, &v0, &v1);
    const double scale = dmax(1e-12, cad_v3_length(cad_surface_point(surface, u0, v0)) + (u1 - u0) + (v1 - v0));
    enum { kSamples = 5 };
    CadVec3s ders = {NULL, 0, 0};
    bool pole = false;
    for (int edge = 0; edge < 4 && !pole; ++edge) {
        for (int i = 0; i <= kSamples; ++i) {
            const double f = (double)i / (double)kSamples;
            const double u = (edge < 2) ? u0 + f * (u1 - u0) : (edge == 2 ? u0 : u1);
            const double v = (edge < 2) ? (edge == 0 ? v0 : v1) : v0 + f * (v1 - v0);
            cad_surface_derivatives(surface, u, v, 1, &ders);
            if (ders.len < 4) continue;
            // ders[k * 2 + l] is the (k in u, l in v) partial.
            if (cad_v3_length(cad_v3_cross(ders.items[2], ders.items[1])) <= scale * 1e-9) {
                pole = true;
                break;
            }
        }
    }
    array_free(&ders);
    return pole;
}

// --- Copying a body ----------------------------------------------------

typedef struct CopyState {
    const CadModel *src;
    CadModel *out;
    IntMap vertex_map;  // source vertex id -> output id
    IntMap edge_map;
} CopyState;

static uint64_t id_key(CadEntityId id) { return (uint64_t)(int64_t)id; }

static CadEntityId copy_vertex(CopyState *s, CadEntityId v) {
    const CadEntityId *found = intmap_get(&s->vertex_map, id_key(v));
    if (found != NULL) return *found;
    const CadVertex *vertex = cad_model_vertex(s->src, v);
    const CadEntityId id = vertex != NULL ? cad_model_add_vertex(s->out, vertex->point, vertex->tolerance)
                                          : CAD_NO_ENTITY;
    *(CadEntityId *)intmap_put(&s->vertex_map, id_key(v), NULL) = id;
    return id;
}

static CadEntityId copy_edge(CopyState *s, CadEntityId e) {
    const CadEntityId *found = intmap_get(&s->edge_map, id_key(e));
    if (found != NULL) return *found;
    const CadEdge *edge = cad_model_edge(s->src, e);
    CadEntityId id = CAD_NO_ENTITY;
    if (edge != NULL) {
        const CadCurve3 *curve = cad_model_curve_at(s->src, edge->curve);
        if (curve != NULL) {
            CadCurve3 clone = {0};  // the copy frees what it replaces, so start empty
            memset(&clone, 0, sizeof clone);  // the copy frees what it overwrites
            cad_curve3_copy(&clone, curve);
            const int index = cad_model_add_curve(s->out, clone);
            // `edge` points into the source, which is not `out`, so it
            // stays valid. Start vertex first, as clang (the tree's
            // compiler) evaluated HEAD's two unsequenced arguments.
            const CadEntityId v0 = copy_vertex(s, edge->start_vertex);
            const CadEntityId v1 = copy_vertex(s, edge->end_vertex);
            id = cad_model_add_edge(s->out, index, v0, v1, edge->t_start, edge->t_end, edge->tolerance);
        }
    }
    *(CadEntityId *)intmap_put(&s->edge_map, id_key(e), NULL) = id;
    return id;
}

// A deep copy of one body into another model, optionally with every
// face's orientation flipped and the shell marked as bounding a void.
// Needed by the containment shortcuts: when neither solid cuts the other,
// the answer is one of the inputs, possibly turned inside out to become a
// cavity in the other.
static CadEntityId copy_body(const CadModel *src, CadEntityId body_id, CadModel *out, bool reverse, bool as_void,
                             const char *name) {
    const CadBody *body = cad_model_body(src, body_id);
    if (body == NULL) return CAD_NO_ENTITY;
    CopyState s;
    s.src = src;
    s.out = out;
    intmap_init(&s.vertex_map, sizeof(CadEntityId));
    intmap_init(&s.edge_map, sizeof(CadEntityId));
    CadEntityIds out_shells = CAD_ENTITY_IDS_INIT;
    CadEntityIds out_faces = CAD_ENTITY_IDS_INIT;
    CadEntityIds out_loops = CAD_ENTITY_IDS_INIT;
    CadEntityIds out_coedges = CAD_ENTITY_IDS_INIT;
    for (size_t si = 0; si < body->shells.len; ++si) {
        const CadShell *shell = cad_model_shell(src, body->shells.items[si]);
        if (shell == NULL) continue;
        array_clear(&out_faces);
        for (size_t fi = 0; fi < shell->faces.len; ++fi) {
            const CadFace *face = cad_model_face(src, shell->faces.items[fi]);
            const CadSurface *surface = cad_model_surface_at(src, face != NULL ? face->surface : -1);
            if (face == NULL || surface == NULL) continue;
            array_clear(&out_loops);
            for (size_t li = 0; li < face->loops.len; ++li) {
                const CadLoop *loop = cad_model_loop(src, face->loops.items[li]);
                if (loop == NULL) continue;
                array_clear(&out_coedges);
                for (size_t ci = 0; ci < loop->coedges.len; ++ci) {
                    const CadCoEdge *coedge = cad_model_coedge(src, loop->coedges.items[ci]);
                    if (coedge == NULL) continue;
                    const CadEntityId edge = copy_edge(&s, coedge->edge);
                    array_push(&out_coedges, cad_model_add_coedge(out, edge, coedge->orientation, -1));
                }
                array_push(&out_loops, cad_model_add_loop(out, out_coedges.items, out_coedges.len, loop->is_outer));
            }
            CadSurface clone = {0};  // the copy frees what it replaces, so start empty
            memset(&clone, 0, sizeof clone);  // the copy frees what it overwrites
            cad_surface_copy(&clone, surface);
            const int index = cad_model_add_surface(out, clone);
            const CadOrientation orientation = reverse ? cad_orientation_flip(face->orientation) : face->orientation;
            array_push(&out_faces,
                       cad_model_add_face(out, index, orientation, out_loops.items, out_loops.len, str_cstr(&face->name),
                                          face->tolerance));
        }
        array_push(&out_shells, cad_model_add_shell(out, out_faces.items, out_faces.len,
                                                    as_void ? false : shell->is_outer));
    }
    const CadEntityId id = cad_model_add_body(out, out_shells.items, out_shells.len, name);
    array_free(&out_shells);
    array_free(&out_faces);
    array_free(&out_loops);
    array_free(&out_coedges);
    intmap_free(&s.vertex_map);
    intmap_free(&s.edge_map);
    return id;
}

// A point on a body's boundary, used only to ask where that body sits
// relative to another one.
static CadVec3 point_on_body(const CadModel *model, const CadEntityIds *faces) {
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    for (size_t i = 0; i < faces->len; ++i) {
        cad_model_edges_of_face(model, faces->items[i], &edges);
        if (edges.len > 0) {
            const CadVec3 p = cad_model_edge_start_point(model, edges.items[0]);
            array_free(&edges);
            return p;
        }
    }
    array_free(&edges);
    return cad_v3(0.0, 0.0, 0.0);
}

// --- Seams -------------------------------------------------------------

typedef struct Range {
    double first, second;
} Range;

typedef struct Ranges {
    Range *items;
    size_t len, cap;
} Ranges;

static double unwrap(double value, double reference, double period) {
    if (period <= 0.0) return value;
    return value - period * round((value - reference) / period);
}

// Which copy of the parameter rectangle a point has landed in. It
// changes by one exactly when the curve crosses a seam.
typedef struct Band {
    long long u, v;
} Band;

static Band band_of(double u, double v, double u_lo, double v_lo, double period_u, double period_v) {
    Band b;
    b.u = period_u > 0.0 ? (long long)floor((u - u_lo) / period_u) : 0;
    b.v = period_v > 0.0 ? (long long)floor((v - v_lo) / period_v) : 0;
    return b;
}
static bool same_band(Band a, Band b) { return a.u == b.u && a.v == b.v; }

// Where an intersection curve crosses the seam of a periodic face, as a
// list of sub-ranges of its own parameter (replacing `out`'s contents).
//
// A cylinder's parameter space is a rectangle with its two vertical edges
// glued, and a curve that runs all the way round crosses that glue. Its
// p-curve is built by projecting and unwrapping for continuity (Part
// C.1's cad_build_pcurve_on_surface), which is right -- a p-curve that
// jumped by a full turn in the middle would be useless -- but it means
// the curve comes back running outside the surface's stated domain. The
// arrangement then cannot see that it meets the face's own seam edges,
// the face comes out uncut, and the boolean quietly returns the solid
// unchanged.
//
// cad_make_cylinder's tube never showed this because the analytic plane/
// cylinder intersection happens to build its circle on the cylinder's own
// frame, so the p-curve starts exactly at the seam and runs exactly to
// it. A tube built by extruding a sketched circle has no reason to line
// up that way, and does not.
static void seam_split_ranges(const CadSurface *surface, const CadCurve3 *curve, double t0, double t1,
                              const CadIntersectOptions *options, Ranges *out) {
    array_clear(out);
    const Range whole = {t0, t1};
    array_push(out, whole);
    double u_lo = 0.0;
    double u_hi = 0.0;
    double v_lo = 0.0;
    double v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    const double period_u = cad_surface_is_closed_u(surface, &options->tolerance) ? (u_hi - u_lo) : 0.0;
    const double period_v = cad_surface_is_closed_v(surface, &options->tolerance) ? (v_hi - v_lo) : 0.0;
    if (period_u <= 0.0 && period_v <= 0.0) return;

    const int samples = imax(64, options->samples);
    CadDoubles parameters = {NULL, 0, 0};
    CadVec2s unwrapped = {NULL, 0, 0};
    CadDoubles cuts = {NULL, 0, 0};
    CadVec2 previous = {0.0, 0.0};
    bool have_previous = false;
    for (int i = 0; i <= samples; ++i) {
        const double t = t0 + (t1 - t0) * (double)i / (double)samples;
        double u = 0.0;
        double v = 0.0;
        if (!surface_closest(surface, cad_curve3_point(curve, t), &u, &v, &options->tolerance)) goto done;
        if (have_previous) {
            u = unwrap(u, previous.x, period_u);
            v = unwrap(v, previous.y, period_v);
        }
        previous = cad_v2(u, v);
        have_previous = true;
        array_push(&parameters, t);
        array_push(&unwrapped, previous);
    }

    for (size_t i = 1; i < unwrapped.len; ++i) {
        const Band start_band =
            band_of(unwrapped.items[i - 1].x, unwrapped.items[i - 1].y, u_lo, v_lo, period_u, period_v);
        if (same_band(start_band, band_of(unwrapped.items[i].x, unwrapped.items[i].y, u_lo, v_lo, period_u, period_v)))
            continue;
        // Bisect for the crossing, so the two pieces meet on the seam
        // rather than a sample interval either side of it.
        double inside = parameters.items[i - 1];
        double outside = parameters.items[i];
        for (int step = 0; step < 50; ++step) {
            const double middle = 0.5 * (inside + outside);
            double u = 0.0;
            double v = 0.0;
            if (!surface_closest(surface, cad_curve3_point(curve, middle), &u, &v, &options->tolerance)) break;
            u = unwrap(u, unwrapped.items[i - 1].x, period_u);
            v = unwrap(v, unwrapped.items[i - 1].y, period_v);
            if (same_band(band_of(u, v, u_lo, v_lo, period_u, period_v), start_band)) {
                inside = middle;
            } else {
                outside = middle;
            }
        }
        array_push(&cuts, 0.5 * (inside + outside));
    }
    if (cuts.len == 0) goto done;

    array_clear(out);
    double from = t0;
    for (size_t i = 0; i < cuts.len; ++i) {
        const double cut = cuts.items[i];
        if (fabs(cut - from) > fabs(t1 - t0) * 1e-9) {
            const Range r = {from, cut};
            array_push(out, r);
        }
        from = cut;
    }
    if (fabs(t1 - from) > fabs(t1 - t0) * 1e-9) {
        const Range r = {from, t1};
        array_push(out, r);
    }
done:
    array_free(&parameters);
    array_free(&unwrapped);
    array_free(&cuts);
}

// Moves a p-curve into the surface's own parameter rectangle: the curve
// itself, or a moved copy added to the pool.
//
// A curve cut at the seam produces one piece either side, and the second
// of them is unwrapped from wherever cad_surface_closest_point happened
// to land its first sample -- which at the seam is genuinely ambiguous,
// and comes back as the copy of the rectangle next door about half the
// time. The piece is then perfectly shaped and in the wrong place: it
// does not meet the face's boundary, the arrangement drops it for having
// nothing to connect to, and the face comes out uncut with no error
// anywhere.
static const CadCurve3 *shift_into_domain(const CadSurface *surface, const CadCurve3 *pcurve,
                                          const CadIntersectOptions *options, CurvePool *pool) {
    double u_lo = 0.0;
    double u_hi = 0.0;
    double v_lo = 0.0;
    double v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    const double period_u = cad_surface_is_closed_u(surface, &options->tolerance) ? (u_hi - u_lo) : 0.0;
    const double period_v = cad_surface_is_closed_v(surface, &options->tolerance) ? (v_hi - v_lo) : 0.0;
    if (period_u <= 0.0 && period_v <= 0.0) return pcurve;
    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(pcurve, &lo, &hi);
    // Judged by the middle of the piece rather than an end: an end can sit
    // exactly on the seam, where which side it belongs to is the very
    // question being asked.
    const CadVec3 middle = cad_curve3_point(pcurve, 0.5 * (lo + hi));
    double shift_u = 0.0;
    double shift_v = 0.0;
    if (period_u > 0.0) shift_u = -period_u * round((middle.x - 0.5 * (u_lo + u_hi)) / period_u);
    if (period_v > 0.0) shift_v = -period_v * round((middle.y - 0.5 * (v_lo + v_hi)) / period_v);
    if (shift_u == 0.0 && shift_v == 0.0) return pcurve;
    CadCurve3 moved = {0};  // the copy frees what it replaces, so start empty
    memset(&moved, 0, sizeof moved);  // the copy frees what it overwrites
    cad_curve3_copy(&moved, pcurve);
    const CadMat4 translation = cad_mat4_translation(cad_v3(shift_u, shift_v, 0.0));
    cad_curve3_transform(&moved, &translation);
    return pool_take(pool, moved);
}

// --- Pieces ------------------------------------------------------------

typedef struct SegmentLists {
    Segments *items;
    size_t len, cap;
} SegmentLists;

// One piece a face falls into: the surface it lies on, its outer cycle,
// and any cycles bounding holes in it.
typedef struct FacePiece {
    const CadSurface *surface;
    CadOrientation orientation;
    Segments outer;
    SegmentLists holes;
    // Several points in the piece's interior, deepest first. Classifying
    // takes the first that is not on the other solid's boundary.
    CadVec3s sample_points;
    bool from_a;
    const char *name;  // borrowed from the input face
} FacePiece;

typedef struct FacePieces {
    FacePiece *items;
    size_t len, cap;
} FacePieces;

static void segment_lists_free(SegmentLists *lists) {
    for (size_t i = 0; i < lists->len; ++i) array_free(&lists->items[i]);
    array_free(lists);
}

static void piece_free(FacePiece *piece) {
    array_free(&piece->outer);
    segment_lists_free(&piece->holes);
    array_free(&piece->sample_points);
}

// An intersection curve trimmed to a run lying on both faces.
typedef struct CurveOnFaces {
    const CadCurve3 *curve;
    double t0;
    double t1;
    CadEntityId face_a;
    CadEntityId face_b;
} CurveOnFaces;

typedef struct CurvesOnFaces {
    CurveOnFaces *items;
    size_t len, cap;
} CurvesOnFaces;

// What the branch walk needs to ask whether a point is on both faces.
typedef struct BranchWalk {
    const CadCurve3 *curve;
    const CadSurface *surface_a;
    const CadSurface *surface_b;
    const CadModel *a_model;
    const CadModel *b_model;
    CadEntityId fa;
    CadEntityId fb;
    const CadTolerance *tolerance;
} BranchWalk;

// On a face means on its surface *and* inside its boundary -- and the
// first half has to be checked. cad_surface_closest_point clamps to the
// surface's parameter range rather than failing, so a point beyond a
// surface's own extent comes back sitting on that extent's edge, which
// the point-in-face test then decides by round-off. A surface trimmed to
// exactly its face -- which an extruded side face is -- makes that the
// common case rather than the exotic one, and the branch gets trimmed to
// a run that was never on the face at all.
static bool lands_on(const BranchWalk *w, const CadSurface *surface, const CadModel *model, CadEntityId face,
                     CadVec3 p) {
    double u = 0.0;
    double v = 0.0;
    if (!surface_closest(surface, p, &u, &v, w->tolerance)) return false;
    if (!cad_tol_same_point3(w->tolerance, cad_surface_point(surface, u, v), p)) return false;
    return cad_point_in_face(model, face, u, v);
}

static bool on_both(const BranchWalk *w, double t) {
    const CadVec3 p = cad_curve3_point(w->curve, t);
    return lands_on(w, w->surface_a, w->a_model, w->fa, p) && lands_on(w, w->surface_b, w->b_model, w->fb, p);
}

// The parameter of the transition between an inside and an outside
// sample, to the curve's own tolerance.
static double bisect(const BranchWalk *w, double inside, double outside) {
    for (int step = 0; step < 60; ++step) {
        const double middle = 0.5 * (inside + outside);
        if (cad_v3_length(cad_v3_sub(cad_curve3_point(w->curve, inside), cad_curve3_point(w->curve, outside))) <=
            w->tolerance->linear * 0.01) {
            break;
        }
        if (on_both(w, middle)) {
            inside = middle;
        } else {
            outside = middle;
        }
    }
    return inside;
}

static void faces_of(const CadModel *model, const CadBody *body, CadEntityIds *faces) {
    for (size_t i = 0; i < body->shells.len; ++i) {
        const CadShell *shell = cad_model_shell(model, body->shells.items[i]);
        if (shell == NULL) continue;
        for (size_t k = 0; k < shell->faces.len; ++k) array_push(faces, shell->faces.items[k]);
    }
}

// Refuse a pole before doing any work, with a message that says what is
// wrong -- see has_parameter_pole for why these faces cannot be cut.
static bool check_poles(const CadModel *model, const CadEntityIds *faces, const char *which,
                        CadBooleanReport *report) {
    for (size_t i = 0; i < faces->len; ++i) {
        const CadFace *face = cad_model_face(model, faces->items[i]);
        const CadSurface *surface = cad_model_surface_at(model, face != NULL ? face->surface : -1);
        if (surface != NULL && has_parameter_pole(surface)) {
            str_clear(&report->error);
            str_appendf(&report->error,
                        "the %s solid has a face whose parameterization has a pole (a sphere's poles, a "
                        "cone's apex, a revolution meeting its axis); cutting such a face is not "
                        "implemented -- see cad_boolean.h",
                        which);
            return false;
        }
    }
    return true;
}

static void set_error(CadBooleanReport *report, const char *message) {
    str_clear(&report->error);
    str_append_cstr(&report->error, message);
}

// Turning one cycle back into 3D segments. The arrangement split the
// p-curves wherever they crossed, and each piece's 3D parameter range has
// to be recovered from its new parameter-space range -- the two curves
// were fitted independently and do not share a parameterization, so the
// correspondence goes through geometry.
static bool rebuild_cycle(const CadArrangement *arrangement, int cycle, const Segments *segments,
                          const CadSurface *surface, Segments *out) {
    CadArrangementSegments pieces = {NULL, 0, 0};
    cad_arrangement_cycle_segments(arrangement, cycle, &pieces);
    bool ok = true;
    for (size_t i = 0; i < pieces.len && ok; ++i) {
        const CadArrangementSegment *piece = &pieces.items[i];
        if (piece->tag < 0 || (size_t)piece->tag >= segments->len) {
            ok = false;
            break;
        }
        Segment segment = segments->items[(size_t)piece->tag];
        segment.p0 = piece->t0;
        segment.p1 = piece->t1;
        // Walked along the piece rather than read off its two ends.
        //
        // Inverting a point on a *closed* curve is ambiguous at its seam:
        // the start of the circle and its end are the same place, and
        // cad_curve3_closest_point may answer with either parameter.
        // Taking each end on its own therefore produces, about half the
        // time, a range that runs the long way round -- a quarter of a
        // rim came back claiming to be the other three quarters, so two
        // faces of one hole claimed the same edge and a third edge went
        // unused. Following the piece through its middle settles it, and
        // the result is then slid back into the curve's own domain, since
        // a range shifted by a whole turn describes the same arc but would
        // not match the other face's copy of it.
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(segment.curve3d, &lo, &hi);
        const bool closed =
            cad_v3_length(cad_v3_sub(cad_curve3_point(segment.curve3d, lo), cad_curve3_point(segment.curve3d, hi))) <=
            1e-9;
        const double period = closed ? (hi - lo) : 0.0;
        enum { kWalk = 8 };
        double previous = 0.0;
        double first = 0.0;
        double last = 0.0;
        for (int k = 0; k <= kWalk; ++k) {
            const double at = segment.p0 + (segment.p1 - segment.p0) * (double)k / (double)kWalk;
            double value = 0.0;
            if (!corresponding_parameter(&segment, surface, at, &value)) {
                ok = false;
                break;
            }
            if (k > 0 && period > 0.0) {
                value -= period * round((value - previous) / period);
            }
            previous = value;
            if (k == 0) first = value;
            last = value;
        }
        if (!ok) break;
        if (period > 0.0) {
            const double shift = period * floor((dmin(first, last) - lo) / period);
            first -= shift;
            last -= shift;
        }
        segment.c0 = first;
        segment.c1 = last;
        array_push(out, segment);
    }
    array_free(&pieces);
    return ok;
}

typedef struct ImprintContext {
    const CurvesOnFaces *curves;
    const CadBooleanOptions *options;
    CurvePool *pool;
    FacePieces *pieces;
} ImprintContext;

static void add_segment(CadArrangement *arrangement, Segments *segments, const Segment *segment) {
    CadArrangementSegment entry;
    entry.curve = segment->pcurve;
    entry.t0 = segment->p0;
    entry.t1 = segment->p1;
    entry.tag = (int)segments->len;
    array_push(segments, *segment);
    cad_arrangement_add_segment(arrangement, &entry);
}

static void imprint_face(const ImprintContext *ctx, const CadModel *model, CadEntityId face_id, bool from_a) {
    const CadBooleanOptions *options = ctx->options;
    const CadFace *face = cad_model_face(model, face_id);
    if (face == NULL) return;
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    if (surface == NULL) return;

    // Every segment this face's arrangement will work on, kept here so a
    // region's boundary can be traced back to the 3D geometry it came
    // from. The arrangement itself reasons only in parameter space and
    // carries the index as a tag.
    Segments segments = {NULL, 0, 0};
    CadArrangement arrangement;
    cad_arrangement_init(&arrangement);
    // The face's own boundary.
    for (size_t li = 0; li < face->loops.len; ++li) {
        const CadLoop *loop = cad_model_loop(model, face->loops.items[li]);
        if (loop == NULL) continue;
        for (size_t ci = 0; ci < loop->coedges.len; ++ci) {
            const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[ci]);
            if (coedge == NULL) continue;
            const CadCurve3 *pcurve = cad_model_pcurve_at(model, coedge->pcurve);
            const CadEdge *edge = cad_model_edge(model, coedge->edge);
            if (pcurve == NULL || edge == NULL) continue;
            const CadCurve3 *curve = cad_model_curve_at(model, edge->curve);
            if (curve == NULL) continue;
            Segment segment;
            double lo = 0.0;
            double hi = 0.0;
            cad_curve3_domain(pcurve, &lo, &hi);
            segment.pcurve = pcurve;
            segment.p0 = lo;
            segment.p1 = hi;
            segment.curve3d = curve;
            segment.c0 = edge->t_start;
            segment.c1 = edge->t_end;
            segment.from_intersection = false;
            add_segment(&arrangement, &segments, &segment);
        }
    }
    // The intersection curves that land on this face.
    Ranges ranges = {NULL, 0, 0};
    for (size_t ei = 0; ei < ctx->curves->len; ++ei) {
        const CurveOnFaces *entry = &ctx->curves->items[ei];
        if ((from_a ? entry->face_a : entry->face_b) != face_id) continue;
        // Cut at the face's seam first, so that no piece has to be
        // described by a p-curve running outside the surface's own
        // parameter rectangle.
        seam_split_ranges(surface, entry->curve, entry->t0, entry->t1, &options->intersect, &ranges);
        for (size_t ri = 0; ri < ranges.len; ++ri) {
            const Range range = ranges.items[ri];
            CadCurve3 built;
            if (!cad_build_pcurve_on_surface(surface, entry->curve, range.first, range.second, &options->intersect,
                                             &built)) {
                continue;
            }
            const CadCurve3 *pcurve = shift_into_domain(surface, pool_take(ctx->pool, built), &options->intersect,
                                                        ctx->pool);
            Segment segment;
            double lo = 0.0;
            double hi = 0.0;
            cad_curve3_domain(pcurve, &lo, &hi);
            segment.pcurve = pcurve;
            segment.p0 = lo;
            segment.p1 = hi;
            segment.curve3d = entry->curve;
            segment.c0 = range.first;
            segment.c1 = range.second;
            segment.from_intersection = true;
            add_segment(&arrangement, &segments, &segment);
        }
    }
    array_free(&ranges);
    if (!cad_arrangement_build(&arrangement, options->curve_samples)) {
        if (getenv("MEP_BOOL_DEBUG")) fprintf(stderr, "    BUILD FAILED\n");
        cad_arrangement_free(&arrangement);
        array_free(&segments);
        return;
    }

    CadArrangementRegions regions = {NULL, 0, 0};
    cad_arrangement_regions(&arrangement, 4, &regions);
    for (size_t gi = 0; gi < regions.len; ++gi) {
        const CadArrangementRegion *region = &regions.items[gi];
        const CadVec2s *interiors = &region->interior;
        const CadVec2 interior = interiors->items[0];
        // Regions of the arrangement that fall outside the original face
        // are discarded -- they are artefacts of cutting, not parts of the
        // solid.
        if (!cad_point_in_face(model, face_id, interior.x, interior.y)) {
            continue;
        }
        FacePiece piece;
        memset(&piece, 0, sizeof piece);
        if (!rebuild_cycle(&arrangement, region->outer_cycle, &segments, surface, &piece.outer)) {
            piece_free(&piece);
            continue;
        }
        bool holes_ok = true;
        for (size_t hi = 0; hi < region->hole_cycles.len; ++hi) {
            Segments hole_out = {NULL, 0, 0};
            if (!rebuild_cycle(&arrangement, region->hole_cycles.items[hi], &segments, surface, &hole_out)) {
                array_free(&hole_out);
                holes_ok = false;
                break;
            }
            array_push(&piece.holes, hole_out);
        }
        if (!holes_ok) {
            piece_free(&piece);
            continue;
        }

        piece.surface = surface;
        piece.orientation = face->orientation;
        for (size_t k = 0; k < interiors->len; ++k) {
            const CadVec2 uv = interiors->items[k];
            if (!cad_point_in_face(model, face_id, uv.x, uv.y)) continue;
            array_push(&piece.sample_points, cad_surface_point(surface, uv.x, uv.y));
        }
        piece.from_a = from_a;
        piece.name = str_cstr(&face->name);
        array_push(ctx->pieces, piece);
    }
    cad_arrangement_regions_free(&regions);
    cad_arrangement_free(&arrangement);
    array_free(&segments);
}

// --- Harmonising the splits ---------------------------------------------

static int compare_doubles(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const double x = *(const double *)a;
    const double y = *(const double *)b;
    return x < y ? -1 : (y < x ? 1 : 0);
}

static uint64_t curve_key(const CadCurve3 *curve) { return (uint64_t)(uintptr_t)curve; }

static CadDoubles *breaks_of(IntMap *breaks, const CadCurve3 *curve) {
    bool added = false;
    CadDoubles *list = intmap_put(breaks, curve_key(curve), &added);
    if (added) memset(list, 0, sizeof *list);
    return list;
}

static void gather(IntMap *breaks, const Segments *loop) {
    for (size_t i = 0; i < loop->len; ++i) {
        const Segment *segment = &loop->items[i];
        CadDoubles *list = breaks_of(breaks, segment->curve3d);
        array_push(list, segment->c0);
        array_push(list, segment->c1);
    }
}

static void resplit(IntMap *breaks, Segments *loop, double merge_distance) {
    Segments rebuilt = {NULL, 0, 0};
    CadDoubles cuts = {NULL, 0, 0};
    for (size_t si = 0; si < loop->len; ++si) {
        const Segment *segment = &loop->items[si];
        const CadCurve3 *curve = segment->curve3d;
        const CadDoubles *list = breaks_of(breaks, curve);
        const double lo = dmin(segment->c0, segment->c1);
        const double hi = dmax(segment->c0, segment->c1);
        const CadVec3 lo_point = cad_curve3_point(curve, lo);
        const CadVec3 hi_point = cad_curve3_point(curve, hi);
        array_clear(&cuts);
        array_push(&cuts, lo);
        for (size_t i = 0; i < list->len; ++i) {
            const double t = list->items[i];
            if (t <= lo || t >= hi) continue;
            const CadVec3 point = cad_curve3_point(curve, t);
            if (cad_v3_length(cad_v3_sub(point, lo_point)) <= merge_distance) continue;
            if (cad_v3_length(cad_v3_sub(point, hi_point)) <= merge_distance) continue;
            array_push(&cuts, t);
        }
        array_push(&cuts, hi);
        if (cuts.len == 2) {
            array_push(&rebuilt, *segment);
            continue;
        }
        // The segment runs c0 -> c1, which may descend; the cuts were
        // gathered ascending, so they are walked the way the segment goes.
        // The p-curve range is carried along proportionally -- it is only
        // the arrangement's input and is not read again after this, but
        // leaving it describing the whole span would make the struct lie.
        const bool ascending = segment->c1 >= segment->c0;
        for (size_t i = 0; i + 1 < cuts.len; ++i) {
            const size_t k = ascending ? i : cuts.len - 2 - i;
            Segment part = *segment;
            part.c0 = ascending ? cuts.items[k] : cuts.items[k + 1];
            part.c1 = ascending ? cuts.items[k + 1] : cuts.items[k];
            const double f0 = (part.c0 - segment->c0) / (segment->c1 - segment->c0);
            const double f1 = (part.c1 - segment->c0) / (segment->c1 - segment->c0);
            part.p0 = segment->p0 + f0 * (segment->p1 - segment->p0);
            part.p1 = segment->p0 + f1 * (segment->p1 - segment->p0);
            array_push(&rebuilt, part);
        }
    }
    array_free(&cuts);
    array_free(loop);
    *loop = rebuilt;
}

// Both faces along an intersection curve carry segments of the *same*
// curve, but not necessarily the same segments of it. A cylinder's
// lateral face has a seam, so the circle where it meets a plane arrives
// there as two arcs, while on the plane it is one closed curve. The
// stitch matches edges by their endpoints, so those two descriptions of
// one edge never meet: every edge on both faces comes out used once, and
// the shell is open along the whole circle.
//
// The fix is to make every piece agree on where the curve is cut. Each
// parameter at which any piece breaks the curve becomes a break for all
// of them, so the two faces describe the seam-split circle the same way
// and the existing endpoint match finds it.
static void harmonise_splits(FacePieces *kept, const CadBooleanOptions *options) {
    IntMap breaks;  // curve -> CadDoubles of break parameters
    intmap_init(&breaks, sizeof(CadDoubles));
    for (size_t i = 0; i < kept->len; ++i) {
        gather(&breaks, &kept->items[i].outer);
        for (size_t h = 0; h < kept->items[i].holes.len; ++h) gather(&breaks, &kept->items[i].holes.items[h]);
    }
    // Breakpoints are merged by *distance in space*, not by closeness in
    // parameter. The same corner is computed independently on each of the
    // two faces that meet there, and the two answers agree to a
    // tolerance, not to the last bit -- a parameter-space epsilon tight
    // enough to be meaningful therefore leaves the two as distinct
    // breaks, and the segment between them becomes a sliver a few
    // nanometres long that exists on one face and not the other. The
    // shell is then open along it, which is how six edges of a box/box
    // union came out used once.
    const double merge_distance = dmax(1e-12, options->tolerance.linear);
    for (size_t e = 0; e < intmap_len(&breaks); ++e) {
        const CadCurve3 *curve = (const CadCurve3 *)(uintptr_t)intmap_key_at(&breaks, e);
        CadDoubles *list = intmap_value_at(&breaks, e);
        sort_like_std(list->items, list->len, sizeof(double), compare_doubles, NULL);
        CadDoubles unique = {NULL, 0, 0};
        for (size_t i = 0; i < list->len; ++i) {
            const double t = list->items[i];
            if (unique.len == 0 ||
                cad_v3_length(cad_v3_sub(cad_curve3_point(curve, t), cad_curve3_point(curve, array_last(&unique)))) >
                    merge_distance) {
                array_push(&unique, t);
            }
        }
        array_free(list);
        *list = unique;
    }
    for (size_t i = 0; i < kept->len; ++i) {
        resplit(&breaks, &kept->items[i].outer, merge_distance);
        for (size_t h = 0; h < kept->items[i].holes.len; ++h)
            resplit(&breaks, &kept->items[i].holes.items[h], merge_distance);
    }
    for (size_t e = 0; e < intmap_len(&breaks); ++e) array_free((CadDoubles *)intmap_value_at(&breaks, e));
    intmap_free(&breaks);
}

// --- Stitching ----------------------------------------------------------

typedef struct QPoint {
    long long x, y, z;
} QPoint;

typedef struct EdgeKey {
    QPoint a, b, mid;
} EdgeKey;

static int qpoint_compare(QPoint p, QPoint q) {
    if (p.x != q.x) return p.x < q.x ? -1 : 1;
    if (p.y != q.y) return p.y < q.y ? -1 : 1;
    if (p.z != q.z) return p.z < q.z ? -1 : 1;
    return 0;
}

typedef struct Stitch {
    CadModel *out;
    const CadBooleanOptions *options;
    double q;
    StrMap vertex_map;  // QPoint bytes -> vertex id
    StrMap edge_map;    // EdgeKey bytes -> edge id
} Stitch;

static QPoint quantize(const Stitch *s, CadVec3 p) {
    QPoint k;
    k.x = llround(p.x * s->q);
    k.y = llround(p.y * s->q);
    k.z = llround(p.z * s->q);
    return k;
}

static CadEntityId vertex_for(Stitch *s, CadVec3 p) {
    const QPoint key = quantize(s, p);
    const StrView k = sv_make((const char *)&key, sizeof key);
    const CadEntityId *found = strmap_get(&s->vertex_map, k);
    if (found != NULL) return *found;
    const CadEntityId id = cad_model_add_vertex(s->out, p, s->options->tolerance.linear);
    *(CadEntityId *)strmap_put(&s->vertex_map, k, NULL) = id;
    return id;
}

static CadEntityId build_loop(Stitch *s, const Segments *segments, bool is_outer) {
    CadModel *out = s->out;
    const CadBooleanOptions *options = s->options;
    CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
    for (size_t i = 0; i < segments->len; ++i) {
        const Segment *segment = &segments->items[i];
        const CadVec3 start = cad_curve3_point(segment->curve3d, segment->c0);
        const CadVec3 end = cad_curve3_point(segment->curve3d, segment->c1);
        const CadVec3 middle = cad_curve3_point(segment->curve3d, 0.5 * (segment->c0 + segment->c1));
        EdgeKey key;
        memset(&key, 0, sizeof key);
        key.a = quantize(s, start);
        key.b = quantize(s, end);
        key.mid = quantize(s, middle);
        bool forward = true;
        if (qpoint_compare(key.b, key.a) < 0) {
            const QPoint t = key.a;
            key.a = key.b;
            key.b = t;
            forward = false;
        }
        const StrView k = sv_make((const char *)&key, sizeof key);
        CadEntityId edge_id = CAD_NO_ENTITY;
        const CadEntityId *found = strmap_get(&s->edge_map, k);
        if (found != NULL) {
            edge_id = *found;
        } else {
            CadCurve3 clone = {0};  // the copy frees what it replaces, so start empty
            memset(&clone, 0, sizeof clone);  // the copy frees what it overwrites
            cad_curve3_copy(&clone, segment->curve3d);
            const int curve_index = cad_model_add_curve(out, clone);
            const CadEntityId v0 = vertex_for(s, forward ? start : end);
            const CadEntityId v1 = vertex_for(s, forward ? end : start);
            edge_id = cad_model_add_edge(out, curve_index, v0, v1, forward ? segment->c0 : segment->c1,
                                         forward ? segment->c1 : segment->c0, options->tolerance.linear);
            *(CadEntityId *)strmap_put(&s->edge_map, k, NULL) = edge_id;
        }
        const CadEdge *edge = cad_model_edge(out, edge_id);
        const bool runs_forward =
            edge != NULL && cad_tol_same_point3(&options->tolerance, cad_model_edge_start_point(out, edge_id), start);
        array_push(&coedges, cad_model_add_coedge(out, edge_id, runs_forward ? CAD_FORWARD : CAD_REVERSED, -1));
    }
    const CadEntityId loop = cad_model_add_loop(out, coedges.items, coedges.len, is_outer);
    array_free(&coedges);
    return loop;
}

// --- Finishing ------------------------------------------------------------

static bool build_result_pcurves(CadModel *out, const CadBooleanOptions *options, CadBooleanReport *report) {
    CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
    pcurve_options.tolerance = options->tolerance;
    Str error = STR_INIT;
    const bool ok = cad_build_all_pcurves(out, &pcurve_options, &error);
    if (!ok) {
        str_clear(&report->error);
        str_append_cstr(&report->error, "could not build p-curves on the result: ");
        str_append(&report->error, str_view(&error));
    }
    str_free(&error);
    return ok;
}

void cad_boolean_report_init(CadBooleanReport *report) {
    memset(report, 0, sizeof *report);
    str_init(&report->error);
    report->body = CAD_NO_ENTITY;
}

void cad_boolean_report_free(CadBooleanReport *report) { str_free(&report->error); }

bool cad_boolean_operation(const CadModel *a_model, CadEntityId a_body, const CadModel *b_model, CadEntityId b_body,
                           CadBooleanOp op, CadModel *out, CadBooleanReport *report,
                           const CadBooleanOptions *options) {
    report->ok = false;
    const CadBody *ba = cad_model_body(a_model, a_body);
    const CadBody *bb = cad_model_body(b_model, b_body);
    if (ba == NULL || bb == NULL) {
        set_error(report, "one of the bodies does not exist");
        return false;
    }

    bool ok = false;
    CadEntityIds a_faces = CAD_ENTITY_IDS_INIT;
    CadEntityIds b_faces = CAD_ENTITY_IDS_INIT;
    CurvePool pool = {NULL, 0, 0};
    CurvesOnFaces curves = {NULL, 0, 0};
    FacePieces pieces = {NULL, 0, 0};
    FacePieces kept = {NULL, 0, 0};
    CadSurfaceIntersection isect = CAD_SURFACE_INTERSECTION_INIT;
    faces_of(a_model, ba, &a_faces);
    faces_of(b_model, bb, &b_faces);

    if (!check_poles(a_model, &a_faces, "first", report)) goto done;
    if (!check_poles(b_model, &b_faces, "second", report)) goto done;

    // --- Imprint, step one: the curves ---------------------------------
    //
    // Every face pair whose bounds overlap is intersected, and each branch
    // is trimmed to the runs that lie on *both* faces -- an intersection
    // of two infinite surfaces says nothing about whether the curve is
    // inside either face's trimming loops.
    for (size_t ia = 0; ia < a_faces.len; ++ia) {
        const CadEntityId fa = a_faces.items[ia];
        const CadFace *face_a = cad_model_face(a_model, fa);
        const CadSurface *surface_a = cad_model_surface_at(a_model, face_a != NULL ? face_a->surface : -1);
        if (surface_a == NULL) continue;
        for (size_t ib = 0; ib < b_faces.len; ++ib) {
            const CadEntityId fb = b_faces.items[ib];
            const CadFace *face_b = cad_model_face(b_model, fb);
            const CadSurface *surface_b = cad_model_surface_at(b_model, face_b != NULL ? face_b->surface : -1);
            if (surface_b == NULL) continue;
            const CadBox3 box_a = cad_surface_bounds(surface_a);
            const CadBox3 box_b = cad_surface_bounds(surface_b);
            const double pad = options->tolerance.linear;
            if (!(cad_interval_overlaps(cad_interval_padded(box_a.x, pad), box_b.x) &&
                  cad_interval_overlaps(cad_interval_padded(box_a.y, pad), box_b.y) &&
                  cad_interval_overlaps(cad_interval_padded(box_a.z, pad), box_b.z))) {
                continue;
            }

            cad_intersect_surfaces(surface_a, surface_b, &options->intersect, &isect);
            if (isect.kind == CAD_CONTACT_COINCIDENT) {
                set_error(report,
                          "the two solids share a coincident face; merging those needs a separate code path that "
                          "this implementation does not have (see cad_boolean.h)");
                goto done;
            }
            if (isect.branches.len == 0) continue;
            ++report->face_pairs_intersected;

            for (size_t bi = 0; bi < isect.branches.len; ++bi) {
                // The branch's curve moves to the pool: the runs kept below
                // borrow it until the end.
                CadCurve3 *branch_curve = isect.branches.items[bi].curve;
                isect.branches.items[bi].curve = NULL;
                array_push(&pool, branch_curve);
                double lo = 0.0;
                double hi = 0.0;
                cad_curve3_domain(branch_curve, &lo, &hi);
                // Walk the branch and keep the runs that lie on both
                // faces.
                //
                // Where a run begins and ends is found by bisection, not
                // read off the sample grid. Two things depend on it. The
                // cut has to reach the face's boundary exactly, or it
                // leaves a slit the arrangement can walk around instead
                // of a cut that separates the face -- and a slit shows up
                // as a region of the full, uncut area, not as an error.
                // And the two faces that meet along the cut have to agree
                // on where it ends to better than their own tolerance,
                // or the stitch finds two edges where there is one.
                //
                // The sample count is also generous rather than minimal,
                // because a run shorter than one sample interval is not
                // refined, it is never seen: a corner overlap 0.5 across
                // on a branch spanning tens of units went missing that
                // way, on both faces at once, and the only symptom was a
                // shell that would not close.
                const BranchWalk walk = {branch_curve, surface_a, surface_b, a_model, b_model,
                                         fa,           fb,        &options->tolerance};
                const int samples = imax(256, options->curve_samples * 4);
                const double step = (hi - lo) / (double)samples;
                int run_start = -1;
                for (int i = 0; i <= samples; ++i) {
                    const double t = lo + step * (double)i;
                    const bool inside = on_both(&walk, t);
                    if (inside && run_start < 0) run_start = i;
                    if ((!inside || i == samples) && run_start >= 0) {
                        const int run_end = inside ? i : (i - 1);
                        CurveOnFaces entry;
                        entry.curve = branch_curve;
                        entry.t0 = lo + step * (double)run_start;
                        entry.t1 = lo + step * (double)run_end;
                        entry.face_a = CAD_NO_ENTITY;
                        entry.face_b = CAD_NO_ENTITY;
                        // Push each end out to where the branch actually
                        // leaves the two faces. A run of a single sample
                        // is kept rather than discarded -- it is a real
                        // crossing, just a short one, and after
                        // refinement it has its true length.
                        if (run_start > 0) entry.t0 = bisect(&walk, entry.t0, entry.t0 - step);
                        if (run_end < samples) entry.t1 = bisect(&walk, entry.t1, entry.t1 + step);
                        // Long enough to be a cut rather than a touch.
                        // Measured through the midpoint, because a run
                        // that covers a closed branch has the *same*
                        // point at both ends -- an intersection circle
                        // lying wholly inside both faces is the common
                        // case, not a corner one, and an end-to-end
                        // length test throws every one of them away.
                        const CadVec3 start = cad_curve3_point(branch_curve, entry.t0);
                        const CadVec3 middle = cad_curve3_point(branch_curve, 0.5 * (entry.t0 + entry.t1));
                        const CadVec3 finish = cad_curve3_point(branch_curve, entry.t1);
                        if (dmax(cad_v3_length(cad_v3_sub(middle, start)), cad_v3_length(cad_v3_sub(finish, middle))) >
                            options->tolerance.linear) {
                            entry.face_a = fa;
                            entry.face_b = fb;
                            array_push(&curves, entry);
                        }
                        run_start = -1;
                    }
                }
            }
        }
    }
    report->intersection_curves = (int)curves.len;
    if (curves.len == 0) {
        // No face of one solid cuts a face of the other. That is three
        // different situations, not one, and they are told apart by
        // asking where a point of each solid lies in the other: the
        // solids are disjoint, or one is wholly inside the other. Each
        // answer is one of the inputs copied out, so there is nothing to
        // imprint, classify or stitch -- but getting here and reporting
        // "they do not intersect" would be wrong for the contained case,
        // where the answer is perfectly well defined.
        const bool b_in_a = cad_classify_point(a_model, a_body, point_on_body(b_model, &b_faces), &options->classify) ==
                            CAD_POINT_INSIDE;
        const bool a_in_b = cad_classify_point(b_model, b_body, point_on_body(a_model, &a_faces), &options->classify) ==
                            CAD_POINT_INSIDE;
        switch (op) {
            case CAD_BOOLEAN_UNION:
                if (b_in_a) report->body = copy_body(a_model, a_body, out, false, false, "boolean");
                if (a_in_b) report->body = copy_body(b_model, b_body, out, false, false, "boolean");
                break;
            case CAD_BOOLEAN_INTERSECTION:
                if (b_in_a) report->body = copy_body(b_model, b_body, out, false, false, "boolean");
                if (a_in_b) report->body = copy_body(a_model, a_body, out, false, false, "boolean");
                break;
            case CAD_BOOLEAN_DIFFERENCE:
                if (!b_in_a && !a_in_b) {
                    // Disjoint: A is untouched by removing something that
                    // never met it.
                    report->body = copy_body(a_model, a_body, out, false, false, "boolean");
                } else if (b_in_a) {
                    // B is wholly inside A, so A - B is A with a cavity:
                    // one outer shell and one inner shell bounding the
                    // void, the latter turned inside out so its faces
                    // point into the material.
                    const CadEntityId copied = copy_body(a_model, a_body, out, false, false, "boolean");
                    const CadEntityId void_body = copy_body(b_model, b_body, out, true, true, "");
                    const CadBody *outer = cad_model_body(out, copied);
                    const CadBody *inner = cad_model_body(out, void_body);
                    if (outer != NULL && inner != NULL) {
                        CadEntityIds shells = CAD_ENTITY_IDS_INIT;
                        for (size_t i = 0; i < outer->shells.len; ++i) array_push(&shells, outer->shells.items[i]);
                        for (size_t i = 0; i < inner->shells.len; ++i) array_push(&shells, inner->shells.items[i]);
                        report->body = cad_model_add_body(out, shells.items, shells.len, "boolean");
                        array_free(&shells);
                    }
                }
                // a_in_b with no crossing means A is wholly consumed and
                // the result is empty, which is not a body; left refused.
                break;
        }
        if (report->body == CAD_NO_ENTITY) {
            set_error(report,
                      a_in_b || b_in_a
                          ? "one solid lies wholly inside the other and this operation leaves nothing behind; an "
                            "empty result is not a body"
                          : "the two solids are disjoint, so this operation would leave two separate lumps; a body "
                            "with two unconnected outer shells is not something this returns");
            goto done;
        }
        if (!build_result_pcurves(out, options, report)) goto done;
        report->ok = true;
        ok = true;
        goto done;
    }

    // --- Imprint, step two: cut each face ------------------------------
    {
        const ImprintContext ctx = {&curves, options, &pool, &pieces};
        for (size_t i = 0; i < a_faces.len; ++i) imprint_face(&ctx, a_model, a_faces.items[i], true);
        const int after_a = (int)pieces.len;
        for (size_t i = 0; i < b_faces.len; ++i) imprint_face(&ctx, b_model, b_faces.items[i], false);
        report->pieces_from_a = after_a;
        report->pieces_from_b = (int)pieces.len - after_a;
    }

    // --- Classify and select -------------------------------------------
    for (size_t i = 0; i < pieces.len; ++i) {
        FacePiece *piece = &pieces.items[i];
        const CadModel *other_model = piece->from_a ? b_model : a_model;
        const CadEntityId other_body = piece->from_a ? b_body : a_body;
        CadPointClass where = CAD_POINT_BOUNDARY;
        for (size_t k = 0; k < piece->sample_points.len; ++k) {
            where = cad_classify_point(other_model, other_body, piece->sample_points.items[k], &options->classify);
            if (where != CAD_POINT_BOUNDARY) break;
        }
        // Every point tried lands on the other solid's boundary, which is
        // what a genuinely coincident face looks like. Those are refused
        // up front, so reaching here means the piece cannot be placed and
        // is left out rather than guessed at.
        if (where == CAD_POINT_BOUNDARY) continue;
        const bool inside = (where == CAD_POINT_INSIDE);

        bool keep = false;
        bool flip = false;
        switch (op) {
            case CAD_BOOLEAN_UNION:
                keep = !inside;
                break;
            case CAD_BOOLEAN_INTERSECTION:
                keep = inside;
                break;
            case CAD_BOOLEAN_DIFFERENCE:
                // A's outside of B, plus B's inside of A -- and the
                // latter reversed, because it now bounds the cavity
                // rather than the solid it came from.
                keep = piece->from_a ? !inside : inside;
                flip = !piece->from_a;
                break;
        }
        if (!keep) continue;
        if (flip) piece->orientation = cad_orientation_flip(piece->orientation);
        // The piece moves to `kept`; its slot is left empty.
        array_push(&kept, *piece);
        memset(piece, 0, sizeof *piece);
    }
    report->pieces_kept = (int)kept.len;
    if (kept.len == 0) {
        set_error(report, "no face pieces survived classification; the result would be empty");
        goto done;
    }

    // --- Harmonise the splits -------------------------------------------
    harmonise_splits(&kept, options);

    // --- Stitch ---------------------------------------------------------
    //
    // Faces are rebuilt in the output model, with vertices and edges
    // shared between pieces that meet. Matching is geometric: two edges
    // are the same edge when their end points and mid point coincide,
    // in either direction.
    {
        Stitch s;
        s.out = out;
        s.options = options;
        s.q = 1.0 / dmax(1e-12, options->tolerance.linear * 10.0);
        strmap_init(&s.vertex_map, sizeof(CadEntityId));
        strmap_init(&s.edge_map, sizeof(CadEntityId));
        CadEntityIds out_faces = CAD_ENTITY_IDS_INIT;
        CadEntityIds loops = CAD_ENTITY_IDS_INIT;
        for (size_t i = 0; i < kept.len; ++i) {
            const FacePiece *piece = &kept.items[i];
            array_clear(&loops);
            array_push(&loops, build_loop(&s, &piece->outer, true));
            for (size_t h = 0; h < piece->holes.len; ++h) array_push(&loops, build_loop(&s, &piece->holes.items[h], false));
            CadSurface clone = {0};  // the copy frees what it replaces, so start empty
            memset(&clone, 0, sizeof clone);  // the copy frees what it overwrites
            cad_surface_copy(&clone, piece->surface);
            const int surface_index = cad_model_add_surface(out, clone);
            array_push(&out_faces, cad_model_add_face(out, surface_index, piece->orientation, loops.items, loops.len,
                                                      piece->name, options->tolerance.linear));
        }
        const CadEntityId shell = cad_model_add_shell(out, out_faces.items, out_faces.len, true);
        report->body = cad_model_add_body(out, &shell, 1, "boolean");
        array_free(&loops);
        array_free(&out_faces);
        strmap_free(&s.vertex_map);
        strmap_free(&s.edge_map);
    }

    if (!build_result_pcurves(out, options, report)) goto done;
    if (options->validate_result) {
        CadValidationReport validation;
        cad_validation_report_init(&validation);
        CadValidationOptions validation_options = cad_validation_options_default();
        validation_options.tolerance = options->tolerance;
        if (!cad_validate_body(out, report->body, &validation, &validation_options)) {
            Str summary = cad_validation_report_summary(&validation);
            str_clear(&report->error);
            str_append_cstr(&report->error, "the result is not a valid solid:\n");
            str_append(&report->error, str_view(&summary));
            str_free(&summary);
            cad_validation_report_free(&validation);
            goto done;
        }
        cad_validation_report_free(&validation);
    }
    report->ok = true;
    ok = true;

done:
    for (size_t i = 0; i < pieces.len; ++i) piece_free(&pieces.items[i]);
    array_free(&pieces);
    for (size_t i = 0; i < kept.len; ++i) piece_free(&kept.items[i]);
    array_free(&kept);
    array_free(&curves);
    cad_surface_intersection_free(&isect);
    pool_free(&pool);
    array_free(&a_faces);
    array_free(&b_faces);
    return ok;
}

bool cad_copy_body_into(const CadModel *source, CadEntityId body, CadModel *out, CadEntityId *out_body, bool reverse,
                        bool as_void, const char *name, Str *error) {
    const CadEntityId copied = copy_body(source, body, out, reverse, as_void, name);
    if (copied == CAD_NO_ENTITY) {
        if (error != NULL) {
            str_clear(error);
            str_append_cstr(error, "no such body to copy");
        }
        return false;
    }
    *out_body = copied;
    return true;
}
