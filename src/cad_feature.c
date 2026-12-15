#include "cad_feature.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "cad_naming.h"
#include "cad_pcurve.h"
#include "cad_tessellate.h"
#include "cad_validate.h"

// std::min / std::max, NaN handling included: the first argument wins a tie
// or an unordered comparison.
static double min_d(double a, double b) { return b < a ? b : a; }
static double max_d(double a, double b) { return a < b ? b : a; }

static void set_error(Str *error, const char *message) {
    str_clear(error);
    str_append_cstr(error, message);
}

// *error = prefix + *error.
static void prefix_error(Str *error, StrView prefix) {
    Str t = str_from(prefix);
    str_append(&t, str_view(error));
    str_free(error);
    *error = t;
}

static CadEntityId add_vertex(CadModel *m, CadVec3 p) { return cad_model_add_vertex(m, p, 1e-7); }
static CadEntityId add_edge(CadModel *m, int curve, CadEntityId a, CadEntityId b, double t0, double t1) {
    return cad_model_add_edge(m, curve, a, b, t0, t1, 1e-7);
}
static CadEntityId add_coedge(CadModel *m, CadEntityId edge, CadOrientation o) {
    return cad_model_add_coedge(m, edge, o, -1);
}
// Adds a loop of `coedges` and frees them.
static CadEntityId add_loop_take(CadModel *m, CadEntityIds *coedges, bool is_outer) {
    const CadEntityId id = cad_model_add_loop(m, coedges->items, coedges->len, is_outer);
    array_free(coedges);
    return id;
}
static CadEntityId add_face1(CadModel *m, int surface, CadOrientation o, CadEntityId loop, const char *name) {
    return cad_model_add_face(m, surface, o, &loop, 1, name, 1e-7);
}
static int add_curve_copy(CadModel *m, const CadCurve3 *c) {
    CadCurve3 copy = {0};  // the copy frees what it replaces, so start empty
    memset(&copy, 0, sizeof copy);  // (the copy assigns: it frees what copy held)
    cad_curve3_copy(&copy, c);
    return cad_model_add_curve(m, copy);
}

// One piece of a profile's boundary, lifted into world space.
typedef struct WorldPiece {
    CadCurve3 curve;
    CadSketchId entity;
    double t0;
    double t1;
    CadVec3 start;
    CadVec3 end;
} WorldPiece;
typedef struct WorldPieces {
    WorldPiece *items;
    size_t len, cap;
} WorldPieces;

static void world_pieces_clear(WorldPieces *p) {
    for (size_t i = 0; i < p->len; ++i) cad_curve3_free(&p->items[i].curve);
    p->len = 0;
}
static void world_pieces_free(WorldPieces *p) {
    world_pieces_clear(p);
    array_free(p);
}

// The loops of a profile in order: the outer one, then each hole.
static size_t loop_count_of(const CadSketchProfile *profile) { return 1 + profile->holes.len; }
static const CadSketchPieces *loop_of(const CadSketchProfile *profile, size_t i) {
    return i == 0 ? &profile->outer : &profile->holes.items[i - 1];
}

// Whether a loop is one closed curve that the arrangement merely cut up.
//
// It always does cut them up: a closed curve with nothing crossing it has
// only one endpoint and so cannot become a half-edge, so cad_arrangement
// splits it in half on purpose. For deciding topology that is right. For
// building a solid it is not, and the difference matters far more than it
// looks: a circle rebuilt as two half-faces has two seams where a
// cylinder has one, two surfaces where one would do, and two of every
// edge along them for the boolean to match up. Recognising the case and
// building the single seamed face that cad_make_cylinder builds turns an
// extruded circle into exactly the cylinder the rest of the kernel
// already knows how to cut.
static bool is_one_closed_curve(const WorldPieces *pieces) {
    if (pieces->len == 0) return false;
    const CadSketchId entity = pieces->items[0].entity;
    double lo = 0.0;
    double hi = 0.0;
    const CadCurve3 *front = &pieces->items[0].curve;
    cad_curve3_domain(front, &lo, &hi);
    if (cad_v3_length(cad_v3_sub(cad_curve3_point(front, lo), cad_curve3_point(front, hi))) > 1e-9) return false;
    double covered = 0.0;
    for (size_t i = 0; i < pieces->len; ++i) {
        const WorldPiece *piece = &pieces->items[i];
        if (piece->entity != entity) return false;
        covered += fabs(piece->t1 - piece->t0);
    }
    return fabs(covered - (hi - lo)) <= 1e-9 * max_d(1.0, hi - lo);
}

static bool lift_loop(const CadSketch *sketch, const CadSketchPieces *pieces, WorldPieces *out, Str *error) {
    world_pieces_clear(out);
    for (size_t i = 0; i < pieces->len; ++i) {
        const CadSketchPiece *piece = &pieces->items[i];
        WorldPiece lifted;
        if (!cad_sketch_world_curve(sketch, piece->entity, &lifted.curve)) {
            str_clear(error);
            str_appendf(error, "sketch entity %d has no curve", piece->entity);
            return false;
        }
        lifted.entity = piece->entity;
        lifted.t0 = piece->t0;
        lifted.t1 = piece->t1;
        lifted.start = cad_curve3_point(&lifted.curve, piece->t0);
        lifted.end = cad_curve3_point(&lifted.curve, piece->t1);
        array_push(out, lifted);
    }
    if (out->len < 2) {
        // Every loop the arrangement produces has at least two pieces,
        // because a closed curve with nothing to cross is cut in half
        // precisely so that it has two endpoints (see cad_arrangement.c).
        // One piece here would mean an edge with no vertices, which no
        // amount of care further down recovers from.
        set_error(error, "a profile loop came back with fewer than two pieces");
        return false;
    }
    return true;
}

static CadCurve3 moved(const CadCurve3 *curve, CadVec3 offset) {
    CadCurve3 copy = {0};  // the copy frees what it replaces, so start empty
    memset(&copy, 0, sizeof copy);  // (the copy assigns: it frees what copy held)
    cad_curve3_copy(&copy, curve);
    const CadMat4 t = cad_mat4_translation(offset);
    cad_curve3_transform(&copy, &t);
    return copy;
}

// The sketch-space bounding box of a profile, for sizing the cap planes.
static void add_extent(const CadSketch *sketch, const CadSketchPieces *pieces, CadBox3 *box) {
    for (size_t k = 0; k < pieces->len; ++k) {
        const CadSketchPiece *piece = &pieces->items[k];
        CadCurve3 flat;
        if (!cad_sketch_curve(sketch, piece->entity, &flat)) continue;
        for (int i = 0; i <= 16; ++i) {
            const double t = piece->t0 + (piece->t1 - piece->t0) * (double)i / 16.0;
            cad_box3_expand(box, cad_curve3_point(&flat, t));
        }
        cad_curve3_free(&flat);
    }
}
static CadBox3 profile_extent(const CadSketch *sketch, const CadSketchProfile *profile) {
    CadBox3 box = cad_box3_empty();
    for (size_t l = 0; l < loop_count_of(profile); ++l) add_extent(sketch, loop_of(profile, l), &box);
    return box;
}

// One swept loop's worth of topology: the vertices, edges and side faces
// a single boundary loop contributes.
typedef struct SweptLoop {
    CadEntityIds start_vertices;
    CadEntityIds end_vertices;
    CadEntityIds start_edges;  // the loop on the starting cap
    CadEntityIds end_edges;    // the same loop on the far cap
    CadEntityIds rail_edges;   // one per junction, joining the two
    CadEntityIds side_faces;
} SweptLoop;
typedef struct SweptLoops {
    SweptLoop *items;
    size_t len, cap;
} SweptLoops;

static void swept_loops_free(SweptLoops *s) {
    for (size_t i = 0; i < s->len; ++i) {
        SweptLoop *b = &s->items[i];
        array_free(&b->start_vertices);
        array_free(&b->end_vertices);
        array_free(&b->start_edges);
        array_free(&b->end_edges);
        array_free(&b->rail_edges);
        array_free(&b->side_faces);
    }
    array_free(s);
}

// A loop traversed backwards: the coedges in reverse order, each flipped.
// Both caps use this on one side and not the other, which is what makes
// every edge come out used once each way.
static CadEntityIds reversed_coedges(CadModel *model, const CadEntityIds *edges) {
    CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
    for (size_t i = edges->len; i-- > 0;) array_push(&coedges, add_coedge(model, edges->items[i], CAD_REVERSED));
    return coedges;
}

static CadEntityIds forward_coedges(CadModel *model, const CadEntityIds *edges) {
    CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
    for (size_t i = 0; i < edges->len; ++i) array_push(&coedges, add_coedge(model, edges->items[i], CAD_FORWARD));
    return coedges;
}

// The surface a curve sweeps out along a straight direction -- as the
// simplest kind that can express it, not as a generic extrusion.
//
// This is canonical-surface recognition, and it is not an optimisation.
// A line swept is a plane and a circle swept along its own axis is a
// cylinder, and Part C's intersection code has closed-form answers for
// those pairs and a marching solver for everything else. Handing it an
// extrusion surface wrapping a circle means marching around a surface that
// closes on itself, when the answer was a circle that could have been
// written down -- and a hole drilled through a plate came out
// non-manifold for exactly that reason, while the identical hole built
// from cad_make_cylinder came out clean.
static CadSurface swept_surface(const CadCurve3 *curve, double t0, double t1, CadVec3 direction, double distance) {
    const CadVec3 unit = cad_v3_normalized(direction);
    const double lo = min_d(t0, t1);
    const double hi = max_d(t0, t1);

    if (curve->kind == CAD_CURVE_LINE) {
        const CadVec3 a = cad_curve3_point(curve, lo);
        const CadVec3 b = cad_curve3_point(curve, hi);
        const double length = cad_v3_length(cad_v3_sub(b, a));
        if (length > 0.0) {
            return cad_plane_surface_make(a, cad_v3_div(cad_v3_sub(b, a), length), unit, 0.0, length, 0.0, distance);
        }
    }
    if (curve->kind == CAD_CURVE_CIRCLE) {
        const CadCircle3 *circle = &curve->as.circle;
        if (fabs(fabs(cad_v3_dot(cad_v3_cross(circle->x_axis, circle->y_axis), unit)) - 1.0) < 1e-12) {
            // A circle swept along its own axis is a cylinder, and Part C
            // has a closed form for plane/cylinder where it would have to
            // march a generic extrusion. A hole drilled through a plate
            // came out non-manifold for want of this, while the identical
            // hole built from cad_make_cylinder came out clean.
            //
            // The cylinder keeps the *circle's* axis, not the sweep
            // direction, and its height range runs negative when the two
            // disagree. That is the whole trick. A cylinder's angle
            // increases counter-clockwise about its own axis, so taking
            // the sweep direction as the axis makes the angle run
            // backwards relative to the circle's parameter whenever they
            // oppose -- and Part B.2's seam placement then puts the
            // face's p-curves a full turn outside the surface's domain,
            // where nothing can find them. The face simply vanishes: the
            // solid still builds, and the boolean finds nothing to cut.
            // The cylinder's axis is the sweep direction, so its height
            // range is [0, distance] and the face's loop runs the usual
            // way round. Its angular parameter then runs backwards
            // relative to the circle's whenever the two axes oppose --
            // which is not hidden here but handed back to the caller,
            // because the loop's own direction has to follow it.
            const CadVec3 axis = unit;
            const CadVec3 radial = cad_v3_sub(cad_curve3_point(curve, 0.0), circle->center);
            const double radius = cad_v3_length(radial);
            const CadVec3 x_axis = cad_v3_div(radial, radius);
            const CadVec3 y_axis = cad_v3_cross(axis, x_axis);
            double angles[3];
            const double at[3] = {lo, 0.5 * (lo + hi), hi};
            for (int k = 0; k < 3; ++k) {
                const CadVec3 d = cad_v3_sub(cad_curve3_point(curve, at[k]), circle->center);
                angles[k] = atan2(cad_v3_dot(d, y_axis), cad_v3_dot(d, x_axis));
            }
            // Unwrapped to within half a turn of the angle before it.
            const double a0 = angles[0];
            double am = angles[1];
            while (am - a0 > CAD_PI) am -= CAD_TWO_PI;
            while (a0 - am > CAD_PI) am += CAD_TWO_PI;
            double a1 = angles[2];
            while (a1 - am > CAD_PI) a1 -= CAD_TWO_PI;
            while (am - a1 > CAD_PI) a1 += CAD_TWO_PI;
            double whole_lo = 0.0;
            double whole_hi = 0.0;
            cad_curve3_domain(curve, &whole_lo, &whole_hi);
            const bool whole_circle =
                fabs((hi - lo) - (whole_hi - whole_lo)) <= 1e-9 * max_d(1.0, whole_hi - whole_lo);
            double u_lo = 0.0;
            double u_hi = 0.0;
            if (whole_circle) {
                // The face is the whole tube, so it has a seam, and a
                // seam belongs at the *edge* of the parameter range --
                // that is what makes it a seam rather than a cut through
                // the middle of the face.
                u_lo = (am > a0) ? a0 : a0 - CAD_TWO_PI;
                u_hi = u_lo + CAD_TWO_PI;
            } else {
                // A whole turn centred on the arc. Trimming to the arc
                // itself is worse than useless: closest-point clamps to
                // the domain rather than wrapping, so a point on the far
                // side comes back sitting exactly on this face's own
                // boundary, and the point-in-face test then answers by
                // round-off at precisely the places an intersection curve
                // has its endpoints.
                const double middle = 0.5 * (a0 + a1);
                u_lo = middle - CAD_PI;
                u_hi = middle + CAD_PI;
            }
            // Not padded along the axis. A cylinder's own seam already
            // sits at the edge of its angular range, and moving its ends
            // away from the face's rims costs the seam placement in Part
            // B.2 the very landmarks it uses -- a hole cut through a
            // plate came back with one rim edge used only once.
            return cad_cylinder_surface_make(circle->center, x_axis, axis, radius, u_lo, u_hi, 0.0, distance);
        }
    }
    return cad_extrusion_surface_make(cad_curve3_new_copy(curve), unit, 0.0, distance);
}

static void pieces_copy(CadSketchPieces *dst, const CadSketchPieces *src) {
    *dst = (CadSketchPieces){NULL, 0, 0};
    for (size_t i = 0; i < src->len; ++i) array_push(dst, src->items[i]);
}

static void profile_copy(CadSketchProfile *dst, const CadSketchProfile *src) {
    pieces_copy(&dst->outer, &src->outer);
    dst->holes = (CadSketchPieceLists){NULL, 0, 0};
    for (size_t h = 0; h < src->holes.len; ++h) {
        CadSketchPieces hole;
        pieces_copy(&hole, &src->holes.items[h]);
        array_push(&dst->holes, hole);
    }
    dst->area = src->area;
    dst->interior = src->interior;
}

