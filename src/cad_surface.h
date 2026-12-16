#ifndef MEP_CAD_SURFACE_H
#define MEP_CAD_SURFACE_H

#include "cad_curve.h"
#include "cad_math.h"
#include "cad_nurbs.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Surface geometry (plans/CAD_FEM_PLAN.md Parts A.1, A.3, A.4 and A.5).
//
// Same argument as cad_curve.h for keeping the analytic families
// first-class: a plane that knows it is a plane intersects another plane
// in closed form (Part C.2), survives a STEP round-trip as a PLANE, and
// can answer "what is the radius of this hole" without reverse-
// engineering control points.
//
// One addition here with no curve counterpart: the fundamental forms.
// They are not decoration -- the first fundamental form is the metric
// tensor that the surface mesher in Part G.2 needs in order to generate
// well-shaped elements. Meshing a face by running a plain 2D Delaunay in
// (u,v) produces triangles that are well-shaped *in parameter space* and
// can be arbitrarily distorted in 3D, because the parameterization is not
// an isometry. Refining under the induced metric instead is what makes
// the elements right, and that metric is E, F, G below.
//
// In C the ten families are one tagged union, CadSurface, and every
// operation dispatches on its kind. The derived families own what they
// are built from: an extrusion, revolution or ruled surface owns its
// curves (heap CadCurve3s), an offset owns its base surface, and
// cad_surface_free releases the lot.

typedef enum CadSurfaceKind {
    CAD_SURFACE_PLANE,
    CAD_SURFACE_CYLINDER,
    CAD_SURFACE_CONE,
    CAD_SURFACE_SPHERE,
    CAD_SURFACE_TORUS,
    CAD_SURFACE_NURBS,
    CAD_SURFACE_EXTRUSION,
    CAD_SURFACE_REVOLUTION,
    CAD_SURFACE_RULED,
    CAD_SURFACE_OFFSET,
} CadSurfaceKind;

// ---------------------------------------------------------------------
// Analytic surfaces
// ---------------------------------------------------------------------

// S(u,v) = origin + u*x_axis + v*y_axis, over a rectangular domain.
typedef struct CadPlaneSurface {
    CadVec3 origin, x_axis, y_axis;
    double u_lo, u_hi, v_lo, v_hi;
} CadPlaneSurface;

// S(u,v) = origin + r*(cos(u)*x + sin(u)*y) + v*axis. u is the angle, v
// the height -- the convention STEP's CYLINDRICAL_SURFACE uses, so an
// imported cylinder needs no reparameterization.
typedef struct CadCylinderSurface {
    CadVec3 origin, x_axis, y_axis, axis;
    double radius;
    double u_lo, u_hi, v_lo, v_hi;
} CadCylinderSurface;

// S(u,v) = apex + v*(cos(half_angle)*axis) + v*sin(half_angle)*(cos u * x
// + sin u * y), i.e. v is distance along the axis from the apex. The
// apex (v = 0) is a genuine singular point where the normal is undefined,
// and the domain is allowed to include it -- rejecting it would make a
// full cone unrepresentable.
typedef struct CadConeSurface {
    CadVec3 apex, x_axis, y_axis, axis;
    double half_angle;
    double u_lo, u_hi, v_lo, v_hi;
} CadConeSurface;

// S(u,v) = center + r*(cos(v)*(cos(u)*x + sin(u)*y) + sin(v)*axis), with
// u the longitude and v the latitude in [-pi/2, pi/2]. Both poles are
// singular, same as the cone's apex.
typedef struct CadSphereSurface {
    CadVec3 center, x_axis, y_axis, axis;
    double radius;
    double u_lo, u_hi, v_lo, v_hi;
} CadSphereSurface;

// A torus of major radius R about `axis` and minor radius r. u runs
// around the axis, v around the tube. Unlike the sphere and cone this one
// has no singular point as long as r < R.
typedef struct CadTorusSurface {
    CadVec3 center, x_axis, y_axis, axis;
    double major, minor;
    double u_lo, u_hi, v_lo, v_hi;
} CadTorusSurface;

// ---------------------------------------------------------------------
// NURBS surface
// ---------------------------------------------------------------------

