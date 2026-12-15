#ifndef MEP_CAD_CURVE_H
#define MEP_CAD_CURVE_H

#include "cad_math.h"
#include "cad_nurbs.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Curve geometry (plans/CAD_FEM_PLAN.md Parts A.1, A.2 and A.5): one
// interface, four implementations, and the point-inversion every other
// part of the kernel leans on.
//
// The analytic curves stay first-class rather than being converted to
// NURBS on sight, which is a decision worth stating plainly because the
// opposite is tempting: a kernel that represents everything as a NURBS
// has one evaluation path and one intersection routine instead of many.
// It also has no idea that two of its curves are circles. Concretely,
// that costs three things this kernel is not willing to give up:
//
//   * Exact intersections. Line/line, line/circle and circle/circle have
//     closed-form answers. Fed to a general NURBS intersector they become
//     iterative searches that are slower and, near tangency, less
//     reliable -- and Part C.2's whole argument is that the analytic
//     cases are the common ones.
//   * Lossless interchange. A STEP file that came in carrying a CIRCLE
//     should go out carrying a CIRCLE, not a rational quadratic
//     approximation of one. Downstream CAM and inspection software reads
//     that distinction.
//   * Honest reporting. "This edge is a circular arc of radius 5" is
//     something a user asks for, and reconstructing it from control
//     points afterwards is both lossy and unnecessary.
//
// Every analytic curve can still produce its exact NURBS form on demand
// (ToNurbs), which is what lofting, offsetting and STEP export use.
//
// In C the four families are one tagged union, CadCurve3, and every
// operation dispatches on its kind: the set is closed, so a switch is the
// whole of the virtual table.

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CadCurveKind { CAD_CURVE_LINE, CAD_CURVE_CIRCLE, CAD_CURVE_ELLIPSE, CAD_CURVE_NURBS } CadCurveKind;

// A bounded straight segment. Parameterized by arc length when
// `direction` is a unit vector, which the constructor does not require --
// a caller building a line from two points wants the parameter to run
// 0..1, and forcing unit speed would make that awkward.
typedef struct CadLine3 {
    CadVec3 origin, direction;
    double lo, hi;
} CadLine3;

// A circular arc, parameterized by angle in radians. The frame is stored
// as an explicit orthonormal pair rather than as a normal alone, because
// the x axis is what fixes where the parameter's zero lies -- and an arc
// that loses that has lost its start point.
typedef struct CadCircle3 {
    CadVec3 center, x_axis, y_axis;
    double radius, start, end;
} CadCircle3;

// An elliptical arc. Same frame convention as Circle3, with the two radii
// along the stored axes.
typedef struct CadEllipse3 {
    CadVec3 center, x_axis, y_axis;
    double major, minor, start, end;
} CadEllipse3;

// ---------------------------------------------------------------------
// NURBS curve
// ---------------------------------------------------------------------
typedef struct CadNurbsCurve3 {
    int degree;
    CadDoubles knots;
    CadVec4s control;
} CadNurbsCurve3;

typedef struct CadCurve3 {
    CadCurveKind kind;
    union {
        CadLine3 line;
        CadCircle3 circle;
        CadEllipse3 ellipse;
        CadNurbsCurve3 nurbs;
    } as;
} CadCurve3;

// --- Construction (a NURBS curve owns its arrays: cad_curve3_free) -------

CadCurve3 cad_line3_make(CadVec3 origin, CadVec3 direction, double lo, double hi);
CadCurve3 cad_line3_from_points(CadVec3 a, CadVec3 b);
/** @brief The arc; the axes are orthonormalized (x kept) rather than trusted. */
CadCurve3 cad_circle3_make(CadVec3 center, CadVec3 x_axis, CadVec3 y_axis, double radius, double start_angle,
                           double end_angle);
// A full circle in the plane with the given normal, with the x axis
// chosen arbitrarily but deterministically.
CadCurve3 cad_circle3_from_center_normal_radius(CadVec3 center, CadVec3 normal, double radius);
// The circle through three non-collinear points. Returns false if they
// are collinear (or coincident) -- a real, common case when fitting,
// not an error.
bool cad_circle3_from_three_points(CadVec3 a, CadVec3 b, CadVec3 c, CadCurve3 *out, const CadTolerance *tolerance);
CadCurve3 cad_ellipse3_make(CadVec3 center, CadVec3 x_axis, CadVec3 y_axis, double major_radius, double minor_radius,
                            double start_angle, double end_angle);
