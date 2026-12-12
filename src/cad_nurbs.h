#ifndef MEP_CAD_NURBS_H
#define MEP_CAD_NURBS_H

#include "cad_math.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// The B-spline and NURBS engine (plans/CAD_FEM_PLAN.md Parts A.2 and
// A.3): knot vectors, basis functions, evaluation, the shape-changing
// operations (knot insertion and removal, degree elevation, splitting,
// Bezier decomposition) and fitting.
//
// This file is deliberately *geometry-free*. It knows about knot vectors
// and homogeneous control points and nothing else -- no curve type, no
// surface type, no topology. cad_curve.h and cad_surface.h are the
// geometry; they call in here for the mathematics. Keeping the split
// means the algorithms below can be tested directly against an
// independent implementation of the same recurrence, which is exactly
// what cad_nurbs_test.cpp does, rather than only through the geometry
// that uses them.
//
// The algorithms follow Piegl and Tiller, *The NURBS Book* (2nd edition),
// and each one names the algorithm it implements (A2.1, A5.1 and so on).
// That is not decoration: these are intricate, and being able to check an
// implementation line by line against a published, widely-used reference
// is most of what makes them trustworthy. Where this file departs from
// the book -- and it does, in a few places where the book's pseudocode
// assumes Fortran-style fixed arrays or omits a degenerate case -- the
// departure is called out at the site.
//
// Control points are homogeneous (cad_math.h's Vec4d) throughout. A
// non-rational B-spline is simply the case where every weight is 1, and
// is not given a separate code path: the cost is one division per
// evaluation, and a second set of routines for the polynomial case would
// double the surface area of the most delicate code in the kernel for a
// saving nothing here is close to needing.
#ifdef __cplusplus
extern "C" {
#endif

// Arrays the routines below grow (base/array.h's shape).
typedef struct CadVec4s {
    CadVec4 *items;
    size_t len, cap;
} CadVec4s;

typedef struct CadVec3s {
    CadVec3 *items;
    size_t len, cap;
} CadVec3s;

/** @brief A read-only run of `len` homogeneous points. */
typedef struct CadVec4View {
    const CadVec4 *data;
    size_t len;
} CadVec4View;

// Every knot vector below is (pointer, count); every control polygon is
// (pointer, count) of homogeneous points.

// ---------------------------------------------------------------------
// Knot vectors
// ---------------------------------------------------------------------

// A knot vector is valid when it has exactly control_point_count + degree
// + 1 entries, is non-decreasing, and has no interior knot repeated more
// than `degree` times (a knot of multiplicity degree+1 would split the
// curve into disconnected pieces). Clamped vectors additionally repeat
// the first and last knot degree+1 times, which is what makes the curve
// pass through its end control points.
bool cad_nurbs_validate_knots(const double *knots, size_t knot_count, int degree, int control_point_count,
                              Str *error);

// The clamped uniform knot vector for the given degree and control point
// count: degree+1 zeros, evenly spaced interior knots, degree+1 ones.
// The default when a caller has control points and no opinion about
// parameterization.
void cad_nurbs_clamped_uniform_knots(int degree, int control_point_count, CadDoubles *out);

// True when the knot vector is clamped at both ends.
bool cad_nurbs_is_clamped(const double *knots, size_t knot_count, int degree);

// The parameter range a curve or surface with this knot vector is
// actually defined over: [knots[degree], knots[n]] where n is the control
// point count. Evaluating outside it is meaningless, not merely
// inaccurate, because the basis functions do not sum to one there.
void cad_nurbs_knot_domain(const double *knots, size_t knot_count, int degree, int control_point_count,
                           double *out_lo, double *out_hi);

// The distinct interior knot values and their multiplicities -- the
// curve's own natural subdivision points, which the tessellator and the
// intersector both want (a curve is only C^(degree-multiplicity)
// continuous across one, so it is exactly where a subdivision scheme
// should break).
typedef struct CadKnotSpan {
    double value;
    int multiplicity;
} CadKnotSpan;

typedef struct CadKnotSpans {
    CadKnotSpan *items;
    size_t len, cap;
} CadKnotSpans;

void cad_nurbs_interior_knots(const double *knots, size_t knot_count, int degree, int control_point_count,
                              CadKnotSpans *out);

// ---------------------------------------------------------------------
// Basis functions
// ---------------------------------------------------------------------

// A2.1: the index of the knot span containing `u`, i.e. the i with
// knots[i] <= u < knots[i+1], clamped so that the domain's upper endpoint
// belongs to the last non-empty span rather than falling off the end.
// Returns -1 for a malformed knot vector.
int cad_nurbs_find_span(int degree, const double *knots, size_t knot_count, double u, int control_point_count);

// A2.2: the degree+1 basis functions that are non-zero at `u`, written
// into `out` (which must have room for degree+1). The rest are zero by
// construction and never computed -- which is the whole reason B-splines
// are tractable, and why nothing here ever builds the full basis.
void cad_nurbs_basis(int span, double u, int degree, const double *knots, double *out);

// A2.3: the non-zero basis functions and their derivatives up to
// `max_derivative`. `out` is row-major [derivative][function],
// (max_derivative+1) x (degree+1).
void cad_nurbs_basis_derivatives(int span, double u, int degree, int max_derivative, const double *knots,
                                 CadDoubles *out);

// The value of a single basis function N_{i,p}(u), evaluated by the
// Cox-de Boor recurrence directly. Quadratically slower than
// BasisFunctions above and present for exactly one reason: it is the
// independent implementation the tests check that one against. A bug
// shared between an algorithm and its test is the failure mode that
// matters, and these two share no code at all.
double cad_nurbs_basis_direct(int i, int degree, const double *knots, size_t knot_count, double u);

// ---------------------------------------------------------------------
// Evaluation
// ---------------------------------------------------------------------

// A3.1/A4.1: the homogeneous point on the curve at `u`. Callers wanting a
// Euclidean point project the result (cad_v4_project).
CadVec4 cad_nurbs_curve_point(int degree, const double *knots, size_t knot_count, const CadVec4 *control,
                              size_t control_count, double u);

// A3.2: homogeneous derivatives 0..max_derivative at `u`. Derivatives
// beyond `degree` are identically zero and returned as such.
void cad_nurbs_curve_derivatives(int degree, const double *knots, size_t knot_count, const CadVec4 *control,
                                 size_t control_count, double u, int max_derivative, CadVec4s *out);

// A4.2: turns homogeneous derivatives into Euclidean ones. This is the
// step that is easy to get wrong and impossible to notice: the Euclidean
// derivative of a rational curve is *not* the projection of the
// homogeneous derivative -- the quotient rule brings in every lower-order
// derivative through a binomial sum. Getting it wrong yields a first
// derivative that looks plausible (it points the right way) and a second
// derivative that is silently nonsense, which then shows up as wrong
// curvature in a fillet three parts of the plan later.
void cad_nurbs_rational_derivatives(const CadVec4 *homogeneous, size_t count, int max_derivative, CadVec3s *out);

// ---------------------------------------------------------------------
// Shape-preserving operations
//
// Every operation in this section changes the curve's *representation*
// without changing the curve. That invariant is what the tests check --
// not the resulting control points, which are an implementation detail,
// but that the geometry is unmoved to within round-off.
// ---------------------------------------------------------------------

// A5.1: inserts knot `u` `multiplicity` times. The most fundamental
// operation here -- splitting, Bezier decomposition and the boolean
// imprinting in Part C.4 are all built on it.
bool cad_nurbs_insert_knot(int degree, CadDoubles *knots, CadVec4s *control, double u, int multiplicity);

// A5.4: inserts many knots at once. Materially faster than repeated
// single insertion when refining a whole curve, which the tessellator and
// the intersection marcher both do.
bool cad_nurbs_refine_knots(int degree, CadDoubles *knots, CadVec4s *control, const double *new_knots,
                            size_t new_count);

// A5.8: removes knot `u` up to `times` times, but only while the curve
// stays within `tolerance` of its original shape. Returns how many were
// actually removed, which may be zero -- unlike insertion, removal is not
// always possible, and a caller that assumes it succeeded will silently
// deform its geometry. The tolerance is a real distance in model space.
int cad_nurbs_remove_knot(int degree, CadDoubles *knots, CadVec4s *control, double u, int times, double tolerance);

// A5.9: raises the degree by `times`, leaving the curve unchanged.
// Needed wherever two curves must share a degree before they can be
// combined -- lofting through sections of different degrees (Part A.4),
// and every surface-surface intersection that fits one curve to another.
bool cad_nurbs_elevate_degree(int *degree, CadDoubles *knots, CadVec4s *control, int times);

// Splits the curve at `u` into two curves, each clamped and each covering
// one side of the split. Implemented by inserting `u` to full
// multiplicity and then partitioning -- which is why it cannot fail for a
// `u` strictly inside the domain.
bool cad_nurbs_split_curve(int degree, const double *knots, size_t knot_count, const CadVec4 *control,
                           size_t control_count, double u, CadDoubles *left_knots, CadVec4s *left_control,
                           CadDoubles *right_knots, CadVec4s *right_control);

// Reverses the parameter direction, so the curve traces the same points
// in the opposite order. Needed constantly by the topology in Part B,
// where an edge is used in both directions by the two faces sharing it.
void cad_nurbs_reverse_curve(CadDoubles *knots, CadVec4s *control);

// A5.6: decomposes into Bezier segments -- one set of degree+1 control
// points per segment. The subdivision half of surface-surface
// intersection (Part C.3) works on these, because a Bezier segment's
// control polygon bounds it, which a B-spline's does only loosely.
typedef struct CadBezierSegments {
    int degree;
    // segment_count segments of degree+1 control points each, back to back.
    size_t segment_count;
    CadVec4s points;
    // The parameter interval of the original curve each segment covers,
    // so a hit found on a segment can be mapped back.
    CadDoubles breakpoints;  // segment_count + 1 values
} CadBezierSegments;

void cad_bezier_segments_free(CadBezierSegments *s);
void cad_nurbs_decompose_curve(int degree, const double *knots, size_t knot_count, const CadVec4 *control,
                               size_t control_count, CadBezierSegments *out);

// ---------------------------------------------------------------------
// Fitting
// ---------------------------------------------------------------------

// How sample points are assigned parameter values before fitting. The
// choice visibly changes the resulting curve, and the default is not
// arbitrary: chord length is the usual recommendation, but centripetal
// (Lee's square-root rule) handles sharp turns markedly better, which is
// the case a CAD user notices because it is where an interpolated curve
// otherwise loops or overshoots.
typedef enum CadParameterization {
    CAD_PARAMETERIZATION_UNIFORM,
    CAD_PARAMETERIZATION_CHORD_LENGTH,
    CAD_PARAMETERIZATION_CENTRIPETAL,
} CadParameterization;

void cad_nurbs_compute_parameters(const CadVec3 *points, size_t count, CadParameterization kind, CadDoubles *out);

// A9.1: a curve of the given degree passing exactly through every point.
// Returns false if there are too few points for the degree.
bool cad_nurbs_interpolate_curve(const CadVec3 *points, size_t count, int degree,
                                 CadParameterization parameterization, CadDoubles *out_knots, CadVec4s *out_control);

// The same, with the parameter values supplied rather than derived from
// the points. Needed by surface skinning (LoftSurface), where every
// control-point column must be interpolated against *one shared*
// parameterization -- letting each column compute its own from its own
// point spacing gives each a different knot vector, and the columns then
// cannot be the rows of a single tensor-product grid. `parameters` must
// be strictly increasing and have one entry per point.
bool cad_nurbs_interpolate_curve_with_parameters(const CadVec3 *points, size_t count, int degree,
                                                 const double *parameters, size_t parameter_count,
                                                 CadDoubles *out_knots, CadVec4s *out_control);

// The same again, over homogeneous control points, so that *weights* are
// interpolated along with positions. Skinning a surface through rational
// sections (any section that is a circle or an arc) must go through this
// one: projecting to 3D and interpolating there silently discards the
// weights that make a conic a conic.
bool cad_nurbs_interpolate_homogeneous(const CadVec4 *points, size_t count, int degree, const double *parameters,
                                      size_t parameter_count, CadDoubles *out_knots, CadVec4s *out_control);

// Least-squares approximation with a fixed control point count -- the
// curve passes through the first and last points exactly and near the
// rest. The tool for turning a dense sampled polyline (the output of the
// intersection marcher in Part C.3) back into a compact curve.
// On a failed solve `out_control` may already hold the fixed endpoints
// (as the C++ left it).
bool cad_nurbs_approximate_curve(const CadVec3 *points, size_t count, int degree, int control_point_count,
                                 CadParameterization parameterization, CadDoubles *out_knots, CadVec4s *out_control);

// ---------------------------------------------------------------------
// Surfaces (tensor product)
// ---------------------------------------------------------------------

// Control points for a surface are stored row-major in u: the point at
// (i, j) is control[i * count_v + j], with i indexing u and j indexing v.
// Every surface routine below takes the two counts explicitly rather than
// a 2D container, so the same flat storage works for a NurbsSurface, a
// temporary in a lofting routine and a sub-patch of a decomposition.
size_t cad_nurbs_surface_index(int i, int j, int count_v);

// A3.5/A4.3.
CadVec4 cad_nurbs_surface_point(int degree_u, int degree_v, const double *knots_u, size_t knot_count_u,
                                const double *knots_v, size_t knot_count_v, const CadVec4 *control, int count_u,
                                int count_v, double u, double v);

// A3.6: homogeneous partial derivatives up to total order
// `max_derivative`, written row-major as
// out[k * (max_derivative+1) + l] = the (k in u, l in v) partial.
void cad_nurbs_surface_derivatives(int degree_u, int degree_v, const double *knots_u, size_t knot_count_u,
                                   const double *knots_v, size_t knot_count_v, const CadVec4 *control, int count_u,
                                   int count_v, double u, double v, int max_derivative, CadVec4s *out);

// A4.4: the surface counterpart of RationalDerivatives, with the same
// warning attached -- the binomial correction runs over both indices here.
// `homogeneous` is `row_count` rows of [k][l] partials (rows may be
// short); `out` is (max_derivative+1)^2, row-major.
void cad_nurbs_rational_surface_derivatives(const CadVec4View *homogeneous, size_t row_count, int max_derivative,
                                            CadVec3s *out);

// Extracts an isoparametric curve: the curve traced by holding u (or v)
// fixed. The workhorse of surface tessellation and of the marching
// scheme in Part C.3, and the cheapest way to turn a surface question
// into a curve question.
bool cad_nurbs_surface_iso_curve(int degree_u, int degree_v, const double *knots_u, size_t knot_count_u,
                                 const double *knots_v, size_t knot_count_v, const CadVec4 *control, int count_u,
                                 int count_v, bool fix_u, double fixed_value, int *out_degree, CadDoubles *out_knots,
                                 CadVec4s *out_control);

// Inserts a knot into a surface in one direction, leaving the other
// alone. The surface analogue of InsertKnot, and what trimming and
// splitting a face are built on in Part B.
bool cad_nurbs_insert_knot_surface(int degree_u, int degree_v, CadDoubles *knots_u, CadDoubles *knots_v,
                                   CadVec4s *control, int *count_u, int *count_v, bool in_u, double value,
                                   int multiplicity);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <vector>

#include "base/cxx_shim.h"

namespace cad {

namespace nurbs_detail {
// Vec4d/Vec3d and CadVec4/CadVec3 have one layout, so a vector of them is
// handed to C in place. Copying instead would put a whole control net's
// copy into every curve or surface evaluation -- the kernel's hottest path.
static_assert(std::is_standard_layout_v<Vec4d> && std::is_standard_layout_v<CadVec4> &&
                  sizeof(Vec4d) == sizeof(CadVec4) && offsetof(Vec4d, x) == offsetof(CadVec4, x) &&
                  offsetof(Vec4d, y) == offsetof(CadVec4, y) && offsetof(Vec4d, z) == offsetof(CadVec4, z) &&
                  offsetof(Vec4d, w) == offsetof(CadVec4, w),
              "Vec4d must keep CadVec4's layout");
static_assert(std::is_standard_layout_v<Vec3d> && sizeof(Vec3d) == sizeof(CadVec3) &&
                  offsetof(Vec3d, x) == offsetof(CadVec3, x) && offsetof(Vec3d, y) == offsetof(CadVec3, y) &&
                  offsetof(Vec3d, z) == offsetof(CadVec3, z),
              "Vec3d must keep CadVec3's layout");
inline const CadVec4 *C(const std::vector<Vec4d> &v) { return reinterpret_cast<const CadVec4 *>(v.data()); }
inline const CadVec3 *C(const std::vector<Vec3d> &v) { return reinterpret_cast<const CadVec3 *>(v.data()); }

inline CadDoubles GiveD(const std::vector<double> &v) { return math_detail::Give(v); }
inline std::vector<double> TakeD(CadDoubles &d) { return math_detail::Take(d); }
inline CadVec4s Give4(const std::vector<Vec4d> &v) {
    CadVec4s d{static_cast<CadVec4 *>(std::malloc((v.empty() ? 1 : v.size()) * sizeof(CadVec4))), v.size(),
               v.empty() ? 1 : v.size()};
    for (std::size_t i = 0; i < v.size(); ++i) d.items[i] = ToC(v[i]);
    return d;
}
inline std::vector<Vec4d> Take4(CadVec4s &d) {
    std::vector<Vec4d> v;
    v.reserve(d.len);
    for (std::size_t i = 0; i < d.len; ++i) v.push_back(FromC(d.items[i]));
    std::free(d.items);
    d = CadVec4s{nullptr, 0, 0};
    return v;
}
inline std::vector<Vec3d> Take3(CadVec3s &d) {
    std::vector<Vec3d> v;
    v.reserve(d.len);
    for (std::size_t i = 0; i < d.len; ++i) v.push_back(FromC(d.items[i]));
    std::free(d.items);
    d = CadVec3s{nullptr, 0, 0};
    return v;
}
// An in/out pair: C works on copies, which go back whatever happened (the
// C++ routines that fail part way leave their outputs as they were, and so
// do the C ones).
struct KnotsAndControl {
    std::vector<double> *knots;
    std::vector<Vec4d> *control;
    CadDoubles k;
    CadVec4s c;
    KnotsAndControl(std::vector<double> *kk, std::vector<Vec4d> *cc)
        : knots(kk), control(cc), k(GiveD(*kk)), c(Give4(*cc)) {}
    ~KnotsAndControl() {
        *knots = TakeD(k);
        *control = Take4(c);
    }
    KnotsAndControl(const KnotsAndControl &) = delete;
    KnotsAndControl &operator=(const KnotsAndControl &) = delete;
};
}  // namespace nurbs_detail

inline bool ValidateKnotVector(const std::vector<double> &knots, int degree, int control_point_count,
                               std::string *error) {
    Str e = STR_INIT;
    const bool ok = cad_nurbs_validate_knots(knots.data(), knots.size(), degree, control_point_count, &e);
    if (!ok) *error = mepc::take_std(e);
    else str_free(&e);
    return ok;
}

inline std::vector<double> ClampedUniformKnots(int degree, int control_point_count) {
    CadDoubles out = CAD_DOUBLES_INIT;
    cad_nurbs_clamped_uniform_knots(degree, control_point_count, &out);
    return nurbs_detail::TakeD(out);
}

inline bool IsClamped(const std::vector<double> &knots, int degree) {
    return cad_nurbs_is_clamped(knots.data(), knots.size(), degree);
}

inline void KnotDomain(const std::vector<double> &knots, int degree, int control_point_count, double *out_lo,
                       double *out_hi) {
    cad_nurbs_knot_domain(knots.data(), knots.size(), degree, control_point_count, out_lo, out_hi);
}

struct KnotSpan {
    double value = 0.0;
    int multiplicity = 0;
};

inline std::vector<KnotSpan> InteriorKnots(const std::vector<double> &knots, int degree, int control_point_count) {
    CadKnotSpans spans = {nullptr, 0, 0};
    cad_nurbs_interior_knots(knots.data(), knots.size(), degree, control_point_count, &spans);
    std::vector<KnotSpan> out;
    for (std::size_t i = 0; i < spans.len; ++i) out.push_back(KnotSpan{spans.items[i].value, spans.items[i].multiplicity});
    std::free(spans.items);
    return out;
}

inline int FindSpan(int degree, const std::vector<double> &knots, double u, int control_point_count) {
    return cad_nurbs_find_span(degree, knots.data(), knots.size(), u, control_point_count);
}

inline void BasisFunctions(int span, double u, int degree, const std::vector<double> &knots, double *out) {
    cad_nurbs_basis(span, u, degree, knots.data(), out);
}

inline void BasisFunctionDerivatives(int span, double u, int degree, int max_derivative,
                                     const std::vector<double> &knots, std::vector<std::vector<double>> *out) {
    CadDoubles flat = CAD_DOUBLES_INIT;
    cad_nurbs_basis_derivatives(span, u, degree, max_derivative, knots.data(), &flat);
    const std::size_t cols = static_cast<std::size_t>(degree + 1);
    out->assign(static_cast<std::size_t>(max_derivative + 1), std::vector<double>(cols, 0.0));
    for (std::size_t k = 0; k < out->size(); ++k)
        for (std::size_t j = 0; j < cols; ++j) (*out)[k][j] = flat.items[k * cols + j];
    std::free(flat.items);
}

inline double BasisFunctionDirect(int i, int degree, const std::vector<double> &knots, double u) {
    return cad_nurbs_basis_direct(i, degree, knots.data(), knots.size(), u);
}

inline Vec4d CurvePointHomogeneous(int degree, const std::vector<double> &knots, const std::vector<Vec4d> &control,
                                   double u) {
    return FromC(cad_nurbs_curve_point(degree, knots.data(), knots.size(), nurbs_detail::C(control), control.size(), u));
}

inline void CurveDerivativesHomogeneous(int degree, const std::vector<double> &knots, const std::vector<Vec4d> &control,
                                        double u, int max_derivative, std::vector<Vec4d> *out) {
    CadVec4s d = {nullptr, 0, 0};
    cad_nurbs_curve_derivatives(degree, knots.data(), knots.size(), nurbs_detail::C(control), control.size(), u,
                                max_derivative, &d);
    *out = nurbs_detail::Take4(d);
}

inline void RationalDerivatives(const std::vector<Vec4d> &homogeneous, int max_derivative, std::vector<Vec3d> *out) {
    CadVec3s d = {nullptr, 0, 0};
    cad_nurbs_rational_derivatives(nurbs_detail::C(homogeneous), homogeneous.size(), max_derivative, &d);
    *out = nurbs_detail::Take3(d);
}

inline bool InsertKnot(int degree, std::vector<double> *knots, std::vector<Vec4d> *control, double u, int multiplicity) {
    nurbs_detail::KnotsAndControl io(knots, control);
    return cad_nurbs_insert_knot(degree, &io.k, &io.c, u, multiplicity);
}

inline bool RefineKnots(int degree, std::vector<double> *knots, std::vector<Vec4d> *control,
                        const std::vector<double> &new_knots) {
    nurbs_detail::KnotsAndControl io(knots, control);
    return cad_nurbs_refine_knots(degree, &io.k, &io.c, new_knots.data(), new_knots.size());
}

inline int RemoveKnot(int degree, std::vector<double> *knots, std::vector<Vec4d> *control, double u, int times,
                      double tolerance) {
    nurbs_detail::KnotsAndControl io(knots, control);
    return cad_nurbs_remove_knot(degree, &io.k, &io.c, u, times, tolerance);
}

inline bool ElevateDegree(int *degree, std::vector<double> *knots, std::vector<Vec4d> *control, int times) {
    nurbs_detail::KnotsAndControl io(knots, control);
    return cad_nurbs_elevate_degree(degree, &io.k, &io.c, times);
}

inline bool SplitCurve(int degree, const std::vector<double> &knots, const std::vector<Vec4d> &control, double u,
                       std::vector<double> *left_knots, std::vector<Vec4d> *left_control,
                       std::vector<double> *right_knots, std::vector<Vec4d> *right_control) {
    nurbs_detail::KnotsAndControl left(left_knots, left_control), right(right_knots, right_control);
    return cad_nurbs_split_curve(degree, knots.data(), knots.size(), nurbs_detail::C(control), control.size(), u,
                                 &left.k, &left.c, &right.k, &right.c);
}

inline void ReverseCurve(std::vector<double> *knots, std::vector<Vec4d> *control) {
    nurbs_detail::KnotsAndControl io(knots, control);
    cad_nurbs_reverse_curve(&io.k, &io.c);
}

struct BezierSegments {
    int degree = 0;
    // segment[i] holds degree+1 control points.
    std::vector<std::vector<Vec4d>> segments;
    std::vector<double> breakpoints;  // segments.size() + 1 values
};

inline BezierSegments DecomposeCurve(int degree, const std::vector<double> &knots, const std::vector<Vec4d> &control) {
    CadBezierSegments c = {0, 0, {nullptr, 0, 0}, CAD_DOUBLES_INIT};
    cad_nurbs_decompose_curve(degree, knots.data(), knots.size(), nurbs_detail::C(control), control.size(), &c);
    BezierSegments out;
    out.degree = c.degree;
    const std::size_t per = static_cast<std::size_t>(degree + 1);
    for (std::size_t s = 0; s < c.segment_count; ++s) {
        std::vector<Vec4d> segment;
        for (std::size_t i = 0; i < per; ++i) segment.push_back(FromC(c.points.items[s * per + i]));
        out.segments.push_back(segment);
    }
    out.breakpoints.assign(c.breakpoints.items, c.breakpoints.items + c.breakpoints.len);
    cad_bezier_segments_free(&c);
    return out;
}

enum class Parameterization { Uniform, ChordLength, Centripetal };

namespace nurbs_detail {
inline CadParameterization ToC(Parameterization p) {
    switch (p) {
        case Parameterization::Uniform: return CAD_PARAMETERIZATION_UNIFORM;
        case Parameterization::ChordLength: return CAD_PARAMETERIZATION_CHORD_LENGTH;
        case Parameterization::Centripetal: return CAD_PARAMETERIZATION_CENTRIPETAL;
    }
    return CAD_PARAMETERIZATION_UNIFORM;
}
}  // namespace nurbs_detail

inline std::vector<double> ComputeParameters(const std::vector<Vec3d> &points, Parameterization kind) {
    CadDoubles out = CAD_DOUBLES_INIT;
    cad_nurbs_compute_parameters(nurbs_detail::C(points), points.size(), nurbs_detail::ToC(kind), &out);
    return nurbs_detail::TakeD(out);
}

inline bool InterpolateCurve(const std::vector<Vec3d> &points, int degree, Parameterization parameterization,
                             std::vector<double> *out_knots, std::vector<Vec4d> *out_control) {
    nurbs_detail::KnotsAndControl io(out_knots, out_control);
    return cad_nurbs_interpolate_curve(nurbs_detail::C(points), points.size(), degree,
                                       nurbs_detail::ToC(parameterization), &io.k, &io.c);
}

inline bool InterpolateCurveWithParameters(const std::vector<Vec3d> &points, int degree,
                                           const std::vector<double> &parameters, std::vector<double> *out_knots,
                                           std::vector<Vec4d> *out_control) {
    nurbs_detail::KnotsAndControl io(out_knots, out_control);
    return cad_nurbs_interpolate_curve_with_parameters(nurbs_detail::C(points), points.size(), degree,
                                                       parameters.data(), parameters.size(), &io.k, &io.c);
}

inline bool InterpolateHomogeneous(const std::vector<Vec4d> &points, int degree, const std::vector<double> &parameters,
                                   std::vector<double> *out_knots, std::vector<Vec4d> *out_control) {
    nurbs_detail::KnotsAndControl io(out_knots, out_control);
    return cad_nurbs_interpolate_homogeneous(nurbs_detail::C(points), points.size(), degree, parameters.data(),
                                             parameters.size(), &io.k, &io.c);
}

inline bool ApproximateCurve(const std::vector<Vec3d> &points, int degree, int control_point_count,
                             Parameterization parameterization, std::vector<double> *out_knots,
                             std::vector<Vec4d> *out_control) {
    nurbs_detail::KnotsAndControl io(out_knots, out_control);
    return cad_nurbs_approximate_curve(nurbs_detail::C(points), points.size(), degree, control_point_count,
                                       nurbs_detail::ToC(parameterization), &io.k, &io.c);
}

inline std::size_t SurfaceIndex(int i, int j, int count_v) {
    return static_cast<std::size_t>(i) * static_cast<std::size_t>(count_v) + static_cast<std::size_t>(j);
}

inline Vec4d SurfacePointHomogeneous(int degree_u, int degree_v, const std::vector<double> &knots_u,
                                     const std::vector<double> &knots_v, const std::vector<Vec4d> &control, int count_u,
                                     int count_v, double u, double v) {
    return FromC(cad_nurbs_surface_point(degree_u, degree_v, knots_u.data(), knots_u.size(), knots_v.data(),
                                         knots_v.size(), nurbs_detail::C(control), count_u, count_v, u, v));
}

inline void SurfaceDerivativesHomogeneous(int degree_u, int degree_v, const std::vector<double> &knots_u,
                                          const std::vector<double> &knots_v, const std::vector<Vec4d> &control,
                                          int count_u, int count_v, double u, double v, int max_derivative,
                                          std::vector<std::vector<Vec4d>> *out) {
    CadVec4s flat = {nullptr, 0, 0};
    cad_nurbs_surface_derivatives(degree_u, degree_v, knots_u.data(), knots_u.size(), knots_v.data(), knots_v.size(),
                                  nurbs_detail::C(control), count_u, count_v, u, v, max_derivative, &flat);
    const std::size_t side = static_cast<std::size_t>(max_derivative + 1);
    out->assign(side, std::vector<Vec4d>(side, Vec4d{0, 0, 0, 0}));
    for (std::size_t k = 0; k < side; ++k)
        for (std::size_t l = 0; l < side; ++l) (*out)[k][l] = FromC(flat.items[k * side + l]);
    std::free(flat.items);
}

inline void RationalSurfaceDerivatives(const std::vector<std::vector<Vec4d>> &homogeneous, int max_derivative,
                                       std::vector<std::vector<Vec3d>> *out) {
    std::vector<CadVec4View> rows;
    for (const std::vector<Vec4d> &row : homogeneous) rows.push_back(CadVec4View{nurbs_detail::C(row), row.size()});
    CadVec3s flat = {nullptr, 0, 0};
    cad_nurbs_rational_surface_derivatives(rows.data(), rows.size(), max_derivative, &flat);
    const std::size_t side = static_cast<std::size_t>(max_derivative + 1);
    out->assign(side, std::vector<Vec3d>(side, Vec3d{}));
    for (std::size_t k = 0; k < side; ++k)
        for (std::size_t l = 0; l < side; ++l) (*out)[k][l] = FromC(flat.items[k * side + l]);
    std::free(flat.items);
}

inline bool SurfaceIsoCurve(int degree_u, int degree_v, const std::vector<double> &knots_u,
                            const std::vector<double> &knots_v, const std::vector<Vec4d> &control, int count_u,
                            int count_v, bool fix_u, double fixed_value, int *out_degree,
                            std::vector<double> *out_knots, std::vector<Vec4d> *out_control) {
    nurbs_detail::KnotsAndControl io(out_knots, out_control);
    return cad_nurbs_surface_iso_curve(degree_u, degree_v, knots_u.data(), knots_u.size(), knots_v.data(),
                                       knots_v.size(), nurbs_detail::C(control), count_u, count_v, fix_u, fixed_value,
                                       out_degree, &io.k, &io.c);
}

inline bool InsertKnotSurface(int degree_u, int degree_v, std::vector<double> *knots_u, std::vector<double> *knots_v,
                              std::vector<Vec4d> *control, int *count_u, int *count_v, bool in_u, double value,
                              int multiplicity) {
    CadDoubles kv = nurbs_detail::GiveD(*knots_v);
    nurbs_detail::KnotsAndControl io(knots_u, control);
    const bool ok =
        cad_nurbs_insert_knot_surface(degree_u, degree_v, &io.k, &kv, &io.c, count_u, count_v, in_u, value, multiplicity);
    *knots_v = nurbs_detail::TakeD(kv);
    return ok;
}

}  // namespace cad
#endif

#endif  // MEP_CAD_NURBS_H
