#include "cad_curve.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"

static size_t Idx(int i) { return (size_t)i; }

static void doubles_set(CadDoubles *d, const double *src, size_t n) {
    array_reserve(d, n ? n : 1);
    if (n) memmove(d->items, src, n * sizeof(double));
    d->len = n;
}
static void vec4s_set(CadVec4s *d, const CadVec4 *src, size_t n) {
    array_reserve(d, n ? n : 1);
    if (n) memmove(d->items, src, n * sizeof(CadVec4));
    d->len = n;
}
static void vec3s_zero(CadVec3s *d, size_t n) {
    array_reserve(d, n ? n : 1);
    for (size_t i = 0; i < n; i++) d->items[i] = cad_v3(0.0, 0.0, 0.0);
    d->len = n;
}
static double v3_at(CadVec3 v, size_t i) { return i == 0 ? v.x : (i == 1 ? v.y : v.z); }

// The point where two coplanar lines meet, as a parameter along the first.
// Returns false when they are parallel. Used by the arc-to-NURBS
// construction, where the two lines are tangents at the ends of a span
// and their meeting point is the middle control point.
static bool intersect_lines(CadVec3 p0, CadVec3 t0, CadVec3 p2, CadVec3 t2, CadVec3 *out) {
    // Solve p0 + a*t0 = p2 + b*t2 in the least-squares sense, which for
    // genuinely coplanar input is exact and for input that has drifted
    // slightly out of plane gives the nearest thing to an answer.
    const CadVec3 w = cad_v3_sub(p2, p0);
    const double a = cad_v3_dot(t0, t0);
    const double b = cad_v3_dot(t0, t2);
    const double c = cad_v3_dot(t2, t2);
    const double d = cad_v3_dot(t0, w);
    const double e = cad_v3_dot(t2, w);
    const double denominator = a * c - b * b;
    if (fabs(denominator) <= 1e-300) return false;
    const double s = (d * c - e * b) / denominator;
    *out = cad_v3_add(p0, cad_v3_scale(t0, s));
    return true;
}

static CadVec3 conic_point(CadVec3 center, CadVec3 x_axis, CadVec3 y_axis, double rx, double ry, double u) {
    return cad_v3_add(cad_v3_add(center, cad_v3_scale(x_axis, rx * cos(u))), cad_v3_scale(y_axis, ry * sin(u)));
}

// Expands `box` by the extreme points of r_x*cos(u)*X + r_y*sin(u)*Y over
// the angular range [start, end], exactly rather than by sampling. Along
// each world axis k the coordinate is r_x*X_k*cos(u) + r_y*Y_k*sin(u),
// whose stationary points are at u = atan2(r_y*Y_k, r_x*X_k) and that
// angle plus pi. Including only the ones inside the range is what makes
// an *arc*'s box tight rather than the whole conic's.
static void expand_conic_bounds(CadBox3 *box, CadVec3 center, CadVec3 x_axis, CadVec3 y_axis, double rx, double ry,
                                double start, double end) {
    cad_box3_expand(box, conic_point(center, x_axis, y_axis, rx, ry, start));
    cad_box3_expand(box, conic_point(center, x_axis, y_axis, rx, ry, end));
    for (size_t k = 0; k < 3; ++k) {
        const double ax = rx * v3_at(x_axis, k);
        const double ay = ry * v3_at(y_axis, k);
        if (ax == 0.0 && ay == 0.0) continue;
        const double base = atan2(ay, ax);
        for (int half = 0; half < 2; ++half) {
            const double candidate = base + (double)half * CAD_PI;
            // The stationary angle is only defined modulo 2*pi; shift it
            // into the arc's own range before testing membership.
            double u = candidate;
            while (u < start) u += CAD_TWO_PI;
            while (u > end) u -= CAD_TWO_PI;
            if (u >= start && u <= end) cad_box3_expand(box, conic_point(center, x_axis, y_axis, rx, ry, u));
        }
    }
}

// The orthonormalized frame both conics construct with: x kept (unit),
// y made perpendicular to it.
static void conic_frame(CadVec3 x_axis, CadVec3 y_axis, CadVec3 *out_x, CadVec3 *out_y) {
    *out_x = cad_v3_normalized(x_axis);
    const CadVec3 projected = cad_v3_sub(y_axis, cad_v3_scale(*out_x, cad_v3_dot(*out_x, y_axis)));
    *out_y = cad_v3_length_squared(projected) > 0.0 ? cad_v3_normalized(projected)
                                                    : cad_vec3_any_perpendicular(*out_x);
}

// ---------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------

CadCurve3 cad_line3_make(CadVec3 origin, CadVec3 direction, double lo, double hi) {
    CadCurve3 c;
    c.kind = CAD_CURVE_LINE;
    c.as.line.origin = origin;
    c.as.line.direction = direction;
    c.as.line.lo = lo;
    c.as.line.hi = hi;
    return c;
}

CadCurve3 cad_line3_from_points(CadVec3 a, CadVec3 b) { return cad_line3_make(a, cad_v3_sub(b, a), 0.0, 1.0); }

CadCurve3 cad_circle3_make(CadVec3 center, CadVec3 x_axis, CadVec3 y_axis, double radius, double start_angle,
                           double end_angle) {
    // Orthonormalize rather than trust: a caller assembling a frame from
    // a normal and a reference direction routinely hands over axes that
    // are a degree or two off, and a silently sheared "circle" is a
    // miserable thing to debug.
    CadCurve3 c;
    c.kind = CAD_CURVE_CIRCLE;
    CadCircle3 *k = &c.as.circle;
    k->center = center;
    k->radius = radius;
    k->start = start_angle;
    k->end = end_angle;
    conic_frame(x_axis, y_axis, &k->x_axis, &k->y_axis);
    if (k->end < k->start) k->end += CAD_TWO_PI;
    return c;
}

