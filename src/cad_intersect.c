#include "cad_intersect.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"

// std::max / std::min argument semantics (NaN handling included).
static double std_max(double a, double b) { return (a < b) ? b : a; }
static double std_min(double a, double b) { return (b < a) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }
static int imin(int a, int b) { return (b < a) ? b : a; }

static const CadTolerance kDefaultTolerance = CAD_TOLERANCE_INIT;

static bool surface_closest(const CadSurface *s, CadVec3 p, double *u, double *v, CadVec3 *on,
                              const CadTolerance *tol) {
    return cad_surface_closest_point(s, p, u, v, on, tol, 24);
}

// A heap copy of a curve value, taking over its arrays.
static CadCurve3 *curve_box(CadCurve3 c) {
    CadCurve3 *out = (CadCurve3 *)xmalloc(sizeof *out);
    *out = c;
    return out;
}

static void branch_free(CadIntersectionBranch *b) {
    CadCurve3 *curves[3] = {b->curve, b->pcurve_a, b->pcurve_b};
    for (int i = 0; i < 3; ++i) {
        if (curves[i] != NULL) {
            cad_curve3_free(curves[i]);
            free(curves[i]);
        }
    }
    b->curve = b->pcurve_a = b->pcurve_b = NULL;
}

void cad_surface_intersection_free(CadSurfaceIntersection *r) {
    for (size_t i = 0; i < r->branches.len; ++i) branch_free(&r->branches.items[i]);
    array_free(&r->branches);
    str_free(&r->note);
    r->kind = CAD_CONTACT_NONE;
    r->exact = false;
}

static void push_branch(CadSurfaceIntersection *out, CadCurve3 curve, bool closed) {
    CadIntersectionBranch b = {curve_box(curve), NULL, NULL, closed};
    array_push(&out->branches, b);
}

static void set_note(CadSurfaceIntersection *out, const char *note) {
    str_clear(&out->note);
    str_append_cstr(&out->note, note);
}

// --- Curve-curve -----------------------------------------------------

// The distance from a point on `a` to the whole of `b`. Built on
// cad_curve3_closest_point, which is already two-stage and already
// verified exact against brute force -- reusing it here is both less code
// and strictly more robust than a second projection written from scratch.
static double distance_to_curve(const CadCurve3 *a, const CadCurve3 *b, double t, const CadTolerance *tolerance,
                                double *out_t2) {
    double t2 = 0.0;
    CadVec3 on_b = {0.0, 0.0, 0.0};
    if (!cad_curve3_closest_point(b, cad_curve3_point(a, t), &t2, &on_b, tolerance, 64)) return 1e300;
    if (out_t2 != NULL) *out_t2 = t2;
    return cad_v3_length(cad_v3_sub(cad_curve3_point(a, t), on_b));
}

typedef struct CurvePairCtx {
    const CadCurve3 *a, *b;
    const CadTolerance *tolerance;
} CurvePairCtx;

static double curve_pair_distance(double t, void *ctx) {
    const CurvePairCtx *c = (const CurvePairCtx *)ctx;
    return distance_to_curve(c->a, c->b, t, c->tolerance, NULL);
}

static void add_curve_hit(CadCurveCurveHits *hits, const CadCurveCurveHit *hit, const CadTolerance *tolerance) {
    for (size_t i = 0; i < hits->len; ++i) {
        if (cad_tol_same_point3(tolerance, hits->items[i].point, hit->point)) return;
    }
    array_push(hits, *hit);
}

// --- Analytic helpers -------------------------------------------------

// The plane through `point` with unit normal `normal`, as the pair
// (normal, offset) with offset = normal . point.
typedef struct PlaneForm {
    CadVec3 normal;
    double offset;
} PlaneForm;

static PlaneForm plane_of(const CadPlaneSurface *plane) {
    PlaneForm form;
    form.normal = cad_v3_normalized(cad_v3_cross(plane->x_axis, plane->y_axis));
    form.offset = cad_v3_dot(form.normal, plane->origin);
    return form;
}

// A circle lying in a plane.
static CadCurve3 make_circle(CadVec3 center, CadVec3 normal, double radius) {
    const CadVec3 n = cad_v3_normalized(normal);
    const CadVec3 x = cad_vec3_any_perpendicular(n);
    return cad_circle3_make(center, x, cad_v3_cross(n, x), radius, 0.0, CAD_TWO_PI);
}

static CadCurve3 make_ellipse(CadVec3 center, CadVec3 major_axis, CadVec3 minor_axis, double major, double minor) {
    return cad_ellipse3_make(center, major_axis, minor_axis, major, minor, 0.0, CAD_TWO_PI);
}

static bool on_both(const CadSurface *a, const CadSurface *b, CadVec3 origin, CadVec3 direction, double t,
                    const CadTolerance *tolerance) {
    const CadVec3 p = cad_v3_add(origin, cad_v3_scale(direction, t));
    return cad_surface_contains_point(a, p, NULL, NULL, tolerance) &&
           cad_surface_contains_point(b, p, NULL, NULL, tolerance);
}

static double clip_parameter(double lowest, double highest, int i, int samples) {
    return lowest + (highest - lowest) * (double)i / (double)samples;
}

// Clips an infinite line to the part where both surfaces actually contain
// the point, by sampling and then bisecting at the boundaries. Analytic
// intersections are naturally unbounded -- a plane meets a cylinder in a
// line whether or not the cylinder is that long -- and the branch has to
// be cut back to where both surfaces are defined before it can become an
// edge.
static bool clip_line_to_surfaces(CadVec3 origin, CadVec3 direction, const CadSurface *a, const CadSurface *b,
                                  const CadIntersectOptions *options, double extent, double *out_lo,
                                  double *out_hi) {
    const CadTolerance *tol = &options->tolerance;
    // The window is the part of the line where the two surfaces could
    // possibly both be -- the overlap of their bounding boxes -- not a
    // span sized by the whole model.
    //
    // Two things go wrong with the obvious version. The line's origin
    // comes out of a 3x3 solve and is wherever that lands, usually near
    // the coordinate origin, so a window centred on it can miss the
    // surfaces entirely. And a window sized by the *model* gives a
    // fixed number of samples to cover it, so a genuine overlap shorter
    // than one sample interval is not refined, it is never seen: a
    // fillet's cutter is a fraction of the size of the part it is cutting,
    // and its faces met the part's in runs that fell between samples.
    // The same fillet on a smaller part worked, which is exactly the
    // shape of bug that gets called intermittent.
    CadBox3 overlap = cad_surface_bounds(a);
    const CadBox3 other = cad_surface_bounds(b);
    if (cad_box3_is_empty(&overlap) || cad_box3_is_empty(&other)) return false;
    overlap.x = cad_interval(std_max(overlap.x.lo, other.x.lo), std_min(overlap.x.hi, other.x.hi));
    overlap.y = cad_interval(std_max(overlap.y.lo, other.y.lo), std_min(overlap.y.hi, other.y.hi));
    overlap.z = cad_interval(std_max(overlap.z.lo, other.z.lo), std_min(overlap.z.hi, other.z.hi));
    // A little slack, so a surface that only just reaches the other is
    // not excluded by rounding.
    const double slack = std_max(1e-9, extent * 1e-6);
    double lowest = 0.0;
    double highest = 0.0;
    for (int corner = 0; corner < 8; ++corner) {
        const CadVec3 point = cad_v3((corner & 1) ? overlap.x.hi + slack : overlap.x.lo - slack,
                                     (corner & 2) ? overlap.y.hi + slack : overlap.y.lo - slack,
                                     (corner & 4) ? overlap.z.hi + slack : overlap.z.lo - slack);
        const double along = cad_v3_dot(cad_v3_sub(point, origin), direction);
        lowest = (corner == 0) ? along : std_min(lowest, along);
        highest = (corner == 0) ? along : std_max(highest, along);
    }
    if (!(highest > lowest)) return false;
    const int samples = imax(256, options->samples * 4);
    int first = -1;
    int last = -1;
    for (int i = 0; i <= samples; ++i) {
        if (!on_both(a, b, origin, direction, clip_parameter(lowest, highest, i, samples), tol)) continue;
        if (first < 0) first = i;
        last = i;
    }
    if (first < 0) return false;
    // Bisect outward from the first and last accepted samples to find the
    // true ends, so the clipped range is not quantised to the sampling.
    double lo = clip_parameter(lowest, highest, first, samples);
    if (first > 0) {
        double outside = clip_parameter(lowest, highest, first - 1, samples);
        double inside = lo;
        for (int i = 0; i < 40; ++i) {
            const double mid = 0.5 * (outside + inside);
            if (on_both(a, b, origin, direction, mid, tol)) {
                inside = mid;
            } else {
                outside = mid;
            }
        }
        lo = inside;
    }
    double hi = clip_parameter(lowest, highest, last, samples);
    if (last < samples) {
        double outside = clip_parameter(lowest, highest, last + 1, samples);
        double inside = hi;
        for (int i = 0; i < 40; ++i) {
            const double mid = 0.5 * (outside + inside);
            if (on_both(a, b, origin, direction, mid, tol)) {
                inside = mid;
            } else {
                outside = mid;
            }
        }
        hi = inside;
    }
    if (!(hi > lo)) return false;
    *out_lo = lo;
    *out_hi = hi;
    return true;
}