typedef struct CadNurbsSurface {
    int degree_u, degree_v;
    int count_u, count_v;
    CadDoubles knots_u, knots_v;
    CadVec4s control;  // count_u * count_v, row-major in u (cad_nurbs_surface_index)
} CadNurbsSurface;

// ---------------------------------------------------------------------
// Derived surfaces (Part A.4)
// ---------------------------------------------------------------------

struct CadSurface;

// A profile curve swept along a straight direction. S(u,v) = C(u) + v*d.
typedef struct CadExtrusionSurface {
    CadCurve3 *profile;  // owned
    CadVec3 direction;
    double v_lo, v_hi;
} CadExtrusionSurface;

// A profile curve revolved about an axis. u is the profile parameter and
// v the rotation angle.
typedef struct CadRevolutionSurface {
    CadCurve3 *profile;  // owned
    CadVec3 axis_origin, axis_direction;
    double v_lo, v_hi;
} CadRevolutionSurface;

// The straight-line interpolation between two curves. The two-section
// loft, and the simplest surface that is not a primitive.
typedef struct CadRuledSurface {
    CadCurve3 *first, *second;  // owned
} CadRuledSurface;

// An offset of another surface along its own normal. Evaluated lazily:
// an offset surface self-intersects wherever the offset distance exceeds
// the local radius of curvature, and resolving that needs trimming, which
// is Part E.4's job and not representable here. What this type does is
// evaluate correctly wherever the offset is well-defined, and report
// where it is not.
typedef struct CadOffsetSurface {
    struct CadSurface *base;  // owned
    double distance;
} CadOffsetSurface;

typedef struct CadSurface {
    CadSurfaceKind kind;
    union {
        CadPlaneSurface plane;
        CadCylinderSurface cylinder;
        CadConeSurface cone;
        CadSphereSurface sphere;
        CadTorusSurface torus;
        CadNurbsSurface nurbs;
        CadExtrusionSurface extrusion;
        CadRevolutionSurface revolution;
        CadRuledSurface ruled;
        CadOffsetSurface offset;
    } as;
} CadSurface;

// --- Construction ---------------------------------------------------------
// The analytic constructors orthonormalize the frame they are given (the
// plane keeps x; the quadrics keep the axis and project x onto it).

CadSurface cad_plane_surface_make(CadVec3 origin, CadVec3 x_axis, CadVec3 y_axis, double u_lo, double u_hi,
                                  double v_lo, double v_hi);
CadSurface cad_cylinder_surface_make(CadVec3 origin, CadVec3 x_axis, CadVec3 axis, double radius, double u_lo,
                                     double u_hi, double v_lo, double v_hi);
CadSurface cad_cone_surface_make(CadVec3 apex, CadVec3 x_axis, CadVec3 axis, double half_angle, double u_lo,
                                 double u_hi, double v_lo, double v_hi);
CadSurface cad_sphere_surface_make(CadVec3 center, double radius, CadVec3 x_axis, CadVec3 axis, double u_lo,
                                   double u_hi, double v_lo, double v_hi);
CadSurface cad_torus_surface_make(CadVec3 center, CadVec3 x_axis, CadVec3 axis, double major_radius,
                                  double minor_radius, double u_lo, double u_hi, double v_lo, double v_hi);
bool cad_nurbs_surface_create(int degree_u, int degree_v, const double *knots_u, size_t knot_count_u,
                              const double *knots_v, size_t knot_count_v, const CadVec4 *control,
                              size_t control_count, int count_u, int count_v, CadSurface *out, Str *error);
/** @brief Takes ownership of `profile` (heap, or NULL). */
CadSurface cad_extrusion_surface_make(CadCurve3 *profile, CadVec3 direction, double v_lo, double v_hi);
/** @brief Takes ownership of `profile`; the axis direction is normalized. */
CadSurface cad_revolution_surface_make(CadCurve3 *profile, CadVec3 axis_origin, CadVec3 axis_direction, double v_lo,
                                       double v_hi);