bool cad_select_profile(const CadSketch *sketch, int profile_index, CadSketchProfile *out, Str *error) {
    CadSketchProfiles profiles = {NULL, 0, 0};
    Str extract_error = STR_INIT;
    if (!cad_sketch_extract_profiles(sketch, &profiles, &extract_error)) {
        if (extract_error.len == 0) {
            set_error(error, "the sketch's geometry could not be arranged");
        } else {
            str_clear(error);
            str_append(error, str_view(&extract_error));
        }
        str_free(&extract_error);
        cad_sketch_profiles_free(&profiles);
        return false;
    }
    str_free(&extract_error);
    if (profiles.len == 0) {
        set_error(error, "the sketch has no closed region to build from");
        cad_sketch_profiles_free(&profiles);
        return false;
    }
    size_t best = 0;
    if (profile_index >= 0) {
        if ((size_t)profile_index >= profiles.len) {
            str_clear(error);
            str_appendf(error, "the sketch has only %zu profile(s)", profiles.len);
            cad_sketch_profiles_free(&profiles);
            return false;
        }
        best = (size_t)profile_index;
    } else {
        // The largest. A closed outline with holes inside it comes out as
        // the outline-with-holes *and* each hole's own disc, and the
        // outline is the one meant -- asking for "the profile" of a plate
        // with two holes should not sometimes give you one of the holes.
        for (size_t i = 1; i < profiles.len; ++i) {
            if (profiles.items[i].area > profiles.items[best].area) best = i;
        }
    }
    cad_sketch_profile_free(out);
    profile_copy(out, &profiles.items[best]);
    cad_sketch_profiles_free(&profiles);
    return true;
}

// --- Extrude -----------------------------------------------------------

static bool finish_pcurves(CadModel *out, const char *what, Str *error) {
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    Str pcurve_error = STR_INIT;
    if (!cad_build_all_pcurves(out, &options, &pcurve_error)) {
        str_clear(error);
        str_appendf(error, "could not build p-curves on the %s: ", what);
        str_append(error, str_view(&pcurve_error));
        str_free(&pcurve_error);
        return false;
    }
    str_free(&pcurve_error);
    return true;
}

bool cad_extrude_profile(const CadSketch *sketch, const CadSketchProfile *profile, CadVec3 direction,
                         double distance, CadModel *out, CadEntityId *out_body, Str *error) {
    str_clear(error);
    if (!(fabs(distance) > 0.0)) {
        set_error(error, "an extrude needs a non-zero distance");
        return false;
    }
    const CadVec3 offset = cad_v3_scale(cad_v3_normalized(direction), distance);
    const CadSketchPlane *plane = &sketch->plane;
    if (fabs(cad_v3_dot(offset, cad_sketch_plane_normal(plane))) <= 1e-12) {
        set_error(error, "the extrude direction lies in the sketch plane");
        return false;
    }
    // Extruding against the plane's own normal swaps which cap is the
    // near one, and with it every orientation below. Rather than carry a
    // sign through the whole construction, the profile is built from the
    // far end -- the geometry is the same solid either way.
    const bool along_normal = cad_v3_dot(offset, cad_sketch_plane_normal(plane)) > 0.0;

    SweptLoops swept = {NULL, 0, 0};
    WorldPieces pieces = {NULL, 0, 0};
    bool ok = true;
    for (size_t l = 0; l < loop_count_of(profile) && ok; ++l) {
        if (!lift_loop(sketch, loop_of(profile, l), &pieces, error)) {
            ok = false;
            break;
        }
        const size_t n = pieces.len;

        SweptLoop built = {CAD_ENTITY_IDS_INIT, CAD_ENTITY_IDS_INIT, CAD_ENTITY_IDS_INIT,
                           CAD_ENTITY_IDS_INIT, CAD_ENTITY_IDS_INIT, CAD_ENTITY_IDS_INIT};
        if (is_one_closed_curve(&pieces)) {
            // One face with a seam, the way cad_make_cylinder builds a tube.
            const CadCurve3 *curve = &pieces.items[0].curve;
            double lo = 0.0;
            double hi = 0.0;
            cad_curve3_domain(curve, &lo, &hi);
            // Which way round the loop actually goes. A hole's loop runs
            // clockwise, and the curve's own parameter runs
            // counter-clockwise, so a closed hole built from the curve's
            // direction comes out as an outer loop with the wrong sign --
            // which the validator catches as a hole enclosing positive
            // area, and which would otherwise have added the hole's
            // volume instead of removing it.
            double signed_span = 0.0;
            for (size_t i = 0; i < n; ++i) signed_span += pieces.items[i].t1 - pieces.items[i].t0;
            const bool ccw = signed_span >= 0.0;
            const double from = ccw ? lo : hi;
            const double to = ccw ? hi : lo;
            const CadVec3 seam = cad_curve3_point(curve, from);
            const CadEntityId near_seam = add_vertex(out, seam);
            const CadEntityId far_seam = add_vertex(out, cad_v3_add(seam, offset));
            const int near_curve = add_curve_copy(out, curve);
            const int far_curve = cad_model_add_curve(out, moved(curve, offset));
            const int rail_curve = cad_model_add_curve(out, cad_line3_from_points(seam, cad_v3_add(seam, offset)));
            // Closed edges: they start and end at the same vertex, having
            // gone all the way round.
            array_push(&built.start_vertices, near_seam);
            array_push(&built.end_vertices, far_seam);
            array_push(&built.start_edges, add_edge(out, near_curve, near_seam, near_seam, from, to));
            array_push(&built.end_edges, add_edge(out, far_curve, far_seam, far_seam, from, to));
            array_push(&built.rail_edges, add_edge(out, rail_curve, near_seam, far_seam, 0.0, 1.0));

            const int surface = cad_model_add_surface(
                out, swept_surface(curve, lo, hi, cad_v3_normalized(offset), cad_v3_length(offset)));

            // The same loop cad_make_cylinder walks -- along the near rim,
            // up the seam, back along the far rim, down the seam -- but
            // which way "along the near rim" is takes working out.
            //
            // The loop has to run counter-clockwise in the surface's own
            // (u, v), and v increases along the sweep, so the near rim
            // must be traversed in *increasing u*. On a cylinder whose
            // axis is the sweep direction, u increases counter-clockwise
            // about that direction -- which is the circle's own direction
            // only when the sweep goes along the circle's normal. So a
            // clockwise loop, or a sweep against the normal, reverses it,
            // and both together reverse it back.
            //
            // Getting this wrong does not produce a wrong solid; it
            // produces a face whose p-curves land a full turn outside its
            // surface's domain, where nothing can find them. The face
            // vanishes, the body still validates, and a boolean against
            // it silently finds nothing to cut.
            const bool u_increases = (ccw == along_normal);
            CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
            array_push(&coedges, add_coedge(out, built.start_edges.items[0], u_increases ? CAD_FORWARD : CAD_REVERSED));
            array_push(&coedges, add_coedge(out, built.rail_edges.items[0], CAD_FORWARD));
            array_push(&coedges, add_coedge(out, built.end_edges.items[0], u_increases ? CAD_REVERSED : CAD_FORWARD));
            array_push(&coedges, add_coedge(out, built.rail_edges.items[0], CAD_REVERSED));
            const CadEntityId loop_id = add_loop_take(out, &coedges, true);
            // The surface normal is (direction of increasing u) x (sweep),
            // and the outward direction is (direction the loop runs) x
            // (the plane's normal). Working the two signs through leaves
            // just this: the surface's own normal is the outward one
            // exactly when the loop runs counter-clockwise in the sketch.
            Str name = str_printf("side %zu.0", swept.len);
            array_push(&built.side_faces,
                       add_face1(out, surface, ccw ? CAD_FORWARD : CAD_REVERSED, loop_id, str_cstr(&name)));
            str_free(&name);
            array_push(&swept, built);
            continue;
        }
        for (size_t i = 0; i < n; ++i) {
            const WorldPiece *piece = &pieces.items[i];
            array_push(&built.start_vertices, add_vertex(out, piece->start));
            array_push(&built.end_vertices, add_vertex(out, cad_v3_add(piece->start, offset)));
        }
        for (size_t i = 0; i < n; ++i) {
            const WorldPiece *piece = &pieces.items[i];
            const size_t next = (i + 1) % n;
            const int near_curve = add_curve_copy(out, &piece->curve);
            const int far_curve = cad_model_add_curve(out, moved(&piece->curve, offset));
            array_push(&built.start_edges, add_edge(out, near_curve, built.start_vertices.items[i],
                                                    built.start_vertices.items[next], piece->t0, piece->t1));
            array_push(&built.end_edges, add_edge(out, far_curve, built.end_vertices.items[i],
                                                  built.end_vertices.items[next], piece->t0, piece->t1));
            const int rail_curve =
                cad_model_add_curve(out, cad_line3_from_points(piece->start, cad_v3_add(piece->start, offset)));
            array_push(&built.rail_edges, add_edge(out, rail_curve, built.start_vertices.items[i],
                                                   built.end_vertices.items[i], 0.0, 1.0));
        }

        // The side faces.
        //
        // Each is a piece of the boundary swept along `offset`, and its
        // surface normal is T x offset where T is the boundary's tangent.
        // That is outward for *both* an outer loop and a hole, which is
        // worth stating because it looks as though it should not be: an
        // outer loop runs counter-clockwise and a hole clockwise, so the
        // tangents run opposite ways -- but the material is on the left
        // in one case and on the right in the other, and the two
        // reversals cancel. So there is no special case here, and a
        // construction that introduced one would be wrong.
        for (size_t i = 0; i < n; ++i) {
            const WorldPiece *piece = &pieces.items[i];
            const size_t next = (i + 1) % n;
            const int surface = cad_model_add_surface(
                out, swept_surface(&piece->curve, piece->t0, piece->t1, cad_v3_normalized(offset),
                                   cad_v3_length(offset)));

            // The loop, counter-clockwise in the surface's own (u, v):
            // along the near edge in increasing u, up the rail at the
            // larger u, back along the far edge, down the rail at the
            // smaller u. A piece whose parameters descend -- which the
            // arrangement produces whenever it reversed a half-edge --
            // has its two rails the other way round, and nothing else
            // about it changes.
            const bool ascending = piece->t1 >= piece->t0;
            const CadEntityId rail_at_min = ascending ? built.rail_edges.items[i] : built.rail_edges.items[next];
            const CadEntityId rail_at_max = ascending ? built.rail_edges.items[next] : built.rail_edges.items[i];
            CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
            array_push(&coedges, add_coedge(out, built.start_edges.items[i], ascending ? CAD_FORWARD : CAD_REVERSED));
            array_push(&coedges, add_coedge(out, rail_at_max, CAD_FORWARD));
            array_push(&coedges, add_coedge(out, built.end_edges.items[i], ascending ? CAD_REVERSED : CAD_FORWARD));
            array_push(&coedges, add_coedge(out, rail_at_min, CAD_REVERSED));
            const CadEntityId loop_id = add_loop_take(out, &coedges, true);
            // Whether the surface's own normal is the outward one.
            //
            // The surface normal is dC/du x dir. The outward direction is
            // T x n, where T is the tangent *the loop* runs in and n is
            // the sketch plane's normal -- and that is outward for an
            // outer loop and a hole alike, because the material is on the
            // left in one and on the right in the other and the two
            // reversals cancel. Two things can put the surface's normal
            // the other way round. A piece whose parameters descend has
            // dC/du = -T. And an extrude against the plane's normal has
            // dir = -n. Either one flips it; both together flip it back.
            const bool outward = (ascending == along_normal);
            // Each side face is named for the loop and the piece it came
            // from, not just "side". A face's role is one of the
            // strongest signals Part B.4 has, and giving every side of a
            // block the same one throws it away -- which leaves a
            // reference to one of them ambiguous against all the others,
            // and a fillet unable to find its own edge after a rebuild.
            Str name = str_printf("side %zu.%zu", swept.len, i);
            array_push(&built.side_faces,
                       add_face1(out, surface, outward ? CAD_FORWARD : CAD_REVERSED, loop_id, str_cstr(&name)));
            str_free(&name);
        }
        array_push(&swept, built);
    }
    world_pieces_free(&pieces);
    if (!ok) {
        swept_loops_free(&swept);
        return false;
    }

    // The caps.
    //
    // The near one's outward normal points away from the extrude, so its
    // plane is built with its axes swapped -- u along the sketch's y and
    // v along its x -- which negates the normal without having to flip
    // the face. Its loops are then traversed backwards, and the far cap's
    // forwards, which is what leaves every edge used once each way.
    const CadBox3 extent = profile_extent(sketch, profile);
    const double pad = max_d(1.0, cad_v3_length(cad_box3_extent(&extent))) * 0.25;
    const CadVec3 near_origin = along_normal ? plane->origin : cad_v3_add(plane->origin, offset);
    const CadVec3 far_origin = along_normal ? cad_v3_add(plane->origin, offset) : plane->origin;

    const int near_surface = cad_model_add_surface(
        out, cad_plane_surface_make(near_origin, plane->y_axis, plane->x_axis, extent.y.lo - pad, extent.y.hi + pad,
                                    extent.x.lo - pad, extent.x.hi + pad));
    const int far_surface = cad_model_add_surface(
        out, cad_plane_surface_make(far_origin, plane->x_axis, plane->y_axis, extent.x.lo - pad, extent.x.hi + pad,
                                    extent.y.lo - pad, extent.y.hi + pad));

    CadEntityIds near_loops = CAD_ENTITY_IDS_INIT;
    CadEntityIds far_loops = CAD_ENTITY_IDS_INIT;
    for (size_t i = 0; i < swept.len; ++i) {
        const SweptLoop *built = &swept.items[i];
        const CadEntityIds *near_edges = along_normal ? &built->start_edges : &built->end_edges;
        const CadEntityIds *far_edges = along_normal ? &built->end_edges : &built->start_edges;
        CadEntityIds near_coedges = reversed_coedges(out, near_edges);
        array_push(&near_loops, add_loop_take(out, &near_coedges, i == 0));
        CadEntityIds far_coedges = forward_coedges(out, far_edges);
        array_push(&far_loops, add_loop_take(out, &far_coedges, i == 0));
    }
    const CadEntityId near_face =
        cad_model_add_face(out, near_surface, CAD_FORWARD, near_loops.items, near_loops.len, "start", 1e-7);
    const CadEntityId far_face =
        cad_model_add_face(out, far_surface, CAD_FORWARD, far_loops.items, far_loops.len, "end", 1e-7);
    array_free(&near_loops);
    array_free(&far_loops);

    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    array_push(&faces, near_face);
    array_push(&faces, far_face);
    for (size_t i = 0; i < swept.len; ++i) {
        for (size_t k = 0; k < swept.items[i].side_faces.len; ++k) array_push(&faces, swept.items[i].side_faces.items[k]);
    }
    swept_loops_free(&swept);
    const CadEntityId shell = cad_model_add_shell(out, faces.items, faces.len, true);
    array_free(&faces);
    *out_body = cad_model_add_body(out, &shell, 1, "extrude");

    return finish_pcurves(out, "extrusion", error);
}

// --- Revolve -----------------------------------------------------------

typedef struct RevolveAxis {
    CadVec3 origin;
    CadVec3 axis;
} RevolveAxis;