static double model_extent(const CadSurface *a, const CadSurface *b) {
    CadBox3 box = cad_surface_bounds(a);
    const CadBox3 other = cad_surface_bounds(b);
    cad_box3_expand_box(&box, &other);
    return std_max(1.0, cad_box3_diagonal(&box));
}

static CadCurve3 line_between(CadVec3 origin, CadVec3 unit, double lo, double hi) {
    return cad_line3_from_points(cad_v3_add(origin, cad_v3_scale(unit, lo)), cad_v3_add(origin, cad_v3_scale(unit, hi)));
}

// --- The analytic table ----------------------------------------------

static bool plane_plane(const CadPlaneSurface *a, const CadPlaneSurface *b, const CadSurface *sa, const CadSurface *sb,
                        CadSurfaceIntersection *out, const CadIntersectOptions *options) {
    const PlaneForm fa = plane_of(a);
    const PlaneForm fb = plane_of(b);
    const CadVec3 direction = cad_v3_cross(fa.normal, fb.normal);
    if (cad_v3_length(direction) <= options->tolerance.angular) {
        // Parallel. Either the same plane or no intersection at all, and
        // the difference matters to a boolean: coincident faces have to be
        // merged, not intersected.
        const double gap = fabs(fa.offset - fb.offset * (cad_v3_dot(fa.normal, fb.normal) > 0.0 ? 1.0 : -1.0));
        out->kind = (gap <= options->tolerance.linear) ? CAD_CONTACT_COINCIDENT : CAD_CONTACT_NONE;
        out->exact = true;
        set_note(out, (out->kind == CAD_CONTACT_COINCIDENT) ? "planes are coincident" : "planes are parallel");
        return true;
    }
    // A point on the line: solve the 3x3 system whose rows are the two
    // normals and the line direction.
    const CadMat3 system = cad_mat3_from_rows(fa.normal, fb.normal, direction);
    CadVec3 origin = {0.0, 0.0, 0.0};
    if (!cad_mat3_solve(&system, cad_v3(fa.offset, fb.offset, 0.0), &origin, &options->tolerance)) return false;
    const CadVec3 unit = cad_v3_normalized(direction);

    double lo = 0.0;
    double hi = 0.0;
    if (!clip_line_to_surfaces(origin, unit, sa, sb, options, model_extent(sa, sb), &lo, &hi)) {
        out->kind = CAD_CONTACT_NONE;
        out->exact = true;
        set_note(out, "planes cross, but not within either face's parameter range");
        return true;
    }
    push_branch(out, line_between(origin, unit, lo, hi), false);
    out->kind = CAD_CONTACT_TRANSVERSAL;
    out->exact = true;
    set_note(out, "plane/plane: a line");
    return true;
}

static bool plane_sphere(const CadPlaneSurface *plane, const CadSphereSurface *sphere, CadSurfaceIntersection *out,
                         const CadIntersectOptions *options) {
    const PlaneForm form = plane_of(plane);
    const double signed_distance = cad_v3_dot(form.normal, sphere->center) - form.offset;
    const double distance = fabs(signed_distance);
    const double radius = sphere->radius;
    if (distance > radius + options->tolerance.linear) {
        out->kind = CAD_CONTACT_NONE;
        out->exact = true;
        return true;
    }
    const CadVec3 center = cad_v3_sub(sphere->center, cad_v3_scale(form.normal, signed_distance));
    if (distance >= radius - options->tolerance.linear) {
        // Tangent: a single point. Reported as Tangent rather than as a
        // degenerate circle, because a boolean cannot separate material
        // along it.
        out->kind = CAD_CONTACT_TANGENT;
        out->exact = true;
        set_note(out, "plane touches sphere at one point");
        return true;
    }
    push_branch(out, make_circle(center, form.normal, sqrt(radius * radius - distance * distance)), true);
    out->kind = CAD_CONTACT_TRANSVERSAL;
    out->exact = true;
    set_note(out, "plane/sphere: a circle");
    return true;
}

static bool plane_cylinder(const CadPlaneSurface *plane, const CadCylinderSurface *cylinder, const CadSurface *sa,
                           const CadSurface *sb, CadSurfaceIntersection *out, const CadIntersectOptions *options) {
    const PlaneForm form = plane_of(plane);
    const CadVec3 axis = cad_v3_normalized(cylinder->axis);
    const double alignment = cad_v3_dot(form.normal, axis);
    const double radius = cylinder->radius;

    if (fabs(fabs(alignment) - 1.0) <= options->tolerance.angular) {
        // Perpendicular to the axis: a circle.
        const double t = (form.offset - cad_v3_dot(form.normal, cylinder->origin)) / alignment;
        push_branch(out, make_circle(cad_v3_add(cylinder->origin, cad_v3_scale(axis, t)), axis, radius), true);
        out->kind = CAD_CONTACT_TRANSVERSAL;
        out->exact = true;
        set_note(out, "plane/cylinder: a circle");
        return true;
    }

    if (fabs(alignment) <= options->tolerance.angular) {
        // Parallel to the axis: zero, one or two lines, depending on how
        // far the plane is from the axis.
        const double axis_distance = fabs(cad_v3_dot(form.normal, cylinder->origin) - form.offset);
        if (axis_distance > radius + options->tolerance.linear) {
            out->kind = CAD_CONTACT_NONE;
            out->exact = true;
            return true;
        }
        const CadVec3 foot = cad_v3_sub(
            cylinder->origin, cad_v3_scale(form.normal, cad_v3_dot(form.normal, cylinder->origin) - form.offset));
        if (axis_distance >= radius - options->tolerance.linear) {
            out->kind = CAD_CONTACT_TANGENT;
            out->exact = true;
            set_note(out, "plane is tangent to the cylinder along one line");
            return true;
        }
        const double half = sqrt(radius * radius - axis_distance * axis_distance);
        const CadVec3 across = cad_v3_normalized(cad_v3_cross(axis, form.normal));
        const double extent = model_extent(sa, sb);
        for (int side = -1; side <= 1; side += 2) {
            const CadVec3 origin = cad_v3_add(foot, cad_v3_scale(across, half * (double)side));
            double lo = 0.0;
            double hi = 0.0;
            if (!clip_line_to_surfaces(origin, axis, sa, sb, options, extent, &lo, &hi)) continue;
            push_branch(out, line_between(origin, axis, lo, hi), false);
        }
        out->kind = out->branches.len == 0 ? CAD_CONTACT_NONE : CAD_CONTACT_TRANSVERSAL;
        out->exact = true;
        set_note(out, "plane/cylinder: two lines");
        return true;
    }

    // Oblique: an ellipse. Its minor axis is the cylinder's own radius and
    // its major axis is that divided by the cosine of the tilt, which is
    // exactly |normal . axis|.
    const double t = (form.offset - cad_v3_dot(form.normal, cylinder->origin)) / alignment;
    const CadVec3 center = cad_v3_add(cylinder->origin, cad_v3_scale(axis, t));
    const CadVec3 minor_direction = cad_v3_normalized(cad_v3_cross(axis, form.normal));
    const CadVec3 major_direction = cad_v3_normalized(cad_v3_cross(form.normal, minor_direction));
    push_branch(out, make_ellipse(center, major_direction, minor_direction, radius / fabs(alignment), radius), true);
    out->kind = CAD_CONTACT_TRANSVERSAL;
    out->exact = true;
    set_note(out, "plane/cylinder: an ellipse");
    return true;
}