// Returns false (leaving the object empty) if the knot vector does not
// match the degree and control point count -- see ValidateKnotVector.
bool cad_nurbs_curve3_create(int degree, const double *knots, size_t knot_count, const CadVec4 *control,
                             size_t control_count, CadCurve3 *out, Str *error);
// Convenience for the non-rational case.
bool cad_nurbs_curve3_create_from_points(int degree, const double *knots, size_t knot_count, const CadVec3 *control,
                                         size_t control_count, CadCurve3 *out, Str *error);
// Interpolation and approximation, wrapping cad_nurbs.h's fitting.
bool cad_nurbs_curve3_interpolate(const CadVec3 *points, size_t count, int degree, CadParameterization parameterization,
                                  CadCurve3 *out);
bool cad_nurbs_curve3_approximate(const CadVec3 *points, size_t count, int degree, int control_point_count,
                                  CadParameterization parameterization, CadCurve3 *out);
void cad_curve3_free(CadCurve3 *c);
/** @brief A deep copy (the C++ Clone). Assigns: `dst` must already hold a curve
 *  (zeroed is fine), because what it held is freed. */
void cad_curve3_copy(CadCurve3 *dst, const CadCurve3 *src);

// --- The interface ------------------------------------------------------

// The parameter interval this curve is defined over. Analytic curves
// carry a real interval (an arc is a circle plus an angle range), so
// this is not always [0,1] and callers must not assume it is.
void cad_curve3_domain(const CadCurve3 *c, double *lo, double *hi);
CadVec3 cad_curve3_point(const CadCurve3 *c, double u);
// Derivatives 0..max_derivative at `u`, so a caller that needs the
// point and the tangent and the curvature pays for one evaluation
// rather than three. Orders above what the curve can support come
// back as zero rather than as an error.
void cad_curve3_derivatives(const CadCurve3 *c, double u, int max_derivative, CadVec3s *out);
// A bound on the curve, not necessarily a tight one. Analytic curves
// return an exact box; a NURBS returns its control polygon's box,
// which contains the curve by the convex hull property and is usually
// somewhat larger. Callers that need tightness subdivide.
CadBox3 cad_curve3_bounds(const CadCurve3 *c);
bool cad_curve3_is_closed(const CadCurve3 *c, const CadTolerance *tolerance);
void cad_curve3_transform(CadCurve3 *c, const CadMat4 *transform);
// The exact NURBS representation. Every curve here has one -- that is
// what makes NURBS the lingua franca -- and for the analytic families
// the *shape* is exact, not approximate: a NURBS circle passes through
// radius r to machine precision, not to a fitting tolerance.
//
// What is NOT preserved, and this matters enough to state plainly
// because it is invisible until it bites: the parameterization inside
// a span. The conversion preserves the domain [lo, hi], both
// endpoints, and every internal span boundary exactly -- but a
// rational quadratic traverses its arc non-uniformly in its own
// parameter, so for a half-circle the NURBS at the parameter meaning
// "22.5 degrees" is actually at 21.6 degrees. This is not a defect to
// be fixed: no NURBS can be parameterized by arc angle, since that
// would need transcendental basis functions, and the standard
// construction trades parameterization for exactness of shape.
//
// The consequence for callers: never assume curve.Point(u) equals
// nurbs.Point(u) away from a span boundary. Where a genuine parameter
// correspondence is needed -- constructing the p-curve of an edge on
// a face (Part B.2) is the case that will care -- invert one against
// the other with ClosestPoint rather than pairing parameters.
bool cad_curve3_to_nurbs(const CadCurve3 *c, int *out_degree, CadDoubles *out_knots, CadVec4s *out_control);
// Reverses the direction of travel in place: the curve traces the
// same point set in the opposite order, so the old start point is the
// new end point.
//
// The domain is NOT guaranteed to be preserved, and callers must
// re-read Domain() afterwards. Line3, Circle3 and NurbsCurve3 do keep
// it; Ellipse3 cannot, because a reversed elliptical arc has no
// canonical representation over the original parameter range (see
// Ellipse3::Reverse for the algebra). Promising domain preservation
// in the interface would mean either a lie or an ellipse that silently
// changes shape, so the interface promises the weaker, true thing.
void cad_curve3_reverse(CadCurve3 *c);