static CadMat4 revolve_turn(const RevolveAxis *a, double by) {
    const CadMat4 to = cad_mat4_translation(a->origin);
    const CadMat4 rot = cad_mat4_rotation(a->axis, by);
    const CadMat4 back = cad_mat4_translation(cad_v3_neg(a->origin));
    const CadMat4 first = cad_mat4_mul(&to, &rot);
    return cad_mat4_mul(&first, &back);
}

static CadVec3 revolve_rotate(const RevolveAxis *a, CadVec3 p, double by) {
    const CadMat4 m = revolve_turn(a, by);
    return cad_mat4_transform_point(&m, p);
}

// One flat end of a revolve: the profile in its own plane, with exactly one
// of the two caps having its plane's axes swapped (which negates that
// plane's normal) and its loops traversed backwards.
static CadEntityId revolve_cap(CadModel *out, const SweptLoops *swept, CadVec3 origin, CadVec3 ax, CadVec3 ay,
                               CadInterval ex, CadInterval ey, double pad, bool flip, bool start_edges,
                               const char *name) {
    const int surface = cad_model_add_surface(
        out, cad_plane_surface_make(origin, flip ? ay : ax, flip ? ax : ay, (flip ? ey.lo : ex.lo) - pad,
                                    (flip ? ey.hi : ex.hi) + pad, (flip ? ex.lo : ey.lo) - pad,
                                    (flip ? ex.hi : ey.hi) + pad));
    CadEntityIds loops = CAD_ENTITY_IDS_INIT;
    for (size_t i = 0; i < swept->len; ++i) {
        const CadEntityIds *edges = start_edges ? &swept->items[i].start_edges : &swept->items[i].end_edges;
        CadEntityIds coedges = flip ? reversed_coedges(out, edges) : forward_coedges(out, edges);
        array_push(&loops, add_loop_take(out, &coedges, i == 0));
    }
    const CadEntityId face = cad_model_add_face(out, surface, CAD_FORWARD, loops.items, loops.len, name, 1e-7);
    array_free(&loops);
    return face;
}

bool cad_revolve_profile(const CadSketch *sketch, const CadSketchProfile *profile, CadVec2 axis_point,
                         CadVec2 axis_direction, double angle, CadModel *out, CadEntityId *out_body, Str *error) {
    str_clear(error);
    if (!(fabs(angle) > 1e-9)) {
        set_error(error, "a revolve needs a non-zero angle");
        return false;
    }
    if (cad_v2_length(axis_direction) <= 0.0) {
        set_error(error, "the revolve axis has no direction");
        return false;
    }
    const bool full_turn = fabs(fabs(angle) - CAD_TWO_PI) < 1e-9;
    const CadSketchPlane *plane = &sketch->plane;
    RevolveAxis ra;
    ra.origin = cad_sketch_plane_to_world(plane, axis_point);
    const CadVec2 unit = cad_v2_div(axis_direction, cad_v2_length(axis_direction));
    ra.axis = cad_v3_normalized(cad_v3_add(cad_v3_scale(plane->x_axis, unit.x), cad_v3_scale(plane->y_axis, unit.y)));
    const CadVec3 axis_origin = ra.origin;
    const CadVec3 axis = ra.axis;

    // Everything must be on one side of the axis, and none of it may
    // touch. A profile crossing its own axis of revolution sweeps through
    // itself, and the result is not a solid -- it is a self-intersecting
    // surface that every later operation would then have to cope with.
    // Refusing here is the only place the check is cheap.
    double profile_side = 0.0;
    {
        double lowest = 0.0;
        double highest = 0.0;
        bool first = true;
        for (size_t l = 0; l < loop_count_of(profile); ++l) {
            const CadSketchPieces *pieces = loop_of(profile, l);
            for (size_t k = 0; k < pieces->len; ++k) {
                const CadSketchPiece *piece = &pieces->items[k];
                CadCurve3 flat;
                if (!cad_sketch_curve(sketch, piece->entity, &flat)) continue;
                for (int i = 0; i <= 24; ++i) {
                    const double t = piece->t0 + (piece->t1 - piece->t0) * (double)i / 24.0;
                    const CadVec3 p = cad_curve3_point(&flat, t);
                    const CadVec2 d = cad_v2(p.x - axis_point.x, p.y - axis_point.y);
                    const double side = cad_v2_cross(d, unit);
                    lowest = first ? side : min_d(lowest, side);
                    highest = first ? side : max_d(highest, side);
                    first = false;
                }
                cad_curve3_free(&flat);
            }
        }
        const double span = max_d(fabs(lowest), fabs(highest));
        if (lowest < -1e-9 * max_d(1.0, span) && highest > 1e-9 * max_d(1.0, span)) {
            set_error(error, "the profile crosses its own axis of revolution");
            return false;
        }
        profile_side = 0.5 * (lowest + highest);
    }

    // Which way the sweep sets off, relative to the sketch plane's normal.
    //
    // An extrude sweeps along a direction the caller gave, so comparing
    // it with the plane's normal is a dot product. A revolve's sweep
    // direction is axis x radius, which depends on which side of the axis
    // the profile sits -- a profile to the left of the axis sets off one
    // way and a mirror image of it the other, for the same axis and the
    // same angle. Getting this from the geometry rather than assuming it
    // is what keeps a revolve from coming out inside out, which it does
    // *validly*: every face is sewn correctly to its neighbours and the
    // volume is negative.
    const bool sweep_along_normal = (profile_side < 0.0) == (angle > 0.0);

    SweptLoops swept = {NULL, 0, 0};
    WorldPieces pieces = {NULL, 0, 0};
    bool ok = true;
    for (size_t l = 0; l < loop_count_of(profile) && ok; ++l) {
        if (!lift_loop(sketch, loop_of(profile, l), &pieces, error)) {
            ok = false;
            break;
        }
        const size_t n = pieces.len;
        SweptLoop built = {CAD_ENTITY_IDS_INIT, CAD_ENTITY_IDS_INIT, CAD_ENTITY_IDS_INIT,
                           CAD_ENTITY_IDS_INIT, CAD_ENTITY_IDS_INIT, CAD_ENTITY_IDS_INIT};
        for (size_t i = 0; i < n; ++i) {
            const WorldPiece *piece = &pieces.items[i];
            array_push(&built.start_vertices, add_vertex(out, piece->start));
            array_push(&built.end_vertices, full_turn ? array_last(&built.start_vertices)
                                                      : add_vertex(out, revolve_rotate(&ra, piece->start, angle)));
        }
        const CadMat4 turn = revolve_turn(&ra, angle);
        for (size_t i = 0; i < n && ok; ++i) {
            const WorldPiece *piece = &pieces.items[i];
            const size_t next = (i + 1) % n;
            const int near_curve = add_curve_copy(out, &piece->curve);
            array_push(&built.start_edges, add_edge(out, near_curve, built.start_vertices.items[i],
                                                    built.start_vertices.items[next], piece->t0, piece->t1));
            if (full_turn) {
                // The two ends of the sweep are the same place, so the
                // profile's own edge serves as both -- which is exactly
                // what a seam is.
                array_push(&built.end_edges, array_last(&built.start_edges));
            } else {
                CadCurve3 turned = {0};  // the copy frees what it replaces, so start empty
                memset(&turned, 0, sizeof turned);  // (the copy assigns: it frees what turned held)
                cad_curve3_copy(&turned, &piece->curve);
                cad_curve3_transform(&turned, &turn);
                const int far_curve = cad_model_add_curve(out, turned);
                array_push(&built.end_edges, add_edge(out, far_curve, built.end_vertices.items[i],
                                                      built.end_vertices.items[next], piece->t0, piece->t1));
            }
            // The rail: the circular path the junction point traces.
            const CadVec3 from_axis = cad_v3_sub(piece->start, axis_origin);
            const double along = cad_v3_dot(from_axis, axis);
            const CadVec3 radial = cad_v3_sub(from_axis, cad_v3_scale(axis, along));
            const double radius = cad_v3_length(radial);
            if (radius <= 1e-12) {
                // The junction is on the axis: it does not move, so there
                // is no rail edge, only a point. That is a degeneracy the
                // surfaces cope with (it is a pole) but the topology here
                // does not, so it is refused rather than mis-built.
                set_error(error, "the profile touches its axis of revolution");
                ok = false;
                break;
            }
            const CadVec3 rail_x = cad_v3_div(radial, radius);
            const CadVec3 rail_y = cad_v3_cross(axis, rail_x);
            const int rail_curve = cad_model_add_curve(
                out, cad_circle3_make(cad_v3_add(axis_origin, cad_v3_scale(axis, along)), rail_x, rail_y, radius, 0.0,
                                      full_turn ? CAD_TWO_PI : angle));
            array_push(&built.rail_edges, add_edge(out, rail_curve, built.start_vertices.items[i],
                                                   built.end_vertices.items[i], 0.0, full_turn ? CAD_TWO_PI : angle));
        }

        for (size_t i = 0; i < n && ok; ++i) {
            const WorldPiece *piece = &pieces.items[i];
            const size_t next = (i + 1) % n;
            const int surface = cad_model_add_surface(
                out, cad_revolution_surface_make(cad_curve3_new_copy(&piece->curve), axis_origin, axis, 0.0,
                                                 full_turn ? CAD_TWO_PI : angle));
            const bool ascending = piece->t1 >= piece->t0;
            const CadEntityId rail_at_min = ascending ? built.rail_edges.items[i] : built.rail_edges.items[next];
            const CadEntityId rail_at_max = ascending ? built.rail_edges.items[next] : built.rail_edges.items[i];
            CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
            array_push(&coedges, add_coedge(out, built.start_edges.items[i], ascending ? CAD_FORWARD : CAD_REVERSED));
            array_push(&coedges, add_coedge(out, rail_at_max, CAD_FORWARD));
            array_push(&coedges, add_coedge(out, built.end_edges.items[i], ascending ? CAD_REVERSED : CAD_FORWARD));
            array_push(&coedges, add_coedge(out, rail_at_min, CAD_REVERSED));
            const CadEntityId loop_id = add_loop_take(out, &coedges, true);
            // Exactly the extrude's argument, with the sweep direction
            // worked out above instead of given.
            const bool outward = (ascending == sweep_along_normal);
            array_push(&built.side_faces,
                       add_face1(out, surface, outward ? CAD_FORWARD : CAD_REVERSED, loop_id, "side"));
        }
        array_push(&swept, built);
    }
    world_pieces_free(&pieces);
    if (!ok) {
        swept_loops_free(&swept);
        return false;
    }

    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    for (size_t i = 0; i < swept.len; ++i) {
        for (size_t k = 0; k < swept.items[i].side_faces.len; ++k) array_push(&faces, swept.items[i].side_faces.items[k]);
    }
    if (!full_turn) {
        // The two flat ends, each the profile in its own plane. The
        // starting one faces backwards along the sweep and so has its
        // axes swapped, exactly as an extrude's near cap does.
        const CadBox3 extent = profile_extent(sketch, profile);
        const double pad = max_d(1.0, cad_v3_length(cad_box3_extent(&extent))) * 0.25;
        const CadVec3 swept_x = cad_v3_sub(revolve_rotate(&ra, cad_v3_add(plane->origin, plane->x_axis), angle),
                                           revolve_rotate(&ra, plane->origin, angle));
        const CadVec3 swept_y = cad_v3_sub(revolve_rotate(&ra, cad_v3_add(plane->origin, plane->y_axis), angle),
                                           revolve_rotate(&ra, plane->origin, angle));
        const CadVec3 swept_origin = revolve_rotate(&ra, plane->origin, angle);
        // The starting cap faces backwards along the sweep and the ending
        // one forwards, so exactly one of them has its plane's axes
        // swapped -- which negates that plane's normal -- and exactly one
        // has its loops traversed backwards. Which one is which follows
        // from the sweep direction, the same as everything else here.
        array_push(&faces, revolve_cap(out, &swept, plane->origin, plane->x_axis, plane->y_axis, extent.x, extent.y,
                                       pad, sweep_along_normal, true, "start"));
        array_push(&faces, revolve_cap(out, &swept, swept_origin, swept_x, swept_y, extent.x, extent.y, pad,
                                       !sweep_along_normal, false, "end"));
    }
    swept_loops_free(&swept);

    const CadEntityId shell = cad_model_add_shell(out, faces.items, faces.len, true);
    array_free(&faces);
    *out_body = cad_model_add_body(out, &shell, 1, "revolve");

    return finish_pcurves(out, "revolution", error);
}

// --- Loft and sweep ----------------------------------------------------
//
// Both build the same thing: a stack of closed sections, corresponding
// pieces joined by a ruled surface, and a flat cap at each end. They
// differ only in where the sections come from -- given, for a loft;
// generated along a spine, for a sweep -- so the construction is written
// once and the two features supply rings to it.

// One section of a swept or lofted solid: its loops in world space, and
// the plane they lie in so the end caps can be built.
typedef struct Ring {
    WorldPieces *loops;
    size_t loop_len, loop_cap;
    CadVec3 origin;
    CadVec3 x_axis;
    CadVec3 y_axis;
    CadInterval u;
    CadInterval v;
} Ring;
typedef struct Rings {
    Ring *items;
    size_t len, cap;
} Rings;

static void ring_free(Ring *ring) {
    for (size_t l = 0; l < ring->loop_len; ++l) world_pieces_free(&ring->loops[l]);
    free(ring->loops);
}
static void rings_free(Rings *rings) {
    for (size_t i = 0; i < rings->len; ++i) ring_free(&rings->items[i]);
    array_free(rings);
}
static WorldPieces *ring_add_loop(Ring *ring) {
    if (ring->loop_len == ring->loop_cap) {
        ring->loop_cap = ring->loop_cap ? ring->loop_cap * 2 : 2;
        ring->loops = xrealloc(ring->loops, ring->loop_cap * sizeof *ring->loops);
    }
    WorldPieces *p = &ring->loops[ring->loop_len++];
    *p = (WorldPieces){NULL, 0, 0};
    return p;
}
static Ring ring_empty(void) {
    Ring ring;
    memset(&ring, 0, sizeof ring);
    return ring;
}

typedef struct RuledCap {
    const Rings *rings;
    const CadEntityIds *ring_edges;  // [level * loop_count + loop]
    size_t loop_count;
} RuledCap;

