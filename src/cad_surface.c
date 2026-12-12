#include "cad_surface.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"

static size_t Idx(int i) { return (size_t)i; }
static double std_max(double a, double b) { return (a < b) ? b : a; }

static const CadVec4 kUnit4 = {0.0, 0.0, 0.0, 1.0};

static void doubles_set(CadDoubles *d, const double *src, size_t n) {
    array_reserve(d, n ? n : 1);
    if (n) memmove(d->items, src, n * sizeof(double));
    d->len = n;
}
static void doubles_fill(CadDoubles *d, size_t n, double v) {
    array_reserve(d, n ? n : 1);
    for (size_t i = 0; i < n; i++) d->items[i] = v;
    d->len = n;
}
static void vec4s_set(CadVec4s *d, const CadVec4 *src, size_t n) {
    array_reserve(d, n ? n : 1);
    if (n) memmove(d->items, src, n * sizeof(CadVec4));
    d->len = n;
}
static void vec4s_fill(CadVec4s *d, size_t n, CadVec4 v) {
    array_reserve(d, n ? n : 1);
    for (size_t i = 0; i < n; i++) d->items[i] = v;
    d->len = n;
}
static double v3_at(CadVec3 v, size_t i) { return i == 0 ? v.x : (i == 1 ? v.y : v.z); }

// The `out` grid of partials, (max_derivative+1)^2 zeros, row-major [k][l].
static CadVec3 *partials_zero(CadVec3s *out, int max_derivative) {
    const size_t side = Idx(max_derivative + 1);
    array_reserve(out, side ? side * side : 1);
    out->len = side * side;
    for (size_t i = 0; i < out->len; i++) out->items[i] = cad_v3(0.0, 0.0, 0.0);
    return out->items;
}
#define AT(o, k, l) (o)[Idx(k) * side + Idx(l)]

static bool intersect_lines(CadVec3 p0, CadVec3 t0, CadVec3 p2, CadVec3 t2, CadVec3 *out) {
    const CadVec3 w = cad_v3_sub(p2, p0);
    const double a = cad_v3_dot(t0, t0);
    const double b = cad_v3_dot(t0, t2);
    const double c = cad_v3_dot(t2, t2);
    const double d = cad_v3_dot(t0, w);
    const double e = cad_v3_dot(t2, w);
    const double denominator = a * c - b * b;
    if (fabs(denominator) <= 1e-300) return false;
    *out = cad_v3_add(p0, cad_v3_scale(t0, (d * c - e * b) / denominator));
    return true;
}

// A8.1 (MakeRevolvedSurf). Revolves a NURBS generatrix about an axis,
// producing a tensor-product control grid with the *revolution* as the
// first (u) parameter. Every quadric in this file goes through here --
// cylinder, cone, sphere and torus are all revolutions of a line or an
// arc -- which is deliberate: one construction that is right beats five
// that are each nearly right, and the tests cross-check all five against
// their own analytic evaluation.
static bool revolve_control_points(CadVec3 axis_origin, CadVec3 axis_direction, double angle_lo, double angle_hi,
                                   const double *generatrix_knots, size_t generatrix_knot_count,
                                   const CadVec4 *generatrix, size_t generatrix_count, CadDoubles *out_knots_u,
                                   CadDoubles *out_knots_v, CadVec4s *out_control, int *out_count_u,
                                   int *out_count_v) {
    const double sweep = angle_hi - angle_lo;
    if (!(sweep > 0.0)) return false;
    int arc_count = 1;
    if (sweep > CAD_HALF_PI) arc_count = 2;
    if (sweep > CAD_PI) arc_count = 3;
    if (sweep > 1.5 * CAD_PI) arc_count = 4;
    const double delta = sweep / (double)arc_count;
    const double wm = cos(delta * 0.5);

    const int count_u = 2 * arc_count + 1;
    const int count_v = (int)generatrix_count;
    *out_count_u = count_u;
    *out_count_v = count_v;
    vec4s_fill(out_control, Idx(count_u) * Idx(count_v), kUnit4);

    double cosines[5], sines[5];
    for (int i = 0; i <= arc_count; ++i) {
        const double angle = angle_lo + delta * (double)i;
        cosines[i] = cos(angle);
        sines[i] = sin(angle);
    }
    const CadVec3 axis = cad_v3_normalized(axis_direction);

    for (int j = 0; j < count_v; ++j) {
        const CadVec4 source = generatrix[j];
        const CadVec3 p = cad_v4_project(source);
        const double weight = source.w;
        // Project the generatrix point onto the axis to find the centre
        // of the circle it sweeps.
        const CadVec3 on_axis =
            cad_v3_add(axis_origin, cad_v3_scale(axis, cad_v3_dot(cad_v3_sub(p, axis_origin), axis)));
        const CadVec3 radial = cad_v3_sub(p, on_axis);
        const double radius = cad_v3_length(radial);
        // A generatrix point *on* the axis stays put: its circle has zero
        // radius. Not a degeneracy to reject -- it is what closes a
        // sphere at its poles and a cone at its apex.
        const CadVec3 x_axis = (radius > 0.0) ? cad_v3_div(radial, radius) : cad_vec3_any_perpendicular(axis);
        const CadVec3 y_axis = cad_v3_cross(axis, x_axis);
#define CIRCLE_POINT(i)                                                                                   \
    cad_v3_add(cad_v3_add(on_axis, cad_v3_scale(x_axis, radius * cosines[i])), cad_v3_scale(y_axis, radius * sines[i]))
#define CIRCLE_TANGENT(i) cad_v3_add(cad_v3_scale(x_axis, -sines[i]), cad_v3_scale(y_axis, cosines[i]))

        CadVec3 p0 = CIRCLE_POINT(0);
        CadVec3 t0 = CIRCLE_TANGENT(0);
        out_control->items[cad_nurbs_surface_index(0, j, count_v)] = cad_v4_from_weighted(p0, weight);
        int index = 0;
        for (int i = 1; i <= arc_count; ++i) {
            const CadVec3 p2 = CIRCLE_POINT(i);
            const CadVec3 t2 = CIRCLE_TANGENT(i);
            CadVec3 p1 = cad_v3(0.0, 0.0, 0.0);
            if (radius > 0.0) {
                if (!intersect_lines(p0, t0, p2, t2, &p1)) return false;
            } else {
                p1 = on_axis;
            }
            out_control->items[cad_nurbs_surface_index(index + 1, j, count_v)] = cad_v4_from_weighted(p1, wm * weight);
            out_control->items[cad_nurbs_surface_index(index + 2, j, count_v)] = cad_v4_from_weighted(p2, weight);
            index += 2;
            p0 = p2;
            t0 = t2;
        }
#undef CIRCLE_POINT
#undef CIRCLE_TANGENT
    }

    doubles_fill(out_knots_u, Idx(count_u + 3), 0.0);
    const int j = 2 * arc_count + 1;
    for (int i = 0; i < 3; ++i) {
        out_knots_u->items[i] = angle_lo;
        out_knots_u->items[i + j] = angle_hi;
    }
    for (int i = 1; i < arc_count; ++i) {
        const double value = angle_lo + delta * (double)i;
        out_knots_u->items[1 + 2 * i] = value;
        out_knots_u->items[2 + 2 * i] = value;
    }
    doubles_set(out_knots_v, generatrix_knots, generatrix_knot_count);
    return true;
}

// Swaps the two parameter directions of a control grid. Needed because
// A8.1 produces the revolution in u while the revolution surface's
// interface puts the profile there.
static void transpose_grid(CadVec4s *control, int *count_u, int *count_v, CadDoubles *knots_u, CadDoubles *knots_v,
                           int *degree_u, int *degree_v) {
    CadVec4 *transposed = (CadVec4 *)xmalloc(xmul(control->len ? control->len : 1, sizeof(CadVec4)));
    for (size_t i = 0; i < control->len; i++) transposed[i] = kUnit4;
    for (int i = 0; i < *count_u; ++i) {
        for (int j = 0; j < *count_v; ++j) {
            transposed[cad_nurbs_surface_index(j, i, *count_u)] = control->items[cad_nurbs_surface_index(i, j, *count_v)];
        }
    }
    memcpy(control->items, transposed, control->len * sizeof(CadVec4));
    free(transposed);
    const int c = *count_u;
    *count_u = *count_v;
    *count_v = c;
    const CadDoubles k = *knots_u;
    *knots_u = *knots_v;
    *knots_v = k;
    const int d = *degree_u;
    *degree_u = *degree_v;
    *degree_v = d;
}

// The frame the quadrics construct with: the axis kept (unit), x projected
// perpendicular to it, y = axis x x.
static void quadric_frame(CadVec3 x_axis_in, CadVec3 axis_in, CadVec3 *x_axis, CadVec3 *y_axis, CadVec3 *axis) {
    *axis = cad_v3_normalized(axis_in);
    const CadVec3 projected = cad_v3_sub(x_axis_in, cad_v3_scale(*axis, cad_v3_dot(*axis, x_axis_in)));
    *x_axis = cad_v3_length_squared(projected) > 0.0 ? cad_v3_normalized(projected) : cad_vec3_any_perpendicular(*axis);
    *y_axis = cad_v3_cross(*axis, *x_axis);
}

// The same re-derived after a transform, which a reflection turns inside
// out. The angle u is measured from x towards y, and y is recomputed as
// axis x x -- a cross product, which comes out on the other side when the
// transform reverses handedness. So the transformed surface traces the
// same points with u running backwards, and the trimmed domain has to say
// so. Nothing produced a reflection before Part E.5's mirror pattern,
// which is why this went unnoticed: the surface was right as a *set* and
// wrong as a parameterization, and only a trimmed face notices the
// difference.
static void quadric_transform(const CadMat4 *transform, CadVec3 x, CadVec3 *x_axis, CadVec3 *y_axis, CadVec3 *axis,
                              double *u_lo, double *u_hi) {
    *axis = cad_v3_normalized(cad_mat4_transform_vector(transform, *axis));
    const CadVec3 projected = cad_v3_sub(x, cad_v3_scale(*axis, cad_v3_dot(*axis, x)));
    *x_axis = cad_v3_length_squared(projected) > 0.0 ? cad_v3_normalized(projected) : cad_vec3_any_perpendicular(*axis);
    *y_axis = cad_v3_cross(*axis, *x_axis);
    if (cad_mat4_linear_determinant(transform) < 0.0) {
        const double lo = *u_lo;
        *u_lo = -*u_hi;
        *u_hi = -lo;
    }
}

// ---------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------

CadSurface cad_plane_surface_make(CadVec3 origin, CadVec3 x_axis, CadVec3 y_axis, double u_lo, double u_hi,
                                  double v_lo, double v_hi) {
    CadSurface s;
    s.kind = CAD_SURFACE_PLANE;
    CadPlaneSurface *p = &s.as.plane;
    p->origin = origin;
    p->u_lo = u_lo;
    p->u_hi = u_hi;
    p->v_lo = v_lo;
    p->v_hi = v_hi;
    p->x_axis = cad_v3_normalized(x_axis);
    const CadVec3 projected = cad_v3_sub(y_axis, cad_v3_scale(p->x_axis, cad_v3_dot(p->x_axis, y_axis)));
    p->y_axis =
        cad_v3_length_squared(projected) > 0.0 ? cad_v3_normalized(projected) : cad_vec3_any_perpendicular(p->x_axis);
    return s;
}

CadSurface cad_cylinder_surface_make(CadVec3 origin, CadVec3 x_axis, CadVec3 axis, double radius, double u_lo,
                                     double u_hi, double v_lo, double v_hi) {
    CadSurface s;
    s.kind = CAD_SURFACE_CYLINDER;
    CadCylinderSurface *c = &s.as.cylinder;
    c->origin = origin;
    c->radius = radius;
    c->u_lo = u_lo;
    c->u_hi = u_hi;
    c->v_lo = v_lo;
    c->v_hi = v_hi;
    quadric_frame(x_axis, axis, &c->x_axis, &c->y_axis, &c->axis);
    return s;
}