// Unit tangent. Zero-length at a cusp or a stationary point, which
// callers test for rather than being protected from -- a curve that
// genuinely has a cusp is not an error.
CadVec3 cad_curve3_tangent(const CadCurve3 *c, double u);
// |C' x C''| / |C'|^3. Zero on a straight curve; 1/r on a circle of
// radius r.
double cad_curve3_curvature(const CadCurve3 *c, double u);
// The principal normal: the unit vector in the osculating plane
// pointing toward the centre of curvature. Zero where curvature is.
CadVec3 cad_curve3_normal(const CadCurve3 *c, double u);
// Arc length over [from, to], by adaptive quadrature of |C'(u)|.
// Line and Circle override this with their closed forms -- not
// primarily for speed, but because quadrature of a constant is exact
// anyway and the closed form says so without a tolerance argument.
double cad_curve3_length_between(const CadCurve3 *c, double from, double to, double tolerance);
double cad_curve3_length(const CadCurve3 *c, double tolerance);

// --- Point inversion (Part A.5) ------------------------------------

// The closest point on the curve to `point`. Returns false only if the
// curve is degenerate; otherwise it always produces *a* local minimum,
// and `out_u` is clamped to the domain.
//
// Two-stage, and both stages are necessary. A coarse sampling locates
// the right basin -- a bare Newton started at the domain midpoint
// converges to whichever local minimum it happens to find, and a curve
// that loops back on itself has several. Newton then refines, solving
// C'(u).(C(u) - P) = 0, which is the condition that the residual
// vector is perpendicular to the tangent.
//
// `sample_count` controls the coarse stage. The default is generous
// because the failure it prevents (converging to the wrong branch) is
// silent, whereas its cost is a few dozen evaluations.
bool cad_curve3_closest_point(const CadCurve3 *c, CadVec3 point, double *out_u, CadVec3 *out_point,
                              const CadTolerance *tolerance, int sample_count);
// Whether `point` lies on the curve to within tolerance, and where.
bool cad_curve3_contains_point(const CadCurve3 *c, CadVec3 point, double *out_u, const CadTolerance *tolerance);
// Parameters at which the curve's smoothness drops -- the interior
// knot values for a NURBS, empty for the analytic families, which are
// analytic everywhere. Tessellate seeds its subdivision here so that
// a kink is never straddled by a single segment: recursive halving
// alone can step right over one if it happens to land near a
// midpoint, and the result is a visibly cut corner.
void cad_curve3_natural_breaks(const CadCurve3 *c, CadDoubles *out);
// Samples the curve adaptively so that the polyline through the
// samples is within `chord_tolerance` of the true curve, and no
// segment turns by more than `angle_tolerance` radians. The
// tessellation primitive everything visual is built on, and the
// seeding step for the intersection code in Part C.
void cad_curve3_tessellate(const CadCurve3 *c, CadDoubles *out_parameters, CadVec3s *out_points,
                           double chord_tolerance, double angle_tolerance, int max_samples);

// --- NURBS-only -----------------------------------------------------------

bool cad_nurbs_curve3_is_rational(const CadCurve3 *c, const CadTolerance *tolerance);
// Shape-preserving edits, forwarding to cad_nurbs.h.
bool cad_nurbs_curve3_insert_knot(CadCurve3 *c, double u, int multiplicity);
int cad_nurbs_curve3_remove_knot(CadCurve3 *c, double u, int times, double tolerance);
bool cad_nurbs_curve3_elevate_degree(CadCurve3 *c, int times);
/** @brief Splits into two new curves (left/right must be freed); false leaves them untouched. */
bool cad_nurbs_curve3_split(const CadCurve3 *c, double u, CadCurve3 *left, CadCurve3 *right);