// The caps, as for an extrude: the near one's axes swapped so its normal
// points away from the sweep, and its loops traversed backwards, which
// is what leaves every edge used once each way.
static CadEntityId ruled_cap(CadModel *out, const RuledCap *c, size_t level, bool near_end) {
    const Ring *ring = &c->rings->items[level];
    const double pad = max_d(1.0, max_d(cad_interval_width(ring->u), cad_interval_width(ring->v))) * 0.25;
    const int surface = cad_model_add_surface(
        out, cad_plane_surface_make(ring->origin, near_end ? ring->y_axis : ring->x_axis,
                                    near_end ? ring->x_axis : ring->y_axis, (near_end ? ring->v.lo : ring->u.lo) - pad,
                                    (near_end ? ring->v.hi : ring->u.hi) + pad,
                                    (near_end ? ring->u.lo : ring->v.lo) - pad,
                                    (near_end ? ring->u.hi : ring->v.hi) + pad));
    CadEntityIds loops = CAD_ENTITY_IDS_INIT;
    for (size_t l = 0; l < c->loop_count; ++l) {
        const CadEntityIds *edges = &c->ring_edges[level * c->loop_count + l];
        CadEntityIds coedges = near_end ? reversed_coedges(out, edges) : forward_coedges(out, edges);
        array_push(&loops, add_loop_take(out, &coedges, l == 0));
    }
    const CadEntityId face =
        cad_model_add_face(out, surface, CAD_FORWARD, loops.items, loops.len, near_end ? "start" : "end", 1e-7);
    array_free(&loops);
    return face;
}

static bool build_ruled_solid(const Rings *rings, const char *name, CadModel *out, CadEntityId *out_body,
                              Str *error) {
    if (rings->len < 2) {
        set_error(error, "a lofted or swept solid needs at least two sections");
        return false;
    }
    const size_t levels = rings->len;
    const size_t loop_count = rings->items[0].loop_len;
    for (size_t s = 0; s < levels; ++s) {
        if (rings->items[s].loop_len != loop_count) {
            set_error(error, "every section must have the same number of loops");
            return false;
        }
        for (size_t l = 0; l < loop_count; ++l) {
            // Every section must have the same number of boundary pieces
            // in each loop, because one ruled surface runs between each
            // corresponding pair. Matching sections that do not
            // correspond -- a triangle to a circle -- is a real feature
            // and a much larger one: it needs the sections
            // re-parameterised against each other first, and guessing a
            // correspondence is how a loft produces a twisted,
            // self-intersecting mess that still validates.
            if (rings->items[s].loops[l].len != rings->items[0].loops[l].len) {
                str_clear(error);
                str_appendf(error,
                            "every section must have the same number of boundary pieces (%zu here, %zu in section %zu)",
                            rings->items[0].loops[l].len, rings->items[s].loops[l].len, s);
                return false;
            }
        }
    }

    // Vertices and ring edges, level by level ([level * loop_count + loop]).
    const size_t slots = levels * loop_count;
    CadEntityIds *vertices = xcalloc(slots ? slots : 1, sizeof *vertices);
    CadEntityIds *ring_edges = xcalloc(slots ? slots : 1, sizeof *ring_edges);
    for (size_t s = 0; s < levels; ++s) {
        for (size_t l = 0; l < loop_count; ++l) {
            const WorldPieces *pieces = &rings->items[s].loops[l];
            CadEntityIds *v = &vertices[s * loop_count + l];
            for (size_t i = 0; i < pieces->len; ++i) array_push(v, add_vertex(out, pieces->items[i].start));
            for (size_t i = 0; i < pieces->len; ++i) {
                const int curve = add_curve_copy(out, &pieces->items[i].curve);
                array_push(&ring_edges[s * loop_count + l],
                           add_edge(out, curve, v->items[i], v->items[(i + 1) % pieces->len], pieces->items[i].t0,
                                    pieces->items[i].t1));
            }
        }
    }

    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s + 1 < levels; ++s) {
        for (size_t l = 0; l < loop_count; ++l) {
            const WorldPieces *pieces = &rings->items[s].loops[l];
            const WorldPieces *upper = &rings->items[s + 1].loops[l];
            const size_t n = pieces->len;
            CadEntityIds rails = CAD_ENTITY_IDS_INIT;
            for (size_t i = 0; i < n; ++i) {
                const int curve =
                    cad_model_add_curve(out, cad_line3_from_points(pieces->items[i].start, upper->items[i].start));
                array_push(&rails, add_edge(out, curve, vertices[s * loop_count + l].items[i],
                                            vertices[(s + 1) * loop_count + l].items[i], 0.0, 1.0));
            }
            for (size_t i = 0; i < n; ++i) {
                const size_t next = (i + 1) % n;
                // A ruled surface between the two corresponding pieces.
                // Its v runs from this section to the next and its u
                // along the pieces, so the extrude's orientation argument
                // carries over unchanged.
                const int surface = cad_model_add_surface(
                    out, cad_ruled_surface_make(cad_curve3_new_copy(&pieces->items[i].curve),
                                                cad_curve3_new_copy(&upper->items[i].curve)));
                const bool ascending = pieces->items[i].t1 >= pieces->items[i].t0;
                const CadEntityId rail_at_min = ascending ? rails.items[i] : rails.items[next];
                const CadEntityId rail_at_max = ascending ? rails.items[next] : rails.items[i];
                CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
                array_push(&coedges, add_coedge(out, ring_edges[s * loop_count + l].items[i],
                                                ascending ? CAD_FORWARD : CAD_REVERSED));
                array_push(&coedges, add_coedge(out, rail_at_max, CAD_FORWARD));
                array_push(&coedges, add_coedge(out, ring_edges[(s + 1) * loop_count + l].items[i],
                                                ascending ? CAD_REVERSED : CAD_FORWARD));
                array_push(&coedges, add_coedge(out, rail_at_min, CAD_REVERSED));
                const CadEntityId loop_id = add_loop_take(out, &coedges, true);
                array_push(&faces, add_face1(out, surface, ascending ? CAD_FORWARD : CAD_REVERSED, loop_id, "side"));
            }
            array_free(&rails);
        }
    }

    const RuledCap cap = {rings, ring_edges, loop_count};
    array_push(&faces, ruled_cap(out, &cap, 0, true));
    array_push(&faces, ruled_cap(out, &cap, levels - 1, false));
    for (size_t i = 0; i < slots; ++i) {
        array_free(&vertices[i]);
        array_free(&ring_edges[i]);
    }
    free(vertices);
    free(ring_edges);

    const CadEntityId shell = cad_model_add_shell(out, faces.items, faces.len, true);
    array_free(&faces);
    *out_body = cad_model_add_body(out, &shell, 1, name);

    return finish_pcurves(out, name, error);
}

// The plane a sketch profile lies in, and the profile's extent within it.
static void ring_plane_from_sketch(const CadSketch *sketch, const CadSketchProfile *profile, Ring *ring) {
    const CadBox3 extent = profile_extent(sketch, profile);
    ring->origin = sketch->plane.origin;
    ring->x_axis = sketch->plane.x_axis;
    ring->y_axis = sketch->plane.y_axis;
    ring->u = extent.x;
    ring->v = extent.y;
}

bool cad_loft_profiles(const CadSketch *const *sketches, size_t sketch_count, const CadSketchProfile *profiles,
                       size_t profile_count, CadModel *out, CadEntityId *out_body, Str *error) {
    str_clear(error);
    if (sketch_count != profile_count || sketch_count < 2) {
        set_error(error, "a loft needs at least two sections");
        return false;
    }
    Rings rings = {NULL, 0, 0};
    for (size_t s = 0; s < sketch_count; ++s) {
        Ring ring = ring_empty();
        for (size_t l = 0; l < loop_count_of(&profiles[s]); ++l) {
            if (!lift_loop(sketches[s], loop_of(&profiles[s], l), ring_add_loop(&ring), error)) {
                ring_free(&ring);
                rings_free(&rings);
                return false;
            }
        }
        ring_plane_from_sketch(sketches[s], &profiles[s], &ring);
        array_push(&rings, ring);
    }
    const bool ok = build_ruled_solid(&rings, "loft", out, out_body, error);
    rings_free(&rings);
    return ok;
}

bool cad_sweep_profile(const CadSketch *sketch, const CadSketchProfile *profile, const CadCurve3 *spine,
                       int sections, double twist, double end_scale, CadModel *out, CadEntityId *out_body,
                       Str *error) {
    str_clear(error);
    if (sections < 2) {
        set_error(error, "a sweep needs at least two sections");
        return false;
    }
    if (!(end_scale > 0.0)) {
        set_error(error, "a sweep's end scale must be positive");
        return false;
    }
    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(spine, &lo, &hi);

    // Rotation-minimizing frames, not Frenet.
    //
    // The Frenet frame is undefined wherever the spine is momentarily
    // straight and spins through 180 degrees at an inflection, so a
    // Frenet sweep along an S-curve twists the profile visibly and a
    // sweep along a straight run has no frame at all. Part A.7 computes
    // the rotation-minimizing frame by double reflection, which is
    // defined everywhere the tangent is and carries no twist of its own
    // -- leaving whatever twist the feature asks for, and no more.
    double *parameters = xmalloc((size_t)sections * sizeof *parameters);
    for (int i = 0; i < sections; ++i) {
        parameters[i] = lo + (hi - lo) * (double)i / (double)(sections - 1);
    }
    CadFrames frames = {NULL, 0, 0};
    cad_rotation_minimizing_frames(spine, parameters, (size_t)sections, sketch->plane.x_axis, &frames);
    free(parameters);
    if (frames.len != (size_t)sections) {
        set_error(error, "could not build frames along the spine");
        free(frames.items);
        return false;
    }

    // The profile's own frame, which each section is mapped out of.
    CadMat4 from_sketch = cad_mat4_identity();
    {
        const CadMat4 frame =
            cad_mat4_frame(sketch->plane.origin, cad_sketch_plane_normal(&sketch->plane), sketch->plane.x_axis);
        const CadTolerance tol = CAD_TOLERANCE_INIT;
        if (!cad_mat4_inverse(&frame, &from_sketch, &tol)) {
            set_error(error, "the sketch plane is degenerate");
            free(frames.items);
            return false;
        }
    }

    Rings rings = {NULL, 0, 0};
    bool ok = true;
    for (size_t i = 0; i < frames.len && ok; ++i) {
        const CadFrame *f = &frames.items[i];
        const double along = (double)i / (double)(frames.len - 1);
        const double scale = 1.0 + (end_scale - 1.0) * along;
        const CadMat4 m_frame = cad_mat4_frame(f->origin, f->tangent, f->normal);
        const CadMat4 m_twist = cad_mat4_rotation(cad_v3(0.0, 0.0, 1.0), twist * along);
        const CadMat4 m_scale = cad_mat4_scaling(cad_v3(scale, scale, 1.0));
        const CadMat4 a = cad_mat4_mul(&m_frame, &m_twist);
        const CadMat4 b = cad_mat4_mul(&a, &m_scale);
        const CadMat4 place = cad_mat4_mul(&b, &from_sketch);

        Ring ring = ring_empty();
        for (size_t l = 0; l < loop_count_of(profile); ++l) {
            WorldPieces *lifted = ring_add_loop(&ring);
            if (!lift_loop(sketch, loop_of(profile, l), lifted, error)) {
                ok = false;
                break;
            }
            for (size_t k = 0; k < lifted->len; ++k) {
                WorldPiece *piece = &lifted->items[k];
                cad_curve3_transform(&piece->curve, &place);
                piece->start = cad_curve3_point(&piece->curve, piece->t0);
                piece->end = cad_curve3_point(&piece->curve, piece->t1);
            }
        }
        if (!ok) {
            ring_free(&ring);
            break;
        }
        const CadBox3 extent = profile_extent(sketch, profile);
        ring.origin = f->origin;
        ring.x_axis = f->normal;
        ring.y_axis = f->binormal;
        ring.u = cad_interval(extent.x.lo * scale, extent.x.hi * scale);
        ring.v = cad_interval(extent.y.lo * scale, extent.y.hi * scale);
        array_push(&rings, ring);
    }
    free(frames.items);
    if (ok) ok = build_ruled_solid(&rings, "sweep", out, out_body, error);
    rings_free(&rings);
    return ok;
}

// --- Naming an edge by the faces it lies between -----------------------
//
// Part B.4 will not guess: it reports a reference it cannot pin down as
// ambiguous rather than picking one, deliberately, because resolving
// wrongly costs a silently incorrect part. A box's twelve edges are
// alike in everything it scores on, so a direct reference to one of them
// is ambiguous against the rest and always will be. Its two faces are
// not alike -- different normals, different roles, different neighbours
// -- so naming them instead is both stronger and the usual practice.

static bool ids_contain(const CadEntityIds *ids, CadEntityId id) {
    for (size_t i = 0; i < ids->len; ++i)
        if (ids->items[i] == id) return true;
    return false;
}

static StrView face_name_view(const CadFace *face) {
    return sv_from_cstr(str_cstr(&face->name));
}

bool cad_capture_edge_between_faces(const CadModel *model, CadEntityId edge, int generating_feature,
                                    CadEntityName *face_a, CadEntityName *face_b) {
    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    for (size_t f = 0; f < model->faces.len; ++f) {
        const CadFace *face = &model->faces.items[f];
        for (size_t k = 0; k < face->loops.len; ++k) {
            const CadLoop *loop = cad_model_loop(model, face->loops.items[k]);
            if (loop == NULL) continue;
            for (size_t c = 0; c < loop->coedges.len; ++c) {
                const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[c]);
                if (coedge != NULL && coedge->edge == edge && !ids_contain(&faces, face->id)) {
                    array_push(&faces, face->id);
                }
            }
        }
    }
    if (faces.len != 2) {
        array_free(&faces);
        return false;
    }
    CadEntityName a;
    cad_capture_face_name(model, faces.items[0], generating_feature,
                          face_name_view(cad_model_face(model, faces.items[0])), &a);
    CadEntityName b;
    cad_capture_face_name(model, faces.items[1], generating_feature,
                          face_name_view(cad_model_face(model, faces.items[1])), &b);
    array_free(&faces);
    cad_entity_name_free(face_a);
    *face_a = a;
    cad_entity_name_free(face_b);
    *face_b = b;
    return true;
}

// Every edge a face's loops use, in loop order, duplicates kept.
static void edges_of(const CadModel *model, CadEntityId face_id, CadEntityIds *ids) {
    const CadFace *face = cad_model_face(model, face_id);
    if (face == NULL) return;
    for (size_t k = 0; k < face->loops.len; ++k) {
        const CadLoop *loop = cad_model_loop(model, face->loops.items[k]);
        if (loop == NULL) continue;
        for (size_t c = 0; c < loop->coedges.len; ++c) {
            const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[c]);
            if (coedge != NULL) array_push(ids, coedge->edge);
        }
    }
}