CadSurface cad_cone_surface_make(CadVec3 apex, CadVec3 x_axis, CadVec3 axis, double half_angle, double u_lo,
                                 double u_hi, double v_lo, double v_hi) {
    CadSurface s;
    s.kind = CAD_SURFACE_CONE;
    CadConeSurface *c = &s.as.cone;
    c->apex = apex;
    c->half_angle = half_angle;
    c->u_lo = u_lo;
    c->u_hi = u_hi;
    c->v_lo = v_lo;
    c->v_hi = v_hi;
    quadric_frame(x_axis, axis, &c->x_axis, &c->y_axis, &c->axis);
    return s;
}

CadSurface cad_sphere_surface_make(CadVec3 center, double radius, CadVec3 x_axis, CadVec3 axis, double u_lo,
                                   double u_hi, double v_lo, double v_hi) {
    CadSurface s;
    s.kind = CAD_SURFACE_SPHERE;
    CadSphereSurface *c = &s.as.sphere;
    c->center = center;
    c->radius = radius;
    c->u_lo = u_lo;
    c->u_hi = u_hi;
    c->v_lo = v_lo;
    c->v_hi = v_hi;
    quadric_frame(x_axis, axis, &c->x_axis, &c->y_axis, &c->axis);
    return s;
}

CadSurface cad_torus_surface_make(CadVec3 center, CadVec3 x_axis, CadVec3 axis, double major_radius,
                                  double minor_radius, double u_lo, double u_hi, double v_lo, double v_hi) {
    CadSurface s;
    s.kind = CAD_SURFACE_TORUS;
    CadTorusSurface *c = &s.as.torus;
    c->center = center;
    c->major = major_radius;
    c->minor = minor_radius;
    c->u_lo = u_lo;
    c->u_hi = u_hi;
    c->v_lo = v_lo;
    c->v_hi = v_hi;
    quadric_frame(x_axis, axis, &c->x_axis, &c->y_axis, &c->axis);
    return s;
}

static CadSurface nurbs_surface_empty(void) {
    CadSurface s;
    s.kind = CAD_SURFACE_NURBS;
    s.as.nurbs.degree_u = s.as.nurbs.degree_v = 3;
    s.as.nurbs.count_u = s.as.nurbs.count_v = 0;
    s.as.nurbs.knots_u = (CadDoubles)CAD_DOUBLES_INIT;
    s.as.nurbs.knots_v = (CadDoubles)CAD_DOUBLES_INIT;
    s.as.nurbs.control.items = NULL;
    s.as.nurbs.control.len = s.as.nurbs.control.cap = 0;
    return s;
}

bool cad_nurbs_surface_create(int degree_u, int degree_v, const double *knots_u, size_t knot_count_u,
                              const double *knots_v, size_t knot_count_v, const CadVec4 *control,
                              size_t control_count, int count_u, int count_v, CadSurface *out, Str *error) {
    if (!cad_nurbs_validate_knots(knots_u, knot_count_u, degree_u, count_u, error)) return false;
    if (!cad_nurbs_validate_knots(knots_v, knot_count_v, degree_v, count_v, error)) return false;
    if (control_count != Idx(count_u) * Idx(count_v)) {
        str_clear(error);
        str_append_cstr(error, "control grid must hold count_u * count_v points");
        return false;
    }
    for (size_t i = 0; i < control_count; i++) {
        if (control[i].w <= 0.0) {
            str_clear(error);
            str_append_cstr(error, "control point weights must be positive");
            return false;
        }
    }
    CadSurface s = nurbs_surface_empty();
    s.as.nurbs.degree_u = degree_u;
    s.as.nurbs.degree_v = degree_v;
    doubles_set(&s.as.nurbs.knots_u, knots_u, knot_count_u);
    doubles_set(&s.as.nurbs.knots_v, knots_v, knot_count_v);
    vec4s_set(&s.as.nurbs.control, control, control_count);
    s.as.nurbs.count_u = count_u;
    s.as.nurbs.count_v = count_v;
    *out = s;
    return true;
}

CadSurface cad_extrusion_surface_make(CadCurve3 *profile, CadVec3 direction, double v_lo, double v_hi) {
    CadSurface s;
    s.kind = CAD_SURFACE_EXTRUSION;
    s.as.extrusion.profile = profile;
    s.as.extrusion.direction = direction;
    s.as.extrusion.v_lo = v_lo;
    s.as.extrusion.v_hi = v_hi;
    return s;
}

CadSurface cad_revolution_surface_make(CadCurve3 *profile, CadVec3 axis_origin, CadVec3 axis_direction, double v_lo,
                                       double v_hi) {
    CadSurface s;
    s.kind = CAD_SURFACE_REVOLUTION;
    s.as.revolution.profile = profile;
    s.as.revolution.axis_origin = axis_origin;
    s.as.revolution.axis_direction = cad_v3_normalized(axis_direction);
    s.as.revolution.v_lo = v_lo;
    s.as.revolution.v_hi = v_hi;
    return s;
}

CadSurface cad_ruled_surface_make(CadCurve3 *first, CadCurve3 *second) {
    CadSurface s;
    s.kind = CAD_SURFACE_RULED;
    s.as.ruled.first = first;
    s.as.ruled.second = second;
    return s;
}

CadSurface cad_offset_surface_make(CadSurface *base, double distance) {
    CadSurface s;
    s.kind = CAD_SURFACE_OFFSET;
    s.as.offset.base = base;
    s.as.offset.distance = distance;
    return s;
}

CadCurve3 *cad_curve3_new_copy(const CadCurve3 *c) {
    if (c == NULL) return NULL;
    CadCurve3 *copy = (CadCurve3 *)xcalloc(1, sizeof *copy);
    copy->kind = CAD_CURVE_LINE;
    cad_curve3_copy(copy, c);
    return copy;
}

static void curve_delete(CadCurve3 *c) {
    if (c == NULL) return;
    cad_curve3_free(c);
    free(c);
}

void cad_surface_free(CadSurface *s) {
    switch (s->kind) {
        case CAD_SURFACE_NURBS:
            array_free(&s->as.nurbs.knots_u);
            array_free(&s->as.nurbs.knots_v);
            array_free(&s->as.nurbs.control);
            break;
        case CAD_SURFACE_EXTRUSION:
            curve_delete(s->as.extrusion.profile);
            s->as.extrusion.profile = NULL;
            break;
        case CAD_SURFACE_REVOLUTION:
            curve_delete(s->as.revolution.profile);
            s->as.revolution.profile = NULL;
            break;
        case CAD_SURFACE_RULED:
            curve_delete(s->as.ruled.first);
            curve_delete(s->as.ruled.second);
            s->as.ruled.first = s->as.ruled.second = NULL;
            break;
        case CAD_SURFACE_OFFSET:
            if (s->as.offset.base) {
                cad_surface_free(s->as.offset.base);
                free(s->as.offset.base);
                s->as.offset.base = NULL;
            }
            break;
        case CAD_SURFACE_PLANE:
        case CAD_SURFACE_CYLINDER:
        case CAD_SURFACE_CONE:
        case CAD_SURFACE_SPHERE:
        case CAD_SURFACE_TORUS: break;
    }
}

void cad_surface_copy(CadSurface *dst, const CadSurface *src) {
    if (dst == src) return;
    CadSurface c = *src;
    switch (src->kind) {
        case CAD_SURFACE_NURBS:
            c.as.nurbs.knots_u = (CadDoubles)CAD_DOUBLES_INIT;
            c.as.nurbs.knots_v = (CadDoubles)CAD_DOUBLES_INIT;
            c.as.nurbs.control.items = NULL;
            c.as.nurbs.control.len = c.as.nurbs.control.cap = 0;
            doubles_set(&c.as.nurbs.knots_u, src->as.nurbs.knots_u.items, src->as.nurbs.knots_u.len);
            doubles_set(&c.as.nurbs.knots_v, src->as.nurbs.knots_v.items, src->as.nurbs.knots_v.len);
            vec4s_set(&c.as.nurbs.control, src->as.nurbs.control.items, src->as.nurbs.control.len);
            break;
        case CAD_SURFACE_EXTRUSION: c.as.extrusion.profile = cad_curve3_new_copy(src->as.extrusion.profile); break;
        case CAD_SURFACE_REVOLUTION: c.as.revolution.profile = cad_curve3_new_copy(src->as.revolution.profile); break;
        case CAD_SURFACE_RULED:
            c.as.ruled.first = cad_curve3_new_copy(src->as.ruled.first);
            c.as.ruled.second = cad_curve3_new_copy(src->as.ruled.second);
            break;
        case CAD_SURFACE_OFFSET:
            if (src->as.offset.base) {
                c.as.offset.base = (CadSurface *)xcalloc(1, sizeof(CadSurface));
                c.as.offset.base->kind = CAD_SURFACE_PLANE;
                cad_surface_copy(c.as.offset.base, src->as.offset.base);
            }
            break;
        case CAD_SURFACE_PLANE:
        case CAD_SURFACE_CYLINDER:
        case CAD_SURFACE_CONE:
        case CAD_SURFACE_SPHERE:
        case CAD_SURFACE_TORUS: break;
    }
    cad_surface_free(dst);
    *dst = c;
}

// ---------------------------------------------------------------------
// Domain, point, derivatives
// ---------------------------------------------------------------------

void cad_surface_domain(const CadSurface *s, double *u_lo, double *u_hi, double *v_lo, double *v_hi) {
    switch (s->kind) {
#define BOX(f)                \
    *u_lo = s->as.f.u_lo;     \
    *u_hi = s->as.f.u_hi;     \
    *v_lo = s->as.f.v_lo;     \
    *v_hi = s->as.f.v_hi;     \
    return
        case CAD_SURFACE_PLANE: BOX(plane);
        case CAD_SURFACE_CYLINDER: BOX(cylinder);
        case CAD_SURFACE_CONE: BOX(cone);
        case CAD_SURFACE_SPHERE: BOX(sphere);
        case CAD_SURFACE_TORUS: BOX(torus);
#undef BOX
        case CAD_SURFACE_NURBS: {
            const CadNurbsSurface *n = &s->as.nurbs;
            cad_nurbs_knot_domain(n->knots_u.items, n->knots_u.len, n->degree_u, n->count_u, u_lo, u_hi);
            cad_nurbs_knot_domain(n->knots_v.items, n->knots_v.len, n->degree_v, n->count_v, v_lo, v_hi);
            return;
        }
        case CAD_SURFACE_EXTRUSION:
            cad_curve3_domain(s->as.extrusion.profile, u_lo, u_hi);
            *v_lo = s->as.extrusion.v_lo;
            *v_hi = s->as.extrusion.v_hi;
            return;
        case CAD_SURFACE_REVOLUTION:
            cad_curve3_domain(s->as.revolution.profile, u_lo, u_hi);
            *v_lo = s->as.revolution.v_lo;
            *v_hi = s->as.revolution.v_hi;
            return;
        case CAD_SURFACE_RULED:
            // The two curves are traversed in lockstep over a normalized
            // [0,1] parameter, so they need not share a domain -- which they
            // generally do not, one being an arc and the other a spline.
            *u_lo = 0.0;
            *u_hi = 1.0;
            *v_lo = 0.0;
            *v_hi = 1.0;
            return;
        case CAD_SURFACE_OFFSET: cad_surface_domain(s->as.offset.base, u_lo, u_hi, v_lo, v_hi); return;
    }
}

static CadVec3 revolution_point(const CadRevolutionSurface *r, double u, double v) {
    const CadVec3 p = cad_curve3_point(r->profile, u);
    const CadVec3 on_axis = cad_v3_add(
        r->axis_origin, cad_v3_scale(r->axis_direction, cad_v3_dot(cad_v3_sub(p, r->axis_origin), r->axis_direction)));
    const CadVec3 radial = cad_v3_sub(p, on_axis);
    const CadVec3 perpendicular = cad_v3_cross(r->axis_direction, radial);
    return cad_v3_add(cad_v3_add(on_axis, cad_v3_scale(radial, cos(v))), cad_v3_scale(perpendicular, sin(v)));
}

