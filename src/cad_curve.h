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

#endif  // MEP_CAD_CURVE_H