CadCurve3 cad_circle3_from_center_normal_radius(CadVec3 center, CadVec3 normal, double radius) {
    const CadVec3 n = cad_v3_normalized(normal);
    const CadVec3 x = cad_vec3_any_perpendicular(n);
    return cad_circle3_make(center, x, cad_v3_cross(n, x), radius, 0.0, CAD_TWO_PI);
}

bool cad_circle3_from_three_points(CadVec3 a, CadVec3 b, CadVec3 c, CadCurve3 *out, const CadTolerance *tolerance) {
    const CadVec3 ab = cad_v3_sub(b, a);
    const CadVec3 ac = cad_v3_sub(c, a);
    const CadVec3 normal = cad_v3_cross(ab, ac);
    const double normal_length_squared = cad_v3_length_squared(normal);
    // Collinear (or coincident) points define no circle. This is a real
    // outcome when fitting an arc through sampled data that happens to be
    // straight, not a caller error.
    if (normal_length_squared <= tolerance->linear * tolerance->linear) return false;

    // Circumcentre, by the standard barycentric formula.
    const double ab2 = cad_v3_length_squared(ab);
    const double ac2 = cad_v3_length_squared(ac);
    const CadVec3 to_center =
        cad_v3_div(cad_v3_add(cad_v3_scale(cad_v3_cross(normal, ab), ac2), cad_v3_scale(cad_v3_cross(ac, normal), ab2)),
                   2.0 * normal_length_squared);
    const CadVec3 center = cad_v3_add(a, to_center);
    const double radius = cad_v3_length(to_center);
    const CadVec3 x = cad_v3_normalized(cad_v3_sub(a, center));
    const CadVec3 unit_normal = cad_v3_normalized(normal);
    *out = cad_circle3_make(center, x, cad_v3_cross(unit_normal, x), radius, 0.0, CAD_TWO_PI);
    return true;
}

CadCurve3 cad_ellipse3_make(CadVec3 center, CadVec3 x_axis, CadVec3 y_axis, double major_radius, double minor_radius,
                            double start_angle, double end_angle) {
    CadCurve3 c;
    c.kind = CAD_CURVE_ELLIPSE;
    CadEllipse3 *k = &c.as.ellipse;
    k->center = center;
    k->major = major_radius;
    k->minor = minor_radius;
    k->start = start_angle;
    k->end = end_angle;
    conic_frame(x_axis, y_axis, &k->x_axis, &k->y_axis);
    if (k->end < k->start) k->end += CAD_TWO_PI;
    return c;
}

static CadCurve3 nurbs_empty(int degree) {
    CadCurve3 c;
    c.kind = CAD_CURVE_NURBS;
    c.as.nurbs.degree = degree;
    c.as.nurbs.knots = (CadDoubles)CAD_DOUBLES_INIT;
    c.as.nurbs.control.items = NULL;
    c.as.nurbs.control.len = c.as.nurbs.control.cap = 0;
    return c;
}

bool cad_nurbs_curve3_create(int degree, const double *knots, size_t knot_count, const CadVec4 *control,
                             size_t control_count, CadCurve3 *out, Str *error) {
    if (!cad_nurbs_validate_knots(knots, knot_count, degree, (int)control_count, error)) return false;
    for (size_t i = 0; i < control_count; i++) {
        if (control[i].w <= 0.0) {
            str_clear(error);
            str_append_cstr(error,
                            "control point weights must be positive; a zero or negative weight is a point at infinity "
                            "or a sign flip, neither of which this kernel represents");
            return false;
        }
    }
    *out = nurbs_empty(degree);
    doubles_set(&out->as.nurbs.knots, knots, knot_count);
    vec4s_set(&out->as.nurbs.control, control, control_count);
    return true;
}

bool cad_nurbs_curve3_create_from_points(int degree, const double *knots, size_t knot_count, const CadVec3 *control,
                                         size_t control_count, CadCurve3 *out, Str *error) {
    CadVec4 *weighted = (CadVec4 *)xmalloc(xmul(control_count ? control_count : 1, sizeof(CadVec4)));
    for (size_t i = 0; i < control_count; i++) weighted[i] = cad_v4_from_weighted(control[i], 1.0);
    const bool ok = cad_nurbs_curve3_create(degree, knots, knot_count, weighted, control_count, out, error);
    free(weighted);
    return ok;
}

bool cad_nurbs_curve3_interpolate(const CadVec3 *points, size_t count, int degree, CadParameterization parameterization,
                                  CadCurve3 *out) {
    CadCurve3 made = nurbs_empty(degree);
    if (!cad_nurbs_interpolate_curve(points, count, degree, parameterization, &made.as.nurbs.knots,
                                     &made.as.nurbs.control)) {
        cad_curve3_free(&made);
        return false;
    }
    *out = made;
    return true;
}

bool cad_nurbs_curve3_approximate(const CadVec3 *points, size_t count, int degree, int control_point_count,
                                  CadParameterization parameterization, CadCurve3 *out) {
    CadCurve3 made = nurbs_empty(degree);
    if (!cad_nurbs_approximate_curve(points, count, degree, control_point_count, parameterization,
                                     &made.as.nurbs.knots, &made.as.nurbs.control)) {
        cad_curve3_free(&made);
        return false;
    }
    *out = made;
    return true;
}