static bool plane_cone(const CadPlaneSurface *plane, const CadConeSurface *cone, CadSurfaceIntersection *out,
                       const CadIntersectOptions *options) {
    const PlaneForm form = plane_of(plane);
    const CadVec3 axis = cad_v3_normalized(cone->axis);
    const CadVec3 apex = cone->apex;
    const double half_angle = cone->half_angle;
    const double alignment = cad_v3_dot(form.normal, axis);
    const double apex_distance = cad_v3_dot(form.normal, apex) - form.offset;

    if (fabs(apex_distance) <= options->tolerance.linear) {
        // Through the apex: a point or a pair of lines. Left to the
        // general path, since the degenerate vertex needs care a closed
        // form would only obscure.
        return false;
    }
    if (fabs(fabs(alignment) - 1.0) <= options->tolerance.angular) {
        // Perpendicular to the axis: a circle.
        const double height = fabs(apex_distance);
        push_branch(out,
                    make_circle(cad_v3_sub(apex, cad_v3_scale(form.normal, apex_distance)), axis,
                                height * tan(half_angle)),
                    true);
        out->kind = CAD_CONTACT_TRANSVERSAL;
        out->exact = true;
        set_note(out, "plane/cone: a circle");
        return true;
    }
    // An ellipse only when the plane cuts every generator, which happens
    // when it is steeper than the cone's own half angle. A parabola or
    // hyperbola is a real intersection too, but unbounded, and this
    // kernel has no representation for one -- so it declines and lets the
    // general marcher produce a bounded piece.
    if (fabs(alignment) <= sin(half_angle) + options->tolerance.angular) return false;

    // The two extreme points, where the plane meets the two generators
    // lying in the plane spanned by the axis and the normal.
    CadVec3 across = cad_v3_sub(form.normal, cad_v3_scale(axis, alignment));
    if (cad_v3_length_squared(across) <= 0.0) return false;
    across = cad_v3_normalized(across);
    CadVec3 ends[2];
    for (int side = 0; side < 2; ++side) {
        const double sign = (side == 0) ? 1.0 : -1.0;
        const CadVec3 generator =
            cad_v3_add(cad_v3_scale(axis, cos(half_angle)), cad_v3_scale(across, sign * sin(half_angle)));
        const double denominator = cad_v3_dot(form.normal, generator);
        if (fabs(denominator) <= 1e-300) return false;
        ends[side] = cad_v3_add(apex, cad_v3_scale(generator, (form.offset - cad_v3_dot(form.normal, apex)) / denominator));
    }
    const CadVec3 center = cad_v3_scale(cad_v3_add(ends[0], ends[1]), 0.5);
    const CadVec3 major_direction = cad_v3_normalized(cad_v3_sub(ends[1], ends[0]));
    const double major = cad_v3_length(cad_v3_sub(ends[1], ends[0])) * 0.5;
    // The semi-minor axis, from requiring a point at C + s*m to lie on
    // the cone: ((P-A).axis)^2 = |P-A|^2 cos^2(alpha), a quadratic in s.
    const CadVec3 minor_direction = cad_v3_normalized(cad_v3_cross(form.normal, major_direction));
    const CadVec3 offset = cad_v3_sub(center, apex);
    const double cos2 = cos(half_angle) * cos(half_angle);
    const double a_term = cad_v3_dot(minor_direction, axis) * cad_v3_dot(minor_direction, axis) - cos2;
    const double b_term = 2.0 * (cad_v3_dot(offset, axis) * cad_v3_dot(minor_direction, axis) -
                                 cos2 * cad_v3_dot(offset, minor_direction));
    const double c_term = cad_v3_dot(offset, axis) * cad_v3_dot(offset, axis) - cos2 * cad_v3_dot(offset, offset);
    double minor = 0.0;
    if (fabs(a_term) <= 1e-300) return false;
    const double discriminant = b_term * b_term - 4.0 * a_term * c_term;
    if (discriminant < 0.0) return false;
    const double root = sqrt(discriminant);
    minor = fabs((-b_term + root) / (2.0 * a_term) - (-b_term - root) / (2.0 * a_term)) * 0.5;
    if (!(minor > 0.0)) return false;

    push_branch(out, make_ellipse(center, major_direction, minor_direction, major, minor), true);
    out->kind = CAD_CONTACT_TRANSVERSAL;
    out->exact = true;
    set_note(out, "plane/cone: an ellipse");
    return true;
}

static bool sphere_sphere(const CadSphereSurface *a, const CadSphereSurface *b, CadSurfaceIntersection *out,
                          const CadIntersectOptions *options) {
    const CadVec3 between = cad_v3_sub(b->center, a->center);
    const double distance = cad_v3_length(between);
    const double ra = a->radius;
    const double rb = b->radius;
    if (distance <= options->tolerance.linear) {
        out->kind = (fabs(ra - rb) <= options->tolerance.linear) ? CAD_CONTACT_COINCIDENT : CAD_CONTACT_NONE;
        out->exact = true;
        set_note(out, "concentric spheres");
        return true;
    }
    if (distance > ra + rb + options->tolerance.linear || distance < fabs(ra - rb) - options->tolerance.linear) {
        out->kind = CAD_CONTACT_NONE;
        out->exact = true;
        return true;
    }
    if (distance >= ra + rb - options->tolerance.linear || distance <= fabs(ra - rb) + options->tolerance.linear) {
        out->kind = CAD_CONTACT_TANGENT;
        out->exact = true;
        set_note(out, "spheres touch at one point");
        return true;
    }
    const CadVec3 axis = cad_v3_div(between, distance);
    const double along = (distance * distance + ra * ra - rb * rb) / (2.0 * distance);
    const double radius = sqrt(std_max(0.0, ra * ra - along * along));
    push_branch(out, make_circle(cad_v3_add(a->center, cad_v3_scale(axis, along)), axis, radius), true);
    out->kind = CAD_CONTACT_TRANSVERSAL;
    out->exact = true;
    set_note(out, "sphere/sphere: a circle");
    return true;
}

static bool sphere_cylinder_coaxial(const CadSphereSurface *sphere, const CadCylinderSurface *cylinder,
                                    CadSurfaceIntersection *out, const CadIntersectOptions *options) {
    // Only the coaxial case is closed-form; otherwise the intersection is
    // a general quartic and belongs to the marcher.
    const CadVec3 axis = cad_v3_normalized(cylinder->axis);
    const CadVec3 to_center = cad_v3_sub(sphere->center, cylinder->origin);
    const CadVec3 off_axis = cad_v3_sub(to_center, cad_v3_scale(axis, cad_v3_dot(to_center, axis)));
    if (cad_v3_length(off_axis) > options->tolerance.linear) return false;

    const double r_cylinder = cylinder->radius;
    const double r_sphere = sphere->radius;
    if (r_cylinder > r_sphere + options->tolerance.linear) {
        out->kind = CAD_CONTACT_NONE;
        out->exact = true;
        return true;
    }
    if (r_cylinder >= r_sphere - options->tolerance.linear) {
        out->kind = CAD_CONTACT_TANGENT;
        out->exact = true;
        set_note(out, "the cylinder touches the sphere's equator");
        return true;
    }
    const double half = sqrt(r_sphere * r_sphere - r_cylinder * r_cylinder);
    for (int side = -1; side <= 1; side += 2) {
        push_branch(out, make_circle(cad_v3_add(sphere->center, cad_v3_scale(axis, half * (double)side)), axis, r_cylinder),
                    true);
    }
    out->kind = CAD_CONTACT_TRANSVERSAL;
    out->exact = true;
    set_note(out, "coaxial sphere/cylinder: two circles");
    return true;
}

static bool cylinder_cylinder(const CadCylinderSurface *a, const CadCylinderSurface *b, const CadSurface *sa,
                              const CadSurface *sb, CadSurfaceIntersection *out, const CadIntersectOptions *options) {
    const CadVec3 axis_a = cad_v3_normalized(a->axis);
    const CadVec3 axis_b = cad_v3_normalized(b->axis);
    if (cad_v3_length(cad_v3_cross(axis_a, axis_b)) > options->tolerance.angular) return false;  // skew: the marcher's job

    // Parallel axes: the problem drops to two circles in the plane
    // perpendicular to them.
    const CadVec3 between = cad_v3_sub(b->origin, a->origin);
    const CadVec3 offset = cad_v3_sub(between, cad_v3_scale(axis_a, cad_v3_dot(between, axis_a)));
    const double distance = cad_v3_length(offset);
    const double ra = a->radius;
    const double rb = b->radius;
    if (distance <= options->tolerance.linear) {
        out->kind = (fabs(ra - rb) <= options->tolerance.linear) ? CAD_CONTACT_COINCIDENT : CAD_CONTACT_NONE;
        out->exact = true;
        set_note(out, "coaxial cylinders");
        return true;
    }
    if (distance > ra + rb + options->tolerance.linear || distance < fabs(ra - rb) - options->tolerance.linear) {
        out->kind = CAD_CONTACT_NONE;
        out->exact = true;
        return true;
    }
    if (distance >= ra + rb - options->tolerance.linear || distance <= fabs(ra - rb) + options->tolerance.linear) {
        out->kind = CAD_CONTACT_TANGENT;
        out->exact = true;
        set_note(out, "parallel cylinders touch along one line");
        return true;
    }
    const CadVec3 unit = cad_v3_div(offset, distance);
    const CadVec3 across = cad_v3_normalized(cad_v3_cross(axis_a, unit));
    const double along = (distance * distance + ra * ra - rb * rb) / (2.0 * distance);
    const double half = sqrt(std_max(0.0, ra * ra - along * along));
    const double extent = model_extent(sa, sb);
    for (int side = -1; side <= 1; side += 2) {
        const CadVec3 origin =
            cad_v3_add(cad_v3_add(a->origin, cad_v3_scale(unit, along)), cad_v3_scale(across, half * (double)side));
        double lo = 0.0;
        double hi = 0.0;
        if (!clip_line_to_surfaces(origin, axis_a, sa, sb, options, extent, &lo, &hi)) continue;
        push_branch(out, line_between(origin, axis_a, lo, hi), false);
    }
    out->kind = out->branches.len == 0 ? CAD_CONTACT_NONE : CAD_CONTACT_TRANSVERSAL;
    out->exact = true;
    set_note(out, "parallel cylinders: two lines");
    return true;
}