CadSurface cad_ruled_surface_make(CadCurve3 *first, CadCurve3 *second);
CadSurface cad_offset_surface_make(CadSurface *base, double distance);
/** @brief A heap copy of `c` (or NULL for NULL), for the derived surfaces to own. */
CadCurve3 *cad_curve3_new_copy(const CadCurve3 *c);
void cad_surface_free(CadSurface *s);
/** @brief A deep copy (the C++ Clone). Assigns: `dst` must already hold a surface
 *  (zeroed is fine), because what it held is freed. */
void cad_surface_copy(CadSurface *dst, const CadSurface *src);

// --- The interface ----------------------------------------------------------

void cad_surface_domain(const CadSurface *s, double *u_lo, double *u_hi, double *v_lo, double *v_hi);
CadVec3 cad_surface_point(const CadSurface *s, double u, double v);
// Partial derivatives up to total order `max_derivative`, indexed
// out[k * (max_derivative+1) + l] = the (k in u, l in v) partial. out[0][0] is the point.
void cad_surface_derivatives(const CadSurface *s, double u, double v, int max_derivative, CadVec3s *out);
CadBox3 cad_surface_bounds(const CadSurface *s);
void cad_surface_transform(CadSurface *s, const CadMat4 *transform);
// The exact NURBS form. As with curves the *shape* is exact for every
// analytic family; the parameterization inside a span is not
// preserved for anything built on a conic (see Curve3::ToNurbs for
// why that is inherent rather than a defect).
bool cad_surface_to_nurbs(const CadSurface *s, int *out_degree_u, int *out_degree_v, CadDoubles *out_knots_u,
                          CadDoubles *out_knots_v, CadVec4s *out_control, int *out_count_u, int *out_count_v);
// Whether the surface closes on itself in each direction -- a
// cylinder in u, a torus in both. The topology in Part B needs this
// to know where a face has a seam rather than a boundary.
bool cad_surface_is_closed_u(const CadSurface *s, const CadTolerance *tolerance);
bool cad_surface_is_closed_v(const CadSurface *s, const CadTolerance *tolerance);

// --- Derived quantities -------------------------------------------

// The unit normal, from the cross product of the two tangents. Zero
// at a degenerate point (a sphere's pole, a cone's apex), which is a
// real feature of those surfaces rather than an error -- callers
// near a pole must handle it, and Part B.2's p-curve construction is
// where that first matters.
CadVec3 cad_surface_normal(const CadSurface *s, double u, double v);
// The first fundamental form: E = Su.Su, F = Su.Sv, G = Sv.Sv. The
// metric induced on parameter space by the embedding -- see this
// file's header for why the mesher needs it.
void cad_surface_first_fundamental_form(const CadSurface *s, double u, double v, double *e, double *f, double *g);
// The second fundamental form: L = Suu.n, M = Suv.n, N = Svv.n.
//
// Note the sign convention, because differential geometry texts are
// split on it and the difference is invisible until something like an
// offset silently folds the wrong way: with the *outward* normal this
// convention makes a convex surface's curvatures negative. A sphere
// of radius r oriented outward has principal curvatures -1/r, mean
// curvature -1/r, and Gaussian curvature +1/r^2 (positive, since the
// two signs multiply). Callers that want the "radius of curvature"
// want 1/|k|.
void cad_surface_second_fundamental_form(const CadSurface *s, double u, double v, double *l, double *m, double *n);
// Gaussian and mean curvature, from the two forms. The curvature-
// driven sizing field in Part G.1 reads these: a face gets smaller
// elements where it bends faster, and "faster" means these.
double cad_surface_gaussian_curvature(const CadSurface *s, double u, double v);
double cad_surface_mean_curvature(const CadSurface *s, double u, double v);
// The two principal curvatures, sorted so |k1| >= |k2|. The larger in
// magnitude is what bounds the element size.
void cad_surface_principal_curvatures(const CadSurface *s, double u, double v, double *k1, double *k2);
// Surface area over the whole domain, by quadrature of the area
// element sqrt(EG - F^2). Analytic surfaces override this where a
// closed form exists.
double cad_surface_area(const CadSurface *s, double tolerance);

// --- Point inversion (Part A.5) ------------------------------------