void cad_curve3_free(CadCurve3 *c) {
    if (c->kind != CAD_CURVE_NURBS) return;
    array_free(&c->as.nurbs.knots);
    array_free(&c->as.nurbs.control);
}

void cad_curve3_copy(CadCurve3 *dst, const CadCurve3 *src) {
    if (dst == src) return;
    if (src->kind != CAD_CURVE_NURBS) {
        cad_curve3_free(dst);
        *dst = *src;
        return;
    }
    CadCurve3 c = nurbs_empty(src->as.nurbs.degree);
    doubles_set(&c.as.nurbs.knots, src->as.nurbs.knots.items, src->as.nurbs.knots.len);
    vec4s_set(&c.as.nurbs.control, src->as.nurbs.control.items, src->as.nurbs.control.len);
    cad_curve3_free(dst);
    *dst = c;
}

// ---------------------------------------------------------------------
// The interface
// ---------------------------------------------------------------------

void cad_curve3_domain(const CadCurve3 *c, double *lo, double *hi) {
    switch (c->kind) {
        case CAD_CURVE_LINE:
            *lo = c->as.line.lo;
            *hi = c->as.line.hi;
            return;
        case CAD_CURVE_CIRCLE:
            *lo = c->as.circle.start;
            *hi = c->as.circle.end;
            return;
        case CAD_CURVE_ELLIPSE:
            *lo = c->as.ellipse.start;
            *hi = c->as.ellipse.end;
            return;
        case CAD_CURVE_NURBS:
            cad_nurbs_knot_domain(c->as.nurbs.knots.items, c->as.nurbs.knots.len, c->as.nurbs.degree,
                                  (int)c->as.nurbs.control.len, lo, hi);
            return;
    }
}

CadVec3 cad_curve3_point(const CadCurve3 *c, double u) {
    switch (c->kind) {
        case CAD_CURVE_LINE: return cad_v3_add(c->as.line.origin, cad_v3_scale(c->as.line.direction, u));
        case CAD_CURVE_CIRCLE: {
            const CadCircle3 *k = &c->as.circle;
            return conic_point(k->center, k->x_axis, k->y_axis, k->radius, k->radius, u);
        }
        case CAD_CURVE_ELLIPSE: {
            const CadEllipse3 *k = &c->as.ellipse;
            return conic_point(k->center, k->x_axis, k->y_axis, k->major, k->minor, u);
        }
        case CAD_CURVE_NURBS: {
            const CadNurbsCurve3 *k = &c->as.nurbs;
            return cad_v4_project(
                cad_nurbs_curve_point(k->degree, k->knots.items, k->knots.len, k->control.items, k->control.len, u));
        }
    }
    return cad_v3(0.0, 0.0, 0.0);
}

// Differentiating (cos, sin) k times rotates it by k quarter turns: the
// pattern repeats with period 4, so the derivative of any order is exact
// and costs nothing.
static void conic_derivatives(const CadCurve3 *c, CadVec3 x_axis, CadVec3 y_axis, double rx, double ry, double u,
                              int max_derivative, CadVec3s *out) {
    vec3s_zero(out, Idx(max_derivative + 1));
    const double co = cos(u);
    const double si = sin(u);
    for (int k = 0; k <= max_derivative; ++k) {
        double dc = 0.0;
        double ds = 0.0;
        switch (k % 4) {
            case 0: dc = co; ds = si; break;
            case 1: dc = -si; ds = co; break;
            case 2: dc = -co; ds = -si; break;
            default: dc = si; ds = -co; break;
        }
        out->items[k] = cad_v3_add(cad_v3_scale(x_axis, rx * dc), cad_v3_scale(y_axis, ry * ds));
    }
    out->items[0] = cad_curve3_point(c, u);
}

void cad_curve3_derivatives(const CadCurve3 *c, double u, int max_derivative, CadVec3s *out) {
    switch (c->kind) {
        case CAD_CURVE_LINE:
            vec3s_zero(out, Idx(max_derivative + 1));
            out->items[0] = cad_curve3_point(c, u);
            if (max_derivative >= 1) out->items[1] = c->as.line.direction;
            // Everything above the first derivative is exactly zero, which
            // the zeroing above already established.
            return;
        case CAD_CURVE_CIRCLE:
            conic_derivatives(c, c->as.circle.x_axis, c->as.circle.y_axis, c->as.circle.radius, c->as.circle.radius, u,
                              max_derivative, out);
            return;
        case CAD_CURVE_ELLIPSE:
            conic_derivatives(c, c->as.ellipse.x_axis, c->as.ellipse.y_axis, c->as.ellipse.major, c->as.ellipse.minor,
                              u, max_derivative, out);
            return;
        case CAD_CURVE_NURBS: {
            const CadNurbsCurve3 *k = &c->as.nurbs;
            CadVec4s homogeneous = {NULL, 0, 0};
            cad_nurbs_curve_derivatives(k->degree, k->knots.items, k->knots.len, k->control.items, k->control.len, u,
                                        max_derivative, &homogeneous);
            cad_nurbs_rational_derivatives(homogeneous.items, homogeneous.len, max_derivative, out);
            array_free(&homogeneous);
            return;
        }
    }
}