bool cad_resolve_edge_between_faces(const CadModel *model, CadEntityId body, const CadEntityName *face_a,
                                    const CadEntityName *face_b, CadEntityId *out, Str *error) {
    (void)body;
    const CadNamingOptions options = CAD_NAMING_OPTIONS_INIT;
    CadResolveResult a;
    CadResolveResult b;
    cad_resolve_face(model, face_a, &options, &a);
    cad_resolve_face(model, face_b, &options, &b);
    if (a.status != CAD_RESOLVED || b.status != CAD_RESOLVED) {
        const CadResolveStatus status = a.status != CAD_RESOLVED ? a.status : b.status;
        str_clear(error);
        str_appendf(error, "a face this edge lies between could not be found again (%s)",
                    status == CAD_AMBIGUOUS ? "ambiguous" : "lost");
        cad_resolve_result_free(&a);
        cad_resolve_result_free(&b);
        return false;
    }
    // The edge the two resolved faces share. Two faces of a solid share
    // at most one edge unless they meet twice, which is why finding more
    // than one is reported rather than picked from.
    CadEntityIds first = CAD_ENTITY_IDS_INIT;
    CadEntityIds second = CAD_ENTITY_IDS_INIT;
    CadEntityIds shared = CAD_ENTITY_IDS_INIT;
    edges_of(model, a.entity, &first);
    edges_of(model, b.entity, &second);
    cad_resolve_result_free(&a);
    cad_resolve_result_free(&b);
    for (size_t i = 0; i < first.len; ++i) {
        const CadEntityId edge = first.items[i];
        if (!ids_contain(&second, edge)) continue;
        if (!ids_contain(&shared, edge)) array_push(&shared, edge);
    }
    array_free(&first);
    array_free(&second);
    if (shared.len != 1) {
        str_clear(error);
        str_appendf(error,
                    "the two faces this edge lies between now share %zu edges, so which one was meant is no longer "
                    "clear",
                    shared.len);
        array_free(&shared);
        return false;
    }
    *out = shared.items[0];
    array_free(&shared);
    return true;
}

// --- Blends: fillets and chamfers (Part E.3) ---------------------------
//
// The whole operation is local. Nothing outside the four faces around the
// edge is looked at, let alone classified, and no surface is intersected
// with one it is tangent to -- which is the entire reason this is not
// done as a boolean. See the header for the post-mortem of the attempt
// that was.

// Everything the surgery needs to know about one edge, worked out once
// and checked once, so that the rebuild below can be pure bookkeeping.
typedef struct BlendSite {
    CadEntityId edge;
    CadEntityId vertex[2];  // the edge's two ends
    CadVec3 point[2];
    CadVec3 direction;  // unit, from end 0 to end 1
    double length;

    CadEntityId face[2];  // the two faces along it
    CadVec3 normal[2];    // their *outward* normals
    CadVec3 into[2];      // into each face, square to the edge

    // Which way the material turns at this edge. A convex blend takes
    // material away, a concave one puts it back; the two differ by the
    // side the ball rolls on and by nothing else.
    bool convex;

    CadEntityId end_face[2];  // the face across each end
    // adjacent[f][k] is the edge of face[f] meeting this one at end k, and
    // the parameter along it that the blend trims it back to.
    CadEntityId adjacent[2][2];
    double adjacent_param[2][2];

    CadVec3 centre[2];      // the rolling ball's axis, at each end
    CadVec3 tangent[2][2];  // tangent[f][k]: where the blend meets face[f] at end k
} BlendSite;

static void blend_site_init(BlendSite *s) {
    memset(s, 0, sizeof *s);
    s->edge = CAD_NO_ENTITY;
    for (int i = 0; i < 2; ++i) {
        s->vertex[i] = CAD_NO_ENTITY;
        s->face[i] = CAD_NO_ENTITY;
        s->end_face[i] = CAD_NO_ENTITY;
        for (int k = 0; k < 2; ++k) s->adjacent[i][k] = CAD_NO_ENTITY;
    }
    s->convex = true;
}

// The average of samples along a face's outer boundary. Used only to ask
// which side of the edge the face is on -- see the note at its one call
// site for why that question cannot be answered from the normals.
static CadVec3 outer_boundary_centroid(const CadModel *model, CadEntityId face) {
    const CadFace *f = cad_model_face(model, face);
    if (f == NULL) return cad_v3(0.0, 0.0, 0.0);
    CadVec3 sum = cad_v3(0.0, 0.0, 0.0);
    int count = 0;
    for (size_t k = 0; k < f->loops.len; ++k) {
        const CadLoop *loop = cad_model_loop(model, f->loops.items[k]);
        if (loop == NULL || !loop->is_outer) continue;
        for (size_t c = 0; c < loop->coedges.len; ++c) {
            const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[c]);
            if (coedge == NULL) continue;
            const CadEdge *edge = cad_model_edge(model, coedge->edge);
            const CadCurve3 *curve = edge != NULL ? cad_model_curve_at(model, edge->curve) : NULL;
            if (curve == NULL) continue;
            for (int i = 0; i < 8; ++i) {
                const double s = (double)i / 8.0;
                sum = cad_v3_add(sum, cad_curve3_point(curve, edge->t_start + (edge->t_end - edge->t_start) * s));
                ++count;
            }
        }
    }
    return count > 0 ? cad_v3_scale(sum, 1.0 / (double)count) : cad_v3(0.0, 0.0, 0.0);
}

// The face's outward normal, which for a plane is a constant and for a
// reversed face is the surface's own normal flipped.
static bool planar_face_normal(const CadModel *model, CadEntityId face, CadVec3 *out) {
    const CadFace *f = cad_model_face(model, face);
    if (f == NULL) return false;
    const CadSurface *s = cad_model_surface_at(model, f->surface);
    if (s == NULL || s->kind != CAD_SURFACE_PLANE) return false;
    CadVec3 n = cad_v3_normalized(cad_v3_cross(s->as.plane.x_axis, s->as.plane.y_axis));
    if (f->orientation == CAD_REVERSED) n = cad_v3_scale(n, -1.0);
    *out = n;
    return true;
}

// The two edges of `face` that meet `edge` at its two ends, found by
// walking the loop rather than by searching: a face can touch an edge's
// end vertex somewhere else entirely, and the one that matters is the one
// next to it in the traversal.
static bool neighbours_in_face(const CadModel *model, CadEntityId face, CadEntityId edge, CadEntityId v0,
                               CadEntityId *at_v0, CadEntityId *at_v1, Str *error) {
    const CadFace *f = cad_model_face(model, face);
    if (f == NULL) {
        set_error(error, "the face along the edge is missing");
        return false;
    }
    for (size_t k = 0; k < f->loops.len; ++k) {
        const CadLoop *loop = cad_model_loop(model, f->loops.items[k]);
        if (loop == NULL) continue;
        const size_t n = loop->coedges.len;
        for (size_t i = 0; i < n; ++i) {
            const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[i]);
            if (coedge == NULL || coedge->edge != edge) continue;
            if (n < 3) {
                set_error(error,
                          "the loop along this edge has fewer than three sides, so there is no corner to trim back to");
                return false;
            }
            const CadCoEdge *before = cad_model_coedge(model, loop->coedges.items[(i + n - 1) % n]);
            const CadCoEdge *after = cad_model_coedge(model, loop->coedges.items[(i + 1) % n]);
            if (before == NULL || after == NULL) {
                set_error(error, "the loop along this edge is broken");
                return false;
            }
            const bool forward = cad_model_coedge_start_vertex(model, loop->coedges.items[i]) == v0;
            *at_v0 = forward ? before->edge : after->edge;
            *at_v1 = forward ? after->edge : before->edge;
            if (*at_v0 == edge || *at_v1 == edge || *at_v0 == *at_v1) {
                set_error(error, "this edge meets itself around its face, which a blend cannot trim");
                return false;
            }
            return true;
        }
    }
    set_error(error, "the edge is not in any loop of the face that claims it");
    return false;
}

// The other face using `edge`.
static CadEntityId face_across(const CadModel *model, CadEntityId edge, CadEntityId known) {
    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    cad_model_faces_of_edge(model, edge, &faces);
    CadEntityId found = CAD_NO_ENTITY;
    for (size_t i = 0; i < faces.len; ++i) {
        if (faces.items[i] != known) {
            found = faces.items[i];
            break;
        }
    }
    array_free(&faces);
    return found;
}

// Where along `edge` the blend trims it back to, and -- just as much the
// point -- which of the two ways it can fail it failed.
//
// Note what is NOT used here: closest-point clamps to the curve's domain
// rather than reporting that it ran off the end, so a target well past
// the far end comes back as the far endpoint and reads as "this edge does
// not point the right way" when the truth is "this radius does not fit".
// Both are refusals, but only one of them tells the user to type a
// smaller number, so the arithmetic is done here where the two can be
// told apart.
static bool trim_parameter(const CadModel *model, CadEntityId edge, CadEntityId vertex, CadVec3 target,
                           const CadTolerance *tolerance, double *out, Str *error) {
    const CadEdge *e = cad_model_edge(model, edge);
    const CadCurve3 *curve = e != NULL ? cad_model_curve_at(model, e->curve) : NULL;
    if (curve == NULL) {
        set_error(error, "an edge next to the blend has no curve");
        return false;
    }
    const double drop = e->start_vertex == vertex ? e->t_start : e->t_end;
    const double keep = e->start_vertex == vertex ? e->t_end : e->t_start;
    const CadVec3 corner = cad_curve3_point(curve, drop);
    const CadVec3 far = cad_curve3_point(curve, keep);
    const CadVec3 span = cad_v3_sub(far, corner);
    const double span_length = cad_v3_length(span);
    if (curve->kind != CAD_CURVE_LINE || !(span_length > 0.0)) {
        set_error(error,
                  "the edge next to the blend is not straight, so the blend surface would have to be intersected "
                  "with the face beyond it rather than simply stopping there");
        return false;
    }
    const CadVec3 direction = cad_v3_scale(span, 1.0 / span_length);
    const CadVec3 relative = cad_v3_sub(target, corner);
    const double along = cad_v3_dot(relative, direction);
    if (!cad_tol_same_point3(tolerance, cad_v3_add(corner, cad_v3_scale(direction, along)), target)) {
        set_error(error,
                  "the edge next to the blend does not run away from the corner in the direction the blend trims, "
                  "so there is no point on it to trim back to");
        return false;
    }
    const double fraction = along / span_length;
    if (fraction >= 1.0 - 1e-9) {
        set_error(error,
                  "the blend is too large for the face next to it: trimming back that far would run past the far "
                  "end of a neighbouring edge");
        return false;
    }
    if (fraction <= 1e-9) {
        set_error(error, "the blend does not reach into the face next to it");
        return false;
    }
    *out = drop + (keep - drop) * fraction;
    return true;
}

static bool describe_blend_site(const CadModel *model, CadEntityId body, CadEntityId edge,
                                const CadBlendOptions *options, BlendSite *site, Str *error) {
    if (cad_model_body(model, body) == NULL) {
        set_error(error, "no such body");
        return false;
    }
    if (!(options->radius > 0.0)) {
        set_error(error, "a blend needs a positive radius");
        return false;
    }
    const CadEdge *e = cad_model_edge(model, edge);
    if (e == NULL) {
        set_error(error, "no such edge");
        return false;
    }
    if (e->start_vertex == e->end_vertex && e->start_vertex != CAD_NO_ENTITY) {
        set_error(error, "a closed edge has no two ends for the blend to stop at");
        return false;
    }
    const CadCurve3 *curve = cad_model_curve_at(model, e->curve);
    if (curve == NULL || curve->kind != CAD_CURVE_LINE) {
        set_error(error,
                  "this blend handles straight edges only; a curved edge needs the blend surface to be intersected "
                  "with its neighbours, which is a later piece of work");
        return false;
    }

    site->edge = edge;
    site->vertex[0] = e->start_vertex;
    site->vertex[1] = e->end_vertex;
    site->point[0] = cad_model_edge_start_point(model, edge);
    site->point[1] = cad_model_edge_end_point(model, edge);
    const CadVec3 along = cad_v3_sub(site->point[1], site->point[0]);
    site->length = cad_v3_length(along);
    if (!(site->length > 0.0)) {
        set_error(error, "the edge has no length");
        return false;
    }
    site->direction = cad_v3_scale(along, 1.0 / site->length);

    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    cad_model_faces_of_edge(model, edge, &faces);
    if (faces.len != 2) {
        str_clear(error);
        str_appendf(error, "this edge is used by %zu faces; a blend needs exactly two", faces.len);
        array_free(&faces);
        return false;
    }
    site->face[0] = faces.items[0];
    site->face[1] = faces.items[1];
    array_free(&faces);
    for (int f = 0; f < 2; ++f) {
        if (!planar_face_normal(model, site->face[f], &site->normal[f])) {
            set_error(error,
                      "this blend handles planar faces only, and the face on one side of the edge is not a plane");
            return false;
        }
    }
    if (cad_v3_length(cad_v3_cross(site->normal[0], site->normal[1])) <= 1e-9) {
        set_error(error, "the two faces along this edge are parallel, so there is no corner to blend");
        return false;
    }

    // WHICH SIDE THE FACE IS ON cannot be read off the two normals. A
    // box's convex corner and an L's reflex corner present the very same
    // pair of normals -- what differs is which way each face extends from
    // the edge, and that has to be asked of the face's own boundary.
    const CadVec3 middle = cad_v3_scale(cad_v3_add(site->point[0], site->point[1]), 0.5);
    for (int f = 0; f < 2; ++f) {
        const CadVec3 across = cad_v3_normalized(cad_v3_cross(site->normal[f], site->direction));
        const double side = cad_v3_dot(cad_v3_sub(outer_boundary_centroid(model, site->face[f]), middle), across);
        if (fabs(side) <= 1e-9) {
            set_error(error, "the face along this edge straddles it, so which way it extends is not clear");
            return false;
        }
        site->into[f] = side > 0.0 ? across : cad_v3_scale(across, -1.0);
    }
    site->convex = cad_v3_dot(site->into[0], site->normal[1]) < 0.0;

    // The rolling ball. Its centre is the point at distance `radius` from
    // both planes, square to the edge -- on the material side for a
    // convex blend, which removes material, and in the void for a concave
    // one, which adds it. That single sign is the whole difference.
    const double sign = site->convex ? -1.0 : 1.0;
    const CadMat3 frame = cad_mat3_from_rows(site->normal[0], site->normal[1], site->direction);
    CadVec3 offset = cad_v3(0.0, 0.0, 0.0);
    const CadTolerance solve_tol = CAD_TOLERANCE_INIT;
    if (!cad_mat3_solve(&frame, cad_v3(sign * options->radius, sign * options->radius, 0.0), &offset, &solve_tol)) {
        set_error(error, "the rolling ball's centre is not determined at this edge");
        return false;
    }
    for (int k = 0; k < 2; ++k) site->centre[k] = cad_v3_add(site->point[k], offset);

    // Where the blend meets each face. For a fillet that is where the
    // ball touches, which is only `radius` from the edge when the faces
    // meet squarely and is further when they meet at a sharper angle. For
    // a chamfer `radius` is the setback itself, which is what a chamfer
    // is specified by.
    for (int f = 0; f < 2; ++f) {
        for (int k = 0; k < 2; ++k) {
            site->tangent[f][k] = options->kind == CAD_BLEND_FILLET
                                      ? cad_v3_sub(site->centre[k], cad_v3_scale(site->normal[f], sign * options->radius))
                                      : cad_v3_add(site->point[k], cad_v3_scale(site->into[f], options->radius));
        }
        // A cross-check of the side test above: the blend has to land
        // inside the face it trims, not behind it.
        if (cad_v3_dot(cad_v3_sub(site->tangent[f][0], site->point[0]), site->into[f]) <= 0.0) {
            set_error(error, "the blend lands outside the face it would trim");
            return false;
        }
    }

    // The faces across the edge's two ends. The blend's cross-section
    // lives in each of them, so each has to be a plane square to the
    // edge -- otherwise the cross-section is not a circle and the end
    // needs the blend surface intersected with whatever is there.
    for (int k = 0; k < 2; ++k) {
        for (int f = 0; f < 2; ++f) {
            CadEntityId at_v0 = CAD_NO_ENTITY;
            CadEntityId at_v1 = CAD_NO_ENTITY;
            if (!neighbours_in_face(model, site->face[f], edge, site->vertex[0], &at_v0, &at_v1, error)) {
                return false;
            }
            site->adjacent[f][0] = at_v0;
            site->adjacent[f][1] = at_v1;
        }
        const CadEntityId across_a = face_across(model, site->adjacent[0][k], site->face[0]);
        const CadEntityId across_b = face_across(model, site->adjacent[1][k], site->face[1]);
        if (across_a == CAD_NO_ENTITY || across_a != across_b) {
            set_error(error,
                      "the two faces along this edge do not meet a single common face at one of its ends, so the "
                      "blend has nothing to stop against there");
            return false;
        }
        site->end_face[k] = across_a;
        CadVec3 end_normal;
        if (!planar_face_normal(model, site->end_face[k], &end_normal)) {
            set_error(error, "the face across one end of this edge is not a plane");
            return false;
        }
        if (fabs(cad_v3_dot(end_normal, site->direction)) < 1.0 - 1e-9) {
            set_error(error,
                      "the face across one end of this edge is not square to it; a blend that runs out onto a "
                      "slanted face needs its surface intersected with that face, which is a later piece of work");
            return false;
        }
    }
    if (site->adjacent[0][0] == site->adjacent[1][0] || site->adjacent[0][1] == site->adjacent[1][1]) {
        set_error(error, "the two faces along this edge share another edge at one of its ends");
        return false;
    }

    for (int f = 0; f < 2; ++f) {
        for (int k = 0; k < 2; ++k) {
            if (!trim_parameter(model, site->adjacent[f][k], site->vertex[k], site->tangent[f][k],
                                &options->tolerance, &site->adjacent_param[f][k], error)) {
                return false;
            }
        }
    }
    return true;
}

