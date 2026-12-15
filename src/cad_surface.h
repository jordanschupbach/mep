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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The class hierarchy stays (callers hold unique_ptr<Surface>, dynamic_cast
// to the families, copy them, and read members by reference); each class
// keeps its HEAD members and runs every operation in C on a CadSurface
// view of them. A derived surface's view points its children at views of
// its own child objects, held in a ViewScratch for the length of the call.
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

namespace cad {

enum class SurfaceKind { Plane, Cylinder, Cone, Sphere, Torus, Nurbs, Extrusion, Revolution, Ruled, Offset };

// Storage for the views of a surface's children during one call: two
// curves and a nested surface per level, allocated only for an offset of
// an offset.
struct SurfaceViewScratch {
    CadCurve3 curves[2];
    CadSurface surface;
    std::unique_ptr<SurfaceViewScratch> next;
    SurfaceViewScratch *Next() {
        if (!next) next = std::make_unique<SurfaceViewScratch>();
        return next.get();
    }
};

class Surface;
// The C++ object for a C surface (a copy; the C surface is unchanged).
inline std::unique_ptr<Surface> SurfaceFromC(const CadSurface &s);

namespace surface_detail {
inline void TakeDerivatives(CadVec3s &flat, int max_derivative, std::vector<std::vector<Vec3d>> *out) {
    const std::size_t side = static_cast<std::size_t>(max_derivative + 1);
    out->assign(side, std::vector<Vec3d>(side, Vec3d{}));
    for (std::size_t k = 0; k < side; ++k)
        for (std::size_t l = 0; l < side; ++l) (*out)[k][l] = FromC(flat.items[k * side + l]);
    std::free(flat.items);
}
}  // namespace surface_detail

class Surface {
public:
    virtual ~Surface() = default;

    virtual SurfaceKind Kind() const = 0;
    virtual std::unique_ptr<Surface> Clone() const = 0;

    virtual void Domain(double *u_lo, double *u_hi, double *v_lo, double *v_hi) const {
        SurfaceViewScratch s;
        const CadSurface v = View(&s);
        cad_surface_domain(&v, u_lo, u_hi, v_lo, v_hi);
    }
    virtual Vec3d Point(double u, double v) const {
        SurfaceViewScratch s;
        const CadSurface w = View(&s);
        return FromC(cad_surface_point(&w, u, v));
    }
    virtual void Derivatives(double u, double v, int max_derivative, std::vector<std::vector<Vec3d>> *out) const {
        SurfaceViewScratch s;
        const CadSurface w = View(&s);
        CadVec3s flat = {nullptr, 0, 0};
        cad_surface_derivatives(&w, u, v, max_derivative, &flat);
        surface_detail::TakeDerivatives(flat, max_derivative, out);
    }
    virtual Box3d Bounds() const {
        SurfaceViewScratch s;
        const CadSurface v = View(&s);
        return FromC(cad_surface_bounds(&v));
    }
    virtual void Transform(const Mat4d &transform) {
        const CadMat4 m = ToC(transform);
        Mutate([&m](CadSurface *c) { cad_surface_transform(c, &m); });
    }
    virtual bool ToNurbs(int *out_degree_u, int *out_degree_v, std::vector<double> *out_knots_u,
                         std::vector<double> *out_knots_v, std::vector<Vec4d> *out_control, int *out_count_u,
                         int *out_count_v) const {
        SurfaceViewScratch s;
        const CadSurface v = View(&s);
        CadDoubles kv = nurbs_detail::GiveD(*out_knots_v);
        bool ok = false;
        {
            nurbs_detail::KnotsAndControl io(out_knots_u, out_control);
            ok = cad_surface_to_nurbs(&v, out_degree_u, out_degree_v, &io.k, &kv, &io.c, out_count_u, out_count_v);
        }
        *out_knots_v = nurbs_detail::TakeD(kv);
        return ok;
    }
    virtual bool IsClosedU(const Tolerance &tolerance = {}) const {
        SurfaceViewScratch s;
        const CadSurface v = View(&s);
        const CadTolerance t = ToC(tolerance);
        return cad_surface_is_closed_u(&v, &t);
    }
    virtual bool IsClosedV(const Tolerance &tolerance = {}) const {
        SurfaceViewScratch s;
        const CadSurface v = View(&s);
        const CadTolerance t = ToC(tolerance);
        return cad_surface_is_closed_v(&v, &t);
    }

    Vec3d Normal(double u, double v) const {
        SurfaceViewScratch s;
        const CadSurface w = View(&s);
        return FromC(cad_surface_normal(&w, u, v));
    }
    void FirstFundamentalForm(double u, double v, double *e, double *f, double *g) const {
        SurfaceViewScratch s;
        const CadSurface w = View(&s);
        cad_surface_first_fundamental_form(&w, u, v, e, f, g);
    }
    void SecondFundamentalForm(double u, double v, double *l, double *m, double *n) const {
        SurfaceViewScratch s;
        const CadSurface w = View(&s);
        cad_surface_second_fundamental_form(&w, u, v, l, m, n);
    }
    double GaussianCurvature(double u, double v) const {
        SurfaceViewScratch s;
        const CadSurface w = View(&s);
        return cad_surface_gaussian_curvature(&w, u, v);
    }
    double MeanCurvature(double u, double v) const {
        SurfaceViewScratch s;
        const CadSurface w = View(&s);
        return cad_surface_mean_curvature(&w, u, v);
    }
    void PrincipalCurvatures(double u, double v, double *k1, double *k2) const {
        SurfaceViewScratch s;
        const CadSurface w = View(&s);
        cad_surface_principal_curvatures(&w, u, v, k1, k2);
    }
    virtual double Area(double tolerance = 1e-8) const {
        SurfaceViewScratch s;
        const CadSurface v = View(&s);
        return cad_surface_area(&v, tolerance);
    }
    bool ClosestPoint(const Vec3d &point, double *out_u, double *out_v, Vec3d *out_point = nullptr,
                      const Tolerance &tolerance = {}, int sample_count = 24) const {
        SurfaceViewScratch s;
        const CadSurface v = View(&s);
        const CadTolerance t = ToC(tolerance);
        CadVec3 p;
        const bool ok = cad_surface_closest_point(&v, ToC(point), out_u, out_v, out_point != nullptr ? &p : nullptr,
                                                  &t, sample_count);
        if (ok && out_point != nullptr) *out_point = FromC(p);
        return ok;
    }
    bool ContainsPoint(const Vec3d &point, double *out_u = nullptr, double *out_v = nullptr,
                       const Tolerance &tolerance = {}) const {
        SurfaceViewScratch s;
        const CadSurface v = View(&s);
        const CadTolerance t = ToC(tolerance);
        return cad_surface_contains_point(&v, ToC(point), out_u, out_v, &t);
    }
    bool IsoCurve(bool fix_u, double fixed_value, NurbsCurve3 *out) const {
        SurfaceViewScratch s;
        const CadSurface v = View(&s);
        CadCurve3 c;
        if (!cad_surface_iso_curve(&v, fix_u, fixed_value, &c)) return false;
        std::unique_ptr<Curve3> made = CurveFromC(c);
        cad_curve3_free(&c);
        *out = *static_cast<NurbsCurve3 *>(made.get());
        return true;
    }

    // A C view of this surface, its children's views kept in `scratch`:
    // valid while both live and this surface is unchanged.
    virtual CadSurface View(SurfaceViewScratch *scratch) const = 0;

protected:
    friend std::unique_ptr<Surface> SurfaceFromC(const CadSurface &s);
    // Takes a C surface's state into this object (deep: children are copied).
    virtual void Assign(const CadSurface &c) = 0;
    template <class F>
    void Mutate(F f) {
        SurfaceViewScratch s;
        const CadSurface v = View(&s);
        CadSurface owned;
        owned.kind = CAD_SURFACE_PLANE;
        cad_surface_copy(&owned, &v);
        f(&owned);
        Assign(owned);
        cad_surface_free(&owned);
    }
};

class PlaneSurface : public Surface {
public:
    PlaneSurface() = default;
    PlaneSurface(const Vec3d &origin, const Vec3d &x_axis, const Vec3d &y_axis, double u_lo = -1.0,
                 double u_hi = 1.0, double v_lo = -1.0, double v_hi = 1.0) {
        Assign(cad_plane_surface_make(ToC(origin), ToC(x_axis), ToC(y_axis), u_lo, u_hi, v_lo, v_hi));
    }
    const Vec3d &Origin() const { return origin_; }
    Vec3d PlaneNormal() const { return x_axis_.Cross(y_axis_); }
    double SignedDistance(const Vec3d &point) const {
        const CadSurface v = View(nullptr);
        return cad_plane_surface_signed_distance(&v, ToC(point));
    }
    SurfaceKind Kind() const override { return SurfaceKind::Plane; }
    std::unique_ptr<Surface> Clone() const override { return std::make_unique<PlaneSurface>(*this); }
    CadSurface View(SurfaceViewScratch *) const override {
        CadSurface c;
        c.kind = CAD_SURFACE_PLANE;
        c.as.plane = CadPlaneSurface{ToC(origin_), ToC(x_axis_), ToC(y_axis_), u_lo_, u_hi_, v_lo_, v_hi_};
        return c;
    }

protected:
    void Assign(const CadSurface &c) override {
        const CadPlaneSurface &p = c.as.plane;
        origin_ = FromC(p.origin);
        x_axis_ = FromC(p.x_axis);
        y_axis_ = FromC(p.y_axis);
        u_lo_ = p.u_lo;
        u_hi_ = p.u_hi;
        v_lo_ = p.v_lo;
        v_hi_ = p.v_hi;
    }

private:
    Vec3d origin_;
    Vec3d x_axis_{1.0, 0.0, 0.0};
    Vec3d y_axis_{0.0, 1.0, 0.0};
    double u_lo_ = -1.0, u_hi_ = 1.0, v_lo_ = -1.0, v_hi_ = 1.0;
};


class CylinderSurface : public Surface {
public:
    CylinderSurface() = default;
    CylinderSurface(const Vec3d &origin, const Vec3d &x_axis, const Vec3d &axis, double radius, double u_lo = 0.0,
                    double u_hi = kTwoPi, double v_lo = 0.0, double v_hi = 1.0) {
        Assign(cad_cylinder_surface_make(ToC(origin), ToC(x_axis), ToC(axis), radius, u_lo, u_hi, v_lo, v_hi));
    }
    double Radius() const { return radius_; }
    const Vec3d &Axis() const { return axis_; }
    const Vec3d &Origin() const { return origin_; }
    SurfaceKind Kind() const override { return SurfaceKind::Cylinder; }
    std::unique_ptr<Surface> Clone() const override { return std::make_unique<CylinderSurface>(*this); }
    CadSurface View(SurfaceViewScratch *) const override {
        CadSurface c;
        c.kind = CAD_SURFACE_CYLINDER;
        c.as.cylinder = CadCylinderSurface{ToC(origin_), ToC(x_axis_), ToC(y_axis_), ToC(axis_), radius_,
                                           u_lo_, u_hi_, v_lo_, v_hi_};
        return c;
    }

protected:
    void Assign(const CadSurface &c) override {
        const CadCylinderSurface &p = c.as.cylinder;
        origin_ = FromC(p.origin);
        x_axis_ = FromC(p.x_axis);
        y_axis_ = FromC(p.y_axis);
        axis_ = FromC(p.axis);
        radius_ = p.radius;
        u_lo_ = p.u_lo;
        u_hi_ = p.u_hi;
        v_lo_ = p.v_lo;
        v_hi_ = p.v_hi;
    }

private:
    Vec3d origin_;
    Vec3d x_axis_{1.0, 0.0, 0.0};
    Vec3d y_axis_{0.0, 1.0, 0.0};
    Vec3d axis_{0.0, 0.0, 1.0};
    double radius_ = 1.0;
    double u_lo_ = 0.0, u_hi_ = kTwoPi, v_lo_ = 0.0, v_hi_ = 1.0;
};

class ConeSurface : public Surface {
public:
    ConeSurface() = default;
    ConeSurface(const Vec3d &apex, const Vec3d &x_axis, const Vec3d &axis, double half_angle, double u_lo = 0.0,
                double u_hi = kTwoPi, double v_lo = 0.0, double v_hi = 1.0) {
        Assign(cad_cone_surface_make(ToC(apex), ToC(x_axis), ToC(axis), half_angle, u_lo, u_hi, v_lo, v_hi));
    }
    double HalfAngle() const { return half_angle_; }
    const Vec3d &Apex() const { return apex_; }
    const Vec3d &Axis() const { return axis_; }
    SurfaceKind Kind() const override { return SurfaceKind::Cone; }
    std::unique_ptr<Surface> Clone() const override { return std::make_unique<ConeSurface>(*this); }
    CadSurface View(SurfaceViewScratch *) const override {
        CadSurface c;
        c.kind = CAD_SURFACE_CONE;
        c.as.cone = CadConeSurface{ToC(apex_), ToC(x_axis_), ToC(y_axis_), ToC(axis_), half_angle_,
                                   u_lo_, u_hi_, v_lo_, v_hi_};
        return c;
    }

protected:
    void Assign(const CadSurface &c) override {
        const CadConeSurface &p = c.as.cone;
        apex_ = FromC(p.apex);
        x_axis_ = FromC(p.x_axis);
        y_axis_ = FromC(p.y_axis);
        axis_ = FromC(p.axis);
        half_angle_ = p.half_angle;
        u_lo_ = p.u_lo;
        u_hi_ = p.u_hi;
        v_lo_ = p.v_lo;
        v_hi_ = p.v_hi;
    }

private:
    Vec3d apex_;
    Vec3d x_axis_{1.0, 0.0, 0.0};
    Vec3d y_axis_{0.0, 1.0, 0.0};
    Vec3d axis_{0.0, 0.0, 1.0};
    double half_angle_ = 0.5;
    double u_lo_ = 0.0, u_hi_ = kTwoPi, v_lo_ = 0.0, v_hi_ = 1.0;
};

class SphereSurface : public Surface {
public:
    SphereSurface() = default;
    SphereSurface(const Vec3d &center, double radius, const Vec3d &x_axis = Vec3d{1, 0, 0},
                  const Vec3d &axis = Vec3d{0, 0, 1}, double u_lo = 0.0, double u_hi = kTwoPi,
                  double v_lo = -kHalfPi, double v_hi = kHalfPi) {
        Assign(cad_sphere_surface_make(ToC(center), radius, ToC(x_axis), ToC(axis), u_lo, u_hi, v_lo, v_hi));
    }
    const Vec3d &Center() const { return center_; }
    double Radius() const { return radius_; }
    const Vec3d &Axis() const { return axis_; }
    SurfaceKind Kind() const override { return SurfaceKind::Sphere; }
    std::unique_ptr<Surface> Clone() const override { return std::make_unique<SphereSurface>(*this); }
    CadSurface View(SurfaceViewScratch *) const override {
        CadSurface c;
        c.kind = CAD_SURFACE_SPHERE;
        c.as.sphere = CadSphereSurface{ToC(center_), ToC(x_axis_), ToC(y_axis_), ToC(axis_), radius_,
                                       u_lo_, u_hi_, v_lo_, v_hi_};
        return c;
    }

protected:
    void Assign(const CadSurface &c) override {
        const CadSphereSurface &p = c.as.sphere;
        center_ = FromC(p.center);
        x_axis_ = FromC(p.x_axis);
        y_axis_ = FromC(p.y_axis);
        axis_ = FromC(p.axis);
        radius_ = p.radius;
        u_lo_ = p.u_lo;
        u_hi_ = p.u_hi;
        v_lo_ = p.v_lo;
        v_hi_ = p.v_hi;
    }

private:
    Vec3d center_;
    Vec3d x_axis_{1.0, 0.0, 0.0};
    Vec3d y_axis_{0.0, 1.0, 0.0};
    Vec3d axis_{0.0, 0.0, 1.0};
    double radius_ = 1.0;
    double u_lo_ = 0.0, u_hi_ = kTwoPi, v_lo_ = -kHalfPi, v_hi_ = kHalfPi;
};

class TorusSurface : public Surface {
public:
    TorusSurface() = default;
    TorusSurface(const Vec3d &center, const Vec3d &x_axis, const Vec3d &axis, double major_radius,
                 double minor_radius, double u_lo = 0.0, double u_hi = kTwoPi, double v_lo = 0.0,
                 double v_hi = kTwoPi) {
        Assign(cad_torus_surface_make(ToC(center), ToC(x_axis), ToC(axis), major_radius, minor_radius, u_lo, u_hi,
                                      v_lo, v_hi));
    }
    double MajorRadius() const { return major_; }
    double MinorRadius() const { return minor_; }
    const Vec3d &Center() const { return center_; }
    const Vec3d &Axis() const { return axis_; }
    SurfaceKind Kind() const override { return SurfaceKind::Torus; }
    std::unique_ptr<Surface> Clone() const override { return std::make_unique<TorusSurface>(*this); }
    CadSurface View(SurfaceViewScratch *) const override {
        CadSurface c;
        c.kind = CAD_SURFACE_TORUS;
        c.as.torus = CadTorusSurface{ToC(center_), ToC(x_axis_), ToC(y_axis_), ToC(axis_), major_, minor_,
                                     u_lo_, u_hi_, v_lo_, v_hi_};
        return c;
    }

protected:
    void Assign(const CadSurface &c) override {
        const CadTorusSurface &p = c.as.torus;
        center_ = FromC(p.center);
        x_axis_ = FromC(p.x_axis);
        y_axis_ = FromC(p.y_axis);
        axis_ = FromC(p.axis);
        major_ = p.major;
        minor_ = p.minor;
        u_lo_ = p.u_lo;
        u_hi_ = p.u_hi;
        v_lo_ = p.v_lo;
        v_hi_ = p.v_hi;
    }

private:
    Vec3d center_;
    Vec3d x_axis_{1.0, 0.0, 0.0};
    Vec3d y_axis_{0.0, 1.0, 0.0};
    Vec3d axis_{0.0, 0.0, 1.0};
    double major_ = 2.0;
    double minor_ = 0.5;
    double u_lo_ = 0.0, u_hi_ = kTwoPi, v_lo_ = 0.0, v_hi_ = kTwoPi;
};

class NurbsSurface : public Surface {
public:
    NurbsSurface() = default;
    static bool Create(int degree_u, int degree_v, const std::vector<double> &knots_u,
                       const std::vector<double> &knots_v, const std::vector<Vec4d> &control, int count_u,
                       int count_v, NurbsSurface *out, std::string *error) {
        CadSurface made;
        Str e = STR_INIT;
        const bool ok =
            cad_nurbs_surface_create(degree_u, degree_v, knots_u.data(), knots_u.size(), knots_v.data(),
                                     knots_v.size(), nurbs_detail::C(control), control.size(), count_u, count_v, &made, &e);
        if (ok) {
            out->Assign(made);
            cad_surface_free(&made);
        } else {
            *error = mepc::to_std(e);
        }
        str_free(&e);
        return ok;
    }
    int DegreeU() const { return degree_u_; }
    int DegreeV() const { return degree_v_; }
    int CountU() const { return count_u_; }
    int CountV() const { return count_v_; }
    const std::vector<double> &KnotsU() const { return knots_u_; }
    const std::vector<double> &KnotsV() const { return knots_v_; }
    const std::vector<Vec4d> &Control() const { return control_; }
    SurfaceKind Kind() const override { return SurfaceKind::Nurbs; }
    std::unique_ptr<Surface> Clone() const override { return std::make_unique<NurbsSurface>(*this); }
    bool InsertKnot(bool in_u, double value, int multiplicity = 1) {
        bool ok = false;
        Mutate([&](CadSurface *c) { ok = cad_nurbs_surface_insert_knot(c, in_u, value, multiplicity); });
        return ok;
    }
    CadSurface View(SurfaceViewScratch *) const override {
        CadSurface c;
        c.kind = CAD_SURFACE_NURBS;
        CadNurbsSurface &n = c.as.nurbs;
        n.degree_u = degree_u_;
        n.degree_v = degree_v_;
        n.count_u = count_u_;
        n.count_v = count_v_;
        n.knots_u = CadDoubles{const_cast<double *>(knots_u_.data()), knots_u_.size(), knots_u_.size()};
        n.knots_v = CadDoubles{const_cast<double *>(knots_v_.data()), knots_v_.size(), knots_v_.size()};
        n.control = CadVec4s{const_cast<CadVec4 *>(nurbs_detail::C(control_)), control_.size(), control_.size()};
        return c;
    }

protected:
    void Assign(const CadSurface &c) override {
        const CadNurbsSurface &n = c.as.nurbs;
        degree_u_ = n.degree_u;
        degree_v_ = n.degree_v;
        count_u_ = n.count_u;
        count_v_ = n.count_v;
        knots_u_.assign(n.knots_u.items, n.knots_u.items + n.knots_u.len);
        knots_v_.assign(n.knots_v.items, n.knots_v.items + n.knots_v.len);
        control_.clear();
        for (std::size_t i = 0; i < n.control.len; ++i) control_.push_back(FromC(n.control.items[i]));
    }

private:
    friend bool LoftSurface(const std::vector<const Curve3 *> &, int, Parameterization, NurbsSurface *,
                            std::string *);
    friend bool SweepSurface(const Curve3 &, const Curve3 &, int, NurbsSurface *, std::string *);
    int degree_u_ = 3;
    int degree_v_ = 3;
    int count_u_ = 0;
    int count_v_ = 0;
    std::vector<double> knots_u_;
    std::vector<double> knots_v_;
    std::vector<Vec4d> control_;
};

namespace surface_detail {
inline std::unique_ptr<Curve3> CloneOrNull(const std::unique_ptr<Curve3> &c) { return c ? c->Clone() : nullptr; }
inline CadCurve3 *ViewInto(const std::unique_ptr<Curve3> &c, CadCurve3 *slot) {
    if (!c) return nullptr;
    *slot = c->View();
    return slot;
}
inline std::unique_ptr<Curve3> FromCOrNull(const CadCurve3 *c) { return c ? CurveFromC(*c) : nullptr; }
}  // namespace surface_detail

class ExtrusionSurface : public Surface {
public:
    ExtrusionSurface() = default;
    ExtrusionSurface(std::unique_ptr<Curve3> profile, const Vec3d &direction, double v_lo = 0.0, double v_hi = 1.0)
        : profile_(std::move(profile)), direction_(direction), v_lo_(v_lo), v_hi_(v_hi) {}
    ExtrusionSurface(const ExtrusionSurface &other)
        : Surface(), profile_(surface_detail::CloneOrNull(other.profile_)), direction_(other.direction_),
          v_lo_(other.v_lo_), v_hi_(other.v_hi_) {}
    ExtrusionSurface &operator=(const ExtrusionSurface &other) {
        if (this != &other) {
            profile_ = surface_detail::CloneOrNull(other.profile_);
            direction_ = other.direction_;
            v_lo_ = other.v_lo_;
            v_hi_ = other.v_hi_;
        }
        return *this;
    }
    SurfaceKind Kind() const override { return SurfaceKind::Extrusion; }
    std::unique_ptr<Surface> Clone() const override { return std::make_unique<ExtrusionSurface>(*this); }
    CadSurface View(SurfaceViewScratch *s) const override {
        CadSurface c;
        c.kind = CAD_SURFACE_EXTRUSION;
        c.as.extrusion = CadExtrusionSurface{surface_detail::ViewInto(profile_, &s->curves[0]), ToC(direction_), v_lo_,
                                             v_hi_};
        return c;
    }

protected:
    void Assign(const CadSurface &c) override {
        profile_ = surface_detail::FromCOrNull(c.as.extrusion.profile);
        direction_ = FromC(c.as.extrusion.direction);
        v_lo_ = c.as.extrusion.v_lo;
        v_hi_ = c.as.extrusion.v_hi;
    }

private:
    std::unique_ptr<Curve3> profile_;
    Vec3d direction_{0.0, 0.0, 1.0};
    double v_lo_ = 0.0, v_hi_ = 1.0;
};

class RevolutionSurface : public Surface {
public:
    RevolutionSurface() = default;
    RevolutionSurface(std::unique_ptr<Curve3> profile, const Vec3d &axis_origin, const Vec3d &axis_direction,
                      double v_lo = 0.0, double v_hi = kTwoPi)
        : profile_(std::move(profile)), axis_origin_(axis_origin), axis_direction_(axis_direction.Normalized()),
          v_lo_(v_lo), v_hi_(v_hi) {}
    RevolutionSurface(const RevolutionSurface &other)
        : Surface(), profile_(surface_detail::CloneOrNull(other.profile_)), axis_origin_(other.axis_origin_),
          axis_direction_(other.axis_direction_), v_lo_(other.v_lo_), v_hi_(other.v_hi_) {}
    RevolutionSurface &operator=(const RevolutionSurface &other) {
        if (this != &other) {
            profile_ = surface_detail::CloneOrNull(other.profile_);
            axis_origin_ = other.axis_origin_;
            axis_direction_ = other.axis_direction_;
            v_lo_ = other.v_lo_;
            v_hi_ = other.v_hi_;
        }
        return *this;
    }
    SurfaceKind Kind() const override { return SurfaceKind::Revolution; }
    std::unique_ptr<Surface> Clone() const override { return std::make_unique<RevolutionSurface>(*this); }
    CadSurface View(SurfaceViewScratch *s) const override {
        CadSurface c;
        c.kind = CAD_SURFACE_REVOLUTION;
        c.as.revolution = CadRevolutionSurface{surface_detail::ViewInto(profile_, &s->curves[0]), ToC(axis_origin_),
                                               ToC(axis_direction_), v_lo_, v_hi_};
        return c;
    }

protected:
    void Assign(const CadSurface &c) override {
        const CadRevolutionSurface &r = c.as.revolution;
        profile_ = surface_detail::FromCOrNull(r.profile);
        axis_origin_ = FromC(r.axis_origin);
        axis_direction_ = FromC(r.axis_direction);
        v_lo_ = r.v_lo;
        v_hi_ = r.v_hi;
    }

private:
    std::unique_ptr<Curve3> profile_;
    Vec3d axis_origin_;
    Vec3d axis_direction_{0.0, 0.0, 1.0};
    double v_lo_ = 0.0, v_hi_ = kTwoPi;
};

class RuledSurface : public Surface {
public:
    RuledSurface() = default;
    RuledSurface(std::unique_ptr<Curve3> first, std::unique_ptr<Curve3> second)
        : first_(std::move(first)), second_(std::move(second)) {}
    RuledSurface(const RuledSurface &other)
        : Surface(), first_(surface_detail::CloneOrNull(other.first_)),
          second_(surface_detail::CloneOrNull(other.second_)) {}
    RuledSurface &operator=(const RuledSurface &other) {
        if (this != &other) {
            first_ = surface_detail::CloneOrNull(other.first_);
            second_ = surface_detail::CloneOrNull(other.second_);
        }
        return *this;
    }
    SurfaceKind Kind() const override { return SurfaceKind::Ruled; }
    std::unique_ptr<Surface> Clone() const override { return std::make_unique<RuledSurface>(*this); }
    CadSurface View(SurfaceViewScratch *s) const override {
        CadSurface c;
        c.kind = CAD_SURFACE_RULED;
        c.as.ruled = CadRuledSurface{surface_detail::ViewInto(first_, &s->curves[0]),
                                     surface_detail::ViewInto(second_, &s->curves[1])};
        return c;
    }

protected:
    void Assign(const CadSurface &c) override {
        first_ = surface_detail::FromCOrNull(c.as.ruled.first);
        second_ = surface_detail::FromCOrNull(c.as.ruled.second);
    }

private:
    std::unique_ptr<Curve3> first_;
    std::unique_ptr<Curve3> second_;
};

class OffsetSurface : public Surface {
public:
    OffsetSurface() = default;
    OffsetSurface(std::unique_ptr<Surface> base, double distance) : base_(std::move(base)), distance_(distance) {}
    OffsetSurface(const OffsetSurface &other)
        : Surface(), base_(other.base_ ? other.base_->Clone() : nullptr), distance_(other.distance_) {}
    OffsetSurface &operator=(const OffsetSurface &other) {
        if (this != &other) {
            base_ = other.base_ ? other.base_->Clone() : nullptr;
            distance_ = other.distance_;
        }
        return *this;
    }
    double Distance() const { return distance_; }
    bool IsDegenerateAt(double u, double v) const {
        SurfaceViewScratch s;
        const CadSurface w = View(&s);
        return cad_offset_surface_is_degenerate_at(&w, u, v);
    }
    SurfaceKind Kind() const override { return SurfaceKind::Offset; }
    std::unique_ptr<Surface> Clone() const override { return std::make_unique<OffsetSurface>(*this); }
    CadSurface View(SurfaceViewScratch *s) const override {
        CadSurface c;
        c.kind = CAD_SURFACE_OFFSET;
        CadSurface *base = nullptr;
        if (base_) {
            s->surface = base_->View(s->Next());
            base = &s->surface;
        }
        c.as.offset = CadOffsetSurface{base, distance_};
        return c;
    }

protected:
    void Assign(const CadSurface &c) override {
        base_ = c.as.offset.base ? SurfaceFromC(*c.as.offset.base) : nullptr;
        distance_ = c.as.offset.distance;
    }

private:
    std::unique_ptr<Surface> base_;
    double distance_ = 0.0;
};

inline std::unique_ptr<Surface> SurfaceFromC(const CadSurface &s) {
    std::unique_ptr<Surface> out;
    switch (s.kind) {
        case CAD_SURFACE_PLANE: out = std::make_unique<PlaneSurface>(); break;
        case CAD_SURFACE_CYLINDER: out = std::make_unique<CylinderSurface>(); break;
        case CAD_SURFACE_CONE: out = std::make_unique<ConeSurface>(); break;
        case CAD_SURFACE_SPHERE: out = std::make_unique<SphereSurface>(); break;
        case CAD_SURFACE_TORUS: out = std::make_unique<TorusSurface>(); break;
        case CAD_SURFACE_NURBS: out = std::make_unique<NurbsSurface>(); break;
        case CAD_SURFACE_EXTRUSION: out = std::make_unique<ExtrusionSurface>(); break;
        case CAD_SURFACE_REVOLUTION: out = std::make_unique<RevolutionSurface>(); break;
        case CAD_SURFACE_RULED: out = std::make_unique<RuledSurface>(); break;
        case CAD_SURFACE_OFFSET: out = std::make_unique<OffsetSurface>(); break;
    }
    if (out) out->Assign(s);
    return out;
}

inline bool LoftSurface(const std::vector<const Curve3 *> &sections, int degree_v, Parameterization parameterization,
                        NurbsSurface *out, std::string *error) {
    std::vector<CadCurve3> views(sections.size());
    std::vector<const CadCurve3 *> pointers;
    for (std::size_t i = 0; i < sections.size(); ++i) {
        if (sections[i] != nullptr) views[i] = sections[i]->View();
        pointers.push_back(sections[i] != nullptr ? &views[i] : nullptr);
    }
    CadSurface made;
    Str e = STR_INIT;
    const bool ok = cad_loft_surface(pointers.data(), pointers.size(), degree_v, nurbs_detail::ToC(parameterization),
                                     &made, &e);
    if (ok) {
        out->Assign(made);
        cad_surface_free(&made);
    } else {
        *error = mepc::to_std(e);
    }
    str_free(&e);
    return ok;
}

inline bool SweepSurface(const Curve3 &profile, const Curve3 &spine, int sample_count, NurbsSurface *out,
                         std::string *error) {
    const CadCurve3 p = profile.View(), s = spine.View();
    CadSurface made;
    Str e = STR_INIT;
    const bool ok = cad_sweep_surface(&p, &s, sample_count, &made, &e);
    if (ok) {
        out->Assign(made);
        cad_surface_free(&made);
    } else {
        *error = mepc::to_std(e);
    }
    str_free(&e);
    return ok;
}

struct Frame {
    double parameter = 0.0;
    Vec3d origin;
    Vec3d tangent;
    Vec3d normal;
    Vec3d binormal;
};

inline std::vector<Frame> RotationMinimizingFrames(const Curve3 &curve, const std::vector<double> &parameters,
                                                   const Vec3d &initial_normal = Vec3d{}) {
    const CadCurve3 c = curve.View();
    CadFrames frames = {nullptr, 0, 0};
    cad_rotation_minimizing_frames(&c, parameters.data(), parameters.size(), ToC(initial_normal), &frames);
    std::vector<Frame> out;
    for (std::size_t i = 0; i < frames.len; ++i) {
        const CadFrame &f = frames.items[i];
        out.push_back(Frame{f.parameter, FromC(f.origin), FromC(f.tangent), FromC(f.normal), FromC(f.binormal)});
    }
    std::free(frames.items);
    return out;
}

}  // namespace cad
#endif

#endif  // MEP_CAD_SURFACE_H