CadVec3 cad_surface_point(const CadSurface *s, double u, double v) {
    switch (s->kind) {
        case CAD_SURFACE_PLANE: {
            const CadPlaneSurface *p = &s->as.plane;
            return cad_v3_add(cad_v3_add(p->origin, cad_v3_scale(p->x_axis, u)), cad_v3_scale(p->y_axis, v));
        }
        case CAD_SURFACE_CYLINDER: {
            const CadCylinderSurface *c = &s->as.cylinder;
            return cad_v3_add(cad_v3_add(cad_v3_add(c->origin, cad_v3_scale(c->x_axis, c->radius * cos(u))),
                                         cad_v3_scale(c->y_axis, c->radius * sin(u))),
                              cad_v3_scale(c->axis, v));
        }
        case CAD_SURFACE_CONE: {
            const CadConeSurface *c = &s->as.cone;
            const double r = v * sin(c->half_angle);
            const double h = v * cos(c->half_angle);
            return cad_v3_add(cad_v3_add(cad_v3_add(c->apex, cad_v3_scale(c->x_axis, r * cos(u))),
                                         cad_v3_scale(c->y_axis, r * sin(u))),
                              cad_v3_scale(c->axis, h));
        }
        case CAD_SURFACE_SPHERE: {
            const CadSphereSurface *c = &s->as.sphere;
            const double cv = cos(v);
            return cad_v3_add(cad_v3_add(cad_v3_add(c->center, cad_v3_scale(c->x_axis, c->radius * cv * cos(u))),
                                         cad_v3_scale(c->y_axis, c->radius * cv * sin(u))),
                              cad_v3_scale(c->axis, c->radius * sin(v)));
        }
        case CAD_SURFACE_TORUS: {
            const CadTorusSurface *c = &s->as.torus;
            const double r = c->major + c->minor * cos(v);
            return cad_v3_add(cad_v3_add(cad_v3_add(c->center, cad_v3_scale(c->x_axis, r * cos(u))),
                                         cad_v3_scale(c->y_axis, r * sin(u))),
                              cad_v3_scale(c->axis, c->minor * sin(v)));
        }
        case CAD_SURFACE_NURBS: {
            const CadNurbsSurface *n = &s->as.nurbs;
            return cad_v4_project(cad_nurbs_surface_point(n->degree_u, n->degree_v, n->knots_u.items, n->knots_u.len,
                                                          n->knots_v.items, n->knots_v.len, n->control.items,
                                                          n->count_u, n->count_v, u, v));
        }
        case CAD_SURFACE_EXTRUSION:
            return cad_v3_add(cad_curve3_point(s->as.extrusion.profile, u),
                              cad_v3_scale(s->as.extrusion.direction, v));
        case CAD_SURFACE_REVOLUTION: return revolution_point(&s->as.revolution, u, v);
        case CAD_SURFACE_RULED: {
            const CadRuledSurface *r = &s->as.ruled;
            double a_lo = 0.0, a_hi = 0.0, b_lo = 0.0, b_hi = 0.0;
            cad_curve3_domain(r->first, &a_lo, &a_hi);
            cad_curve3_domain(r->second, &b_lo, &b_hi);
            const CadVec3 a = cad_curve3_point(r->first, a_lo + u * (a_hi - a_lo));
            const CadVec3 b = cad_curve3_point(r->second, b_lo + u * (b_hi - b_lo));
            return cad_v3_add(cad_v3_scale(a, 1.0 - v), cad_v3_scale(b, v));
        }
        case CAD_SURFACE_OFFSET:
            return cad_v3_add(cad_surface_point(s->as.offset.base, u, v),
                              cad_v3_scale(cad_surface_normal(s->as.offset.base, u, v), s->as.offset.distance));
    }
    return cad_v3(0.0, 0.0, 0.0);
}

static void quarter_turn(int k, double c, double s, double *dc, double *ds) {
    switch (k % 4) {
        case 0: *dc = c; *ds = s; break;
        case 1: *dc = -s; *ds = c; break;
        case 2: *dc = -c; *ds = -s; break;
        default: *dc = s; *ds = -c; break;
    }
}

static CadVec3 offset_at(const CadSurface *s, double a, double b, double u_lo, double u_hi, double v_lo, double v_hi) {
    return cad_surface_point(s, cad_clamp(a, u_lo, u_hi), cad_clamp(b, v_lo, v_hi));
}

void cad_surface_derivatives(const CadSurface *s, double u, double v, int max_derivative, CadVec3s *out) {
    const size_t side = Idx(max_derivative + 1);
    switch (s->kind) {
        case CAD_SURFACE_PLANE: {
            CadVec3 *o = partials_zero(out, max_derivative);
            AT(o, 0, 0) = cad_surface_point(s, u, v);
            if (max_derivative >= 1) {
                AT(o, 1, 0) = s->as.plane.x_axis;
                AT(o, 0, 1) = s->as.plane.y_axis;
            }
            // Every second and higher derivative of a plane is zero.
            return;
        }
        case CAD_SURFACE_CYLINDER: {
            const CadCylinderSurface *c = &s->as.cylinder;
            CadVec3 *o = partials_zero(out, max_derivative);
            const double co = cos(u);
            const double si = sin(u);
            AT(o, 0, 0) = cad_surface_point(s, u, v);
            // Derivatives in u cycle with period 4; v is linear, so the
            // only non-zero v derivative is the first, and every mixed
            // partial past (k,1) vanishes.
            for (int k = 1; k <= max_derivative; ++k) {
                double dc = 0.0, ds = 0.0;
                quarter_turn(k, co, si, &dc, &ds);
                AT(o, k, 0) = cad_v3_add(cad_v3_scale(c->x_axis, c->radius * dc), cad_v3_scale(c->y_axis, c->radius * ds));
            }
            if (max_derivative >= 1) AT(o, 0, 1) = c->axis;
            return;
        }
        case CAD_SURFACE_CONE: {
            const CadConeSurface *c = &s->as.cone;
            CadVec3 *o = partials_zero(out, max_derivative);
            const double sin_half = sin(c->half_angle);
            const double cos_half = cos(c->half_angle);
            const double co = cos(u);
            const double si = sin(u);
            AT(o, 0, 0) = cad_surface_point(s, u, v);
            // S is linear in v and trigonometric in u, so only the (k,0)
            // and (k,1) partials are non-zero.
            for (int k = 1; k <= max_derivative; ++k) {
                double dc = 0.0, ds = 0.0;
                quarter_turn(k, co, si, &dc, &ds);
                AT(o, k, 0) = cad_v3_add(cad_v3_scale(c->x_axis, v * sin_half * dc), cad_v3_scale(c->y_axis, v * sin_half * ds));
                if (max_derivative >= 1) {
                    AT(o, k, 1) = cad_v3_add(cad_v3_scale(c->x_axis, sin_half * dc), cad_v3_scale(c->y_axis, sin_half * ds));
                }
            }
            if (max_derivative >= 1) {
                AT(o, 0, 1) = cad_v3_add(cad_v3_add(cad_v3_scale(c->x_axis, sin_half * co), cad_v3_scale(c->y_axis, sin_half * si)),
                                         cad_v3_scale(c->axis, cos_half));
            }
            return;
        }
        case CAD_SURFACE_SPHERE: {
            const CadSphereSurface *c = &s->as.sphere;
            CadVec3 *o = partials_zero(out, max_derivative);
            // Both parameters are trigonometric, so every partial is a
            // product of two quarter-turn-shifted sinusoids -- computed
            // directly rather than by any recurrence, and exact.
            for (int k = 0; k <= max_derivative; ++k) {
                for (int l = 0; l + k <= max_derivative; ++l) {
                    const double uc = cos(u + (double)k * CAD_HALF_PI);
                    const double us = sin(u + (double)k * CAD_HALF_PI);
                    // d^l/dv^l of cos(v) and of sin(v).
                    const double vc = cos(v + (double)l * CAD_HALF_PI);
                    const double vs = sin(v + (double)l * CAD_HALF_PI);
                    CadVec3 value = cad_v3_add(cad_v3_scale(c->x_axis, c->radius * vc * uc),
                                               cad_v3_scale(c->y_axis, c->radius * vc * us));
                    // The axial term has no u dependence, so it survives
                    // only in the pure-v partials.
                    if (k == 0) value = cad_v3_add(value, cad_v3_scale(c->axis, c->radius * vs));
                    AT(o, k, l) = value;
                }
            }
            AT(o, 0, 0) = cad_surface_point(s, u, v);
            return;
        }
        case CAD_SURFACE_TORUS: {
            const CadTorusSurface *c = &s->as.torus;
            CadVec3 *o = partials_zero(out, max_derivative);
            for (int k = 0; k <= max_derivative; ++k) {
                for (int l = 0; l + k <= max_derivative; ++l) {
                    const double uc = cos(u + (double)k * CAD_HALF_PI);
                    const double us = sin(u + (double)k * CAD_HALF_PI);
                    const double vc = cos(v + (double)l * CAD_HALF_PI);
                    const double vs = sin(v + (double)l * CAD_HALF_PI);
                    // The radial factor is (major + minor*cos v);
                    // differentiating in v hits only the minor*cos v part,
                    // so the constant major term survives only at l = 0.
                    const double radial = (l == 0 ? c->major : 0.0) + c->minor * vc;
                    CadVec3 value = cad_v3_add(cad_v3_scale(c->x_axis, radial * uc), cad_v3_scale(c->y_axis, radial * us));
                    if (k == 0) value = cad_v3_add(value, cad_v3_scale(c->axis, c->minor * vs));
                    AT(o, k, l) = value;
                }
            }
            AT(o, 0, 0) = cad_surface_point(s, u, v);
            return;
        }
        case CAD_SURFACE_NURBS: {
            const CadNurbsSurface *n = &s->as.nurbs;
            CadVec4s flat = {NULL, 0, 0};
            cad_nurbs_surface_derivatives(n->degree_u, n->degree_v, n->knots_u.items, n->knots_u.len, n->knots_v.items,
                                          n->knots_v.len, n->control.items, n->count_u, n->count_v, u, v,
                                          max_derivative, &flat);
            // Rows of the homogeneous partials, as the rational step reads them.
            CadVec4View *rows = (CadVec4View *)xmalloc(xmul(side ? side : 1, sizeof(CadVec4View)));
            for (size_t k = 0; k < side; k++) {
                rows[k].data = flat.items + k * side;
                rows[k].len = side;
            }
            cad_nurbs_rational_surface_derivatives(rows, side, max_derivative, out);
            free(rows);
            array_free(&flat);
            return;
        }
        case CAD_SURFACE_EXTRUSION: {
            const CadExtrusionSurface *e = &s->as.extrusion;
            CadVec3s curve_ders = {NULL, 0, 0};
            cad_curve3_derivatives(e->profile, u, max_derivative, &curve_ders);
            CadVec3 *o = partials_zero(out, max_derivative);
            // Linear in v, so only the pure-u partials and the single first
            // v derivative are non-zero; every mixed partial vanishes.
            for (int k = 0; k <= max_derivative; ++k) AT(o, k, 0) = curve_ders.items[k];
            AT(o, 0, 0) = cad_surface_point(s, u, v);
            if (max_derivative >= 1) AT(o, 0, 1) = e->direction;
            array_free(&curve_ders);
            return;
        }
        case CAD_SURFACE_REVOLUTION: {
            // The profile's own derivatives rotate rigidly with the surface,
            // so each u partial is the rotated profile derivative and each v
            // partial differentiates the rotation. Built by composing the
            // two rather than by a finite difference, so the result is exact.
            const CadRevolutionSurface *r = &s->as.revolution;
            CadVec3s profile_ders = {NULL, 0, 0};
            cad_curve3_derivatives(r->profile, u, max_derivative, &profile_ders);
            CadVec3 *o = partials_zero(out, max_derivative);
            for (int k = 0; k <= max_derivative; ++k) {
                const CadVec3 p = profile_ders.items[k];
                // For k = 0 the point must be decomposed about the axis;
                // for higher derivatives the axis origin drops out and only
                // the direction matters.
                const CadVec3 reference = (k == 0) ? cad_v3_sub(p, r->axis_origin) : p;
                const CadVec3 along = cad_v3_scale(r->axis_direction, cad_v3_dot(reference, r->axis_direction));
                const CadVec3 radial = cad_v3_sub(reference, along);
                const CadVec3 perpendicular = cad_v3_cross(r->axis_direction, radial);
                for (int l = 0; l + k <= max_derivative; ++l) {
                    const double co = cos(v + (double)l * CAD_HALF_PI);
                    const double si = sin(v + (double)l * CAD_HALF_PI);
                    CadVec3 value = cad_v3_add(cad_v3_scale(radial, co), cad_v3_scale(perpendicular, si));
                    // The axial component and the origin do not rotate, so
                    // they appear only in the l = 0 term.
                    if (l == 0) value = cad_v3_add(value, cad_v3_add(along, (k == 0) ? r->axis_origin : cad_v3(0.0, 0.0, 0.0)));
                    AT(o, k, l) = value;
                }
            }
            AT(o, 0, 0) = cad_surface_point(s, u, v);
            array_free(&profile_ders);
            return;
        }
        case CAD_SURFACE_RULED: {
            const CadRuledSurface *r = &s->as.ruled;
            CadVec3 *o = partials_zero(out, max_derivative);
            double a_lo = 0.0, a_hi = 0.0, b_lo = 0.0, b_hi = 0.0;
            cad_curve3_domain(r->first, &a_lo, &a_hi);
            cad_curve3_domain(r->second, &b_lo, &b_hi);
            const double a_scale = a_hi - a_lo;
            const double b_scale = b_hi - b_lo;
            CadVec3s a_ders = {NULL, 0, 0}, b_ders = {NULL, 0, 0};
            cad_curve3_derivatives(r->first, a_lo + u * a_scale, max_derivative, &a_ders);
            cad_curve3_derivatives(r->second, b_lo + u * b_scale, max_derivative, &b_ders);
            // The chain rule for the reparameterization contributes a
            // factor of the domain length per derivative order.
            double a_factor = 1.0;
            double b_factor = 1.0;
            for (int k = 0; k <= max_derivative; ++k) {
                const CadVec3 a = cad_v3_scale(a_ders.items[k], a_factor);
                const CadVec3 b = cad_v3_scale(b_ders.items[k], b_factor);
                AT(o, k, 0) = cad_v3_add(cad_v3_scale(a, 1.0 - v), cad_v3_scale(b, v));
                if (max_derivative - k >= 1) AT(o, k, 1) = cad_v3_sub(b, a);
                a_factor *= a_scale;
                b_factor *= b_scale;
            }
            array_free(&a_ders);
            array_free(&b_ders);
            return;
        }
        case CAD_SURFACE_OFFSET: {
            // The analytic derivative of an offset needs the derivative of
            // the unit normal, which needs one order more from the base than
            // is being asked for and grows unpleasant past first order.
            // Central differences in parameter space are used instead --
            // accurate to about 1e-9 for the first derivatives, which is
            // enough for the tessellation and shelling this type exists to
            // serve, and honest about not being exact.
            CadVec3 *o = partials_zero(out, max_derivative);
            AT(o, 0, 0) = cad_surface_point(s, u, v);
            if (max_derivative < 1) return;
            double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
            cad_surface_domain(s, &u_lo, &u_hi, &v_lo, &v_hi);
            const double hu = std_max(1e-7, (u_hi - u_lo) * 1e-6);
            const double hv = std_max(1e-7, (v_hi - v_lo) * 1e-6);
#define P(a, b) offset_at(s, (a), (b), u_lo, u_hi, v_lo, v_hi)
            AT(o, 1, 0) = cad_v3_div(cad_v3_sub(P(u + hu, v), P(u - hu, v)), 2.0 * hu);
            AT(o, 0, 1) = cad_v3_div(cad_v3_sub(P(u, v + hv), P(u, v - hv)), 2.0 * hv);
            if (max_derivative >= 2) {
                AT(o, 2, 0) = cad_v3_div(cad_v3_add(cad_v3_sub(P(u + hu, v), cad_v3_scale(P(u, v), 2.0)), P(u - hu, v)), hu * hu);
                AT(o, 0, 2) = cad_v3_div(cad_v3_add(cad_v3_sub(P(u, v + hv), cad_v3_scale(P(u, v), 2.0)), P(u, v - hv)), hv * hv);
                AT(o, 1, 1) = cad_v3_div(
                    cad_v3_add(cad_v3_sub(cad_v3_sub(P(u + hu, v + hv), P(u + hu, v - hv)), P(u - hu, v + hv)), P(u - hu, v - hv)),
                    4.0 * hu * hv);
            }
#undef P
            return;
        }
    }
}