// One trim to apply while copying: this edge, at this end, now stops at
// this new vertex and this new parameter.
typedef struct EdgeTrim {
    CadEntityId edge;
    CadEntityId vertex;
    CadEntityId replacement;
    double parameter;
} EdgeTrim;

// The copy of the rest of the body: each source curve, surface, vertex
// and edge copied once, on first use.
typedef struct BlendCopy {
    const CadModel *src;
    CadModel *out;
    int *curve_map;
    int *surface_map;
    CadEntityId *vertex_map;
    CadEntityId *edge_map;
    EdgeTrim trims[4];
} BlendCopy;

// (HEAD indexed its maps with ids it had not checked and copied geometry
// it had not checked for null; a dangling id maps to CAD_NO_ENTITY or a
// null geometry entry here instead.)
static int map_curve(BlendCopy *c, int index) {
    if (index < 0 || (size_t)index >= c->src->curves.len) {
        array_push(&c->out->curves, (CadCurve3 *)NULL);
        return (int)c->out->curves.len - 1;
    }
    int *slot = &c->curve_map[index];
    if (*slot < 0) {
        const CadCurve3 *curve = c->src->curves.items[index];
        if (curve != NULL) {
            *slot = add_curve_copy(c->out, curve);
        } else {
            array_push(&c->out->curves, (CadCurve3 *)NULL);
            *slot = (int)c->out->curves.len - 1;
        }
    }
    return *slot;
}
static int map_surface(BlendCopy *c, int index) {
    if (index < 0 || (size_t)index >= c->src->surfaces.len) {
        array_push(&c->out->surfaces, (CadSurface *)NULL);
        return (int)c->out->surfaces.len - 1;
    }
    int *slot = &c->surface_map[index];
    if (*slot < 0) {
        const CadSurface *surface = c->src->surfaces.items[index];
        if (surface != NULL) {
            CadSurface copy = {0};  // the copy frees what it replaces, so start empty
            memset(&copy, 0, sizeof copy);
            cad_surface_copy(&copy, surface);
            *slot = cad_model_add_surface(c->out, copy);
        } else {
            array_push(&c->out->surfaces, (CadSurface *)NULL);
            *slot = (int)c->out->surfaces.len - 1;
        }
    }
    return *slot;
}
static CadEntityId map_vertex(BlendCopy *c, CadEntityId id) {
    const CadVertex *v = cad_model_vertex(c->src, id);
    if (v == NULL) return CAD_NO_ENTITY;
    CadEntityId *slot = &c->vertex_map[id];
    if (*slot == CAD_NO_ENTITY) *slot = cad_model_add_vertex(c->out, v->point, v->tolerance);
    return *slot;
}
static CadEntityId map_edge(BlendCopy *c, CadEntityId id) {
    const CadEdge *e = cad_model_edge(c->src, id);
    if (e == NULL) return CAD_NO_ENTITY;
    if (c->edge_map[id] != CAD_NO_ENTITY) return c->edge_map[id];
    CadEntityId start = CAD_NO_ENTITY;
    CadEntityId end = CAD_NO_ENTITY;
    double t_start = e->t_start;
    double t_end = e->t_end;
    for (int i = 0; i < 4; ++i) {
        const EdgeTrim *trim = &c->trims[i];
        if (trim->edge != id) continue;
        if (e->start_vertex == trim->vertex) {
            start = trim->replacement;
            t_start = trim->parameter;
        } else if (e->end_vertex == trim->vertex) {
            end = trim->replacement;
            t_end = trim->parameter;
        }
    }
    if (start == CAD_NO_ENTITY) start = map_vertex(c, e->start_vertex);
    if (end == CAD_NO_ENTITY) end = map_vertex(c, e->end_vertex);
    const int curve = map_curve(c, e->curve);
    c->edge_map[id] = cad_model_add_edge(c->out, curve, start, end, t_start, t_end, e->tolerance);
    return c->edge_map[id];
}

static bool stitch_blend(const CadModel *src, CadEntityId body, const BlendSite *site, const CadBlendOptions *options,
                         CadModel *out, CadEntityId *out_body, Str *error) {
    const CadBody *src_body = cad_model_body(src, body);
    const CadFace *first_face = cad_model_face(src, site->face[0]);
    if (src_body == NULL || first_face == NULL) {
        set_error(error, "the body went missing between describing the blend and building it");
        return false;
    }
    const CadEntityId blend_shell = first_face->shell;

    // --- The blend's own geometry --------------------------------------
    CadEntityId tangent_vertex[2][2];
    for (int f = 0; f < 2; ++f) {
        for (int k = 0; k < 2; ++k) tangent_vertex[f][k] = add_vertex(out, site->tangent[f][k]);
    }

    // The two lines where the blend meets the faces it trims. Each runs
    // from the edge's end 0 to its end 1, which is the direction the
    // original edge ran, so a loop that used the original edge keeps its
    // coedge's orientation unchanged.
    CadEntityId tangent_edge[2];
    for (int f = 0; f < 2; ++f) {
        const int c = cad_model_add_curve(out, cad_line3_from_points(site->tangent[f][0], site->tangent[f][1]));
        tangent_edge[f] = add_edge(out, c, tangent_vertex[f][0], tangent_vertex[f][1], 0.0, 1.0);
    }

    // The frame the blend surface and both its cross-sections share: u
    // measured about the ball's axis from the first face's tangent line.
    const CadVec3 x_axis = cad_v3_normalized(cad_v3_sub(site->tangent[0][0], site->centre[0]));
    const CadVec3 y_axis = cad_v3_normalized(cad_v3_cross(site->direction, x_axis));
    const CadVec3 to_second = cad_v3_normalized(cad_v3_sub(site->tangent[1][0], site->centre[0]));
    const double sweep = atan2(cad_v3_dot(to_second, y_axis), cad_v3_dot(to_second, x_axis));
    if (!(fabs(sweep) > 1e-9) || fabs(sweep) > CAD_PI - 1e-9) {
        set_error(error, "the two faces meet at an angle the blend cannot span");
        return false;
    }
    const double chord = cad_v3_length(cad_v3_sub(site->tangent[1][0], site->tangent[0][0]));
    const bool fillet = options->kind == CAD_BLEND_FILLET;

    // The cross-sections: an arc of the rolling ball for a fillet, the
    // chord itself for a chamfer. Both run from the first face's tangent
    // point to the second's.
    CadEntityId cross_edge[2];
    for (int k = 0; k < 2; ++k) {
        if (fillet) {
            const int c = cad_model_add_curve(out, cad_circle3_make(site->centre[k], x_axis, y_axis, options->radius,
                                                                    min_d(0.0, sweep), max_d(0.0, sweep)));
            cross_edge[k] = add_edge(out, c, tangent_vertex[0][k], tangent_vertex[1][k], 0.0, sweep);
        } else {
            const int c = cad_model_add_curve(out, cad_line3_from_points(site->tangent[0][k], site->tangent[1][k]));
            cross_edge[k] = add_edge(out, c, tangent_vertex[0][k], tangent_vertex[1][k], 0.0, 1.0);
        }
    }

    // The blend surface, and the rectangle its boundary is in the
    // surface's own (u, v). A loop runs counter-clockwise there whatever
    // the face's orientation turns out to be -- that is the convention
    // everything else in this file builds to.
    CadSurface surface;
    CadEntityId blend_coedges[4];
    if (fillet) {
        surface = cad_cylinder_surface_make(site->centre[0], x_axis, site->direction, options->radius,
                                            min_d(0.0, sweep), max_d(0.0, sweep), 0.0, site->length);
        if (sweep > 0.0) {
            // u runs from the first face's tangent line to the second's.
            blend_coedges[0] = add_coedge(out, cross_edge[0], CAD_FORWARD);
            blend_coedges[1] = add_coedge(out, tangent_edge[1], CAD_FORWARD);
            blend_coedges[2] = add_coedge(out, cross_edge[1], CAD_REVERSED);
            blend_coedges[3] = add_coedge(out, tangent_edge[0], CAD_REVERSED);
        } else {
            blend_coedges[0] = add_coedge(out, cross_edge[0], CAD_REVERSED);
            blend_coedges[1] = add_coedge(out, tangent_edge[0], CAD_FORWARD);
            blend_coedges[2] = add_coedge(out, cross_edge[1], CAD_FORWARD);
            blend_coedges[3] = add_coedge(out, tangent_edge[1], CAD_REVERSED);
        }
    } else {
        surface = cad_plane_surface_make(site->tangent[0][0],
                                         cad_v3_normalized(cad_v3_sub(site->tangent[1][0], site->tangent[0][0])),
                                         site->direction, 0.0, chord, 0.0, site->length);
        blend_coedges[0] = add_coedge(out, cross_edge[0], CAD_FORWARD);
        blend_coedges[1] = add_coedge(out, tangent_edge[1], CAD_FORWARD);
        blend_coedges[2] = add_coedge(out, cross_edge[1], CAD_REVERSED);
        blend_coedges[3] = add_coedge(out, tangent_edge[0], CAD_REVERSED);
    }

    // WHICH WAY THE BLEND FACES. A convex blend took material away, so
    // what is left lies on the far side of the blend from the edge it
    // replaced, and the outward normal points back towards that edge. A
    // concave blend put material in, so it points away. One test, both
    // kinds, both convexities -- and no chance of quietly getting the
    // sign of a cross product backwards.
    double u_lo = 0.0;
    double u_hi = 0.0;
    double v_lo = 0.0;
    double v_hi = 0.0;
    cad_surface_domain(&surface, &u_lo, &u_hi, &v_lo, &v_hi);
    const CadVec3 mid = cad_surface_point(&surface, 0.5 * (u_lo + u_hi), 0.5 * (v_lo + v_hi));
    const CadVec3 surface_normal = cad_surface_normal(&surface, 0.5 * (u_lo + u_hi), 0.5 * (v_lo + v_hi));
    const CadVec3 edge_middle = cad_v3_scale(cad_v3_add(site->point[0], site->point[1]), 0.5);
    const CadVec3 outward = site->convex ? cad_v3_sub(edge_middle, mid) : cad_v3_sub(mid, edge_middle);
    const CadOrientation blend_orientation = cad_v3_dot(surface_normal, outward) > 0.0 ? CAD_FORWARD : CAD_REVERSED;
    const int blend_surface = cad_model_add_surface(out, surface);
    const CadEntityId blend_loop = cad_model_add_loop(out, blend_coedges, 4, true);
    const CadEntityId blend_face =
        add_face1(out, blend_surface, blend_orientation, blend_loop, fillet ? "fillet" : "chamfer");

    // --- Everything else, copied with four edges trimmed ---------------
    BlendCopy c;
    c.src = src;
    c.out = out;
    int t = 0;
    for (int f = 0; f < 2; ++f) {
        for (int k = 0; k < 2; ++k) {
            c.trims[t++] = (EdgeTrim){site->adjacent[f][k], site->vertex[k], tangent_vertex[f][k],
                                      site->adjacent_param[f][k]};
        }
    }
    c.curve_map = xmalloc((src->curves.len + 1) * sizeof *c.curve_map);
    for (size_t i = 0; i < src->curves.len; ++i) c.curve_map[i] = -1;
    c.surface_map = xmalloc((src->surfaces.len + 1) * sizeof *c.surface_map);
    for (size_t i = 0; i < src->surfaces.len; ++i) c.surface_map[i] = -1;
    c.vertex_map = xmalloc((src->vertices.len + 1) * sizeof *c.vertex_map);
    for (size_t i = 0; i < src->vertices.len; ++i) c.vertex_map[i] = CAD_NO_ENTITY;
    c.edge_map = xmalloc((src->edges.len + 1) * sizeof *c.edge_map);
    for (size_t i = 0; i < src->edges.len; ++i) c.edge_map[i] = CAD_NO_ENTITY;

    CadEntityIds new_shells = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s < src_body->shells.len; ++s) {
        const CadEntityId shell_id = src_body->shells.items[s];
        const CadShell *shell = cad_model_shell(src, shell_id);
        if (shell == NULL) continue;
        CadEntityIds new_faces = CAD_ENTITY_IDS_INIT;
        for (size_t fi = 0; fi < shell->faces.len; ++fi) {
            const CadEntityId face_id = shell->faces.items[fi];
            const CadFace *face = cad_model_face(src, face_id);
            if (face == NULL) continue;
            int side = -1;
            if (face_id == site->face[0]) side = 0;
            else if (face_id == site->face[1]) side = 1;
            int end = -1;
            if (face_id == site->end_face[0]) end = 0;
            else if (face_id == site->end_face[1]) end = 1;

            CadEntityIds new_loops = CAD_ENTITY_IDS_INIT;
            for (size_t li = 0; li < face->loops.len; ++li) {
                const CadLoop *loop = cad_model_loop(src, face->loops.items[li]);
                if (loop == NULL) continue;
                const size_t n = loop->coedges.len;
                CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
                for (size_t i = 0; i < n; ++i) {
                    const CadCoEdge *coedge = cad_model_coedge(src, loop->coedges.items[i]);
                    if (coedge == NULL) continue;  // (HEAD dereferenced it)
                    if (side >= 0 && coedge->edge == site->edge) {
                        // The blended edge, traded for the line the blend
                        // meets this face along.
                        array_push(&coedges, add_coedge(out, tangent_edge[side], coedge->orientation));
                    } else {
                        const CadEntityId mapped = map_edge(&c, coedge->edge);
                        array_push(&coedges, add_coedge(out, mapped, coedge->orientation));
                    }
                    if (end < 0) continue;
                    // The corner where the two trimmed edges used to meet,
                    // traded for the blend's cross-section. The corner
                    // vertex itself is left behind: nothing references it
                    // any more.
                    const CadEntityId next = loop->coedges.items[(i + 1) % n];
                    if (cad_model_coedge_end_vertex(src, loop->coedges.items[i]) != site->vertex[end] ||
                        cad_model_coedge_start_vertex(src, next) != site->vertex[end]) {
                        continue;
                    }
                    const bool from_first =
                        cad_model_coedge_end_vertex(out, array_last(&coedges)) == tangent_vertex[0][end];
                    array_push(&coedges, add_coedge(out, cross_edge[end], from_first ? CAD_FORWARD : CAD_REVERSED));
                }
                array_push(&new_loops, add_loop_take(out, &coedges, loop->is_outer));
            }
            const int mapped_surface = map_surface(&c, face->surface);
            array_push(&new_faces, cad_model_add_face(out, mapped_surface, face->orientation, new_loops.items,
                                                      new_loops.len, str_cstr(&face->name),
                                                      face->tolerance));
            array_free(&new_loops);
        }
        if (shell_id == blend_shell) array_push(&new_faces, blend_face);
        array_push(&new_shells, cad_model_add_shell(out, new_faces.items, new_faces.len, shell->is_outer));
        array_free(&new_faces);
    }
    *out_body = cad_model_add_body(out, new_shells.items, new_shells.len, str_cstr(&src_body->name));
    array_free(&new_shells);
    free(c.curve_map);
    free(c.surface_map);
    free(c.vertex_map);
    free(c.edge_map);

    CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
    pcurve_options.tolerance = options->tolerance;
    if (!cad_build_all_pcurves(out, &pcurve_options, error)) {
        prefix_error(error, sv_from_cstr("the blended body's p-curves could not be built: "));
        return false;
    }
    return true;
}