CadBox3 cad_curve3_bounds(const CadCurve3 *c) {
    CadBox3 box = cad_box3_empty();
    switch (c->kind) {
        case CAD_CURVE_LINE:
            cad_box3_expand(&box, cad_curve3_point(c, c->as.line.lo));
            cad_box3_expand(&box, cad_curve3_point(c, c->as.line.hi));
            break;
        case CAD_CURVE_CIRCLE: {
            const CadCircle3 *k = &c->as.circle;
            expand_conic_bounds(&box, k->center, k->x_axis, k->y_axis, k->radius, k->radius, k->start, k->end);
            break;
        }
        case CAD_CURVE_ELLIPSE: {
            const CadEllipse3 *k = &c->as.ellipse;
            expand_conic_bounds(&box, k->center, k->x_axis, k->y_axis, k->major, k->minor, k->start, k->end);
            break;
        }
        case CAD_CURVE_NURBS:
            // The control polygon's box. Contains the curve by the convex
            // hull property, and is not tight -- which is stated in the
            // interface, and is why the subdivision in Part C.3 refines
            // before it trusts a box.
            for (size_t i = 0; i < c->as.nurbs.control.len; i++)
                cad_box3_expand(&box, cad_v4_project(c->as.nurbs.control.items[i]));
            break;
    }
    return box;
}

bool cad_curve3_is_closed(const CadCurve3 *c, const CadTolerance *tolerance) {
    switch (c->kind) {
        case CAD_CURVE_LINE:
            // Only a degenerate line is "closed", and that is worth
            // reporting honestly rather than answering a flat no.
            return cad_tol_same_point3(tolerance, cad_curve3_point(c, c->as.line.lo),
                                       cad_curve3_point(c, c->as.line.hi));
        case CAD_CURVE_CIRCLE:
        case CAD_CURVE_ELLIPSE: {
            double start = 0.0, end = 0.0;
            cad_curve3_domain(c, &start, &end);
            return fabs((end - start) - CAD_TWO_PI) <= tolerance->angular ||
                   cad_tol_same_point3(tolerance, cad_curve3_point(c, start), cad_curve3_point(c, end));
        }
        case CAD_CURVE_NURBS: {
            const CadVec4s *control = &c->as.nurbs.control;
            if (control->len < 2) return false;
            return cad_tol_same_point3(tolerance, cad_v4_project(control->items[0]),
                                       cad_v4_project(control->items[control->len - 1]));
        }
    }
    return false;
}

void cad_curve3_transform(CadCurve3 *c, const CadMat4 *transform) {
    switch (c->kind) {
        case CAD_CURVE_LINE:
            c->as.line.origin = cad_mat4_transform_point(transform, c->as.line.origin);
            c->as.line.direction = cad_mat4_transform_vector(transform, c->as.line.direction);
            return;
        case CAD_CURVE_CIRCLE: {
            CadCircle3 *k = &c->as.circle;
            k->center = cad_mat4_transform_point(transform, k->center);
            const CadVec3 x = cad_mat4_transform_vector(transform, k->x_axis);
            const CadVec3 y = cad_mat4_transform_vector(transform, k->y_axis);
            // A non-uniform scale turns a circle into an ellipse, which
            // this type cannot represent. Taking the mean radius is the
            // honest approximation, and callers that must not lose the
            // shape convert to an Ellipse3 or a NURBS first -- flagged here
            // rather than silently producing a wrong circle.
            k->radius *= 0.5 * (cad_v3_length(x) + cad_v3_length(y));
            conic_frame(x, y, &k->x_axis, &k->y_axis);
            return;
        }
        case CAD_CURVE_ELLIPSE: {
            CadEllipse3 *k = &c->as.ellipse;
            k->center = cad_mat4_transform_point(transform, k->center);
            const CadVec3 x = cad_mat4_transform_vector(transform, k->x_axis);
            const CadVec3 y = cad_mat4_transform_vector(transform, k->y_axis);
            k->major *= cad_v3_length(x);
            k->minor *= cad_v3_length(y);
            conic_frame(x, y, &k->x_axis, &k->y_axis);
            return;
        }
        case CAD_CURVE_NURBS:
            // Transform the *Euclidean* points and re-weight. Applying the
            // matrix to the weighted coordinates directly would be
            // equivalent for an affine transform, but only because the last
            // row is (0,0,0,1) -- the explicit form stays correct if that
            // ever stops being true.
            for (size_t i = 0; i < c->as.nurbs.control.len; i++) {
                CadVec4 *p = &c->as.nurbs.control.items[i];
                *p = cad_v4_from_weighted(cad_mat4_transform_point(transform, cad_v4_project(*p)), p->w);
            }
            return;
    }
}