// ---------------------------------------------------------------------
// Bounds
// ---------------------------------------------------------------------

// Expands `box` by the ring of radius `r` around `center` in the frame
// (x, y), over the angular range -- the angular extremes exactly, the same
// way the conic bounds in cad_curve.c do.
static void expand_ring(CadBox3 *box, CadVec3 center, CadVec3 x_axis, CadVec3 y_axis, double r, double u_lo,
                        double u_hi) {
    for (size_t k = 0; k < 3; ++k) {
        const double ax = r * v3_at(x_axis, k);
        const double ay = r * v3_at(y_axis, k);
        if (ax == 0.0 && ay == 0.0) continue;
        const double base = atan2(ay, ax);
        for (int half = 0; half < 2; ++half) {
            double u = base + (double)half * CAD_PI;
            while (u < u_lo) u += CAD_TWO_PI;
            while (u > u_hi) u -= CAD_TWO_PI;
            if (u >= u_lo && u <= u_hi) {
                cad_box3_expand(box, cad_v3_add(cad_v3_add(center, cad_v3_scale(x_axis, r * cos(u))),
                                                cad_v3_scale(y_axis, r * sin(u))));
            }
        }
    }
}

static void expand_grid(CadBox3 *box, const CadSurface *s, double u_lo, double u_hi, double v_lo, double v_hi, int n) {
    for (int i = 0; i <= n; ++i) {
        const double u = u_lo + (u_hi - u_lo) * (double)i / (double)n;
        for (int j = 0; j <= n; ++j) {
            const double v = v_lo + (v_hi - v_lo) * (double)j / (double)n;
            cad_box3_expand(box, cad_surface_point(s, u, v));
        }
    }
}

CadBox3 cad_surface_bounds(const CadSurface *s) {
    CadBox3 box = cad_box3_empty();
    const CadTolerance tolerance = CAD_TOLERANCE_INIT;
    switch (s->kind) {
        case CAD_SURFACE_PLANE: {
            const CadPlaneSurface *p = &s->as.plane;
            cad_box3_expand(&box, cad_surface_point(s, p->u_lo, p->v_lo));
            cad_box3_expand(&box, cad_surface_point(s, p->u_hi, p->v_lo));
            cad_box3_expand(&box, cad_surface_point(s, p->u_lo, p->v_hi));
            cad_box3_expand(&box, cad_surface_point(s, p->u_hi, p->v_hi));
            return box;
        }
        case CAD_SURFACE_CYLINDER: {
            const CadCylinderSurface *c = &s->as.cylinder;
            const double vs[2] = {c->v_lo, c->v_hi};
            for (int i = 0; i < 2; i++) {
                const double v = vs[i];
                const CadVec3 center = cad_v3_add(c->origin, cad_v3_scale(c->axis, v));
                cad_box3_expand(&box, cad_surface_point(s, c->u_lo, v));
                cad_box3_expand(&box, cad_surface_point(s, c->u_hi, v));
                expand_ring(&box, center, c->x_axis, c->y_axis, c->radius, c->u_lo, c->u_hi);
            }
            return box;
        }
        case CAD_SURFACE_CONE: {
            const CadConeSurface *c = &s->as.cone;
            const double vs[2] = {c->v_lo, c->v_hi};
            for (int i = 0; i < 2; i++) {
                const double v = vs[i];
                const double r = v * sin(c->half_angle);
                const CadVec3 center = cad_v3_add(c->apex, cad_v3_scale(c->axis, v * cos(c->half_angle)));
                cad_box3_expand(&box, cad_surface_point(s, c->u_lo, v));
                cad_box3_expand(&box, cad_surface_point(s, c->u_hi, v));
                expand_ring(&box, center, c->x_axis, c->y_axis, r, c->u_lo, c->u_hi);
            }
            return box;
        }
        case CAD_SURFACE_SPHERE: {
            // For a partial sphere an exact box needs the stationary points
            // in both parameters; sampling a modest grid plus the corners is
            // tight enough for a culling bound and is exact for the full
            // sphere, which is the case that matters.
            const CadSphereSurface *c = &s->as.sphere;
            if (cad_surface_is_closed_u(s, &tolerance) && fabs(c->v_hi - c->v_lo - CAD_PI) <= tolerance.angular) {
                const CadVec3 r = cad_v3(c->radius, c->radius, c->radius);
                cad_box3_expand(&box, cad_v3_sub(c->center, r));
                cad_box3_expand(&box, cad_v3_add(c->center, r));
                return box;
            }
            expand_grid(&box, s, c->u_lo, c->u_hi, c->v_lo, c->v_hi, 32);
            return box;
        }
        case CAD_SURFACE_TORUS: {
            const CadTorusSurface *c = &s->as.torus;
            if (cad_surface_is_closed_u(s, &tolerance) && cad_surface_is_closed_v(s, &tolerance)) {
                const double outer = c->major + c->minor;
                // The exact box of a full torus: outer radius in the plane,
                // minor radius along the axis.
                for (int sx = -1; sx <= 1; sx += 2) {
                    for (int sy = -1; sy <= 1; sy += 2) {
                        for (int sz = -1; sz <= 1; sz += 2) {
                            cad_box3_expand(&box, cad_v3_add(cad_v3_add(cad_v3_add(c->center, cad_v3_scale(c->x_axis, outer * (double)sx)),
                                                                        cad_v3_scale(c->y_axis, outer * (double)sy)),
                                                             cad_v3_scale(c->axis, c->minor * (double)sz)));
                        }
                    }
                }
                return box;
            }
            expand_grid(&box, s, c->u_lo, c->u_hi, c->v_lo, c->v_hi, 32);
            return box;
        }
        case CAD_SURFACE_NURBS:
            for (size_t i = 0; i < s->as.nurbs.control.len; i++)
                cad_box3_expand(&box, cad_v4_project(s->as.nurbs.control.items[i]));
            return box;
        case CAD_SURFACE_EXTRUSION: {
            const CadExtrusionSurface *e = &s->as.extrusion;
            const CadBox3 profile = cad_curve3_bounds(e->profile);
            cad_box3_expand(&box, cad_v3_add(cad_box3_min(&profile), cad_v3_scale(e->direction, e->v_lo)));
            cad_box3_expand(&box, cad_v3_add(cad_box3_max(&profile), cad_v3_scale(e->direction, e->v_lo)));
            cad_box3_expand(&box, cad_v3_add(cad_box3_min(&profile), cad_v3_scale(e->direction, e->v_hi)));
            cad_box3_expand(&box, cad_v3_add(cad_box3_max(&profile), cad_v3_scale(e->direction, e->v_hi)));
            return box;
        }
        case CAD_SURFACE_REVOLUTION: {
            double u_lo = 0.0, u_hi = 0.0;
            cad_curve3_domain(s->as.revolution.profile, &u_lo, &u_hi);
            expand_grid(&box, s, u_lo, u_hi, s->as.revolution.v_lo, s->as.revolution.v_hi, 48);
            return box;
        }
        case CAD_SURFACE_RULED: {
            box = cad_curve3_bounds(s->as.ruled.first);
            const CadBox3 second = cad_curve3_bounds(s->as.ruled.second);
            cad_box3_expand_box(&box, &second);
            return box;
        }
        case CAD_SURFACE_OFFSET: {
            const CadBox3 base = cad_surface_bounds(s->as.offset.base);
            const double pad = fabs(s->as.offset.distance);
            const CadVec3 p = cad_v3(pad, pad, pad);
            cad_box3_expand(&box, cad_v3_sub(cad_box3_min(&base), p));
            cad_box3_expand(&box, cad_v3_add(cad_box3_max(&base), p));
            return box;
        }
    }
    return box;
}