bool cad_blend_edge(const CadModel *model, CadEntityId body, CadEntityId edge, const CadBlendOptions *options,
                    CadModel *out, CadEntityId *out_body, Str *error) {
    str_clear(error);
    cad_model_free(out);
    *out_body = CAD_NO_ENTITY;
    BlendSite site;
    blend_site_init(&site);
    if (!describe_blend_site(model, body, edge, options, &site, error)) return false;
    return stitch_blend(model, body, &site, options, out, out_body, error);
}

bool cad_blend_edges(const CadModel *model, CadEntityId body, const CadEntityId *edges, size_t edge_count,
                     const CadBlendOptions *options, CadModel *out, CadEntityId *out_body, Str *error) {
    str_clear(error);
    if (edge_count == 0) {
        set_error(error, "a blend needs at least one edge");
        return false;
    }
    // Name every edge up front, against the model they were picked in.
    // After the first blend the ids mean nothing, and the face pair is
    // the only description that survives.
    CadEntityName *named = xmalloc(2 * edge_count * sizeof *named);
    size_t named_count = 0;
    bool ok = true;
    for (size_t i = 0; i < edge_count; ++i) {
        CadEntityName a;
        cad_entity_name_init(&a);
        CadEntityName b;
        cad_entity_name_init(&b);
        if (!cad_capture_edge_between_faces(model, edges[i], -1, &a, &b)) {
            str_clear(error);
            str_appendf(error, "edge %d does not lie between two faces", edges[i]);
            cad_entity_name_free(&a);
            cad_entity_name_free(&b);
            ok = false;
            break;
        }
        named[named_count++] = a;
        named[named_count++] = b;
    }

    CadModel current;
    cad_model_init(&current);
    CadEntityId current_body = CAD_NO_ENTITY;
    for (size_t i = 0; i < edge_count && ok; ++i) {
        const CadModel *source = i == 0 ? model : &current;
        const CadEntityId source_body = i == 0 ? body : current_body;
        CadEntityId target = edges[0];
        if (i > 0 && !cad_resolve_edge_between_faces(source, source_body, &named[2 * i], &named[2 * i + 1], &target,
                                                     error)) {
            Str prefix = str_printf("blend %zu of %zu could not find its edge again after the earlier ones: ", i + 1,
                                    edge_count);
            prefix_error(error, str_view(&prefix));
            str_free(&prefix);
            ok = false;
            break;
        }
        CadModel next;
        cad_model_init(&next);
        CadEntityId next_body = CAD_NO_ENTITY;
        if (!cad_blend_edge(source, source_body, target, options, &next, &next_body, error)) {
            Str prefix = str_printf("blend %zu of %zu: ", i + 1, edge_count);
            prefix_error(error, str_view(&prefix));
            str_free(&prefix);
            cad_model_free(&next);
            ok = false;
            break;
        }
        cad_model_free(&current);
        current = next;
        current_body = next_body;
    }
    for (size_t i = 0; i < named_count; ++i) cad_entity_name_free(&named[i]);
    free(named);
    if (!ok) {
        cad_model_free(&current);
        return false;
    }
    cad_model_free(out);
    *out = current;
    *out_body = current_body;
    return true;
}

// --- The tree ----------------------------------------------------------

void cad_feature_init(CadFeature *f) {
    f->id = -1;
    f->kind = CAD_FEATURE_EXTRUDE;
    f->name = (Str)STR_INIT;
    f->suppressed = false;
    f->sketch = -1;
    f->profile_index = -1;
    f->combine = CAD_COMBINE_NEW_BODY;
    f->end = CAD_EXTRUDE_BLIND;
    f->distance = 1.0;
    f->reverse = false;
    f->axis_entity = CAD_NO_SKETCH_ID;
    f->angle = CAD_TWO_PI;
    f->sections = (CadInts){NULL, 0, 0};
    f->spine = -1;
    f->spine_entity = CAD_NO_SKETCH_ID;
    f->spine_sections = 12;
    f->twist = 0.0;
    f->end_scale = 1.0;
    cad_sketch_init(&f->sketch_geometry);
}

void cad_feature_free(CadFeature *f) {
    str_free(&f->name);
    array_free(&f->sections);
    cad_sketch_free(&f->sketch_geometry);
}

void cad_feature_copy(CadFeature *dst, const CadFeature *src) {
    *dst = *src;
    dst->name = str_from(str_view(&src->name));
    dst->sections = (CadInts){NULL, 0, 0};
    for (size_t i = 0; i < src->sections.len; ++i) array_push(&dst->sections, src->sections.items[i]);
    cad_sketch_copy(&dst->sketch_geometry, &src->sketch_geometry);
}

static void ids_assign(CadEntityIds *dst, const CadEntityIds *src) {
    dst->len = 0;
    for (size_t i = 0; i < src->len; ++i) array_push(dst, src->items[i]);
}

static void result_reset(CadFeatureResult *r) {
    str_free(&r->error);
    array_free(&r->bodies);
    r->ok = false;
    r->volume = 0.0;
}

void cad_feature_result_init(CadFeatureResult *r) {
    memset(r, 0, sizeof *r);
    r->ok = false;
    r->volume = 0.0;
}

void cad_feature_result_copy(CadFeatureResult *dst, const CadFeatureResult *src) {
    cad_feature_result_init(dst);
    dst->ok = src->ok;
    dst->error = str_from(str_view(&src->error));
    ids_assign(&dst->bodies, &src->bodies);
    dst->volume = src->volume;
}

void cad_feature_result_free(CadFeatureResult *r) { result_reset(r); }

static void step_free(CadFeatureStep *s) {
    cad_model_free(&s->model);
    array_free(&s->bodies);
}

// steps[i] = a copy of (model, bodies).
static void step_assign(CadFeatureStep *s, const CadModel *model, const CadEntityIds *bodies) {
    CadModel copy;
    cad_model_copy(&copy, model);
    cad_model_free(&s->model);
    s->model = copy;
    ids_assign(&s->bodies, bodies);
}

void cad_feature_tree_init(CadFeatureTree *t) {
    memset(t, 0, sizeof *t);
    cad_model_init(&t->model);
}

void cad_feature_tree_free(CadFeatureTree *t) {
    for (size_t i = 0; i < t->features.len; ++i) cad_feature_free(&t->features.items[i]);
    array_free(&t->features);
    for (size_t i = 0; i < t->results.len; ++i) result_reset(&t->results.items[i]);
    array_free(&t->results);
    for (size_t i = 0; i < t->steps.len; ++i) step_free(&t->steps.items[i]);
    array_free(&t->steps);
    cad_model_free(&t->model);
    array_free(&t->bodies);
    cad_feature_tree_init(t);
}

void cad_feature_tree_copy(CadFeatureTree *dst, const CadFeatureTree *src) {
    cad_feature_tree_init(dst);
    for (size_t i = 0; i < src->features.len; ++i) {
        CadFeature f;
        cad_feature_copy(&f, &src->features.items[i]);
        array_push(&dst->features, f);
    }
    for (size_t i = 0; i < src->results.len; ++i) {
        CadFeatureResult copy;
        cad_feature_result_copy(&copy, &src->results.items[i]);
        array_push(&dst->results, copy);
    }
    for (size_t i = 0; i < src->steps.len; ++i) {
        CadFeatureStep s;
        cad_model_init(&s.model);
        s.bodies = (CadEntityIds)CAD_ENTITY_IDS_INIT;
        step_assign(&s, &src->steps.items[i].model, &src->steps.items[i].bodies);
        array_push(&dst->steps, s);
    }
    dst->next_id = src->next_id;
    dst->first_dirty = src->first_dirty;
    cad_model_copy(&dst->model, &src->model);
    ids_assign(&dst->bodies, &src->bodies);
}

static int index_of(const CadFeatureTree *t, int id) {
    for (size_t i = 0; i < t->features.len; ++i) {
        if (t->features.items[i].id == id) return (int)i;
    }
    return -1;
}

int cad_feature_tree_add_sketch(CadFeatureTree *t, const CadSketch *sketch, StrView name) {
    CadFeature feature;
    cad_feature_init(&feature);
    feature.kind = CAD_FEATURE_SKETCH;
    str_set(&feature.name, name.len == 0 ? sv_from_cstr("sketch") : name);
    cad_sketch_free(&feature.sketch_geometry);
    cad_sketch_copy(&feature.sketch_geometry, sketch);
    const int id = cad_feature_tree_add_feature(t, &feature);
    cad_feature_free(&feature);
    return id;
}

int cad_feature_tree_add_feature(CadFeatureTree *t, const CadFeature *feature) {
    CadFeature copy;
    cad_feature_copy(&copy, feature);
    copy.id = t->next_id++;
    array_push(&t->features, copy);
    const CadFeatureResult result = {false, STR_INIT, CAD_ENTITY_IDS_INIT, 0.0};
    array_push(&t->results, result);
    CadFeatureStep step;
    cad_model_init(&step.model);
    step.bodies = (CadEntityIds)CAD_ENTITY_IDS_INIT;
    array_push(&t->steps, step);
    const int last = (int)t->features.len - 1;
    if (last < t->first_dirty) t->first_dirty = last;
    return copy.id;
}

bool cad_feature_tree_remove_feature(CadFeatureTree *t, int id) {
    const int i = index_of(t, id);
    if (i < 0) return false;
    cad_feature_free(&t->features.items[i]);
    array_remove(&t->features, (size_t)i);
    result_reset(&t->results.items[i]);
    array_remove(&t->results, (size_t)i);
    step_free(&t->steps.items[i]);
    array_remove(&t->steps, (size_t)i);
    if (i < t->first_dirty) t->first_dirty = i;
    return true;
}

const CadFeature *cad_feature_tree_get(const CadFeatureTree *t, int id) {
    const int i = index_of(t, id);
    return i >= 0 ? &t->features.items[i] : NULL;
}

CadFeature *cad_feature_tree_get_mutable(CadFeatureTree *t, int id) {
    const int i = index_of(t, id);
    if (i < 0) return NULL;
    // Handing out a mutable feature is itself the change: the caller
    // has no way to tell the tree afterwards that would not be
    // forgotten about half the time.
    if (i < t->first_dirty) t->first_dirty = i;
    return &t->features.items[i];
}

void cad_feature_tree_mark_dirty(CadFeatureTree *t, int id) {
    for (size_t i = 0; i < t->features.len; ++i) {
        if (t->features.items[i].id == id && (int)i < t->first_dirty) t->first_dirty = (int)i;
    }
}

const CadFeatureResult *cad_feature_tree_result_of(const CadFeatureTree *t, int id) {
    const int i = index_of(t, id);
    return i >= 0 ? &t->results.items[i] : NULL;
}

static double bodies_volume(const CadModel *model, const CadEntityIds *bodies) {
    double total = 0.0;
    const CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
    for (size_t i = 0; i < bodies->len; ++i) {
        CadTessellationMesh mesh;
        memset(&mesh, 0, sizeof mesh);
        Str error = STR_INIT;
        if (cad_tessellate_body(model, bodies->items[i], &options, &mesh, &error)) {
            total += cad_tessellation_mesh_signed_volume(&mesh);
        }
        cad_tessellation_mesh_free(&mesh);
        str_free(&error);
    }
    return total;
}

double cad_feature_tree_volume(const CadFeatureTree *t) { return bodies_volume(&t->model, &t->bodies); }

// A tolerance suited to the part in hand rather than to the one the
// default was chosen for.
//
// cad_math.h's CadTolerance says in as many words that its 1e-7 default
// is "the value most kernels settle on for models measured in
// millimetres", and that one global epsilon is the classic way a kernel
// that works on its own primitives falls over. A part measured in
// *metres* is exactly that case. An extruded ellipse 3.25 m across has a
// p-curve that follows its edge to about a micron -- three parts in ten
// million of the part, and entirely respectable -- and a boolean against
// it leaves loops that close to a few microns. Against an absolute 1e-7
// both are errors, the feature refuses to build, and nothing about the
// message says that the part was fine and the yardstick was not.
//
// Relative to the body's own diagonal, with the old absolute value as a
// floor so that nothing which passed before stops passing.
static CadTolerance tolerance_for(const CadModel *model) {
    CadTolerance tolerance = CAD_TOLERANCE_INIT;
    const CadBox3 bounds = cad_model_bounds(model);
    if (cad_box3_is_empty(&bounds)) return tolerance;
    const double wx = cad_interval_width(bounds.x);
    const double wy = cad_interval_width(bounds.y);
    const double wz = cad_interval_width(bounds.z);
    const double diagonal = sqrt(wx * wx + wy * wy + wz * wz);
    if (diagonal > 0.0) tolerance.linear = max_d(tolerance.linear, diagonal * 1e-6);
    return tolerance;
}