// A7.1. A conic needs a rational quadratic, and one quadratic span covers
// at most a half turn before the construction degenerates (the two end
// tangents become parallel), so the arc is split into spans of at most 90
// degrees -- which also keeps the weights comfortably away from zero.
static bool circle_to_nurbs(const CadCurve3 *c, int *out_degree, CadDoubles *out_knots, CadVec4s *out_control) {
    const CadCircle3 *k = &c->as.circle;
    const double sweep = k->end - k->start;
    if (!(sweep > 0.0)) return false;
    int arc_count = 1;
    if (sweep > CAD_HALF_PI) arc_count = 2;
    if (sweep > CAD_PI) arc_count = 3;
    if (sweep > 1.5 * CAD_PI) arc_count = 4;
    const double delta = sweep / (double)arc_count;
    const double w1 = cos(delta * 0.5);

    *out_degree = 2;
    const int control_count = 2 * arc_count + 1;
    array_reserve(out_control, Idx(control_count));
    out_control->len = Idx(control_count);
    for (int i = 0; i < control_count; i++) out_control->items[i] = cad_v4(0.0, 0.0, 0.0, 1.0);

    CadVec3 p0 = cad_curve3_point(c, k->start);
    CadVec3 t0 = cad_v3_add(cad_v3_scale(k->x_axis, -sin(k->start)), cad_v3_scale(k->y_axis, cos(k->start)));
    out_control->items[0] = cad_v4_from_weighted(p0, 1.0);
    int index = 0;
    double angle = k->start;
    for (int i = 1; i <= arc_count; ++i) {
        angle += delta;
        const CadVec3 p2 = cad_curve3_point(c, angle);
        const CadVec3 t2 = cad_v3_add(cad_v3_scale(k->x_axis, -sin(angle)), cad_v3_scale(k->y_axis, cos(angle)));
        CadVec3 p1 = cad_v3(0.0, 0.0, 0.0);
        if (!intersect_lines(p0, t0, p2, t2, &p1)) return false;
        out_control->items[index + 1] = cad_v4_from_weighted(p1, w1);
        out_control->items[index + 2] = cad_v4_from_weighted(p2, 1.0);
        index += 2;
        p0 = p2;
        t0 = t2;
    }

    array_reserve(out_knots, Idx(control_count + 3));
    out_knots->len = Idx(control_count + 3);
    for (size_t i = 0; i < out_knots->len; i++) out_knots->items[i] = 0.0;
    const int j = 2 * arc_count + 1;
    for (int i = 0; i < 3; ++i) {
        out_knots->items[i] = k->start;
        out_knots->items[i + j] = k->end;
    }
    // Interior knots are evenly spaced in the *parameter*, which for this
    // construction is the angle -- so the NURBS and the analytic form
    // share a parameterization and can be compared value for value.
    for (int i = 1; i < arc_count; ++i) {
        const double value = k->start + delta * (double)i;
        out_knots->items[1 + 2 * i] = value;
        out_knots->items[2 + 2 * i] = value;
    }
    return true;
}

bool cad_curve3_to_nurbs(const CadCurve3 *c, int *out_degree, CadDoubles *out_knots, CadVec4s *out_control) {
    switch (c->kind) {
        case CAD_CURVE_LINE: {
            const double lo = c->as.line.lo, hi = c->as.line.hi;
            *out_degree = 1;
            const double knots[4] = {lo, lo, hi, hi};
            doubles_set(out_knots, knots, 4);
            const CadVec4 control[2] = {cad_v4_from_weighted(cad_curve3_point(c, lo), 1.0),
                                        cad_v4_from_weighted(cad_curve3_point(c, hi), 1.0)};
            vec4s_set(out_control, control, 2);
            return true;
        }
        case CAD_CURVE_CIRCLE: return circle_to_nurbs(c, out_degree, out_knots, out_control);
        case CAD_CURVE_ELLIPSE: {
            // An ellipse is the affine image of a circle, and a NURBS is
            // affine invariant -- so building the unit circle's exact
            // representation and then scaling its control points along the
            // two axes is exact, not an approximation. Deriving it this way
            // rather than repeating the A7.1 construction also means the
            // ellipse cannot drift out of agreement with the circle.
            const CadEllipse3 *k = &c->as.ellipse;
            const CadCurve3 unit = cad_circle3_make(k->center, k->x_axis, k->y_axis, 1.0, k->start, k->end);
            if (!circle_to_nurbs(&unit, out_degree, out_knots, out_control)) return false;
            for (size_t i = 0; i < out_control->len; i++) {
                CadVec4 *control = &out_control->items[i];
                const CadVec3 p = cad_v3_sub(cad_v4_project(*control), k->center);
                const double along_x = cad_v3_dot(p, k->x_axis) * k->major;
                const double along_y = cad_v3_dot(p, k->y_axis) * k->minor;
                const CadVec3 scaled =
                    cad_v3_add(cad_v3_add(k->center, cad_v3_scale(k->x_axis, along_x)), cad_v3_scale(k->y_axis, along_y));
                *control = cad_v4_from_weighted(scaled, control->w);
            }
            return true;
        }
        case CAD_CURVE_NURBS:
            *out_degree = c->as.nurbs.degree;
            doubles_set(out_knots, c->as.nurbs.knots.items, c->as.nurbs.knots.len);
            vec4s_set(out_control, c->as.nurbs.control.items, c->as.nurbs.control.len);
            return true;
    }
    return false;
}