// ---------------------------------------------------------------------
// Transform
// ---------------------------------------------------------------------

void cad_surface_transform(CadSurface *s, const CadMat4 *transform) {
    switch (s->kind) {
        case CAD_SURFACE_PLANE: {
            CadPlaneSurface *p = &s->as.plane;
            p->origin = cad_mat4_transform_point(transform, p->origin);
            p->x_axis = cad_v3_normalized(cad_mat4_transform_vector(transform, p->x_axis));
            const CadVec3 y = cad_mat4_transform_vector(transform, p->y_axis);
            const CadVec3 projected = cad_v3_sub(y, cad_v3_scale(p->x_axis, cad_v3_dot(p->x_axis, y)));
            p->y_axis =
                cad_v3_length_squared(projected) > 0.0 ? cad_v3_normalized(projected) : cad_vec3_any_perpendicular(p->x_axis);
            return;
        }
        case CAD_SURFACE_CYLINDER: {
            CadCylinderSurface *c = &s->as.cylinder;
            c->origin = cad_mat4_transform_point(transform, c->origin);
            const CadVec3 x = cad_mat4_transform_vector(transform, c->x_axis);
            c->radius *= cad_v3_length(x);
            quadric_transform(transform, x, &c->x_axis, &c->y_axis, &c->axis, &c->u_lo, &c->u_hi);
            return;
        }
        case CAD_SURFACE_CONE: {
            CadConeSurface *c = &s->as.cone;
            c->apex = cad_mat4_transform_point(transform, c->apex);
            const CadVec3 x = cad_mat4_transform_vector(transform, c->x_axis);
            quadric_transform(transform, x, &c->x_axis, &c->y_axis, &c->axis, &c->u_lo, &c->u_hi);
            return;
        }
        case CAD_SURFACE_SPHERE: {
            CadSphereSurface *c = &s->as.sphere;
            c->center = cad_mat4_transform_point(transform, c->center);
            const CadVec3 x = cad_mat4_transform_vector(transform, c->x_axis);
            c->radius *= cad_v3_length(x);
            quadric_transform(transform, x, &c->x_axis, &c->y_axis, &c->axis, &c->u_lo, &c->u_hi);
            return;
        }
        case CAD_SURFACE_TORUS: {
            CadTorusSurface *c = &s->as.torus;
            c->center = cad_mat4_transform_point(transform, c->center);
            const CadVec3 x = cad_mat4_transform_vector(transform, c->x_axis);
            const double scale = cad_v3_length(x);
            c->major *= scale;
            c->minor *= scale;
            quadric_transform(transform, x, &c->x_axis, &c->y_axis, &c->axis, &c->u_lo, &c->u_hi);
            return;
        }
        case CAD_SURFACE_NURBS:
            for (size_t i = 0; i < s->as.nurbs.control.len; i++) {
                CadVec4 *c = &s->as.nurbs.control.items[i];
                *c = cad_v4_from_weighted(cad_mat4_transform_point(transform, cad_v4_project(*c)), c->w);
            }
            return;
        case CAD_SURFACE_EXTRUSION:
            cad_curve3_transform(s->as.extrusion.profile, transform);
            s->as.extrusion.direction = cad_mat4_transform_vector(transform, s->as.extrusion.direction);
            return;
        case CAD_SURFACE_REVOLUTION:
            cad_curve3_transform(s->as.revolution.profile, transform);
            s->as.revolution.axis_origin = cad_mat4_transform_point(transform, s->as.revolution.axis_origin);
            s->as.revolution.axis_direction =
                cad_v3_normalized(cad_mat4_transform_vector(transform, s->as.revolution.axis_direction));
            return;
        case CAD_SURFACE_RULED:
            cad_curve3_transform(s->as.ruled.first, transform);
            cad_curve3_transform(s->as.ruled.second, transform);
            return;
        case CAD_SURFACE_OFFSET: cad_surface_transform(s->as.offset.base, transform); return;
    }
}

// ---------------------------------------------------------------------
// ToNurbs
// ---------------------------------------------------------------------

static bool revolve_line(CadVec3 axis_origin, CadVec3 axis, double u_lo, double u_hi, double v_lo, double v_hi,
                         CadVec3 start, CadVec3 end, CadDoubles *out_knots_u, CadDoubles *out_knots_v,
                         CadVec4s *out_control, int *out_count_u, int *out_count_v) {
    const double generatrix_knots[4] = {v_lo, v_lo, v_hi, v_hi};
    const CadVec4 generatrix[2] = {cad_v4_from_weighted(start, 1.0), cad_v4_from_weighted(end, 1.0)};
    return revolve_control_points(axis_origin, axis, u_lo, u_hi, generatrix_knots, 4, generatrix, 2, out_knots_u,
                                  out_knots_v, out_control, out_count_u, out_count_v);
}

bool cad_surface_to_nurbs(const CadSurface *s, int *out_degree_u, int *out_degree_v, CadDoubles *out_knots_u,
                          CadDoubles *out_knots_v, CadVec4s *out_control, int *out_count_u, int *out_count_v) {
    switch (s->kind) {
        case CAD_SURFACE_PLANE: {
            const CadPlaneSurface *p = &s->as.plane;
            *out_degree_u = 1;
            *out_degree_v = 1;
            *out_count_u = 2;
            *out_count_v = 2;
            const double ku[4] = {p->u_lo, p->u_lo, p->u_hi, p->u_hi};
            const double kv[4] = {p->v_lo, p->v_lo, p->v_hi, p->v_hi};
            doubles_set(out_knots_u, ku, 4);
            doubles_set(out_knots_v, kv, 4);
            vec4s_fill(out_control, 4, kUnit4);
            out_control->items[cad_nurbs_surface_index(0, 0, 2)] = cad_v4_from_weighted(cad_surface_point(s, p->u_lo, p->v_lo), 1.0);
            out_control->items[cad_nurbs_surface_index(0, 1, 2)] = cad_v4_from_weighted(cad_surface_point(s, p->u_lo, p->v_hi), 1.0);
            out_control->items[cad_nurbs_surface_index(1, 0, 2)] = cad_v4_from_weighted(cad_surface_point(s, p->u_hi, p->v_lo), 1.0);
            out_control->items[cad_nurbs_surface_index(1, 1, 2)] = cad_v4_from_weighted(cad_surface_point(s, p->u_hi, p->v_hi), 1.0);
            return true;
        }
        case CAD_SURFACE_CYLINDER: {
            // The generatrix is the straight segment from v_lo to v_hi at
            // angle u_lo; revolving it gives the cylinder.
            const CadCylinderSurface *c = &s->as.cylinder;
            const CadVec3 rim = cad_v3_add(c->origin, cad_v3_scale(c->x_axis, c->radius));
            const CadVec3 start = cad_v3_add(rim, cad_v3_scale(c->axis, c->v_lo));
            const CadVec3 end = cad_v3_add(rim, cad_v3_scale(c->axis, c->v_hi));
            *out_degree_u = 2;
            *out_degree_v = 1;
            return revolve_line(c->origin, c->axis, c->u_lo, c->u_hi, c->v_lo, c->v_hi, start, end, out_knots_u,
                                out_knots_v, out_control, out_count_u, out_count_v);
        }
        case CAD_SURFACE_CONE: {
            const CadConeSurface *c = &s->as.cone;
            const CadVec3 start = cad_surface_point(s, c->u_lo, c->v_lo);
            const CadVec3 end = cad_surface_point(s, c->u_lo, c->v_hi);
            *out_degree_u = 2;
            *out_degree_v = 1;
            return revolve_line(c->apex, c->axis, c->u_lo, c->u_hi, c->v_lo, c->v_hi, start, end, out_knots_u,
                                out_knots_v, out_control, out_count_u, out_count_v);
        }
        case CAD_SURFACE_SPHERE: {
            // The generatrix is the meridian arc from v_lo to v_hi at
            // longitude u_lo -- itself a circular arc, so its exact NURBS
            // form comes from the circle, and revolving it gives the sphere.
            // Two exact constructions composed, with no fitting anywhere.
            // The circle parameterizes from its own x axis, which here is
            // the polar axis; the knot range is shifted back to latitude.
            const CadSphereSurface *c = &s->as.sphere;
            const CadCurve3 meridian = cad_circle3_make(c->center, c->axis, c->x_axis, c->radius,
                                                        c->v_lo + CAD_HALF_PI, c->v_hi + CAD_HALF_PI);
            int degree_v = *out_degree_v;
            CadDoubles knots = CAD_DOUBLES_INIT;
            CadVec4s control = {NULL, 0, 0};
            int meridian_degree = 0;
            bool ok = cad_curve3_to_nurbs(&meridian, &meridian_degree, &knots, &control);
            if (ok) {
                for (size_t i = 0; i < knots.len; i++) knots.items[i] -= CAD_HALF_PI;
                *out_degree_u = 2;
                degree_v = meridian_degree;
                *out_degree_v = degree_v;
                ok = revolve_control_points(c->center, c->axis, c->u_lo, c->u_hi, knots.items, knots.len,
                                            control.items, control.len, out_knots_u, out_knots_v, out_control,
                                            out_count_u, out_count_v);
            }
            array_free(&knots);
            array_free(&control);
            return ok;
        }
        case CAD_SURFACE_TORUS: {
            // The generatrix is the tube's own circle, in the plane
            // containing the axis and the x direction, centred at distance
            // `major` out.
            const CadTorusSurface *c = &s->as.torus;
            const CadVec3 tube_center = cad_v3_add(c->center, cad_v3_scale(c->x_axis, c->major));
            const CadCurve3 tube = cad_circle3_make(tube_center, c->x_axis, c->axis, c->minor, c->v_lo, c->v_hi);
            int tube_degree = 0;
            CadDoubles knots = CAD_DOUBLES_INIT;
            CadVec4s control = {NULL, 0, 0};
            bool ok = cad_curve3_to_nurbs(&tube, &tube_degree, &knots, &control);
            if (ok) {
                *out_degree_u = 2;
                *out_degree_v = tube_degree;
                ok = revolve_control_points(c->center, c->axis, c->u_lo, c->u_hi, knots.items, knots.len,
                                            control.items, control.len, out_knots_u, out_knots_v, out_control,
                                            out_count_u, out_count_v);
            }
            array_free(&knots);
            array_free(&control);
            return ok;
        }
        case CAD_SURFACE_NURBS: {
            const CadNurbsSurface *n = &s->as.nurbs;
            *out_degree_u = n->degree_u;
            *out_degree_v = n->degree_v;
            doubles_set(out_knots_u, n->knots_u.items, n->knots_u.len);
            doubles_set(out_knots_v, n->knots_v.items, n->knots_v.len);
            vec4s_set(out_control, n->control.items, n->control.len);
            *out_count_u = n->count_u;
            *out_count_v = n->count_v;
            return true;
        }
        case CAD_SURFACE_EXTRUSION: {
            const CadExtrusionSurface *e = &s->as.extrusion;
            int degree = 0;
            CadDoubles knots = CAD_DOUBLES_INIT;
            CadVec4s control = {NULL, 0, 0};
            const bool ok = cad_curve3_to_nurbs(e->profile, &degree, &knots, &control);
            if (ok) {
                *out_degree_u = degree;
                *out_degree_v = 1;
                doubles_set(out_knots_u, knots.items, knots.len);
                const double kv[4] = {e->v_lo, e->v_lo, e->v_hi, e->v_hi};
                doubles_set(out_knots_v, kv, 4);
                *out_count_u = (int)control.len;
                *out_count_v = 2;
                vec4s_fill(out_control, control.len * 2, kUnit4);
                for (size_t i = 0; i < control.len; ++i) {
                    const CadVec3 base = cad_v4_project(control.items[i]);
                    out_control->items[cad_nurbs_surface_index((int)i, 0, 2)] =
                        cad_v4_from_weighted(cad_v3_add(base, cad_v3_scale(e->direction, e->v_lo)), control.items[i].w);
                    out_control->items[cad_nurbs_surface_index((int)i, 1, 2)] =
                        cad_v4_from_weighted(cad_v3_add(base, cad_v3_scale(e->direction, e->v_hi)), control.items[i].w);
                }
            }
            array_free(&knots);
            array_free(&control);
            return ok;
        }
        case CAD_SURFACE_REVOLUTION: {
            const CadRevolutionSurface *r = &s->as.revolution;
            int profile_degree = 0;
            CadDoubles knots = CAD_DOUBLES_INIT;
            CadVec4s control = {NULL, 0, 0};
            bool ok = cad_curve3_to_nurbs(r->profile, &profile_degree, &knots, &control);
            if (ok) {
                int degree_u = 2;
                int degree_v = profile_degree;
                ok = revolve_control_points(r->axis_origin, r->axis_direction, r->v_lo, r->v_hi, knots.items,
                                            knots.len, control.items, control.len, out_knots_u, out_knots_v,
                                            out_control, out_count_u, out_count_v);
                if (ok) {
                    // A8.1 puts the revolution in u; this type's interface
                    // puts the profile there, so the grid is transposed on
                    // the way out.
                    transpose_grid(out_control, out_count_u, out_count_v, out_knots_u, out_knots_v, &degree_u,
                                   &degree_v);
                    *out_degree_u = degree_u;
                    *out_degree_v = degree_v;
                }
            }
            array_free(&knots);
            array_free(&control);
            return ok;
        }
        case CAD_SURFACE_RULED: {
            // Both sections must share a degree and a knot vector before
            // they can be the two rows of a tensor-product grid. That
            // compatibility step is the whole content of a two-section loft.
            const CadCurve3 *sections[2] = {s->as.ruled.first, s->as.ruled.second};
            CadSurface surface;
            Str error = STR_INIT;
            bool ok = cad_loft_surface(sections, 2, 1, CAD_PARAMETERIZATION_UNIFORM, &surface, &error);
            str_free(&error);
            if (!ok) return false;
            ok = cad_surface_to_nurbs(&surface, out_degree_u, out_degree_v, out_knots_u, out_knots_v, out_control,
                                      out_count_u, out_count_v);
            cad_surface_free(&surface);
            return ok;
        }
        case CAD_SURFACE_OFFSET:
            // An offset of a NURBS is not a NURBS in general -- it is only
            // approximable, by fitting. Returning false rather than silently
            // producing an approximation keeps the "ToNurbs is exact"
            // contract that every other surface here honours; Part E.4 is
            // where a fitted offset belongs, with a tolerance the caller
            // chooses.
            return false;
    }
    return false;
}