// Builds the exact NURBS form of any curve and returns it as a
// NurbsCurve3 -- the conversion every caller that wants one uniform
// representation goes through.
bool cad_curve3_to_nurbs_curve(const CadCurve3 *c, CadCurve3 *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The class hierarchy stays (callers hold unique_ptr<Curve3>, dynamic_cast
// to the families and copy them by value); each class keeps its HEAD
// members, and every operation runs in C on a CadCurve3 view of them.
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

namespace cad {

enum class CurveKind { Line, Circle, Ellipse, Nurbs };

namespace curve_detail {
inline std::vector<Vec3d> Take3(CadVec3s &d) { return nurbs_detail::Take3(d); }
}  // namespace curve_detail

class Curve3;
// The C++ object for a C curve (a copy; the C curve is unchanged).
inline std::unique_ptr<Curve3> CurveFromC(const CadCurve3 &c);

class Curve3 {
public:
    virtual ~Curve3() = default;

    virtual CurveKind Kind() const = 0;
    virtual std::unique_ptr<Curve3> Clone() const = 0;

    virtual void Domain(double *lo, double *hi) const {
        const CadCurve3 v = View();
        cad_curve3_domain(&v, lo, hi);
    }
    virtual Vec3d Point(double u) const {
        const CadCurve3 v = View();
        return FromC(cad_curve3_point(&v, u));
    }
    virtual void Derivatives(double u, int max_derivative, std::vector<Vec3d> *out) const {
        const CadCurve3 v = View();
        CadVec3s d = {nullptr, 0, 0};
        cad_curve3_derivatives(&v, u, max_derivative, &d);
        *out = curve_detail::Take3(d);
    }
    virtual Box3d Bounds() const {
        const CadCurve3 v = View();
        return FromC(cad_curve3_bounds(&v));
    }
    virtual bool IsClosed(const Tolerance &tolerance = {}) const {
        const CadCurve3 v = View();
        const CadTolerance t = ToC(tolerance);
        return cad_curve3_is_closed(&v, &t);
    }
    virtual void Transform(const Mat4d &transform) {
        const CadMat4 m = ToC(transform);
        Mutate([&m](CadCurve3 *c) { cad_curve3_transform(c, &m); });
    }
    virtual bool ToNurbs(int *out_degree, std::vector<double> *out_knots, std::vector<Vec4d> *out_control) const {
        const CadCurve3 v = View();
        nurbs_detail::KnotsAndControl io(out_knots, out_control);
        return cad_curve3_to_nurbs(&v, out_degree, &io.k, &io.c);
    }
    virtual void Reverse() {
        Mutate([](CadCurve3 *c) { cad_curve3_reverse(c); });
    }

    Vec3d Tangent(double u) const {
        const CadCurve3 v = View();
        return FromC(cad_curve3_tangent(&v, u));
    }
    double Curvature(double u) const {
        const CadCurve3 v = View();
        return cad_curve3_curvature(&v, u);
    }
    Vec3d Normal(double u) const {
        const CadCurve3 v = View();
        return FromC(cad_curve3_normal(&v, u));
    }
    virtual double Length(double from, double to, double tolerance = 1e-10) const {
        const CadCurve3 v = View();
        return cad_curve3_length_between(&v, from, to, tolerance);
    }
    double Length(double tolerance = 1e-10) const {
        const CadCurve3 v = View();
        return cad_curve3_length(&v, tolerance);
    }
    bool ClosestPoint(const Vec3d &point, double *out_u, Vec3d *out_point = nullptr, const Tolerance &tolerance = {},
                      int sample_count = 64) const {
        const CadCurve3 v = View();
        const CadTolerance t = ToC(tolerance);
        CadVec3 p;
        const bool ok = cad_curve3_closest_point(&v, ToC(point), out_u, out_point != nullptr ? &p : nullptr, &t,
                                                 sample_count);
        if (ok && out_point != nullptr) *out_point = FromC(p);
        return ok;
    }
    bool ContainsPoint(const Vec3d &point, double *out_u = nullptr, const Tolerance &tolerance = {}) const {
        const CadCurve3 v = View();
        const CadTolerance t = ToC(tolerance);
        return cad_curve3_contains_point(&v, ToC(point), out_u, &t);
    }
    virtual std::vector<double> NaturalBreaks() const {
        const CadCurve3 v = View();
        CadDoubles d = CAD_DOUBLES_INIT;
        cad_curve3_natural_breaks(&v, &d);
        return nurbs_detail::TakeD(d);
    }
    void Tessellate(std::vector<double> *out_parameters, std::vector<Vec3d> *out_points, double chord_tolerance = 1e-3,
                    double angle_tolerance = 0.2, int max_samples = 10000) const {
        const CadCurve3 v = View();
        CadDoubles params = CAD_DOUBLES_INIT;
        CadVec3s points = {nullptr, 0, 0};
        cad_curve3_tessellate(&v, &params, &points, chord_tolerance, angle_tolerance, max_samples);
        *out_parameters = nurbs_detail::TakeD(params);
        *out_points = curve_detail::Take3(points);
    }

    // A C view of this curve: valid while it lives and is unchanged.
    virtual CadCurve3 View() const = 0;

protected:
    friend std::unique_ptr<Curve3> CurveFromC(const CadCurve3 &c);
    // Takes a C curve's state into this object.
    virtual void Assign(const CadCurve3 &c) = 0;
    template <class F>
    void Mutate(F f) {
        const CadCurve3 v = View();
        CadCurve3 owned;
        owned.kind = CAD_CURVE_LINE;
        owned.as.line = CadLine3{};
        cad_curve3_copy(&owned, &v);
        f(&owned);
        Assign(owned);
        cad_curve3_free(&owned);
    }
};

class Line3 : public Curve3 {
public:
    Line3() = default;
    Line3(const Vec3d &origin, const Vec3d &direction, double lo = 0.0, double hi = 1.0)
        : origin_(origin), direction_(direction), lo_(lo), hi_(hi) {}
    static Line3 FromPoints(const Vec3d &a, const Vec3d &b) {
        Line3 l;
        l.Assign(cad_line3_from_points(ToC(a), ToC(b)));
        return l;
    }
    const Vec3d &Origin() const { return origin_; }
    const Vec3d &Direction() const { return direction_; }
    CurveKind Kind() const override { return CurveKind::Line; }
    std::unique_ptr<Curve3> Clone() const override { return std::make_unique<Line3>(*this); }
    using Curve3::Length;
    CadCurve3 View() const override {
        CadCurve3 c;
        c.kind = CAD_CURVE_LINE;
        c.as.line = CadLine3{ToC(origin_), ToC(direction_), lo_, hi_};
        return c;
    }

protected:
    void Assign(const CadCurve3 &c) override {
        origin_ = FromC(c.as.line.origin);
        direction_ = FromC(c.as.line.direction);
        lo_ = c.as.line.lo;
        hi_ = c.as.line.hi;
    }

private:
    Vec3d origin_;
    Vec3d direction_{1.0, 0.0, 0.0};
    double lo_ = 0.0;
    double hi_ = 1.0;
};

class Circle3 : public Curve3 {
public:
    Circle3() = default;
    Circle3(const Vec3d &center, const Vec3d &x_axis, const Vec3d &y_axis, double radius, double start_angle = 0.0,
            double end_angle = kTwoPi) {
        Assign(cad_circle3_make(ToC(center), ToC(x_axis), ToC(y_axis), radius, start_angle, end_angle));
    }
    static Circle3 FromCenterNormalRadius(const Vec3d &center, const Vec3d &normal, double radius) {
        Circle3 c;
        c.Assign(cad_circle3_from_center_normal_radius(ToC(center), ToC(normal), radius));
        return c;
    }
    static bool FromThreePoints(const Vec3d &a, const Vec3d &b, const Vec3d &c, Circle3 *out,
                                const Tolerance &tolerance = {}) {
        const CadTolerance t = ToC(tolerance);
        CadCurve3 made;
        if (!cad_circle3_from_three_points(ToC(a), ToC(b), ToC(c), &made, &t)) return false;
        out->Assign(made);
        return true;
    }
    const Vec3d &Center() const { return center_; }
    double Radius() const { return radius_; }
    Vec3d PlaneNormal() const { return x_axis_.Cross(y_axis_); }
    const Vec3d &XAxis() const { return x_axis_; }
    const Vec3d &YAxis() const { return y_axis_; }
    CurveKind Kind() const override { return CurveKind::Circle; }
    std::unique_ptr<Curve3> Clone() const override { return std::make_unique<Circle3>(*this); }
    using Curve3::Length;
    CadCurve3 View() const override {
        CadCurve3 c;
        c.kind = CAD_CURVE_CIRCLE;
        c.as.circle = CadCircle3{ToC(center_), ToC(x_axis_), ToC(y_axis_), radius_, start_, end_};
        return c;
    }

protected:
    void Assign(const CadCurve3 &c) override {
        center_ = FromC(c.as.circle.center);
        x_axis_ = FromC(c.as.circle.x_axis);
        y_axis_ = FromC(c.as.circle.y_axis);
        radius_ = c.as.circle.radius;
        start_ = c.as.circle.start;
        end_ = c.as.circle.end;
    }

private:
    Vec3d center_;
    Vec3d x_axis_{1.0, 0.0, 0.0};
    Vec3d y_axis_{0.0, 1.0, 0.0};
    double radius_ = 1.0;
    double start_ = 0.0;
    double end_ = kTwoPi;
};

class Ellipse3 : public Curve3 {
public:
    Ellipse3() = default;
    Ellipse3(const Vec3d &center, const Vec3d &x_axis, const Vec3d &y_axis, double major_radius, double minor_radius,
             double start_angle = 0.0, double end_angle = kTwoPi) {
        Assign(cad_ellipse3_make(ToC(center), ToC(x_axis), ToC(y_axis), major_radius, minor_radius, start_angle,
                                 end_angle));
    }
    const Vec3d &Center() const { return center_; }
    double MajorRadius() const { return major_; }
    double MinorRadius() const { return minor_; }
    Vec3d PlaneNormal() const { return x_axis_.Cross(y_axis_); }
    const Vec3d &XAxis() const { return x_axis_; }
    const Vec3d &YAxis() const { return y_axis_; }
    CurveKind Kind() const override { return CurveKind::Ellipse; }
    std::unique_ptr<Curve3> Clone() const override { return std::make_unique<Ellipse3>(*this); }
    CadCurve3 View() const override {
        CadCurve3 c;
        c.kind = CAD_CURVE_ELLIPSE;
        c.as.ellipse = CadEllipse3{ToC(center_), ToC(x_axis_), ToC(y_axis_), major_, minor_, start_, end_};
        return c;
    }

protected:
    void Assign(const CadCurve3 &c) override {
        center_ = FromC(c.as.ellipse.center);
        x_axis_ = FromC(c.as.ellipse.x_axis);
        y_axis_ = FromC(c.as.ellipse.y_axis);
        major_ = c.as.ellipse.major;
        minor_ = c.as.ellipse.minor;
        start_ = c.as.ellipse.start;
        end_ = c.as.ellipse.end;
    }

private:
    Vec3d center_;
    Vec3d x_axis_{1.0, 0.0, 0.0};
    Vec3d y_axis_{0.0, 1.0, 0.0};
    double major_ = 1.0;
    double minor_ = 1.0;
    double start_ = 0.0;
    double end_ = kTwoPi;
};

class NurbsCurve3 : public Curve3 {
public:
    NurbsCurve3() = default;

    static bool Create(int degree, const std::vector<double> &knots, const std::vector<Vec4d> &control,
                       NurbsCurve3 *out, std::string *error) {
        return Made(
            [&](CadCurve3 *c, Str *e) {
                return cad_nurbs_curve3_create(degree, knots.data(), knots.size(), nurbs_detail::C(control),
                                               control.size(), c, e);
            },
            out, error);
    }
    static bool CreateFromPoints(int degree, const std::vector<double> &knots, const std::vector<Vec3d> &control,
                                 NurbsCurve3 *out, std::string *error) {
        return Made(
            [&](CadCurve3 *c, Str *e) {
                return cad_nurbs_curve3_create_from_points(degree, knots.data(), knots.size(), nurbs_detail::C(control),
                                                           control.size(), c, e);
            },
            out, error);
    }
    static bool Interpolate(const std::vector<Vec3d> &points, int degree, Parameterization parameterization,
                            NurbsCurve3 *out) {
        return Made(
            [&](CadCurve3 *c, Str *) {
                return cad_nurbs_curve3_interpolate(nurbs_detail::C(points), points.size(), degree,
                                                    nurbs_detail::ToC(parameterization), c);
            },
            out, nullptr);
    }
    static bool Approximate(const std::vector<Vec3d> &points, int degree, int control_point_count,
                            Parameterization parameterization, NurbsCurve3 *out) {
        return Made(
            [&](CadCurve3 *c, Str *) {
                return cad_nurbs_curve3_approximate(nurbs_detail::C(points), points.size(), degree,
                                                    control_point_count, nurbs_detail::ToC(parameterization), c);
            },
            out, nullptr);
    }

    int Degree() const { return degree_; }
    const std::vector<double> &Knots() const { return knots_; }
    const std::vector<Vec4d> &Control() const { return control_; }
    bool IsRational(const Tolerance &tolerance = {}) const {
        const CadCurve3 v = View();
        const CadTolerance t = ToC(tolerance);
        return cad_nurbs_curve3_is_rational(&v, &t);
    }

    CurveKind Kind() const override { return CurveKind::Nurbs; }
    std::unique_ptr<Curve3> Clone() const override { return std::make_unique<NurbsCurve3>(*this); }

    bool InsertKnot(double u, int multiplicity = 1) {
        bool ok = false;
        Mutate([&](CadCurve3 *c) { ok = cad_nurbs_curve3_insert_knot(c, u, multiplicity); });
        return ok;
    }
    int RemoveKnot(double u, int times, double tolerance) {
        int removed = 0;
        Mutate([&](CadCurve3 *c) { removed = cad_nurbs_curve3_remove_knot(c, u, times, tolerance); });
        return removed;
    }
    bool ElevateDegree(int times) {
        bool ok = false;
        Mutate([&](CadCurve3 *c) { ok = cad_nurbs_curve3_elevate_degree(c, times); });
        return ok;
    }
    bool Split(double u, NurbsCurve3 *left, NurbsCurve3 *right) const {
        const CadCurve3 v = View();
        CadCurve3 l, r;
        if (!cad_nurbs_curve3_split(&v, u, &l, &r)) return false;
        left->Assign(l);
        right->Assign(r);
        cad_curve3_free(&l);
        cad_curve3_free(&r);
        return true;
    }

    CadCurve3 View() const override {
        CadCurve3 c;
        c.kind = CAD_CURVE_NURBS;
        c.as.nurbs.degree = degree_;
        c.as.nurbs.knots = CadDoubles{const_cast<double *>(knots_.data()), knots_.size(), knots_.size()};
        c.as.nurbs.control = CadVec4s{const_cast<CadVec4 *>(nurbs_detail::C(control_)), control_.size(), control_.size()};
        return c;
    }

protected:
    void Assign(const CadCurve3 &c) override {
        degree_ = c.as.nurbs.degree;
        knots_.assign(c.as.nurbs.knots.items, c.as.nurbs.knots.items + c.as.nurbs.knots.len);
        control_.clear();
        for (std::size_t i = 0; i < c.as.nurbs.control.len; ++i) control_.push_back(FromC(c.as.nurbs.control.items[i]));
    }

private:
    friend bool CurveToNurbs(const Curve3 &curve, NurbsCurve3 *out);
    template <class F>
    static bool Made(F make, NurbsCurve3 *out, std::string *error) {
        CadCurve3 c;
        Str e = STR_INIT;
        const bool ok = make(&c, &e);
        if (ok) {
            out->Assign(c);
            cad_curve3_free(&c);
        } else if (error != nullptr) {
            *error = mepc::to_std(e);
        }
        str_free(&e);
        return ok;
    }

    int degree_ = 3;
    std::vector<double> knots_;
    std::vector<Vec4d> control_;
};

inline bool CurveToNurbs(const Curve3 &curve, NurbsCurve3 *out) {
    const CadCurve3 v = curve.View();
    CadCurve3 c;
    if (!cad_curve3_to_nurbs_curve(&v, &c)) return false;
    out->Assign(c);
    cad_curve3_free(&c);
    return true;
}

inline std::unique_ptr<Curve3> CurveFromC(const CadCurve3 &c) {
    std::unique_ptr<Curve3> out;
    switch (c.kind) {
        case CAD_CURVE_LINE: out = std::make_unique<Line3>(); break;
        case CAD_CURVE_CIRCLE: out = std::make_unique<Circle3>(); break;
        case CAD_CURVE_ELLIPSE: out = std::make_unique<Ellipse3>(); break;
        case CAD_CURVE_NURBS: out = std::make_unique<NurbsCurve3>(); break;
    }
    if (out) out->Assign(c);
    return out;
}

}  // namespace cad
#endif

#endif  // MEP_CAD_CURVE_H