void cad_curve3_reverse(CadCurve3 *c) {
    switch (c->kind) {
        case CAD_CURVE_LINE: {
            // Keep the domain and flip the geometry, matching ReverseCurve's
            // own convention in cad_nurbs.c.
            CadLine3 *k = &c->as.line;
            const CadVec3 start = cad_curve3_point(c, k->lo);
            const CadVec3 end = cad_curve3_point(c, k->hi);
            const double span = k->hi - k->lo;
            k->direction = cad_v3_div(cad_v3_sub(start, end), span != 0.0 ? span : 1.0);
            k->origin = cad_v3_sub(end, cad_v3_scale(k->direction, k->lo));
            return;
        }
        case CAD_CURVE_CIRCLE: {
            // We want Q(u) = P(phi - u) with phi = start + end, so that Q
            // runs from P(end) to P(start) over the *same* domain. Expanding
            // cos(phi-u) and sin(phi-u) gives exactly a change of frame:
            //
            //   X' =  cos(phi) X + sin(phi) Y
            //   Y' =  sin(phi) X - cos(phi) Y
            //
            // which is orthonormal (X'.Y' = cos.sin - sin.cos = 0) and
            // left-handed relative to the original, i.e. the plane normal
            // flips -- exactly right for a reversed circle. This works
            // because a circle's two radii are equal, so an angular shift
            // *is* a rotation of the frame. The ellipse cannot use it; see
            // its own note.
            CadCircle3 *k = &c->as.circle;
            const double phi = k->start + k->end;
            const double co = cos(phi);
            const double si = sin(phi);
            const CadVec3 new_x = cad_v3_add(cad_v3_scale(k->x_axis, co), cad_v3_scale(k->y_axis, si));
            const CadVec3 new_y = cad_v3_sub(cad_v3_scale(k->x_axis, si), cad_v3_scale(k->y_axis, co));
            k->x_axis = new_x;
            k->y_axis = new_y;
            return;
        }
        case CAD_CURVE_ELLIPSE: {
            // Negating the y axis gives Q(u) = P(-u), which traces the
            // ellipse backwards; the domain therefore becomes [-end, -start].
            //
            // Unlike the circle, the domain cannot be shifted back to where
            // it was. Doing so would need Q(u) = P(phi - u) to be an ellipse
            // in canonical form, and expanding it gives axes
            // V1 = a cos(phi) X + b sin(phi) Y and V2 = a sin(phi) X - b
            // cos(phi) Y whose dot product is (a^2 - b^2) sin(phi) cos(phi).
            // That vanishes only when a = b (a circle) or phi is a multiple
            // of a quarter turn -- so for a general elliptical arc the
            // reversed curve simply is not representable with the original
            // domain. Hence reversal promises direction, not domain, and
            // callers re-read the domain afterwards.
            CadEllipse3 *k = &c->as.ellipse;
            const double start = k->start;
            const double end = k->end;
            k->y_axis = cad_v3_neg(k->y_axis);
            k->start = -end;
            k->end = -start;
            return;
        }
        case CAD_CURVE_NURBS: cad_nurbs_reverse_curve(&c->as.nurbs.knots, &c->as.nurbs.control); return;
    }
}

// ---------------------------------------------------------------------
// Derived quantities
// ---------------------------------------------------------------------

CadVec3 cad_curve3_tangent(const CadCurve3 *c, double u) {
    CadVec3s ders = {NULL, 0, 0};
    cad_curve3_derivatives(c, u, 1, &ders);
    const CadVec3 t = cad_v3_normalized(ders.items[1]);
    array_free(&ders);
    return t;
}

double cad_curve3_curvature(const CadCurve3 *c, double u) {
    CadVec3s ders = {NULL, 0, 0};
    cad_curve3_derivatives(c, u, 2, &ders);
    const double speed = cad_v3_length(ders.items[1]);
    double k = 0.0;
    if (speed > 0.0) k = cad_v3_length(cad_v3_cross(ders.items[1], ders.items[2])) / (speed * speed * speed);
    array_free(&ders);
    return k;
}

CadVec3 cad_curve3_normal(const CadCurve3 *c, double u) {
    CadVec3s ders = {NULL, 0, 0};
    cad_curve3_derivatives(c, u, 2, &ders);
    const CadVec3 tangent = cad_v3_normalized(ders.items[1]);
    // Gram-Schmidt: remove the tangential part of the acceleration, and
    // what is left points at the centre of curvature.
    const CadVec3 normal = cad_v3_sub(ders.items[2], cad_v3_scale(tangent, cad_v3_dot(ders.items[2], tangent)));
    array_free(&ders);
    return cad_v3_normalized(normal);
}

static double speed_at(double u, void *ctx) {
    CadVec3s ders = {NULL, 0, 0};
    cad_curve3_derivatives((const CadCurve3 *)ctx, u, 1, &ders);
    const double s = cad_v3_length(ders.items[1]);
    array_free(&ders);
    return s;
}

double cad_curve3_length_between(const CadCurve3 *c, double from, double to, double tolerance) {
    switch (c->kind) {
        case CAD_CURVE_LINE: return cad_v3_length(c->as.line.direction) * fabs(to - from);
        case CAD_CURVE_CIRCLE: return c->as.circle.radius * fabs(to - from);
        case CAD_CURVE_ELLIPSE:
        case CAD_CURVE_NURBS: break;
    }
    // Arc length is the integral of |C'(u)|, which is a square root and so
    // never a polynomial -- fixed-order quadrature would be wrong by an
    // unknown amount, which is why this one is adaptive even though most
    // integrals in this kernel are not.
    if (to < from) {
        const double tmp = from;
        from = to;
        to = tmp;
    }
    return cad_adaptive_quadrature(speed_at, (void *)(uintptr_t)c, from, to, tolerance, 24, NULL);
}

double cad_curve3_length(const CadCurve3 *c, double tolerance) {
    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(c, &lo, &hi);
    return cad_curve3_length_between(c, lo, hi, tolerance);
}

static double distance_squared(const CadCurve3 *c, double u, CadVec3 point) {
    return cad_v3_length_squared(cad_v3_sub(cad_curve3_point(c, u), point));
}