static bool evaluate(const CadFeatureTree *t, const CadFeature *feature, const CadModel *incoming,
                     const CadEntityIds *incoming_bodies, CadFeatureStep *out, Str *error) {
    const CadFeature *sketch_feature = cad_feature_tree_get(t, feature->sketch);
    if (sketch_feature == NULL || sketch_feature->kind != CAD_FEATURE_SKETCH) {
        set_error(error, "no sketch to build from");
        return false;
    }
    const CadSketch *sketch = &sketch_feature->sketch_geometry;
    CadSketchProfile profile;
    memset(&profile, 0, sizeof profile);
    if (!cad_select_profile(sketch, feature->profile_index, &profile, error)) return false;

    CadModel built;
    cad_model_init(&built);
    CadEntityId built_body = CAD_NO_ENTITY;
    bool ok = true;
    switch (feature->kind) {
        case CAD_FEATURE_EXTRUDE: {
            CadVec3 direction = cad_sketch_plane_normal(&sketch->plane);
            if (feature->reverse) direction = cad_v3_neg(direction);
            double distance = feature->distance;
            CadVec3 start = cad_v3(0.0, 0.0, 0.0);
            if (feature->end == CAD_EXTRUDE_SYMMETRIC) {
                // Built from half a distance below the sketch plane, so
                // the plane ends up in the middle rather than at one end.
                start = cad_v3_scale(cad_v3_neg(direction), feature->distance * 0.5);
                distance = feature->distance;
            } else if (feature->end == CAD_EXTRUDE_THROUGH_ALL) {
                // Far enough to clear whatever is there, worked out from
                // the target's own extent rather than from a big number:
                // a constant large enough for a part in millimetres is
                // not large enough for one in microns, and one large
                // enough for both wrecks the conditioning of every
                // intersection it takes part in.
                CadBox3 extent = cad_box3_empty();
                for (size_t b = 0; b < incoming_bodies->len; ++b) {
                    const CadBody *target = cad_model_body(incoming, incoming_bodies->items[b]);
                    if (target == NULL) continue;
                    for (size_t s = 0; s < target->shells.len; ++s) {
                        const CadShell *shell = cad_model_shell(incoming, target->shells.items[s]);
                        if (shell == NULL) continue;
                        for (size_t f = 0; f < shell->faces.len; ++f) {
                            const CadFace *face = cad_model_face(incoming, shell->faces.items[f]);
                            const CadSurface *surface =
                                face != NULL ? cad_model_surface_at(incoming, face->surface) : NULL;
                            if (surface != NULL) {
                                const CadBox3 bounds = cad_surface_bounds(surface);
                                cad_box3_expand_box(&extent, &bounds);
                            }
                        }
                    }
                }
                if (cad_box3_is_empty(&extent)) {
                    start = cad_v3_scale(cad_v3_neg(direction), fabs(feature->distance));
                    distance = fabs(feature->distance) * 2.0;
                } else {
                    // Exactly far enough, measured along the extrude's own
                    // direction, plus a small margin at each end.
                    //
                    // A large round number instead is the obvious version
                    // and it is quietly destructive: a tool four times the
                    // part's diagonal makes every intersection it takes
                    // part in that much worse conditioned, and the
                    // endpoints of a hole's rim came back three microns
                    // apart -- far enough for the stitch to treat them as
                    // two vertices and leave the shell open.
                    double lowest = 0.0;
                    double highest = 0.0;
                    bool first = true;
                    for (int corner = 0; corner < 8; ++corner) {
                        const CadVec3 point = cad_v3((corner & 1) ? extent.x.hi : extent.x.lo,
                                                     (corner & 2) ? extent.y.hi : extent.y.lo,
                                                     (corner & 4) ? extent.z.hi : extent.z.lo);
                        const double along = cad_v3_dot(cad_v3_sub(point, sketch->plane.origin), direction);
                        lowest = first ? along : min_d(lowest, along);
                        highest = first ? along : max_d(highest, along);
                        first = false;
                    }
                    const double margin = max_d(1e-6, (highest - lowest) * 0.05);
                    start = cad_v3_scale(direction, lowest - margin);
                    distance = (highest - lowest) + 2.0 * margin;
                }
            }
            // A cutting tool is pushed a hair back past its own start.
            //
            // The commonest operation in CAD is a pocket sketched on the
            // face it starts from, and that puts the tool's own end cap
            // exactly on that face -- which Part C.4 refuses, because two
            // coincident faces need a code path it does not have. The
            // distance is lengthened by the same amount, so the floor of
            // the pocket stays where it was asked for and only the end
            // that was already outside the material moves.
            //
            // What this costs, stated rather than hidden: a cut sketched
            // on a plane with material *above* it reaches that far into
            // it. The margin is small enough for that to be far below any
            // tolerance a part is made to, and large enough to be well
            // clear of the coincidence test.
            if (feature->combine == CAD_COMBINE_CUT) {
                const double margin = max_d(1e-6, fabs(distance) * 1e-5);
                start = cad_v3_sub(start, cad_v3_scale(direction, margin));
                distance += margin;
            }
            // The sketch read on a moved plane (its tables are shared, not
            // copied: the construction only reads them).
            CadSketch shifted = *sketch;
            shifted.plane.origin = cad_v3_add(shifted.plane.origin, start);
            ok = cad_extrude_profile(&shifted, &profile, direction, distance, &built, &built_body, error);
            break;
        }
        case CAD_FEATURE_REVOLVE: {
            const CadSketchEntity *axis = cad_sketch_get_entity(sketch, feature->axis_entity);
            if (axis == NULL || axis->kind != CAD_SKETCH_ENTITY_LINE || axis->points.len < 2) {
                set_error(error, "a revolve needs a line in the sketch to turn about");
                ok = false;
                break;
            }
            const CadSketchPoint *a = cad_sketch_get_point(sketch, axis->points.items[0]);
            const CadSketchPoint *b = cad_sketch_get_point(sketch, axis->points.items[1]);
            if (a == NULL || b == NULL) {
                set_error(error, "the revolve axis line has no endpoints");
                ok = false;
                break;
            }
            ok = cad_revolve_profile(sketch, &profile, a->position, cad_v2_sub(b->position, a->position),
                                     feature->angle, &built, &built_body, error);
            break;
        }
        case CAD_FEATURE_LOFT: {
            const size_t n = feature->sections.len;
            const CadSketch **sketches = xmalloc((n + 1) * sizeof *sketches);
            CadSketchProfile *section_profiles = xcalloc(n + 1, sizeof *section_profiles);
            size_t count = 0;
            for (size_t i = 0; i < n && ok; ++i) {
                const CadFeature *s = cad_feature_tree_get(t, feature->sections.items[i]);
                if (s == NULL || s->kind != CAD_FEATURE_SKETCH) {
                    set_error(error, "a lofted section is not a sketch");
                    ok = false;
                    break;
                }
                if (!cad_select_profile(&s->sketch_geometry, -1, &section_profiles[count], error)) {
                    ok = false;
                    break;
                }
                sketches[count++] = &s->sketch_geometry;
            }
            if (ok) ok = cad_loft_profiles(sketches, count, section_profiles, count, &built, &built_body, error);
            for (size_t i = 0; i < n; ++i) cad_sketch_profile_free(&section_profiles[i]);
            free(section_profiles);
            free(sketches);
            break;
        }
        case CAD_FEATURE_SWEEP: {
            const CadFeature *spine_feature = cad_feature_tree_get(t, feature->spine);
            if (spine_feature == NULL || spine_feature->kind != CAD_FEATURE_SKETCH) {
                set_error(error, "a sweep needs a sketch holding its spine");
                ok = false;
                break;
            }
            CadCurve3 spine;
            if (!cad_sketch_world_curve(&spine_feature->sketch_geometry, feature->spine_entity, &spine)) {
                set_error(error, "a sweep needs a curve in the spine sketch to follow");
                ok = false;
                break;
            }
            ok = cad_sweep_profile(sketch, &profile, &spine, feature->spine_sections, feature->twist,
                                   feature->end_scale, &built, &built_body, error);
            cad_curve3_free(&spine);
            break;
        }
        case CAD_FEATURE_SKETCH:
            set_error(error, "a sketch has no geometry of its own");
            ok = false;
            break;
        default:
            break;
    }
    cad_sketch_profile_free(&profile);
    if (!ok) {
        cad_model_free(&built);
        return false;
    }

    {
        CadValidationOptions options = cad_validation_options_default();
        options.tolerance = tolerance_for(&built);
        CadValidationReport report;
        cad_validation_report_init(&report);
        if (!cad_validate_body(&built, built_body, &report, &options)) {
            Str summary = cad_validation_report_summary(&report);
            set_error(error, "the feature produced an invalid body:\n");
            str_append(error, str_view(&summary));
            str_free(&summary);
            cad_validation_report_free(&report);
            cad_model_free(&built);
            return false;
        }
        cad_validation_report_free(&report);
    }

    if (feature->combine == CAD_COMBINE_NEW_BODY || incoming_bodies->len == 0) {
        // Nothing to combine with, whatever was asked for: a cut with no
        // body to cut is the feature's own body, which is almost never
        // what was meant, so it is refused rather than quietly turned
        // into a NewBody.
        if (feature->combine != CAD_COMBINE_NEW_BODY && incoming_bodies->len == 0) {
            set_error(error, "there is no body to combine with");
            cad_model_free(&built);
            return false;
        }
        // The new body is copied into the running model so that
        // everything downstream sees one model rather than a list of them.
        CadModel merged;
        cad_model_copy(&merged, incoming);
        CadEntityId copied = CAD_NO_ENTITY;
        ok = cad_copy_body_into(&built, built_body, &merged, &copied, false, false, str_cstr(&feature->name), error);
        cad_model_free(&built);
        // A copied body arrives without p-curves: copying rebuilds the
        // topology and the geometry, and a p-curve is neither -- it is a
        // derived thing belonging to a coedge on a particular surface.
        // Everything downstream that reads a face's boundary needs them,
        // tessellation included, so a body copied and not rebuilt is a
        // body with no volume.
        const CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
        if (ok) ok = cad_build_all_pcurves(&merged, &pcurve_options, error);
        if (!ok) {
            cad_model_free(&merged);
            return false;
        }
        cad_model_free(&out->model);
        out->model = merged;
        ids_assign(&out->bodies, incoming_bodies);
        array_push(&out->bodies, copied);
        return true;
    }

    CadBooleanOp op = CAD_BOOLEAN_UNION;
    if (feature->combine == CAD_COMBINE_CUT) op = CAD_BOOLEAN_DIFFERENCE;
    if (feature->combine == CAD_COMBINE_INTERSECT) op = CAD_BOOLEAN_INTERSECTION;

    // Combined with the last body. A feature that should combine with a
    // particular one of several is a reference, and that belongs in E.6's
    // multi-body work rather than being guessed at here.
    CadModel result;
    cad_model_init(&result);
    CadBooleanReport report;
    cad_boolean_report_init(&report);
    // The looser of the two parts' tolerances: a small feature cut into a
    // large body has to stitch against the large body's edges, and
    // judging that by the small feature's own scale is judging it by a
    // yardstick the work it has to match was never held to.
    CadBooleanOptions boolean_options = CAD_BOOLEAN_OPTIONS_INIT;
    const CadTolerance incoming_tolerance = tolerance_for(incoming);
    const CadTolerance built_tolerance = tolerance_for(&built);
    boolean_options.tolerance.linear = max_d(incoming_tolerance.linear, built_tolerance.linear);
    ok = cad_boolean_operation(incoming, array_last(incoming_bodies), &built, built_body, op, &result, &report,
                               &boolean_options);
    cad_model_free(&built);
    if (!ok) {
        str_clear(error);
        str_append(error, str_view(&report.error));
        cad_boolean_report_free(&report);
        cad_model_free(&result);
        return false;
    }
    cad_model_free(&out->model);
    out->model = result;
    out->bodies.len = 0;
    array_push(&out->bodies, report.body);
    cad_boolean_report_free(&report);
    return true;
}

bool cad_feature_tree_rebuild(CadFeatureTree *t, Str *error) {
    str_clear(error);
    const int count = (int)t->features.len;
    const int start = t->first_dirty < 0 ? 0 : (t->first_dirty < count ? t->first_dirty : count);
    bool all_ok = true;

    CadModel carried;
    cad_model_init(&carried);
    CadEntityIds carried_bodies = CAD_ENTITY_IDS_INIT;
    if (start > 0) {
        cad_model_copy(&carried, &t->steps.items[start - 1].model);
        ids_assign(&carried_bodies, &t->steps.items[start - 1].bodies);
    }

    for (size_t i = (size_t)start; i < t->features.len; ++i) {
        const CadFeature *feature = &t->features.items[i];
        CadFeatureResult *result = &t->results.items[i];
        result_reset(result);

        if (feature->suppressed || feature->kind == CAD_FEATURE_SKETCH) {
            // A sketch produces no geometry of its own, and a suppressed
            // feature produces none by request. Both carry the incoming
            // state forward unchanged so that the feature after them sees
            // what it would have seen.
            step_assign(&t->steps.items[i], &carried, &carried_bodies);
            result->ok = true;
            ids_assign(&result->bodies, &carried_bodies);
            continue;
        }

        CadFeatureStep step;
        cad_model_init(&step.model);
        step.bodies = (CadEntityIds)CAD_ENTITY_IDS_INIT;
        Str feature_error = STR_INIT;
        if (evaluate(t, feature, &carried, &carried_bodies, &step, &feature_error)) {
            step_free(&t->steps.items[i]);
            t->steps.items[i] = step;
            result->ok = true;
            ids_assign(&result->bodies, &t->steps.items[i].bodies);
        } else {
            // The failure is kept on the feature and the rebuild carries
            // on. A tree that stops at the first broken feature tells you
            // about one problem at a time, and a part with three broken
            // features then takes three rebuilds to understand.
            step_free(&step);
            result->ok = false;
            str_set(&result->error, str_view(&feature_error));
            step_assign(&t->steps.items[i], &carried, &carried_bodies);
            all_ok = false;
            if (error->len == 0) {
                if (feature->name.len > 0) {
                    str_append(error, str_view(&feature->name));
                    str_append_cstr(error, ": ");
                }
                str_append(error, str_view(&feature_error));
            }
        }
        str_free(&feature_error);
        CadModel next;
        cad_model_copy(&next, &t->steps.items[i].model);
        cad_model_free(&carried);
        carried = next;
        ids_assign(&carried_bodies, &t->steps.items[i].bodies);
    }

    cad_model_free(&t->model);
    t->model = carried;
    array_free(&t->bodies);
    t->bodies = carried_bodies;
    for (size_t i = 0; i < t->results.len; ++i) {
        if (!t->results.items[i].ok) continue;
        t->results.items[i].volume = bodies_volume(&t->steps.items[i].model, &t->steps.items[i].bodies);
    }
    t->first_dirty = (int)t->features.len;
    return all_ok;
}