// ---------------------------------------------------------------------
// Closure, area, family queries
// ---------------------------------------------------------------------

static bool full_turn(double lo, double hi, const CadTolerance *tolerance) {
    return fabs((hi - lo) - CAD_TWO_PI) <= tolerance->angular;
}

bool cad_surface_is_closed_u(const CadSurface *s, const CadTolerance *tolerance) {
    switch (s->kind) {
        case CAD_SURFACE_PLANE: return false;
        case CAD_SURFACE_CYLINDER: return full_turn(s->as.cylinder.u_lo, s->as.cylinder.u_hi, tolerance);
        case CAD_SURFACE_CONE: return full_turn(s->as.cone.u_lo, s->as.cone.u_hi, tolerance);
        case CAD_SURFACE_SPHERE: return full_turn(s->as.sphere.u_lo, s->as.sphere.u_hi, tolerance);
        case CAD_SURFACE_TORUS: return full_turn(s->as.torus.u_lo, s->as.torus.u_hi, tolerance);
        case CAD_SURFACE_NURBS: {
            const CadNurbsSurface *n = &s->as.nurbs;
            for (int j = 0; j < n->count_v; ++j) {
                if (!cad_tol_same_point3(tolerance,
                                         cad_v4_project(n->control.items[cad_nurbs_surface_index(0, j, n->count_v)]),
                                         cad_v4_project(n->control.items[cad_nurbs_surface_index(n->count_u - 1, j, n->count_v)]))) {
                    return false;
                }
            }
            return n->count_v > 0;
        }
        case CAD_SURFACE_EXTRUSION: return cad_curve3_is_closed(s->as.extrusion.profile, tolerance);
        case CAD_SURFACE_REVOLUTION: return cad_curve3_is_closed(s->as.revolution.profile, tolerance);
        case CAD_SURFACE_RULED:
            return cad_curve3_is_closed(s->as.ruled.first, tolerance) && cad_curve3_is_closed(s->as.ruled.second, tolerance);
        case CAD_SURFACE_OFFSET: return cad_surface_is_closed_u(s->as.offset.base, tolerance);
    }
    return false;
}

bool cad_surface_is_closed_v(const CadSurface *s, const CadTolerance *tolerance) {
    switch (s->kind) {
        case CAD_SURFACE_TORUS: return full_turn(s->as.torus.v_lo, s->as.torus.v_hi, tolerance);
        case CAD_SURFACE_NURBS: {
            const CadNurbsSurface *n = &s->as.nurbs;
            for (int i = 0; i < n->count_u; ++i) {
                if (!cad_tol_same_point3(tolerance,
                                         cad_v4_project(n->control.items[cad_nurbs_surface_index(i, 0, n->count_v)]),
                                         cad_v4_project(n->control.items[cad_nurbs_surface_index(i, n->count_v - 1, n->count_v)]))) {
                    return false;
                }
            }
            return n->count_u > 0;
        }
        case CAD_SURFACE_REVOLUTION: return full_turn(s->as.revolution.v_lo, s->as.revolution.v_hi, tolerance);
        case CAD_SURFACE_OFFSET: return cad_surface_is_closed_v(s->as.offset.base, tolerance);
        case CAD_SURFACE_PLANE:
        case CAD_SURFACE_CYLINDER:
        case CAD_SURFACE_CONE:
        case CAD_SURFACE_SPHERE:
        case CAD_SURFACE_EXTRUSION:
        case CAD_SURFACE_RULED: return false;
    }
    return false;
}

// ---------------------------------------------------------------------
// Derived quantities
// ---------------------------------------------------------------------

static CadVec3 partial(const CadVec3s *ders, int max_derivative, int k, int l) {
    return ders->items[Idx(k) * Idx(max_derivative + 1) + Idx(l)];
}

CadVec3 cad_surface_normal(const CadSurface *s, double u, double v) {
    CadVec3s ders = {NULL, 0, 0};
    cad_surface_derivatives(s, u, v, 1, &ders);
    const CadVec3 n = cad_v3_normalized(cad_v3_cross(partial(&ders, 1, 1, 0), partial(&ders, 1, 0, 1)));
    array_free(&ders);
    return n;
}

void cad_surface_first_fundamental_form(const CadSurface *s, double u, double v, double *e, double *f, double *g) {
    CadVec3s ders = {NULL, 0, 0};
    cad_surface_derivatives(s, u, v, 1, &ders);
    const CadVec3 su = partial(&ders, 1, 1, 0), sv = partial(&ders, 1, 0, 1);
    *e = cad_v3_dot(su, su);
    *f = cad_v3_dot(su, sv);
    *g = cad_v3_dot(sv, sv);
    array_free(&ders);
}

void cad_surface_second_fundamental_form(const CadSurface *s, double u, double v, double *l, double *m, double *n) {
    CadVec3s ders = {NULL, 0, 0};
    cad_surface_derivatives(s, u, v, 2, &ders);
    const CadVec3 normal = cad_v3_normalized(cad_v3_cross(partial(&ders, 2, 1, 0), partial(&ders, 2, 0, 1)));
    *l = cad_v3_dot(partial(&ders, 2, 2, 0), normal);
    *m = cad_v3_dot(partial(&ders, 2, 1, 1), normal);
    *n = cad_v3_dot(partial(&ders, 2, 0, 2), normal);
    array_free(&ders);
}

double cad_surface_gaussian_curvature(const CadSurface *s, double u, double v) {
    double e = 0.0, f = 0.0, g = 0.0, l = 0.0, m = 0.0, n = 0.0;
    cad_surface_first_fundamental_form(s, u, v, &e, &f, &g);
    cad_surface_second_fundamental_form(s, u, v, &l, &m, &n);
    const double denominator = e * g - f * f;
    if (fabs(denominator) <= 1e-300) return 0.0;
    return (l * n - m * m) / denominator;
}

double cad_surface_mean_curvature(const CadSurface *s, double u, double v) {
    double e = 0.0, f = 0.0, g = 0.0, l = 0.0, m = 0.0, n = 0.0;
    cad_surface_first_fundamental_form(s, u, v, &e, &f, &g);
    cad_surface_second_fundamental_form(s, u, v, &l, &m, &n);
    const double denominator = 2.0 * (e * g - f * f);
    if (fabs(denominator) <= 1e-300) return 0.0;
    return (e * n - 2.0 * f * m + g * l) / denominator;
}

void cad_surface_principal_curvatures(const CadSurface *s, double u, double v, double *k1, double *k2) {
    // The principal curvatures are the roots of k^2 - 2Hk + K = 0. The
    // discriminant can go slightly negative from round-off at an umbilic
    // point (a sphere, where both curvatures are equal), so it is clamped
    // rather than allowed to produce NaN.
    const double mean = cad_surface_mean_curvature(s, u, v);
    const double gaussian = cad_surface_gaussian_curvature(s, u, v);
    const double discriminant = std_max(0.0, mean * mean - gaussian);
    const double root = sqrt(discriminant);
    double a = mean + root;
    double b = mean - root;
    if (fabs(b) > fabs(a)) {
        const double t = a;
        a = b;
        b = t;
    }
    *k1 = a;
    *k2 = b;
}

typedef struct AreaCtx {
    const CadSurface *s;
    double u;
    double v_lo, v_hi, tolerance;
} AreaCtx;

static double area_element(double v, void *ctx) {
    const AreaCtx *a = (const AreaCtx *)ctx;
    double e = 0.0, f = 0.0, g = 0.0;
    cad_surface_first_fundamental_form(a->s, a->u, v, &e, &f, &g);
    return sqrt(std_max(0.0, e * g - f * f));
}

static double area_strip(double u, void *ctx) {
    AreaCtx *a = (AreaCtx *)ctx;
    AreaCtx inner = *a;
    inner.u = u;
    return cad_adaptive_quadrature(area_element, &inner, a->v_lo, a->v_hi, a->tolerance, 24, NULL);
}