bool cad_curve3_closest_point(const CadCurve3 *c, CadVec3 point, double *out_u, CadVec3 *out_point,
                              const CadTolerance *tolerance, int sample_count) {
    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(c, &lo, &hi);
    if (!(hi > lo) || sample_count < 2) return false;

    // Stage one: sample, and collect every *local* minimum rather than
    // only the global best. A curve that passes near the query point
    // twice has two basins, and Newton from the single best sample can
    // still slide into the other one; refining each candidate and
    // comparing at the end costs a few extra iterations and removes the
    // failure entirely.
    const size_t count = Idx(sample_count + 1);
    double *parameters = (double *)xmalloc(xmul(count, sizeof(double)));
    double *distances = (double *)xmalloc(xmul(count, sizeof(double)));
    for (int i = 0; i <= sample_count; ++i) {
        const double u = lo + (hi - lo) * (double)i / (double)sample_count;
        parameters[i] = u;
        distances[i] = distance_squared(c, u, point);
    }
    CadDoubles candidates = CAD_DOUBLES_INIT;
    for (size_t i = 0; i < count; ++i) {
        const bool left_ok = (i == 0) || distances[i] <= distances[i - 1];
        const bool right_ok = (i + 1 == count) || distances[i] <= distances[i + 1];
        if (left_ok && right_ok) array_push(&candidates, parameters[i]);
    }
    if (candidates.len == 0) array_push(&candidates, parameters[0]);

    const bool closed = cad_curve3_is_closed(c, tolerance);
    double best_u = candidates.items[0];
    double best_distance = distance_squared(c, best_u, point);

    CadVec3s ders = {NULL, 0, 0};
    for (size_t ci = 0; ci < candidates.len; ci++) {
        double u = candidates.items[ci];
        // Newton on f(u) = C'(u).(C(u) - P), whose root is the condition
        // that the residual is perpendicular to the tangent -- i.e. a
        // stationary point of the distance.
        for (int iteration = 0; iteration < 64; ++iteration) {
            cad_curve3_derivatives(c, u, 2, &ders);
            const CadVec3 residual = cad_v3_sub(ders.items[0], point);
            const double f = cad_v3_dot(ders.items[1], residual);
            const double df = cad_v3_dot(ders.items[2], residual) + cad_v3_dot(ders.items[1], ders.items[1]);
            const double newton_step = f / df;
            // Three ways this step is useless, all of them reachable:
            //
            //  * df is zero. This is not exotic -- query the centre of a
            //    circle and every point on it is equidistant, making
            //    C''.(C-P) = -r^2 exactly cancel |C'|^2 = r^2. The
            //    distance function is genuinely flat, there is no unique
            //    answer, and any point on the curve is correct.
            //  * The step is not finite, from df underflowing.
            //  * The step is larger than the entire domain. Rounding near
            //    the degenerate case above produces df ~ 1e-17 against
            //    f ~ 1e-16, and the resulting step of ~1e284 is not a
            //    refinement of anything.
            //
            // All three mean Newton has nothing to add, so the sampled
            // candidate stands. (An earlier version clamped or wrapped
            // such a step instead; wrapping it into the domain by
            // repeated addition took about 1e283 iterations, which is
            // how this case announced itself.)
            if (!isfinite(newton_step) || fabs(newton_step) > (hi - lo)) break;
            double next = u - newton_step;
            if (closed) {
                // Wrap rather than clamp: on a closed curve the domain
                // ends are not boundaries, and clamping there would stop
                // the iteration crossing the seam. Modular, not iterative,
                // so the cost does not depend on how far out `next` lands.
                const double span = hi - lo;
                if (span > 0.0) next -= span * floor((next - lo) / span);
                if (!isfinite(next)) break;
            } else {
                next = cad_clamp(next, lo, hi);
            }
            const double step = fabs(next - u);
            u = next;
            if (step <= tolerance->linear * 1e-3 || fabs(f) <= tolerance->linear * 1e-6) break;
        }
        const double distance = distance_squared(c, u, point);
        if (distance < best_distance) {
            best_distance = distance;
            best_u = u;
        }
    }
    // The domain ends are candidate minima in their own right for an open
    // curve -- the true closest point is frequently an endpoint, and no
    // stationary-point search will ever find it there.
    if (!closed) {
        const double ends[2] = {lo, hi};
        for (int e = 0; e < 2; e++) {
            const double distance = distance_squared(c, ends[e], point);
            if (distance < best_distance) {
                best_distance = distance;
                best_u = ends[e];
            }
        }
    }
    *out_u = best_u;
    if (out_point != NULL) *out_point = cad_curve3_point(c, best_u);
    array_free(&ders);
    array_free(&candidates);
    free(parameters);
    free(distances);
    return true;
}

bool cad_curve3_contains_point(const CadCurve3 *c, CadVec3 point, double *out_u, const CadTolerance *tolerance) {
    double u = 0.0;
    CadVec3 on_curve = cad_v3(0.0, 0.0, 0.0);
    if (!cad_curve3_closest_point(c, point, &u, &on_curve, tolerance, 64)) return false;
    if (out_u != NULL) *out_u = u;
    return cad_tol_same_point3(tolerance, on_curve, point);
}

void cad_curve3_natural_breaks(const CadCurve3 *c, CadDoubles *out) {
    out->len = 0;
    if (c->kind != CAD_CURVE_NURBS) return;
    CadKnotSpans spans = {NULL, 0, 0};
    cad_nurbs_interior_knots(c->as.nurbs.knots.items, c->as.nurbs.knots.len, c->as.nurbs.degree,
                             (int)c->as.nurbs.control.len, &spans);
    for (size_t i = 0; i < spans.len; i++) array_push(out, spans.items[i].value);
    array_free(&spans);
}

static int double_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : (y < x ? 1 : 0);
}

typedef struct Segment {
    double u0, u1;
    int depth;
} Segment;