static bool plane_torus(const CadPlaneSurface *plane, const CadTorusSurface *torus, CadSurfaceIntersection *out,
                        const CadIntersectOptions *options) {
    const PlaneForm form = plane_of(plane);
    // Only the two axis-aligned families are closed-form. A general plane
    // cuts a torus in a quartic -- including the Villarceau circles at one
    // special angle -- and that is the marcher's business.
    const CadVec3 unit_axis = cad_v3_normalized(torus->axis);
    const double alignment = cad_v3_dot(form.normal, unit_axis);
    const double major = torus->major;
    const double minor = torus->minor;

    if (fabs(fabs(alignment) - 1.0) <= options->tolerance.angular) {
        // Perpendicular to the axis: zero, one or two concentric circles.
        const double height = cad_v3_dot(form.normal, torus->center) - form.offset;
        const double distance = fabs(height);
        if (distance > minor + options->tolerance.linear) {
            out->kind = CAD_CONTACT_NONE;
            out->exact = true;
            return true;
        }
        const CadVec3 center = cad_v3_sub(torus->center, cad_v3_scale(form.normal, height));
        if (distance >= minor - options->tolerance.linear) {
            push_branch(out, make_circle(center, unit_axis, major), true);
            out->kind = CAD_CONTACT_TANGENT;
            out->exact = true;
            set_note(out, "plane grazes the torus in one circle");
            return true;
        }
        const double half = sqrt(minor * minor - distance * distance);
        for (int side = -1; side <= 1; side += 2) {
            push_branch(out, make_circle(center, unit_axis, major + half * (double)side), true);
        }
        out->kind = CAD_CONTACT_TRANSVERSAL;
        out->exact = true;
        set_note(out, "plane/torus: two concentric circles");
        return true;
    }
    if (fabs(alignment) <= options->tolerance.angular) {
        // Containing the axis: two circles of the tube's own radius.
        const double axis_offset = cad_v3_dot(form.normal, torus->center) - form.offset;
        if (fabs(axis_offset) > options->tolerance.linear) {
            // Parallel to the axis but offset: a quartic, not closed form.
            return false;
        }
        const CadVec3 across = cad_v3_normalized(cad_v3_cross(unit_axis, form.normal));
        for (int side = -1; side <= 1; side += 2) {
            push_branch(out,
                        make_circle(cad_v3_add(torus->center, cad_v3_scale(across, major * (double)side)), form.normal,
                                    minor),
                        true);
        }
        out->kind = CAD_CONTACT_TRANSVERSAL;
        out->exact = true;
        set_note(out, "plane through the axis: two circles");
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------
// C.1
// ---------------------------------------------------------------------

void cad_intersect_curves(const CadCurve3 *a, const CadCurve3 *b, const CadIntersectOptions *options,
                          CadCurveCurveHits *hits) {
    const CadTolerance *tol = &options->tolerance;
    hits->len = 0;
    double a_lo = 0.0, a_hi = 0.0, b_lo = 0.0, b_hi = 0.0;
    cad_curve3_domain(a, &a_lo, &a_hi);
    cad_curve3_domain(b, &b_lo, &b_hi);
    if (!(a_hi > a_lo) || !(b_hi > b_lo)) return;

    // Cheap rejection first. A curve's bounds may be loose (a NURBS
    // returns its control polygon's box) but they always contain it, so a
    // miss here is a genuine miss.
    const CadBox3 box_a = cad_curve3_bounds(a), box_b = cad_curve3_bounds(b);
    if (!cad_box3_overlaps_padded(&box_a, &box_b, tol->linear)) return;

    // The approach is minimisation of the distance from a point on `a` to
    // the whole of `b`, not a Newton solve of the two stationarity
    // conditions. The Newton form is faster and fails exactly where it
    // matters most: at a tangency the two tangents are parallel, its
    // Jacobian is singular, and it reports no hit at all -- which is how
    // a line tangent to a circle came to be missed entirely. Brent
    // minimisation has no such degeneracy, and the projection it builds
    // on is the one already verified against brute force in Part A.5.
    const int samples = imax(8, options->samples);
    double *distances = (double *)xmalloc(sizeof(double) * (size_t)(samples + 1));
    for (int i = 0; i <= samples; ++i) {
        const double t = a_lo + (a_hi - a_lo) * (double)i / (double)samples;
        distances[i] = distance_to_curve(a, b, t, tol, NULL);
    }

    int coincident_samples = 0;
    for (int i = 0; i <= samples; ++i) {
        if (distances[i] <= tol->linear) ++coincident_samples;
    }
    // Most samples coinciding means the curves share a stretch, not that
    // they cross many times. Reporting a hundred "crossings" along an
    // overlap is the classic way this goes wrong.
    if (coincident_samples > samples / 2) {
        CadCurveCurveHit hit = {CAD_CONTACT_COINCIDENT, a_lo, b_lo, cad_curve3_point(a, 0.5 * (a_lo + a_hi)), a_hi,
                                b_hi};
        array_push(hits, hit);
        free(distances);
        return;
    }

    CurvePairCtx ctx = {a, b, tol};
    for (int i = 0; i <= samples; ++i) {
        const bool left_ok = (i == 0) || distances[i] <= distances[i - 1];
        const bool right_ok = (i == samples) || distances[i] <= distances[i + 1];
        if (!left_ok || !right_ok) continue;

        // Refine this local minimum over the bracketing interval.
        const double lo = a_lo + (a_hi - a_lo) * (double)imax(0, i - 1) / (double)samples;
        const double hi = a_lo + (a_hi - a_lo) * (double)imin(samples, i + 1) / (double)samples;
        double t1 = a_lo + (a_hi - a_lo) * (double)i / (double)samples;
        double value = distances[i];
        if (hi > lo) {
            CadSolveOptions solve = CAD_SOLVE_OPTIONS_INIT;
            solve.max_iterations = options->max_iterations;
            solve.x_tol = tol->linear * 1e-3;
            double arg = t1;
            double minimum = value;
            cad_brent_minimize(curve_pair_distance, &ctx, lo, hi, &arg, &minimum, &solve);
            if (minimum <= value) {
                t1 = arg;
                value = minimum;
            }
        }
        if (value > tol->linear) continue;

        double t2 = 0.0;
        distance_to_curve(a, b, t1, tol, &t2);
        CadCurveCurveHit hit;
        hit.t1 = t1;
        hit.t2 = t2;
        hit.point = cad_v3_scale(cad_v3_add(cad_curve3_point(a, t1), cad_curve3_point(b, t2)), 0.5);
        hit.t1_end = 0.0;
        hit.t2_end = 0.0;
        // Tangential when the two tangents are parallel there: the curves
        // touch without crossing, which a boolean must not treat as a
        // transversal split.
        hit.kind = cad_tol_parallel_direction(tol, cad_curve3_tangent(a, t1), cad_curve3_tangent(b, t2))
                       ? CAD_CONTACT_TANGENT
                       : CAD_CONTACT_TRANSVERSAL;
        add_curve_hit(hits, &hit, tol);
    }
    free(distances);
}

typedef struct CurveSurfaceCtx {
    const CadCurve3 *curve;
    const CadSurface *surface;
    const CadTolerance *tolerance;
} CurveSurfaceCtx;

static double curve_surface_distance(double t, void *ctx) {
    const CurveSurfaceCtx *c = (const CurveSurfaceCtx *)ctx;
    double u = 0.0;
    double v = 0.0;
    CadVec3 on_surface = {0.0, 0.0, 0.0};
    if (!surface_closest(c->surface, cad_curve3_point(c->curve, t), &u, &v, &on_surface, c->tolerance)) return 1e300;
    return cad_v3_length(cad_v3_sub(cad_curve3_point(c->curve, t), on_surface));
}

void cad_intersect_curve_surface(const CadCurve3 *curve, const CadSurface *surface, const CadIntersectOptions *options,
                                 CadCurveSurfaceHits *hits) {
    const CadTolerance *tol = &options->tolerance;
    hits->len = 0;
    double t_lo = 0.0;
    double t_hi = 0.0;
    cad_curve3_domain(curve, &t_lo, &t_hi);
    if (!(t_hi > t_lo)) return;
    const CadBox3 box_c = cad_curve3_bounds(curve), box_s = cad_surface_bounds(surface);
    if (!cad_box3_overlaps_padded(&box_c, &box_s, tol->linear)) return;

    // Same structure and same reasoning as cad_intersect_curves: minimise
    // the distance rather than Newton-solve C(t) = S(u,v), because at a
    // tangency the root is a double root and Newton's Jacobian is
    // singular there. A grazing hit is a real and important case -- it is
    // exactly what a boolean must not mistake for a crossing.
    CurveSurfaceCtx ctx = {curve, surface, tol};

    const int samples = imax(8, options->samples);
    double *distances = (double *)xmalloc(sizeof(double) * (size_t)(samples + 1));
    for (int i = 0; i <= samples; ++i) {
        const double t = t_lo + (t_hi - t_lo) * (double)i / (double)samples;
        distances[i] = curve_surface_distance(t, &ctx);
    }
    CadVec3s dc = {NULL, 0, 0};
    CadVec3s ds = {NULL, 0, 0};
    for (int i = 0; i <= samples; ++i) {
        const bool left_ok = (i == 0) || distances[i] <= distances[i - 1];
        const bool right_ok = (i == samples) || distances[i] <= distances[i + 1];
        if (!left_ok || !right_ok) continue;
        const double lo = t_lo + (t_hi - t_lo) * (double)imax(0, i - 1) / (double)samples;
        const double hi = t_lo + (t_hi - t_lo) * (double)imin(samples, i + 1) / (double)samples;
        double t = t_lo + (t_hi - t_lo) * (double)i / (double)samples;
        double value = distances[i];
        if (hi > lo) {
            CadSolveOptions solve = CAD_SOLVE_OPTIONS_INIT;
            solve.max_iterations = options->max_iterations;
            solve.x_tol = tol->linear * 1e-3;
            double arg = t;
            double minimum = value;
            cad_brent_minimize(curve_surface_distance, &ctx, lo, hi, &arg, &minimum, &solve);
            if (minimum <= value) {
                t = arg;
                value = minimum;
            }
        }
        if (value > tol->linear) continue;

        double u = 0.0;
        double v = 0.0;
        CadVec3 on_surface = {0.0, 0.0, 0.0};
        if (!surface_closest(surface, cad_curve3_point(curve, t), &u, &v, &on_surface, tol)) continue;

        // Polish with Newton on C(t) = S(u,v). Brent found the right
        // basin robustly -- including at a tangency, where Newton cannot
        // -- but it is minimising a distance that has a corner at a
        // transversal crossing, so it converges only linearly and stops
        // at roughly the acceptance tolerance. Newton from here is
        // quadratic and reaches machine precision in three or four
        // steps; where its Jacobian is singular (exactly the tangential
        // case) it declines and Brent's answer stands.
        {
            double pt = t;
            double pu = u;
            double pv = v;
            bool ok = true;
            for (int step = 0; step < 8 && ok; ++step) {
                cad_curve3_derivatives(curve, pt, 1, &dc);
                cad_surface_derivatives(surface, pu, pv, 1, &ds);
                // ds is the 2x2 grid [k][l] row-major: [0][0], [0][1], [1][0], [1][1].
                const CadVec3 residual = cad_v3_sub(dc.items[0], ds.items[0]);
                if (cad_v3_length(residual) <= 1e-15) break;
                const CadMat3 jacobian =
                    cad_mat3_from_columns(dc.items[1], cad_v3_neg(ds.items[2]), cad_v3_neg(ds.items[1]));
                CadVec3 delta = {0.0, 0.0, 0.0};
                if (!cad_mat3_solve(&jacobian, cad_v3_neg(residual), &delta, tol)) {
                    ok = false;
                    break;
                }
                if (!isfinite(delta.x) || !isfinite(delta.y) || !isfinite(delta.z)) {
                    ok = false;
                    break;
                }
                pt = cad_clamp(pt + delta.x, t_lo, t_hi);
                pu += delta.y;
                pv += delta.z;
            }
            if (ok && cad_v3_length(cad_v3_sub(cad_curve3_point(curve, pt), cad_surface_point(surface, pu, pv))) <
                          cad_v3_length(cad_v3_sub(cad_curve3_point(curve, t), on_surface))) {
                t = pt;
                u = pu;
                v = pv;
            }
        }
        const CadVec3 point = cad_curve3_point(curve, t);
        bool duplicate = false;
        for (size_t k = 0; k < hits->len; ++k) {
            if (cad_tol_same_point3(tol, hits->items[k].point, point)) duplicate = true;
        }
        if (duplicate) continue;
        CadCurveSurfaceHit hit;
        hit.t = t;
        hit.u = u;
        hit.v = v;
        hit.point = point;
        // Tangential when the curve grazes the surface -- its tangent lies
        // in the tangent plane.
        hit.kind = (fabs(cad_v3_dot(cad_curve3_tangent(curve, t), cad_surface_normal(surface, u, v))) <= tol->angular)
                       ? CAD_CONTACT_TANGENT
                       : CAD_CONTACT_TRANSVERSAL;
        array_push(hits, hit);
    }
    array_free(&dc);
    array_free(&ds);
    free(distances);
}

// ---------------------------------------------------------------------
// C.2
// ---------------------------------------------------------------------

bool cad_intersect_surfaces_analytic(const CadSurface *a, const CadSurface *b, CadSurfaceIntersection *out,
                                     const CadIntersectOptions *options) {
    for (size_t i = 0; i < out->branches.len; ++i) branch_free(&out->branches.items[i]);
    out->branches.len = 0;
    out->exact = false;
    str_clear(&out->note);

    // Each pair is tried in both orders, so every case is written once.
    for (int swap = 0; swap < 2; ++swap) {
        const CadSurface *first = (swap == 0) ? a : b;
        const CadSurface *second = (swap == 0) ? b : a;
        if (first->kind == CAD_SURFACE_PLANE) {
            const CadPlaneSurface *plane = &first->as.plane;
            if (second->kind == CAD_SURFACE_PLANE) {
                return plane_plane(plane, &second->as.plane, first, second, out, options);
            }
            if (second->kind == CAD_SURFACE_SPHERE) {
                return plane_sphere(plane, &second->as.sphere, out, options);
            }
            if (second->kind == CAD_SURFACE_CYLINDER) {
                return plane_cylinder(plane, &second->as.cylinder, first, second, out, options);
            }
            if (second->kind == CAD_SURFACE_CONE) {
                if (plane_cone(plane, &second->as.cone, out, options)) return true;
                continue;
            }
            if (second->kind == CAD_SURFACE_TORUS) {
                if (plane_torus(plane, &second->as.torus, out, options)) return true;
                continue;
            }
        }
        if (first->kind == CAD_SURFACE_SPHERE) {
            if (second->kind == CAD_SURFACE_SPHERE) {
                return sphere_sphere(&first->as.sphere, &second->as.sphere, out, options);
            }
            if (second->kind == CAD_SURFACE_CYLINDER) {
                if (sphere_cylinder_coaxial(&first->as.sphere, &second->as.cylinder, out, options)) return true;
                continue;
            }
        }
        if (first->kind == CAD_SURFACE_CYLINDER) {
            if (second->kind == CAD_SURFACE_CYLINDER) {
                if (cylinder_cylinder(&first->as.cylinder, &second->as.cylinder, first, second, out, options))
                    return true;
                continue;
            }
        }
    }
    return false;
}

static double unwrap(double value, double reference, double period) {
    if (period <= 0.0) return value;
    return value - period * round((value - reference) / period);
}

bool cad_build_pcurve_on_surface(const CadSurface *surface, const CadCurve3 *curve, double t_start, double t_end,
                                 const CadIntersectOptions *options, CadCurve3 *out) {
    const CadTolerance *tol = &options->tolerance;
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    const double period_u = cad_surface_is_closed_u(surface, tol) ? (u_hi - u_lo) : 0.0;
    const double period_v = cad_surface_is_closed_v(surface, tol) ? (v_hi - v_lo) : 0.0;

    const int samples = imax(8, options->samples);
    CadVec3s lifted = {NULL, 0, 0};
    CadVec2 previous = {0.0, 0.0};
    bool have_previous = false;
    bool ok = true;
    for (int i = 0; i <= samples; ++i) {
        const double t = t_start + (t_end - t_start) * (double)i / (double)samples;
        const CadVec3 point = cad_curve3_point(curve, t);
        double u = 0.0;
        double v = 0.0;
        CadVec3 on_surface = {0.0, 0.0, 0.0};
        if (!surface_closest(surface, point, &u, &v, &on_surface, tol) ||
            !cad_tol_same_point3(tol, point, on_surface)) {
            ok = false;
            break;
        }
        if (have_previous) {
            u = unwrap(u, previous.x, period_u);
            v = unwrap(v, previous.y, period_v);
        }
        previous = cad_v2(u, v);
        have_previous = true;
        array_push(&lifted, cad_v3(u, v, 0.0));
    }
    if (ok) ok = cad_nurbs_curve3_interpolate(lifted.items, lifted.len, 3, CAD_PARAMETERIZATION_CENTRIPETAL, out);
    array_free(&lifted);
    return ok;
}

void cad_intersect_surfaces(const CadSurface *a, const CadSurface *b, const CadIntersectOptions *options,
                            CadSurfaceIntersection *out) {
    cad_surface_intersection_free(out);
    if (cad_intersect_surfaces_analytic(a, b, out, options)) return;
    cad_march_surfaces(a, b, options, out);
}

// ---------------------------------------------------------------------
// C.3 The general marcher
// ---------------------------------------------------------------------

// One point on the intersection, carrying its coordinates in both
// parameter spaces as well as in space. All three are needed: the 3D
// point becomes the edge, and the two parameter traces become the
// p-curves that let each face be trimmed by it.
typedef struct MarchPoint {
    CadVec3 position;
    CadVec2 uv_a;
    CadVec2 uv_b;
} MarchPoint;

typedef struct MarchPoints {
    MarchPoint *items;
    size_t len, cap;
} MarchPoints;

typedef struct MarchBranches {
    MarchPoints *items;
    size_t len, cap;
} MarchBranches;

static double v3_at(CadVec3 v, int i) { return i == 0 ? v.x : (i == 1 ? v.y : v.z); }

// Newton correction back onto both surfaces, constrained to a plane.
//
// The unconstrained system A(ua,va) = B(ub,vb) is three equations in four
// unknowns -- underdetermined, because the solution set *is* the
// intersection curve. Adding the constraint that the point lies in a
// given plane picks one point on that curve, and choosing the plane
// perpendicular to the direction of travel is what makes the marcher step
// forward rather than slide along.
static bool correct_to_intersection(const CadSurface *a, const CadSurface *b, CadVec3 anchor, CadVec3 plane_normal,
                                    MarchPoint *point, const CadIntersectOptions *options) {
    // (HEAD read both domains here and did not use them; the reads have
    // no side effects.)
    CadVec3s da = {NULL, 0, 0};
    CadVec3s db = {NULL, 0, 0};
    double m[16];
    const CadMatN jacobian = {4, 4, m};
    CadDoubles step = CAD_DOUBLES_INIT;
    bool failed = false;
    for (int iteration = 0; iteration < options->max_iterations; ++iteration) {
        cad_surface_derivatives(a, point->uv_a.x, point->uv_a.y, 1, &da);
        cad_surface_derivatives(b, point->uv_b.x, point->uv_b.y, 1, &db);
        const CadVec3 gap = cad_v3_sub(da.items[0], db.items[0]);
        const double plane_residual = cad_v3_dot(cad_v3_sub(da.items[0], anchor), plane_normal);
        if (cad_v3_length(gap) <= options->tolerance.linear * 1e-2 &&
            fabs(plane_residual) <= options->tolerance.linear * 1e-2) {
            break;
        }
        const CadVec3 au = da.items[2];
        const CadVec3 av = da.items[1];
        const CadVec3 bu = db.items[2];
        const CadVec3 bv = db.items[1];
        for (int r = 0; r < 3; ++r) {
            m[r * 4 + 0] = v3_at(au, r);
            m[r * 4 + 1] = v3_at(av, r);
            m[r * 4 + 2] = -v3_at(bu, r);
            m[r * 4 + 3] = -v3_at(bv, r);
        }
        m[12] = cad_v3_dot(au, plane_normal);
        m[13] = cad_v3_dot(av, plane_normal);
        m[14] = 0.0;
        m[15] = 0.0;
        const double rhs[4] = {-gap.x, -gap.y, -gap.z, -plane_residual};
        if (!cad_matn_solve_lu(&jacobian, rhs, 4, &step, 1e-14)) {
            failed = true;
            break;
        }
        bool finite = true;
        for (size_t k = 0; k < step.len; ++k) {
            if (!isfinite(step.items[k])) finite = false;
        }
        if (!finite) {
            failed = true;
            break;
        }
        point->uv_a.x += step.items[0];
        point->uv_a.y += step.items[1];
        point->uv_b.x += step.items[2];
        point->uv_b.y += step.items[3];
    }
    array_free(&da);
    array_free(&db);
    array_free(&step);
    if (failed) return false;
    point->position = cad_surface_point(a, point->uv_a.x, point->uv_a.y);
    // Converged only if the two surfaces really do meet here.
    return cad_tol_same_point3(&options->tolerance, point->position, cad_surface_point(b, point->uv_b.x, point->uv_b.y));
}

// Is the point still on the surface, allowing for periodicity?
//
// A closed surface's parameter domain has sides that are not edges of the
// surface at all, only of its parameterization. A cylinder's u = 0 and
// u = 2*pi name the same points; a curve crossing there has not left the
// cylinder. Treating that as a domain exit is what made an intersection
// circle come back as two half-circles -- two spheres meet in a circle
// that crosses the seam twice, and the march stopped dead at each
// crossing.
//
// The parameters themselves are deliberately *not* wrapped: the trace
// they feed becomes a p-curve, which has to be continuous, and wrapping
// mid-curve would tear it. Evaluating a periodic surface outside its
// nominal range is well defined anyway -- the trigonometry is periodic --
// so the unwrapped value is both continuous and correct.
static bool in_domain(const CadSurface *surface, CadVec2 uv, double slack) {
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    if (!cad_surface_is_closed_u(surface, &kDefaultTolerance)) {
        if (uv.x < u_lo - slack || uv.x > u_hi + slack) return false;
    }
    if (!cad_surface_is_closed_v(surface, &kDefaultTolerance)) {
        if (uv.y < v_lo - slack || uv.y > v_hi + slack) return false;
    }
    return true;
}

// The intersection's tangent: perpendicular to both normals, so the cross
// product of them. Zero-length exactly where the surfaces are tangent,
// which is where marching cannot continue and the branch ends.
static CadVec3 intersection_tangent(const CadSurface *a, const CadSurface *b, const MarchPoint *point) {
    const CadVec3 na = cad_surface_normal(a, point->uv_a.x, point->uv_a.y);
    const CadVec3 nb = cad_surface_normal(b, point->uv_b.x, point->uv_b.y);
    return cad_v3_cross(na, nb);
}

// Walks one branch from a seed, in one direction, into `trace` (empty on
// entry). Says whether the branch closed on itself.
static void march_from(const CadSurface *a, const CadSurface *b, const MarchPoint *seed, int sign, double scale,
                       const CadIntersectOptions *options, MarchPoints *trace, bool *out_closed) {
    *out_closed = false;
    MarchPoint current = *seed;
    array_push(trace, current);

    double step = scale * options->max_step_fraction * 0.25;
    const double min_step = scale * options->min_step_fraction;
    const double max_step = scale * options->max_step_fraction;
    const double slack = options->tolerance.linear * 10.0;
    CadVec3s da = {NULL, 0, 0};
    CadVec3s db = {NULL, 0, 0};

    for (int i = 0; i < options->max_points_per_branch; ++i) {
        const CadVec3 tangent = intersection_tangent(a, b, &current);
        if (cad_v3_length(tangent) <= 1e-12) break;  // tangential contact: no way forward
        const CadVec3 direction = cad_v3_scale(cad_v3_normalized(tangent), (double)sign);

        bool advanced = false;
        for (int attempt = 0; attempt < 12 && !advanced; ++attempt) {
            MarchPoint candidate = current;
            const CadVec3 predicted = cad_v3_add(current.position, cad_v3_scale(direction, step));
            // Seed the correction with a first-order guess in each
            // parameter space, so Newton starts close and converges in
            // two or three steps rather than wandering.
            cad_surface_derivatives(a, current.uv_a.x, current.uv_a.y, 1, &da);
            cad_surface_derivatives(b, current.uv_b.x, current.uv_b.y, 1, &db);
            const CadVec3 motion = cad_v3_scale(direction, step);
            double e = 0.0, f = 0.0, g = 0.0;
            cad_surface_first_fundamental_form(a, current.uv_a.x, current.uv_a.y, &e, &f, &g);
            const double det_a = e * g - f * f;
            if (det_a > 0.0) {
                const double pu = cad_v3_dot(motion, da.items[2]);
                const double pv = cad_v3_dot(motion, da.items[1]);
                candidate.uv_a.x += (g * pu - f * pv) / det_a;
                candidate.uv_a.y += (e * pv - f * pu) / det_a;
            }
            cad_surface_first_fundamental_form(b, current.uv_b.x, current.uv_b.y, &e, &f, &g);
            const double det_b = e * g - f * f;
            if (det_b > 0.0) {
                const double pu = cad_v3_dot(motion, db.items[2]);
                const double pv = cad_v3_dot(motion, db.items[1]);
                candidate.uv_b.x += (g * pu - f * pv) / det_b;
                candidate.uv_b.y += (e * pv - f * pu) / det_b;
            }

            if (!correct_to_intersection(a, b, predicted, direction, &candidate, options)) {
                step = std_max(min_step, step * 0.5);
                if (step <= min_step * 1.001) break;
                continue;
            }
            // How far the straight step missed the true curve. The
            // midpoint of the chord, corrected back onto the
            // intersection, is the cheapest honest estimate of that.
            MarchPoint midpoint = current;
            const CadVec3 chord_middle = cad_v3_scale(cad_v3_add(current.position, candidate.position), 0.5);
            if (correct_to_intersection(a, b, chord_middle, direction, &midpoint, options)) {
                const double deviation = cad_v3_length(cad_v3_sub(midpoint.position, chord_middle));
                if (deviation > options->march_tolerance && step > min_step * 1.001) {
                    step = std_max(min_step, step * 0.5);
                    continue;
                }
                if (deviation < options->march_tolerance * 0.1) {
                    step = std_min(max_step, step * 1.5);
                }
            }
            current = candidate;
            advanced = true;
        }
        if (!advanced) break;

        // Left one of the parameter domains? The branch ends there. The
        // exit point is not refined onto the boundary here -- Part C.4
        // trims branches against the faces' real trimming loops anyway,
        // and doing it twice would only disagree.
        if (!in_domain(a, current.uv_a, slack) || !in_domain(b, current.uv_b, slack)) {
            array_push(trace, current);
            break;
        }
        // Closed on itself? Only after enough points that the test cannot
        // fire on the first step back toward the seed.
        // Closed on itself? Compared in space rather than in parameters,
        // so a branch that has crossed a seam still recognises its own
        // start. The threshold tracks the step actually taken, with
        // enough margin that stepping *past* the seed is still caught.
        if (trace->len > 6 && cad_v3_length(cad_v3_sub(current.position, seed->position)) <= step * 1.25) {
            *out_closed = true;
            break;
        }
        array_push(trace, current);
    }
    array_free(&da);
    array_free(&db);
}

static bool already_covered(const MarchBranches *branches, const MarchPoint *seed, double scale,
                            const CadIntersectOptions *options) {
    for (size_t i = 0; i < branches->len; ++i) {
        const MarchPoints *branch = &branches->items[i];
        for (size_t k = 0; k < branch->len; ++k) {
            if (cad_v3_length(cad_v3_sub(branch->items[k].position, seed->position)) <=
                scale * options->max_step_fraction * 0.5) {
                return true;
            }
        }
    }
    return false;
}

static CadVec2 seed_sample(double u_lo, double u_hi, double v_lo, double v_hi, int grid, int i, int j, int ni, int nj,
                           double t) {
    const double u = u_lo + (u_hi - u_lo) * ((double)i + t * (double)(ni - i)) / (double)grid;
    const double v = v_lo + (v_hi - v_lo) * ((double)j + t * (double)(nj - j)) / (double)grid;
    return cad_v2(u, v);
}

void cad_march_surfaces(const CadSurface *a, const CadSurface *b, const CadIntersectOptions *options,
                        CadSurfaceIntersection *result) {
    const CadTolerance *tol = &options->tolerance;
    cad_surface_intersection_free(result);
    result->exact = false;
    const CadBox3 box_a = cad_surface_bounds(a), box_b = cad_surface_bounds(b);
    if (!cad_box3_overlaps_padded(&box_a, &box_b, tol->linear)) {
        result->kind = CAD_CONTACT_NONE;
        set_note(result, "bounding boxes do not overlap");
        return;
    }
    CadBox3 combined = cad_surface_bounds(a);
    const CadBox3 b_bounds = cad_surface_bounds(b);
    cad_box3_expand_box(&combined, &b_bounds);
    const double scale = std_max(1e-9, cad_box3_diagonal(&combined));

    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(a, &u_lo, &u_hi, &v_lo, &v_hi);
    const int grid = imax(4, options->seed_grid);

    // Seeding. The signed distance from a point of A to B -- the gap
    // measured along B's normal -- changes sign exactly across the
    // intersection, so a sign change between neighbouring grid samples
    // brackets a point on it.
    const size_t cells = (size_t)((grid + 1) * (grid + 1));
    double *signed_gap = (double *)xcalloc(cells, sizeof(double));
    char *valid = (char *)xcalloc(cells, 1);
#define INDEX(i, j) ((size_t)((i) * (grid + 1) + (j)))
    for (int i = 0; i <= grid; ++i) {
        for (int j = 0; j <= grid; ++j) {
            const double u = u_lo + (u_hi - u_lo) * (double)i / (double)grid;
            const double v = v_lo + (v_hi - v_lo) * (double)j / (double)grid;
            const CadVec3 p = cad_surface_point(a, u, v);
            double bu = 0.0;
            double bv = 0.0;
            CadVec3 on_b = {0.0, 0.0, 0.0};
            if (!surface_closest(b, p, &bu, &bv, &on_b, tol)) continue;
            const CadVec3 normal = cad_surface_normal(b, bu, bv);
            if (cad_v3_length_squared(normal) <= 0.0) continue;
            signed_gap[INDEX(i, j)] = cad_v3_dot(cad_v3_sub(p, on_b), normal);
            valid[INDEX(i, j)] = 1;
        }
    }

    MarchPoints seeds = {NULL, 0, 0};
    for (int i = 0; i <= grid; ++i) {
        for (int j = 0; j <= grid; ++j) {
            if (!valid[INDEX(i, j)]) continue;
            const double here = signed_gap[INDEX(i, j)];
            // Only the two forward neighbours, so each cell edge is
            // considered once.
            const int neighbours[2][2] = {{i + 1, j}, {i, j + 1}};
            for (int nk = 0; nk < 2; ++nk) {
                const int ni = neighbours[nk][0], nj = neighbours[nk][1];
                if (ni > grid || nj > grid || !valid[INDEX(ni, nj)]) continue;
                const double there = signed_gap[INDEX(ni, nj)];
                const bool crosses = (here > 0.0) != (there > 0.0);
                const bool touches = fabs(here) <= tol->linear;
                if (!crosses && !touches) continue;
                // Bisect along the cell edge to land near the crossing.
                double lo = 0.0;
                double hi = 1.0;
                if (crosses) {
                    for (int k = 0; k < 30; ++k) {
                        const double mid = 0.5 * (lo + hi);
                        const CadVec2 uv = seed_sample(u_lo, u_hi, v_lo, v_hi, grid, i, j, ni, nj, mid);
                        const CadVec3 p = cad_surface_point(a, uv.x, uv.y);
                        double bu = 0.0;
                        double bv = 0.0;
                        CadVec3 on_b = {0.0, 0.0, 0.0};
                        if (!surface_closest(b, p, &bu, &bv, &on_b, tol)) break;
                        const double value = cad_v3_dot(cad_v3_sub(p, on_b), cad_surface_normal(b, bu, bv));
                        if ((value > 0.0) == (here > 0.0)) {
                            lo = mid;
                        } else {
                            hi = mid;
                        }
                    }
                }
                const CadVec2 uv = seed_sample(u_lo, u_hi, v_lo, v_hi, grid, i, j, ni, nj, crosses ? 0.5 * (lo + hi) : 0.0);
                MarchPoint seed;
                seed.uv_a = uv;
                const CadVec3 p = cad_surface_point(a, uv.x, uv.y);
                double bu = 0.0;
                double bv = 0.0;
                if (!surface_closest(b, p, &bu, &bv, NULL, tol)) continue;
                seed.uv_b = cad_v2(bu, bv);
                seed.position = p;
                // Correct onto the intersection proper, in the plane
                // perpendicular to the tangent there.
                const CadVec3 tangent = intersection_tangent(a, b, &seed);
                if (cad_v3_length(tangent) <= 1e-12) continue;
                if (!correct_to_intersection(a, b, seed.position, cad_v3_normalized(tangent), &seed, options)) continue;
                if (!in_domain(a, seed.uv_a, tol->linear * 10.0) || !in_domain(b, seed.uv_b, tol->linear * 10.0)) {
                    continue;
                }
                array_push(&seeds, seed);
            }
        }
    }
#undef INDEX
    free(signed_gap);
    free(valid);
    if (seeds.len == 0) {
        result->kind = CAD_CONTACT_NONE;
        str_clear(&result->note);
        str_appendf(&result->note,
                    "no seed point found on a %dx%d grid; a branch smaller than one cell would be missed", grid,
                    grid);
        return;
    }

    // March each seed that is not already covered by a branch found
    // earlier. Without this the same curve is traced once per seed on it,
    // which for a long branch is dozens of duplicates.
    MarchBranches branches = {NULL, 0, 0};
    for (size_t s = 0; s < seeds.len; ++s) {
        const MarchPoint *seed = &seeds.items[s];
        if (already_covered(&branches, seed, scale, options)) continue;
        bool closed = false;
        MarchPoints forward = {NULL, 0, 0};
        march_from(a, b, seed, 1, scale, options, &forward, &closed);
        MarchPoints branch = {NULL, 0, 0};
        if (closed) {
            branch = forward;
            // Close it exactly. The march stops as soon as it recognises
            // the seed, which leaves the last step's worth of curve
            // untraced -- about half a per cent of a circle's length with
            // the default step. Repeating the seed as the final point
            // spans that gap and makes the fitted curve genuinely closed
            // rather than nearly so.
            array_push(&branch, *seed);
        } else {
            // Open branch: march the other way too and join, so the trace
            // covers the whole curve rather than half of it.
            bool backward_closed = false;
            march_from(a, b, seed, -1, scale, options, &branch, &backward_closed);
            for (size_t x = 0, y = branch.len; x + 1 < y; ++x, --y) {
                const MarchPoint tmp = branch.items[x];
                branch.items[x] = branch.items[y - 1];
                branch.items[y - 1] = tmp;
            }
            for (size_t k = 1; k < forward.len; ++k) array_push(&branch, forward.items[k]);
            array_free(&forward);
        }
        if (branch.len < 2) {
            array_free(&branch);
            continue;
        }
        array_push(&branches, branch);
    }

    MarchPoints branch = {NULL, 0, 0};
    CadVec3s points = {NULL, 0, 0};
    CadVec3s trace_a = {NULL, 0, 0};
    CadVec3s trace_b = {NULL, 0, 0};
    for (size_t r = 0; r < branches.len; ++r) {
        const MarchPoints *raw = &branches.items[r];
        // Thin the trace before fitting, and this is not an optimisation.
        //
        // The step adapts down to its minimum wherever the curve bends
        // hard or approaches a tangency, so a trace routinely contains
        // runs of points a few microns apart. Interpolating a cubic
        // through those makes the collocation matrix ill-conditioned --
        // centripetal parameterization gives them near-zero parameter
        // intervals -- and the resulting curve oscillates wildly *between*
        // the points it passes exactly through. Measured on a sphere met
        // by an offset cylinder, the fitted curve strayed 0.13 from a
        // surface every traced point was on to 1e-9.
        const double spacing = std_max(options->march_tolerance, scale * 1e-6);
        branch.len = 0;
        for (size_t k = 0; k < raw->len; ++k) {
            const MarchPoint *point = &raw->items[k];
            if (branch.len != 0 && cad_v3_length(cad_v3_sub(point->position, array_last(&branch).position)) < spacing)
                continue;
            array_push(&branch, *point);
        }
        // Always keep the true end, or the branch is silently shortened.
        if (raw->len != 0 &&
            (branch.len == 0 || cad_v3_length(cad_v3_sub(array_last(&branch).position, array_last(raw).position)) > 0.0)) {
            array_push(&branch, array_last(raw));
        }
        if (branch.len < 2) continue;

        points.len = trace_a.len = trace_b.len = 0;
        for (size_t k = 0; k < branch.len; ++k) {
            const MarchPoint *point = &branch.items[k];
            array_push(&points, point->position);
            array_push(&trace_a, cad_v3(point->uv_a.x, point->uv_a.y, 0.0));
            array_push(&trace_b, cad_v3(point->uv_b.x, point->uv_b.y, 0.0));
        }
        CadCurve3 curve;
        const int degree = imin(3, (int)points.len - 1);
        if (degree < 1) continue;
        if (!cad_nurbs_curve3_interpolate(points.items, points.len, degree, CAD_PARAMETERIZATION_CENTRIPETAL, &curve))
            continue;

        // Verify the fit against the surfaces it is supposed to lie on,
        // rather than trusting that passing through the traced points is
        // enough. A curve can interpolate every point and still bulge off
        // the surface between them, and a branch that does is worse than
        // useless to a boolean.
        double worst = 0.0;
        {
            double lo = 0.0;
            double hi = 0.0;
            cad_curve3_domain(&curve, &lo, &hi);
            for (int k = 0; k <= 128; ++k) {
                const CadVec3 p = cad_curve3_point(&curve, lo + (hi - lo) * (double)k / 128.0);
                double u = 0.0;
                double v = 0.0;
                CadVec3 on_a = {0.0, 0.0, 0.0};
                CadVec3 on_b = {0.0, 0.0, 0.0};
                surface_closest(a, p, &u, &v, &on_a, tol);
                surface_closest(b, p, &u, &v, &on_b, tol);
                worst = std_max(worst, std_max(cad_v3_length(cad_v3_sub(p, on_a)), cad_v3_length(cad_v3_sub(p, on_b))));
            }
        }
        if (worst > options->march_tolerance * 10.0) {
            str_appendf(&result->note, " [a branch's fit deviates %f from the surfaces and was dropped]", worst);
            cad_curve3_free(&curve);
            continue;
        }

        CadIntersectionBranch fitted = {curve_box(curve), NULL, NULL, false};
        CadCurve3 pcurve_a;
        CadCurve3 pcurve_b;
        if (cad_nurbs_curve3_interpolate(trace_a.items, trace_a.len, degree, CAD_PARAMETERIZATION_CENTRIPETAL,
                                         &pcurve_a)) {
            fitted.pcurve_a = curve_box(pcurve_a);
        }
        if (cad_nurbs_curve3_interpolate(trace_b.items, trace_b.len, degree, CAD_PARAMETERIZATION_CENTRIPETAL,
                                         &pcurve_b)) {
            fitted.pcurve_b = curve_box(pcurve_b);
        }
        fitted.closed = cad_v3_length(cad_v3_sub(points.items[0], array_last(&points))) <=
                        scale * options->max_step_fraction;
        array_push(&result->branches, fitted);
    }
    array_free(&branch);
    array_free(&points);
    array_free(&trace_a);
    array_free(&trace_b);
    for (size_t r = 0; r < branches.len; ++r) array_free(&branches.items[r]);
    array_free(&branches);

    Str note = STR_INIT;
    if (result->branches.len == 0) {
        // Seeds were found but nothing survived. The surfaces do meet --
        // that is what a seed is -- so this is a contact the marcher
        // could not trace, which in practice means a tangency or a
        // singular point on the intersection curve. Saying None here
        // would tell a boolean the two are disjoint, which is worse than
        // useless; Tangent says "they touch and I cannot give you a curve
        // to cut along", which a caller can act on.
        result->kind = CAD_CONTACT_TANGENT;
        str_appendf(&note,
                    "found %zu seed point(s) but could not trace a usable branch; the intersection is most likely "
                    "tangential or singular there",
                    seeds.len);
    } else {
        result->kind = CAD_CONTACT_TRANSVERSAL;
        str_appendf(&note, "marched %zu branch(es)", result->branches.len);
    }
    str_append(&note, sv_make(result->note.ptr, result->note.len));
    str_free(&result->note);
    result->note = note;
    array_free(&seeds);
}