double cad_surface_area(const CadSurface *s, double tolerance) {
    switch (s->kind) {
        case CAD_SURFACE_PLANE: {
            const CadPlaneSurface *p = &s->as.plane;
            return (p->u_hi - p->u_lo) * (p->v_hi - p->v_lo);
        }
        case CAD_SURFACE_CYLINDER: {
            const CadCylinderSurface *c = &s->as.cylinder;
            return c->radius * (c->u_hi - c->u_lo) * (c->v_hi - c->v_lo);
        }
        case CAD_SURFACE_SPHERE: {
            const CadSphereSurface *c = &s->as.sphere;
            return c->radius * c->radius * (c->u_hi - c->u_lo) * (sin(c->v_hi) - sin(c->v_lo));
        }
        case CAD_SURFACE_TORUS: {
            // Integral of |Su||Sv| = minor*(major + minor*cos v) over the
            // domain.
            const CadTorusSurface *c = &s->as.torus;
            return c->minor * c->major * (c->u_hi - c->u_lo) * (c->v_hi - c->v_lo) +
                   c->minor * c->minor * (c->u_hi - c->u_lo) * (sin(c->v_hi) - sin(c->v_lo));
        }
        case CAD_SURFACE_CONE:
        case CAD_SURFACE_NURBS:
        case CAD_SURFACE_EXTRUSION:
        case CAD_SURFACE_REVOLUTION:
        case CAD_SURFACE_RULED:
        case CAD_SURFACE_OFFSET: break;
    }
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(s, &u_lo, &u_hi, &v_lo, &v_hi);
    // The area element is sqrt(EG - F^2): the area of the parallelogram
    // the two tangent vectors span. Nested adaptive quadrature -- the
    // outer integral's integrand is itself an adaptive integral, which is
    // expensive but needs no assumption about the surface's shape.
    AreaCtx ctx = {s, 0.0, v_lo, v_hi, tolerance};
    return cad_adaptive_quadrature(area_strip, &ctx, u_lo, u_hi, tolerance, 24, NULL);
}

bool cad_surface_closest_point(const CadSurface *s, CadVec3 point, double *out_u, double *out_v, CadVec3 *out_point,
                               const CadTolerance *tolerance, int sample_count) {
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(s, &u_lo, &u_hi, &v_lo, &v_hi);
    if (!(u_hi > u_lo) || !(v_hi > v_lo) || sample_count < 2) return false;

    // Coarse grid, then Newton from the best cell. Same reasoning as the
    // curve case: Newton alone finds *a* stationary point, and a surface
    // that wraps around the query point has many.
    double best_u = u_lo;
    double best_v = v_lo;
    double best_distance = 1e300;
    for (int i = 0; i <= sample_count; ++i) {
        const double u = u_lo + (u_hi - u_lo) * (double)i / (double)sample_count;
        for (int j = 0; j <= sample_count; ++j) {
            const double v = v_lo + (v_hi - v_lo) * (double)j / (double)sample_count;
            const double distance = cad_v3_length_squared(cad_v3_sub(cad_surface_point(s, u, v), point));
            if (distance < best_distance) {
                best_distance = distance;
                best_u = u;
                best_v = v;
            }
        }
    }

    const bool closed_u = cad_surface_is_closed_u(s, tolerance);
    const bool closed_v = cad_surface_is_closed_v(s, tolerance);
    double u = best_u;
    double v = best_v;
    CadVec3s ders = {NULL, 0, 0};
    for (int iteration = 0; iteration < 64; ++iteration) {
        cad_surface_derivatives(s, u, v, 2, &ders);
        const CadVec3 residual = cad_v3_sub(partial(&ders, 2, 0, 0), point);
        const CadVec3 su = partial(&ders, 2, 1, 0);
        const CadVec3 sv = partial(&ders, 2, 0, 1);
        // Solve the 2x2 system for the stationary point of the squared
        // distance: both tangents perpendicular to the residual.
        const double f1 = cad_v3_dot(su, residual);
        const double f2 = cad_v3_dot(sv, residual);
        const double j11 = cad_v3_dot(partial(&ders, 2, 2, 0), residual) + cad_v3_dot(su, su);
        const double j12 = cad_v3_dot(partial(&ders, 2, 1, 1), residual) + cad_v3_dot(su, sv);
        const double j21 = j12;  // symmetric: both equal Suv.r + Su.Sv
        const double j22 = cad_v3_dot(partial(&ders, 2, 0, 2), residual) + cad_v3_dot(sv, sv);
        const double determinant = j11 * j22 - j12 * j21;
        if (fabs(determinant) <= 1e-300) break;
        const double du = -(f1 * j22 - f2 * j12) / determinant;
        const double dv = -(j11 * f2 - j21 * f1) / determinant;
        // Same three guards as the curve case, for the same reasons: a
        // degenerate point (a sphere's pole, or the centre of a sphere
        // queried from inside) makes the system singular or the step
        // enormous, and neither is a refinement.
        if (!isfinite(du) || !isfinite(dv)) break;
        if (fabs(du) > (u_hi - u_lo) || fabs(dv) > (v_hi - v_lo)) break;

        double next_u = u + du;
        double next_v = v + dv;
        if (closed_u) {
            const double span = u_hi - u_lo;
            next_u -= span * floor((next_u - u_lo) / span);
        } else {
            next_u = cad_clamp(next_u, u_lo, u_hi);
        }
        if (closed_v) {
            const double span = v_hi - v_lo;
            next_v -= span * floor((next_v - v_lo) / span);
        } else {
            next_v = cad_clamp(next_v, v_lo, v_hi);
        }
        if (!isfinite(next_u) || !isfinite(next_v)) break;
        const double step = fabs(next_u - u) + fabs(next_v - v);
        u = next_u;
        v = next_v;
        if (step <= tolerance->linear * 1e-3) break;
    }
    array_free(&ders);
    // Newton can wander to a worse point on a badly-behaved patch; keep
    // whichever of the refined and sampled answers is actually closer.
    if (cad_v3_length_squared(cad_v3_sub(cad_surface_point(s, u, v), point)) > best_distance) {
        u = best_u;
        v = best_v;
    }
    *out_u = u;
    *out_v = v;
    if (out_point != NULL) *out_point = cad_surface_point(s, u, v);
    return true;
}

bool cad_surface_contains_point(const CadSurface *s, CadVec3 point, double *out_u, double *out_v,
                                const CadTolerance *tolerance) {
    double u = 0.0;
    double v = 0.0;
    CadVec3 on_surface = cad_v3(0.0, 0.0, 0.0);
    if (!cad_surface_closest_point(s, point, &u, &v, &on_surface, tolerance, 24)) return false;
    if (out_u != NULL) *out_u = u;
    if (out_v != NULL) *out_v = v;
    return cad_tol_same_point3(tolerance, on_surface, point);
}

bool cad_surface_iso_curve(const CadSurface *s, bool fix_u, double fixed_value, CadCurve3 *out) {
    int degree_u = 0, degree_v = 0, count_u = 0, count_v = 0;
    CadDoubles knots_u = CAD_DOUBLES_INIT, knots_v = CAD_DOUBLES_INIT, out_knots = CAD_DOUBLES_INIT;
    CadVec4s control = {NULL, 0, 0}, out_control = {NULL, 0, 0};
    int out_degree = 0;
    bool ok = cad_surface_to_nurbs(s, &degree_u, &degree_v, &knots_u, &knots_v, &control, &count_u, &count_v) &&
              cad_nurbs_surface_iso_curve(degree_u, degree_v, knots_u.items, knots_u.len, knots_v.items, knots_v.len,
                                          control.items, count_u, count_v, fix_u, fixed_value, &out_degree,
                                          &out_knots, &out_control);
    if (ok) {
        Str error = STR_INIT;
        ok = cad_nurbs_curve3_create(out_degree, out_knots.items, out_knots.len, out_control.items, out_control.len,
                                     out, &error);
        str_free(&error);
    }
    array_free(&knots_u);
    array_free(&knots_v);
    array_free(&out_knots);
    array_free(&control);
    array_free(&out_control);
    return ok;
}

double cad_plane_surface_signed_distance(const CadSurface *s, CadVec3 point) {
    const CadPlaneSurface *p = &s->as.plane;
    return cad_v3_dot(cad_v3_sub(point, p->origin), cad_v3_cross(p->x_axis, p->y_axis));
}

bool cad_offset_surface_is_degenerate_at(const CadSurface *s, double u, double v) {
    // The offset folds where the offset distance reaches the local radius
    // of curvature. The sign matters and is easy to get backwards, so it
    // is worth pinning down against a case with a known answer.
    //
    // This file's second fundamental form is II = <S_ij, n>, which for an
    // outward-oriented sphere of radius r gives principal curvatures of
    // -1/r (the surface curves *away* from its own normal). Under that
    // convention the offset of radius r by distance d has radius r + d,
    // degenerate at d = -r, and substituting k = -1/r shows the condition
    // is 1 - d*k <= 0, not the 1 + d*k that a convention with the
    // opposite sign would give.
    //
    // Checked both ways round in the tests: offsetting a sphere outward
    // is never degenerate, inward past its own radius always is.
    double k1 = 0.0;
    double k2 = 0.0;
    cad_surface_principal_curvatures(s->as.offset.base, u, v, &k1, &k2);
    const double d = s->as.offset.distance;
    return (1.0 - d * k1) <= 0.0 || (1.0 - d * k2) <= 0.0;
}

bool cad_nurbs_surface_insert_knot(CadSurface *s, bool in_u, double value, int multiplicity) {
    CadNurbsSurface *n = &s->as.nurbs;
    return cad_nurbs_insert_knot_surface(n->degree_u, n->degree_v, &n->knots_u, &n->knots_v, &n->control, &n->count_u,
                                         &n->count_v, in_u, value, multiplicity);
}

// ---------------------------------------------------------------------
// Construction operations
// ---------------------------------------------------------------------

typedef struct Section {
    int degree;
    CadDoubles knots;
    CadVec4s control;
} Section;

static void sections_free(Section *sections, size_t n) {
    for (size_t i = 0; i < n; i++) {
        array_free(&sections[i].knots);
        array_free(&sections[i].control);
    }
    free(sections);
}

static int knot_span_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const double x = ((const CadKnotSpan *)a)->value, y = ((const CadKnotSpan *)b)->value;
    return x < y ? -1 : (y < x ? 1 : 0);
}

static bool loft_fail(Str *error, const char *message) {
    str_clear(error);
    str_append_cstr(error, message);
    return false;
}