void cad_curve3_tessellate(const CadCurve3 *c, CadDoubles *out_parameters, CadVec3s *out_points,
                           double chord_tolerance, double angle_tolerance, int max_samples) {
    out_parameters->len = 0;
    out_points->len = 0;
    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(c, &lo, &hi);
    if (!(hi > lo)) return;

    // Seed at the curve's own break parameters so a kink is always a
    // segment endpoint, never straddled. (std::sort's order, exactly; then
    // equal neighbours dropped, as std::unique does.)
    CadDoubles seeds = CAD_DOUBLES_INIT, breaks = CAD_DOUBLES_INIT;
    array_push(&seeds, lo);
    cad_curve3_natural_breaks(c, &breaks);
    for (size_t i = 0; i < breaks.len; i++)
        if (breaks.items[i] > lo && breaks.items[i] < hi) array_push(&seeds, breaks.items[i]);
    array_push(&seeds, hi);
    sort_like_std(seeds.items, seeds.len, sizeof(double), double_cmp, NULL);
    size_t keep = 0;
    for (size_t i = 0; i < seeds.len; i++)
        if (keep == 0 || !(seeds.items[keep - 1] == seeds.items[i])) seeds.items[keep++] = seeds.items[i];
    seeds.len = keep;

    array_push(out_parameters, seeds.items[0]);
    array_push(out_points, cad_curve3_point(c, seeds.items[0]));

    // Explicit stack rather than recursion: the depth is bounded by
    // max_samples, not by the geometry, and a pathological curve should
    // exhaust an array rather than the call stack.
    struct {
        Segment *items;
        size_t len, cap;
    } stack = {NULL, 0, 0};
    for (size_t s = 0; s + 1 < seeds.len; ++s) {
        stack.len = 0;
        const Segment first = {seeds.items[s], seeds.items[s + 1], 0};
        array_push(&stack, first);
        while (stack.len) {
            const Segment segment = array_pop(&stack);
            const CadVec3 p0 = cad_curve3_point(c, segment.u0);
            const CadVec3 p1 = cad_curve3_point(c, segment.u1);
            const double um = 0.5 * (segment.u0 + segment.u1);
            const CadVec3 pm = cad_curve3_point(c, um);

            // Chord deviation: how far the true midpoint is from the
            // straight segment that would replace it.
            const CadVec3 chord = cad_v3_sub(p1, p0);
            const double chord_length = cad_v3_length(chord);
            double deviation = 0.0;
            if (chord_length > 0.0) {
                deviation = cad_v3_length(cad_v3_cross(chord, cad_v3_sub(pm, p0))) / chord_length;
            } else {
                deviation = cad_v3_length(cad_v3_sub(pm, p0));
            }
            const CadVec3 t0 = cad_curve3_tangent(c, segment.u0);
            const CadVec3 t1 = cad_curve3_tangent(c, segment.u1);
            double angle = 0.0;
            if (cad_v3_length_squared(t0) > 0.0 && cad_v3_length_squared(t1) > 0.0) {
                angle = atan2(cad_v3_length(cad_v3_cross(t0, t1)), cad_v3_dot(t0, t1));
            }
            const bool flat_enough = deviation <= chord_tolerance && angle <= angle_tolerance;
            const bool too_many = (int)out_parameters->len >= max_samples;
            if (flat_enough || segment.depth >= 24 || too_many) {
                array_push(out_parameters, segment.u1);
                array_push(out_points, p1);
                continue;
            }
            // Pushed in reverse so the left half is processed first and
            // the output stays in increasing parameter order.
            const Segment right = {um, segment.u1, segment.depth + 1};
            const Segment left = {segment.u0, um, segment.depth + 1};
            array_push(&stack, right);
            array_push(&stack, left);
        }
    }
    array_free(&stack);
    array_free(&seeds);
    array_free(&breaks);
}

// ---------------------------------------------------------------------
// NURBS-only
// ---------------------------------------------------------------------

bool cad_nurbs_curve3_is_rational(const CadCurve3 *c, const CadTolerance *tolerance) {
    for (size_t i = 0; i < c->as.nurbs.control.len; i++) {
        if (fabs(c->as.nurbs.control.items[i].w - 1.0) > tolerance->relative + tolerance->linear) return true;
    }
    return false;
}

bool cad_nurbs_curve3_insert_knot(CadCurve3 *c, double u, int multiplicity) {
    return cad_nurbs_insert_knot(c->as.nurbs.degree, &c->as.nurbs.knots, &c->as.nurbs.control, u, multiplicity);
}

int cad_nurbs_curve3_remove_knot(CadCurve3 *c, double u, int times, double tolerance) {
    return cad_nurbs_remove_knot(c->as.nurbs.degree, &c->as.nurbs.knots, &c->as.nurbs.control, u, times, tolerance);
}

bool cad_nurbs_curve3_elevate_degree(CadCurve3 *c, int times) {
    return cad_nurbs_elevate_degree(&c->as.nurbs.degree, &c->as.nurbs.knots, &c->as.nurbs.control, times);
}

bool cad_nurbs_curve3_split(const CadCurve3 *c, double u, CadCurve3 *left, CadCurve3 *right) {
    const CadNurbsCurve3 *k = &c->as.nurbs;
    CadCurve3 l = nurbs_empty(k->degree), r = nurbs_empty(k->degree);
    if (!cad_nurbs_split_curve(k->degree, k->knots.items, k->knots.len, k->control.items, k->control.len, u,
                               &l.as.nurbs.knots, &l.as.nurbs.control, &r.as.nurbs.knots, &r.as.nurbs.control)) {
        cad_curve3_free(&l);
        cad_curve3_free(&r);
        return false;
    }
    *left = l;
    *right = r;
    return true;
}

bool cad_curve3_to_nurbs_curve(const CadCurve3 *c, CadCurve3 *out) {
    int degree = 0;
    CadDoubles knots = CAD_DOUBLES_INIT;
    CadVec4s control = {NULL, 0, 0};
    bool ok = cad_curve3_to_nurbs(c, &degree, &knots, &control);
    if (ok) {
        Str error = STR_INIT;
        ok = cad_nurbs_curve3_create(degree, knots.items, knots.len, control.items, control.len, out, &error);
        str_free(&error);
    }
    array_free(&knots);
    array_free(&control);
    return ok;
}