// The closest point on the surface to `point`. Same two-stage shape
// as Curve3::ClosestPoint and for the same reason -- a coarse grid
// locates the basin, then Newton refines -- but the Newton step here
// is a 2x2 solve rather than a scalar division, since both parameters
// move together.
bool cad_surface_closest_point(const CadSurface *s, CadVec3 point, double *out_u, double *out_v, CadVec3 *out_point,
                               const CadTolerance *tolerance, int sample_count);
bool cad_surface_contains_point(const CadSurface *s, CadVec3 point, double *out_u, double *out_v,
                                const CadTolerance *tolerance);
// An isoparametric curve, as a NURBS. The bridge from surface
// questions to curve questions that tessellation and the marching in
// Part C.3 both take.
//
// `fixed_value` is in the surface's *NURBS* parameterization, which
// shares the surface's domain and agrees with the surface's own
// parameter at every span boundary but not strictly inside a span --
// the same inherent mismatch Curve3::ToNurbs describes. Extracting at
// v = 1.1 on a torus therefore lands at a true angle of about 1.086.
// The curve is exactly on the surface either way; it is the label on
// the parameter that differs.
//
// Callers that need an isocurve at a specific *surface* parameter
// should extract at a span boundary (where the two agree exactly), or
// invert with ClosestPoint. Tessellation and marching, the two
// consumers this exists for, care only that the curve is on the
// surface and that consecutive extractions sweep it monotonically --
// both of which hold.
bool cad_surface_iso_curve(const CadSurface *s, bool fix_u, double fixed_value, CadCurve3 *out);

// --- Family-specific ----------------------------------------------------------

// Signed distance from the plane -- positive on the normal's side.
double cad_plane_surface_signed_distance(const CadSurface *s, CadVec3 point);
// True where the offset is degenerate -- the offset distance has
// reached the local radius of curvature and the surface folds. Part
// E.4 trims these regions away; this reports them.
bool cad_offset_surface_is_degenerate_at(const CadSurface *s, double u, double v);
bool cad_nurbs_surface_insert_knot(CadSurface *s, bool in_u, double value, int multiplicity);

// ---------------------------------------------------------------------
// Construction operations (Part A.4)
//
// Unlike the types above, these are *operations* that produce a
// NurbsSurface rather than surface kinds of their own. That is how they
// are used -- nobody wants a "loft surface" that has to re-run the
// skinning algorithm on every evaluation -- and it keeps the evaluation
// path in this file finite.
// ---------------------------------------------------------------------

// Skins a surface through a sequence of section curves. The sections are
// made compatible first (raised to a common degree and a merged knot
// vector), which is the step that makes lofting through curves of
// different shapes work at all.
// `sections` may hold NULLs (reported as unconvertible); `out` is written
// only on success.
bool cad_loft_surface(const CadCurve3 *const *sections, size_t section_count, int degree_v,
                      CadParameterization parameterization, CadSurface *out, Str *error);
// Sweeps a profile along a spine curve.
//
// The frame is rotation-minimizing (the double-reflection method), not
// Frenet. That matters: the Frenet frame is undefined wherever the spine
// is momentarily straight, and it spins through 180 degrees at an
// inflection, so a Frenet sweep along an S-curve twists the profile
// visibly. A rotation-minimizing frame is defined everywhere the tangent
// is and carries no such twist.
bool cad_sweep_surface(const CadCurve3 *profile, const CadCurve3 *spine, int sample_count, CadSurface *out,
                       Str *error);

typedef struct CadFrame {
    double parameter;
    CadVec3 origin, tangent, normal, binormal;
} CadFrame;

typedef struct CadFrames {
    CadFrame *items;
    size_t len, cap;
} CadFrames;

// The rotation-minimizing frames along a curve, sampled at the given
// parameters. Exposed because the sweep is not the only thing that wants
// them -- Part E.2's swept features and Part J.2's tube rendering do too.
void cad_rotation_minimizing_frames(const CadCurve3 *curve, const double *parameters, size_t count,
                                    CadVec3 initial_normal, CadFrames *out);

#endif  // MEP_CAD_SURFACE_H