bool cad_loft_surface(const CadCurve3 *const *section_curves, size_t section_count_in, int degree_v,
                      CadParameterization parameterization, CadSurface *out, Str *error) {
    if (section_count_in < 2) return loft_fail(error, "a loft needs at least two sections");
    const size_t count = section_count_in;
    Section *sections = (Section *)xcalloc(count, sizeof(Section));
    bool ok = true;
    // Step 1: every section as a NURBS.
    for (size_t i = 0; i < count && ok; ++i) {
        Section *sec = &sections[i];
        if (section_curves[i] == NULL || !cad_curve3_to_nurbs(section_curves[i], &sec->degree, &sec->knots, &sec->control)) {
            ok = loft_fail(error, "a section could not be converted to a NURBS");
            break;
        }
        // Normalize each section's parameter range to [0,1] so sections
        // with different domains (an arc parameterized by angle next to a
        // spline parameterized 0..1) can be made compatible at all.
        const double lo = sec->knots.items[0];
        const double hi = sec->knots.items[sec->knots.len - 1];
        if (!(hi > lo)) {
            ok = loft_fail(error, "a section has an empty parameter range");
            break;
        }
        for (size_t k = 0; k < sec->knots.len; k++) sec->knots.items[k] = (sec->knots.items[k] - lo) / (hi - lo);
    }
    if (!ok) {
        sections_free(sections, count);
        return false;
    }

    // Step 2: a common degree.
    int target_degree = sections[0].degree;
    for (size_t i = 1; i < count; i++)
        if (target_degree < sections[i].degree) target_degree = sections[i].degree;
    for (size_t i = 0; i < count && ok; ++i) {
        if (sections[i].degree < target_degree) {
            if (!cad_nurbs_elevate_degree(&sections[i].degree, &sections[i].knots, &sections[i].control,
                                          target_degree - sections[i].degree)) {
                ok = loft_fail(error, "degree elevation failed while making the sections compatible");
            }
        }
    }

    // Step 3: a common knot vector -- the union of every section's
    // interior knots, at the maximum multiplicity any section gives it.
    // This is what lets sections of genuinely different shape be lofted:
    // each gains the others' knots without changing its own geometry.
    CadKnotSpans merged = {NULL, 0, 0}, spans = {NULL, 0, 0};
    for (size_t i = 0; i < count && ok; ++i) {
        cad_nurbs_interior_knots(sections[i].knots.items, sections[i].knots.len, target_degree,
                                 (int)sections[i].control.len, &spans);
        for (size_t k = 0; k < spans.len; k++) {
            const CadKnotSpan span = spans.items[k];
            bool found = false;
            for (size_t m = 0; m < merged.len; m++) {
                CadKnotSpan *existing = &merged.items[m];
                if (fabs(existing->value - span.value) < 1e-12) {
                    if (existing->multiplicity < span.multiplicity) existing->multiplicity = span.multiplicity;
                    found = true;
                    break;
                }
            }
            if (!found) array_push(&merged, span);
        }
    }
    array_free(&spans);
    if (ok) sort_like_std(merged.items, merged.len, sizeof(CadKnotSpan), knot_span_cmp, NULL);
    CadDoubles to_add = CAD_DOUBLES_INIT;
    for (size_t i = 0; i < count && ok; ++i) {
        to_add.len = 0;
        for (size_t m = 0; m < merged.len; m++) {
            const CadKnotSpan span = merged.items[m];
            int present = 0;
            for (size_t k = 0; k < sections[i].knots.len; k++)
                if (fabs(sections[i].knots.items[k] - span.value) < 1e-12) ++present;
            for (int k = present; k < span.multiplicity; ++k) array_push(&to_add, span.value);
        }
        if (to_add.len) {
            if (!cad_nurbs_refine_knots(target_degree, &sections[i].knots, &sections[i].control, to_add.items,
                                        to_add.len)) {
                ok = loft_fail(error, "knot refinement failed while making the sections compatible");
            }
        }
    }
    array_free(&to_add);
    array_free(&merged);
    const size_t control_count = ok ? sections[0].control.len : 0;
    for (size_t i = 0; i < count && ok; ++i) {
        if (sections[i].control.len != control_count) {
            ok = loft_fail(error,
                           "sections could not be made compatible (differing control point counts after refinement)");
        }
    }
    if (!ok) {
        sections_free(sections, count);
        return false;
    }

    // Step 4: interpolate across the sections, control point by control
    // point. Each column of the grid is a curve through the corresponding
    // control point of every section.
    const int section_count = (int)count;
    const int v_degree = degree_v < section_count - 1 ? degree_v : section_count - 1;

    // One parameterization shared by every column, averaged over all of
    // them. This is the step that makes skinning work: interpolating each
    // column against parameters derived from its own point spacing gives
    // each column a different knot vector, and columns with different
    // knot vectors cannot be the rows of one tensor-product surface.
    // Averaging (rather than taking the first column's) is the standard
    // choice -- it keeps the parameterization representative of the whole
    // surface instead of whichever column happened to be first.
    double *parameters = (double *)xcalloc(count, sizeof(double));
    {
        double *accumulated = (double *)xcalloc(count, sizeof(double));
        CadVec3 *column = (CadVec3 *)xmalloc(xmul(count, sizeof(CadVec3)));
        CadDoubles column_parameters = CAD_DOUBLES_INIT;
        for (size_t i = 0; i < control_count; ++i) {
            // Parameterization is a question about *distance* between
            // sections, so it is measured on the projected points; only
            // the interpolation itself needs to be homogeneous.
            for (size_t j = 0; j < count; ++j) column[j] = cad_v4_project(sections[j].control.items[i]);
            cad_nurbs_compute_parameters(column, count, parameterization, &column_parameters);
            for (size_t j = 0; j < count; ++j) accumulated[j] += column_parameters.items[j];
        }
        const double inverse = 1.0 / (double)control_count;
        for (size_t j = 0; j < count; ++j) parameters[j] = accumulated[j] * inverse;
        // Guard the degenerate case where every column collapsed to a
        // point and the averaged parameters are not increasing.
        bool increasing = true;
        for (size_t j = 1; j < count; ++j) {
            if (!(parameters[j] > parameters[j - 1])) increasing = false;
        }
        if (!increasing) {
            for (int j = 0; j < section_count; ++j) parameters[j] = (double)j / (double)(section_count - 1);
        }
        free(accumulated);
        free(column);
        array_free(&column_parameters);
    }

    CadVec4s grid = {NULL, 0, 0};
    vec4s_fill(&grid, control_count * count, kUnit4);
    CadDoubles v_knots = CAD_DOUBLES_INIT;
    if (v_degree <= 1) {
        // Linear across sections: the control points are the sections'
        // own, and the knot vector is the parameters clamped.
        doubles_fill(&v_knots, Idx(section_count + 2), 0.0);
        v_knots.items[0] = 0.0;
        for (int j = 0; j < section_count; ++j) v_knots.items[j + 1] = parameters[j];
        v_knots.items[section_count + 1] = 1.0;
        for (size_t i = 0; i < control_count; ++i) {
            for (int j = 0; j < section_count; ++j) {
                grid.items[cad_nurbs_surface_index((int)i, j, section_count)] = sections[j].control.items[i];
            }
        }
    } else {
        CadVec4 *column = (CadVec4 *)xmalloc(xmul(count, sizeof(CadVec4)));
        CadDoubles column_knots = CAD_DOUBLES_INIT;
        CadVec4s column_control = {NULL, 0, 0};
        for (size_t i = 0; i < control_count && ok; ++i) {
            // Homogeneous, not projected: the sections' weights have to be
            // interpolated too, or every rational section (every arc and
            // circle) degrades into a polynomial through its own control
            // points. See cad_nurbs_interpolate_homogeneous' own note.
            for (size_t j = 0; j < count; ++j) column[j] = sections[j].control.items[i];
            column_knots.len = 0;
            column_control.len = 0;
            if (!cad_nurbs_interpolate_homogeneous(column, count, v_degree, parameters, count, &column_knots,
                                                   &column_control)) {
                ok = loft_fail(error, "interpolation across the sections failed");
                break;
            }
            if (i == 0) doubles_set(&v_knots, column_knots.items, column_knots.len);
            for (size_t j = 0; j < column_control.len; ++j) {
                grid.items[cad_nurbs_surface_index((int)i, (int)j, section_count)] = column_control.items[j];
            }
        }
        free(column);
        array_free(&column_knots);
        array_free(&column_control);
    }
    if (ok) {
        ok = cad_nurbs_surface_create(target_degree, v_degree, sections[0].knots.items, sections[0].knots.len,
                                      v_knots.items, v_knots.len, grid.items, grid.len, (int)control_count,
                                      section_count, out, error);
    }
    free(parameters);
    array_free(&grid);
    array_free(&v_knots);
    sections_free(sections, count);
    return ok;
}

void cad_rotation_minimizing_frames(const CadCurve3 *curve, const double *parameters, size_t count,
                                    CadVec3 initial_normal, CadFrames *out) {
    // Wang's double-reflection method. Each frame is carried to the next
    // by two reflections, which is exact to second order and -- unlike
    // simple projection -- introduces no drift that accumulates along a
    // long spine.
    out->len = 0;
    if (count == 0) return;
    CadVec3 normal = initial_normal;
    const CadVec3 first_tangent = cad_curve3_tangent(curve, parameters[0]);
    if (cad_v3_length_squared(normal) <= 0.0 || fabs(cad_v3_dot(normal, first_tangent)) > 0.99) {
        normal = cad_vec3_any_perpendicular(first_tangent);
    } else {
        normal = cad_v3_normalized(cad_v3_sub(normal, cad_v3_scale(first_tangent, cad_v3_dot(normal, first_tangent))));
    }

    CadFrame current;
    current.parameter = parameters[0];
    current.origin = cad_curve3_point(curve, parameters[0]);
    current.tangent = first_tangent;
    current.normal = normal;
    current.binormal = cad_v3_cross(first_tangent, normal);
    array_push(out, current);

    for (size_t i = 1; i < count; ++i) {
        const CadVec3 next_origin = cad_curve3_point(curve, parameters[i]);
        const CadVec3 next_tangent = cad_curve3_tangent(curve, parameters[i]);
        // First reflection: through the plane bisecting the two points.
        const CadVec3 v1 = cad_v3_sub(next_origin, current.origin);
        const double c1 = cad_v3_dot(v1, v1);
        CadVec3 reflected_normal = current.normal;
        CadVec3 reflected_tangent = current.tangent;
        if (c1 > 0.0) {
            reflected_normal = cad_v3_sub(current.normal, cad_v3_scale(v1, 2.0 / c1 * cad_v3_dot(v1, current.normal)));
            reflected_tangent = cad_v3_sub(current.tangent, cad_v3_scale(v1, 2.0 / c1 * cad_v3_dot(v1, current.tangent)));
        }
        // Second reflection: through the plane bisecting the two tangents,
        // which lands the frame on the new tangent exactly.
        const CadVec3 v2 = cad_v3_sub(next_tangent, reflected_tangent);
        const double c2 = cad_v3_dot(v2, v2);
        CadVec3 next_normal = reflected_normal;
        if (c2 > 0.0) next_normal = cad_v3_sub(reflected_normal, cad_v3_scale(v2, 2.0 / c2 * cad_v3_dot(v2, reflected_normal)));
        next_normal = cad_v3_normalized(cad_v3_sub(next_normal, cad_v3_scale(next_tangent, cad_v3_dot(next_normal, next_tangent))));

        CadFrame frame;
        frame.parameter = parameters[i];
        frame.origin = next_origin;
        frame.tangent = next_tangent;
        frame.normal = next_normal;
        frame.binormal = cad_v3_cross(next_tangent, next_normal);
        array_push(out, frame);
        current = frame;
    }
}

bool cad_sweep_surface(const CadCurve3 *profile, const CadCurve3 *spine, int sample_count, CadSurface *out,
                       Str *error) {
    if (sample_count < 2) return loft_fail(error, "a sweep needs at least two spine samples");
    double spine_lo = 0.0;
    double spine_hi = 0.0;
    cad_curve3_domain(spine, &spine_lo, &spine_hi);
    double *parameters = (double *)xmalloc(xmul(Idx(sample_count), sizeof(double)));
    for (int i = 0; i < sample_count; ++i) {
        parameters[i] = spine_lo + (spine_hi - spine_lo) * (double)i / (double)(sample_count - 1);
    }
    CadFrames frames = {NULL, 0, 0};
    cad_rotation_minimizing_frames(spine, parameters, Idx(sample_count), cad_v3(0.0, 0.0, 0.0), &frames);

    // Place a copy of the profile in each frame, then loft through them.
    // The profile is interpreted in its own local xy plane, which is the
    // convention every CAD sweep uses.
    CadCurve3 *placed = (CadCurve3 *)xcalloc(frames.len ? frames.len : 1, sizeof(CadCurve3));
    const CadCurve3 **sections = (const CadCurve3 **)xcalloc(frames.len ? frames.len : 1, sizeof(CadCurve3 *));
    for (size_t i = 0; i < frames.len; i++) {
        placed[i].kind = CAD_CURVE_LINE;
        cad_curve3_copy(&placed[i], profile);
        // The transform taking the profile's own frame (origin, x, y) to
        // this spine frame (origin, normal, binormal).
        const CadMat4 placement = cad_mat4_frame(frames.items[i].origin, frames.items[i].tangent, frames.items[i].normal);
        cad_curve3_transform(&placed[i], &placement);
        sections[i] = &placed[i];
    }
    const bool ok = cad_loft_surface(sections, frames.len, 3, CAD_PARAMETERIZATION_CHORD_LENGTH, out, error);
    for (size_t i = 0; i < frames.len; i++) cad_curve3_free(&placed[i]);
    free(placed);
    free(sections);
    free(parameters);
    array_free(&frames);
    return ok;
}
