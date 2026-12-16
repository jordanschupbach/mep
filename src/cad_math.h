#ifndef MEP_CAD_MATH_H
#define MEP_CAD_MATH_H

// The double-precision math core under mep's CAD kernel and FEM stack
// (plans/CAD_FEM_PLAN.md Part 0.1).
//
// Deliberately NOT an extension of gfx/vecmath.h, and deliberately not
// sharing a single type with it: that header is float, graphics-shaped
// (its Matrix is a GL-upload layout, see this repo's own
// UploadMatrix/glUniformMatrix4fv note) and its precision is fine for a
// renderer and nowhere near enough for exact geometry. A surface-surface
// intersection marches along a curve correcting back onto two surfaces by
// Newton iteration; in float that iteration stalls at roughly 1e-4 of the
// model size, which is larger than the tolerances a CAD boolean has to
// decide coincidence at. So the kernel is double from top to bottom and
// converts to float exactly once, in the tessellator that produces
// MeshData for display (Part B.5). A float leaking upward from there
// shows up much later as an intermittent boolean failure, which is why
// the two type families are kept visibly distinct rather than made
// interoperable.
#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>

#define CAD_PI 3.14159265358979323846
#define CAD_TWO_PI 6.28318530717958647692
#define CAD_HALF_PI 1.57079632679489661923

// Machine epsilon for double, and a "scaled zero" a few ulps above it --
// the floor below which no tolerance is meaningful regardless of what a
// caller asks for.
#define CAD_EPS DBL_EPSILON

// ---------------------------------------------------------------------
// Vectors
// ---------------------------------------------------------------------

typedef struct CadVec2 {
    double x, y;
} CadVec2;

typedef struct CadVec3 {
    double x, y, z;
} CadVec3;

// Homogeneous point, for rational geometry (plans/CAD_FEM_PLAN.md Part
// A.2). A NURBS curve or surface is a *rational* B-spline: its control
// points carry weights, and it is evaluated by running the ordinary
// polynomial B-spline machinery on the weighted points (w*x, w*y, w*z, w)
// and dividing through by the last component at the end. That is not a
// trick -- it is what makes exact circles, cylinders and spheres
// representable at all, since no polynomial can trace a conic.
//
// Deliberately separate from Vec3d rather than a base of it: mixing the
// two up is the classic NURBS bug, and the type system is the cheapest
// place to catch it. Conversion is explicit in both directions.
typedef struct CadVec4 {
    double x, y, z, w;
} CadVec4;

// Any unit vector perpendicular to this one. Picks the world axis this
// vector is *least* aligned with before crossing, which is what keeps
// the result well-conditioned no matter which way `this` points -- the
// naive "always cross with Z" loses all precision for a vector that is
// itself nearly Z, and that case is not rare (every extrusion along
// the default up axis hits it).
CadVec3 cad_vec3_any_perpendicular(CadVec3 v);

// ---------------------------------------------------------------------
// Tolerance
// ---------------------------------------------------------------------

// The tolerance model, carried per entity rather than kept as one global
// epsilon. This is not over-engineering: a single global tolerance is the
// classic reason a kernel that works on its own primitives falls over on
// imported data. A STEP file from another system arrives with edges that
// only meet to 1e-4 because that is what *its* kernel guaranteed, while
// the same model's freshly-built features meet to 1e-9. One global value
// must then be either too loose (distinct features get merged) or too
// tight (the imported body will not stitch). Storing a tolerance on each
// vertex, edge and face lets both coexist, and lets an operation report
// the tolerance of its own result rather than inheriting a guess.
typedef struct CadTolerance {
    // Absolute distance below which two points are the same point. The
    // default is the value most kernels settle on for models measured in
    // millimetres: tight enough that it is far below any real feature,
    // loose enough to absorb the accumulated error of a few hundred
    // floating-point operations.
    double linear;
    // Radians below which two directions are parallel. Not derived from
    // `linear`: an angle is scale-free and a length is not, so tying them
    // together makes the angular test wrong at every scale but one.
    double angular;
    // Relative companion to `linear`, applied to magnitudes rather than
    // differences -- used where the quantity compared grows with the model
    // (a parameter range, a curve length) and a fixed absolute value would
    // be meaningless at both extremes of scale.
    double relative;
} CadTolerance;

#define CAD_TOLERANCE_INIT {1e-7, 1e-9, 1e-12}

// ---------------------------------------------------------------------
// Intervals
// ---------------------------------------------------------------------

// A closed real interval with outward-rounded-in-spirit arithmetic. Used
// by the subdivision half of surface-surface intersection (Part C.3) to
// prove that a pair of patches *cannot* intersect and cull them without
// any further work, and by the sizing field in the mesher. Deliberately
// not a fully rigorous interval type: it does not switch the FPU rounding
// mode per operation, so the bounds are tight-but-not-certified. That is
// the right trade here -- the culling test is followed by an exact
// refinement step either way, so a bound that is off by an ulp costs one
// extra subdivision, not a wrong answer. Anywhere a *proof* is needed,
// the adaptive predicates in cad_predicates.h are the tool instead.
typedef struct CadInterval {
    double lo, hi;
} CadInterval;

/** @brief The product interval: the hull of the four corner products. */
CadInterval cad_interval_mul(CadInterval a, CadInterval b);

// Axis-aligned bounding box in 3D, as three intervals. The workhorse of
// every culling step in the kernel.
typedef struct CadBox3 {
    CadInterval x, y, z;
} CadBox3;

// ---------------------------------------------------------------------
// Matrices
// ---------------------------------------------------------------------

// Row-major 3x3. Jacobians, metric tensors (the first fundamental form
// the surface mesher works in, Part G.2), inertia tensors, and rotations.
typedef struct CadMat3 {
    // m[row][col].
    double m[3][3];
} CadMat3;

CadMat3 cad_mat3_identity(void);
CadMat3 cad_mat3_zero(void);
// Columns as the three given vectors -- the usual way a Jacobian or a
// frame gets built.
CadMat3 cad_mat3_from_columns(CadVec3 c0, CadVec3 c1, CadVec3 c2);
CadMat3 cad_mat3_from_rows(CadVec3 r0, CadVec3 r1, CadVec3 r2);
// Right-handed rotation of `angle` radians about a unit `axis`
// (Rodrigues). Unnormalized axes are normalized first.
CadMat3 cad_mat3_rotation(CadVec3 axis, double angle);
CadVec3 cad_mat3_mul_vec(const CadMat3 *m, CadVec3 v);
CadMat3 cad_mat3_mul(const CadMat3 *a, const CadMat3 *b);
CadMat3 cad_mat3_add(const CadMat3 *a, const CadMat3 *b);
CadMat3 cad_mat3_scale(const CadMat3 *a, double s);
double cad_mat3_determinant(const CadMat3 *m);
CadMat3 cad_mat3_transposed(const CadMat3 *m);
// Returns false (leaving *out untouched) when |det| <= tol.linear --
// a singular Jacobian is a real, expected outcome at a surface pole or
// a degenerate element, and the callers that hit it need to branch on
// it rather than receive infinities.
bool cad_mat3_inverse(const CadMat3 *m, CadMat3 *out, const CadTolerance *tol);
// Solves M*x = b. Same false-on-singular contract as Inverse.
bool cad_mat3_solve(const CadMat3 *m, CadVec3 b, CadVec3 *out, const CadTolerance *tol);

// Row-major 4x4 affine transform. Rigid motions, scaling, and the
// placement matrices STEP carries on every representation item.
typedef struct CadMat4 {
    double m[4][4];
} CadMat4;

CadMat4 cad_mat4_identity(void);
CadMat4 cad_mat4_translation(CadVec3 t);
CadMat4 cad_mat4_scaling(CadVec3 s);
CadMat4 cad_mat4_rotation(CadVec3 axis, double angle);
// The frame with origin `origin` and the given axes as its X/Y/Z --
// i.e. the transform taking local coordinates to global. `x_axis` and
// `z_axis` need not be exactly orthonormal: they are orthonormalized
// (z kept, x projected perpendicular to it) the way STEP's own
// AXIS2_PLACEMENT_3D is defined to be interpreted.
CadMat4 cad_mat4_frame(CadVec3 origin, CadVec3 z_axis, CadVec3 x_axis);
CadMat3 cad_mat4_linear_part(const CadMat4 *m);
CadMat4 cad_mat4_mul(const CadMat4 *a, const CadMat4 *b);
// Transforms a point (translation applied).
CadVec3 cad_mat4_transform_point(const CadMat4 *m, CadVec3 p);
// Transforms a direction (translation ignored). NOT the right
// transform for a normal under non-uniform scaling -- use
// TransformNormal for that.
CadVec3 cad_mat4_transform_vector(const CadMat4 *m, CadVec3 v);
// Transforms a surface normal: the inverse-transpose of the linear
// part, which is the only thing that keeps a normal perpendicular to
// its surface when the transform scales non-uniformly. Falls back to
// TransformVector (and leaves the result unnormalized) if the linear
// part is singular.
CadVec3 cad_mat4_transform_normal(const CadMat4 *m, CadVec3 n);
// The determinant of the 3x3 linear part. Negative means the
// transform reverses handedness -- a reflection. Worth having as a
// named thing rather than open-coded, because a surface parameterized
// by an angle has to notice: its two parameter directions cross the
// other way round afterwards, so the angle runs backwards. See
// CylinderSurface::Transform.
double cad_mat4_linear_determinant(const CadMat4 *m);
bool cad_mat4_inverse(const CadMat4 *m, CadMat4 *out, const CadTolerance *tol);

// ---------------------------------------------------------------------
// Small dense linear algebra
// ---------------------------------------------------------------------

// A dynamically sized, row-major dense matrix for the *small* systems the
// kernel solves inline: Levenberg-Marquardt normal equations, least-
// squares curve fitting, element-level FEM matrices. Anything large and
// sparse belongs in num_sparse.h instead -- this type is deliberately
// dense and deliberately has no opinion about sparsity, because the code
// that uses it is solving 3x3s and 12x12s where a sparse representation
// would be pure overhead.
typedef struct CadMatN {
    size_t rows, cols;
    double *a;  // rows*cols, row-major; NULL when empty
} CadMatN;

typedef struct CadDoubles {
    double *items;
    size_t len, cap;
} CadDoubles;

typedef struct CadInts {
    int *items;
    size_t len, cap;
} CadInts;

typedef struct CadVec2s {
    CadVec2 *items;
    size_t len, cap;
} CadVec2s;

#define CAD_MATN_INIT {0, 0, NULL}
#define CAD_DOUBLES_INIT {NULL, 0, 0}

/** @brief Makes `m` a zero-filled rows x cols matrix (freeing what it held). */
void cad_matn_resize(CadMatN *m, size_t rows, size_t cols);
void cad_matn_free(CadMatN *m);
void cad_matn_copy(CadMatN *dst, const CadMatN *src);
void cad_matn_fill(CadMatN *m, double v);
void cad_matn_set_identity(CadMatN *m);
void cad_matn_transposed(const CadMatN *m, CadMatN *out);
/** @brief a*b into `out`: a zero a.rows x b.cols matrix when the inner sizes differ. */
void cad_matn_mul(const CadMatN *a, const CadMatN *b, CadMatN *out);
/** @brief m*v into `out` (rows entries; zeros when `n` is not cols). */
void cad_matn_mul_vec(const CadMatN *m, const double *v, size_t n, CadDoubles *out);
// LU with partial pivoting. Returns false on a singular (to `tol`)
// matrix rather than producing NaNs.
bool cad_matn_solve_lu(const CadMatN *m, const double *b, size_t n, CadDoubles *out, double tol);
// Cholesky, for the symmetric positive-definite case (the LM normal
// equations, once damped). Roughly twice as fast as LU and, more to
// the point, its failure *is* the test for positive-definiteness --
// which is how the LM driver below decides its damping is still too
// small.
bool cad_matn_solve_cholesky(const CadMatN *m, const double *b, size_t n, CadDoubles *out, double tol);
// Householder QR least-squares: minimizes ||A*x - b|| for an
// overdetermined system. Preferred over forming the normal equations
// (AtA) when conditioning matters, because it squares neither the
// matrix nor its condition number.
bool cad_matn_solve_least_squares(const CadMatN *m, const double *b, size_t n, CadDoubles *out, double tol);

// Singular value decomposition, A = U * diag(S) * V^T, by one-sided
// Jacobi. Added for Part D.3: a sketch's constraint Jacobian has to be
// asked two questions that no factorisation-with-pivoting answers
// honestly -- what is its numerical rank, and what directions is the
// sketch still free to move in. The first decides whether constraints are
// redundant, the second *is* the set of drag handles, and both need
// singular values rather than a pivot sequence, because a nearly
// dependent constraint is a small singular value and not a zero pivot.
//
// One-sided Jacobi rather than Golub-Kahan for two reasons. It computes
// the small singular values to high *relative* accuracy, which is exactly
// what distinguishes "redundant" from "very nearly redundant". And it is
// about sixty lines of rotations that can be read and checked, against
// several hundred for bidiagonalisation plus an implicit QR sweep -- for
// matrices of the size a sketch produces, the speed difference is not
// worth the difference in how confident one can be that it is right.
//
// `u` and `v` may be null when only the singular values are wanted.
// Singular values come back in descending order.
// On failure every output is left untouched.
bool cad_svd(const CadMatN *a, CadMatN *u, CadDoubles *s, CadMatN *v);

// The numerical rank: the number of singular values above
// `relative_tolerance` times the largest. Returns -1 if the
// decomposition fails.
int cad_matrix_rank(const CadMatN *a, double relative_tolerance);

// An orthonormal basis for the null space of `a` -- the directions x for
// which A*x is zero. Returns the basis size, or -1 on failure.
// The basis vectors are the rows of `basis` (count x a->cols).
int cad_null_space(const CadMatN *a, CadMatN *basis, double relative_tolerance);

// ---------------------------------------------------------------------
// Root finding, minimization, quadrature
// ---------------------------------------------------------------------

// How an iterative solve ended. Callers in the kernel genuinely branch on
// all four -- a point-inversion that hit MaxIterations near a surface pole
// is a different situation from one that diverged, and neither is a bug.
typedef enum CadSolveStatus {
    CAD_SOLVE_CONVERGED,
    CAD_SOLVE_MAX_ITERATIONS,
    CAD_SOLVE_DIVERGED,
    CAD_SOLVE_SINGULAR,
} CadSolveStatus;

typedef struct CadSolveResult {
    CadSolveStatus status;
    int iterations;
    // Final residual norm (2-norm for the vector cases).
    double residual;
} CadSolveResult;

#define CAD_SOLVE_RESULT_INIT {CAD_SOLVE_MAX_ITERATIONS, 0, 0.0}

typedef struct CadSolveOptions {
    int max_iterations;
    // Convergence on the residual...
    double f_tol;
    // ...and on the step size. Both are checked: a flat function converges
    // in the residual while barely moving, a steep one the other way
    // round, and a point-inversion on a nearly-degenerate surface can
    // satisfy one forever without the other.
    double x_tol;
} CadSolveOptions;

#define CAD_SOLVE_OPTIONS_INIT {100, 1e-12, 1e-12}

/** @brief f(x), with ctx passed through. */
typedef double (*CadScalarFn)(double x, void *ctx);
/** @brief f(x), writing f'(x) to *deriv. */
typedef double (*CadScalarDerivFn)(double x, double *deriv, void *ctx);
/** @brief The residuals at x (n parameters) into r, and the Jacobian into j. Either may be resized. */
typedef void (*CadResidualFn)(const double *x, size_t n, CadDoubles *r, CadMatN *j, void *ctx);

// Scalar Newton with a bisection safety net -- Brent's own hybrid idea,
// reduced to the case where a derivative is available. `f` returns the
// value and writes the derivative. The bracket [a,b] must contain a sign
// change; the Newton step is taken when it stays inside the bracket and
// is reducing the interval fast enough, and a bisection step is taken
// when it does not. That guarantee matters: a bare Newton on a curve
// parameter can and does wander off the parameter range entirely.
CadSolveResult cad_newton_bracketed(CadScalarDerivFn f, void *ctx, double a, double b, double *root,
                                    const CadSolveOptions *opt);

// Brent's method without a derivative: inverse quadratic interpolation
// falling back to bisection. For the many places where a derivative is
// available but expensive (every NURBS evaluation computes the point and
// the derivative together, but a *residual's* derivative may need the
// chain rule through a projection).
CadSolveResult cad_brent_root(CadScalarFn f, void *ctx, double a, double b, double *root, const CadSolveOptions *opt);

// Brent's parabolic-interpolation minimization on a bracketed interval.
// The fallback under point-projection (Part A.5): where the Newton
// iteration on the derivative of the squared distance fails to converge,
// minimizing that squared distance directly always terminates.
CadSolveResult cad_brent_minimize(CadScalarFn f, void *ctx, double a, double b, double *arg_min, double *min_value,
                                  const CadSolveOptions *opt);

// Multidimensional Newton for a square system: `residual_and_jacobian`
// fills `r` (n residuals) and `j` (n x n), and the driver solves
// J*dx = -r by LU. Used for curve-curve and curve-surface intersection
// refinement, where the system is genuinely square and small.
CadSolveResult cad_newton_solve(CadResidualFn residual_and_jacobian, void *ctx, CadDoubles *x,
                                const CadSolveOptions *opt);

// Levenberg-Marquardt for an m-residual, n-parameter least-squares
// problem (m >= n or m < n, both allowed -- the damped normal equations
// are solvable either way, which is exactly why LM rather than
// Gauss-Newton is the driver for the sketch constraint solver, where an
// under-constrained sketch is the normal state rather than an error).
//
// The damping schedule is the standard one: start at `lambda0` scaled by
// the diagonal of AtA, decrease it by 10 on an accepted step, increase it
// by 10 on a rejected one. Marquardt's diagonal scaling (rather than
// Levenberg's plain identity) is used so the damping is invariant to the
// units of each parameter -- a sketch mixing millimetres and radians is
// otherwise damped almost entirely in whichever has the larger numbers.
CadSolveResult cad_levenberg_marquardt(CadResidualFn residual_and_jacobian, void *ctx, CadDoubles *x,
                                       size_t residual_count, const CadSolveOptions *opt, double lambda0);

// Gauss-Legendre nodes and weights on [-1, 1], computed on demand by
// Newton iteration on the Legendre polynomial (and cached). Computed
// rather than tabulated because the table for orders up to 32 is some
// hundreds of lines of constants that cannot be checked by reading them,
// whereas the recurrence can -- and the test verifies the result the only
// way that means anything: an order-n rule must integrate every
// polynomial up to degree 2n-1 exactly.
void cad_gauss_legendre_rule(int n, CadDoubles *nodes, CadDoubles *weights);

// Integrates `f` over [a, b] with a fixed n-point Gauss-Legendre rule.
// The workhorse for mass properties (Part A.6) and every FEM element
// integral, where the integrand's polynomial degree is known in advance
// and adaptivity would be wasted work.
double cad_gauss_legendre(CadScalarFn f, void *ctx, double a, double b, int n);

// Adaptive Gauss-Kronrod (G7,K15) with interval bisection. For the
// integrands whose degree is *not* known in advance -- arc length along a
// NURBS curve, area of a trimmed face -- where a fixed rule either
// over-integrates everywhere or silently under-integrates near a kink.
// The Kronrod extension reuses all 7 Gauss nodes, so the error estimate
// costs 8 extra evaluations rather than a second full rule.
// `out_error`, when non-null, receives the final estimated absolute error.
double cad_adaptive_quadrature(CadScalarFn f, void *ctx, double a, double b, double abs_tol, int max_depth,
                               double *out_error);

// The small vector and tolerance helpers, for C callers: what Vec2d,
// Vec3d, Vec4d, Interval, Box3d and Tolerance's inline members are below,
// in the same evaluation order. (C++ keeps its own inline members.)
static inline double cad_square(double x) { return x * x; }
static inline double cad_clamp(double x, double lo, double hi) { return x < lo ? lo : (x > hi ? hi : x); }
static inline double cad_deg_to_rad(double d) { return d * (CAD_PI / 180.0); }
static inline double cad_rad_to_deg(double r) { return r * (180.0 / CAD_PI); }

static inline CadVec2 cad_v2(double x, double y) { CadVec2 r = {x, y}; return r; }
static inline CadVec2 cad_v2_neg(CadVec2 a) { return cad_v2(-a.x, -a.y); }
static inline CadVec2 cad_v2_add(CadVec2 a, CadVec2 b) { return cad_v2(a.x + b.x, a.y + b.y); }
static inline CadVec2 cad_v2_sub(CadVec2 a, CadVec2 b) { return cad_v2(a.x - b.x, a.y - b.y); }
static inline CadVec2 cad_v2_scale(CadVec2 a, double s) { return cad_v2(a.x * s, a.y * s); }
static inline CadVec2 cad_v2_div(CadVec2 a, double s) { return cad_v2(a.x / s, a.y / s); }
static inline double cad_v2_dot(CadVec2 a, CadVec2 b) { return a.x * b.x + a.y * b.y; }
// The 2D "cross product": the z of the 3D cross of (x,y,0) with
// (o.x,o.y,0). Signed area of the parallelogram, so it doubles as the
// orientation test used all over the 2D sketcher -- though note that
// for *robust* orientation the predicates in cad_predicates.h are the
// ones to use, not this.
static inline double cad_v2_cross(CadVec2 a, CadVec2 b) { return a.x * b.y - a.y * b.x; }
static inline double cad_v2_length_squared(CadVec2 a) { return a.x * a.x + a.y * a.y; }
static inline double cad_v2_length(CadVec2 a) { return sqrt(cad_v2_length_squared(a)); }
// Rotated a quarter turn counter-clockwise. The 2D normal, used by
// the sketch constraint Jacobians often enough to earn a name.
static inline CadVec2 cad_v2_perp(CadVec2 a) { return cad_v2(-a.y, a.x); }
static inline CadVec2 cad_v2_normalized(CadVec2 a) {
    const double len = cad_v2_length(a);
    return len > 0.0 ? cad_v2(a.x / len, a.y / len) : cad_v2(0.0, 0.0);
}

static inline CadVec3 cad_v3(double x, double y, double z) { CadVec3 r = {x, y, z}; return r; }
static inline CadVec3 cad_v3_neg(CadVec3 a) { return cad_v3(-a.x, -a.y, -a.z); }
static inline CadVec3 cad_v3_add(CadVec3 a, CadVec3 b) { return cad_v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline CadVec3 cad_v3_sub(CadVec3 a, CadVec3 b) { return cad_v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline CadVec3 cad_v3_scale(CadVec3 a, double s) { return cad_v3(a.x * s, a.y * s, a.z * s); }
static inline CadVec3 cad_v3_div(CadVec3 a, double s) { return cad_v3(a.x / s, a.y / s, a.z / s); }
static inline double cad_v3_dot(CadVec3 a, CadVec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline CadVec3 cad_v3_cross(CadVec3 a, CadVec3 b) {
    return cad_v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
static inline double cad_v3_length_squared(CadVec3 a) { return a.x * a.x + a.y * a.y + a.z * a.z; }
static inline double cad_v3_length(CadVec3 a) { return sqrt(cad_v3_length_squared(a)); }
static inline CadVec3 cad_v3_normalized(CadVec3 a) {
    const double len = cad_v3_length(a);
    return len > 0.0 ? cad_v3(a.x / len, a.y / len, a.z / len) : cad_v3(0.0, 0.0, 0.0);
}
// Signed volume of the parallelepiped -- a.Dot(b.Cross(c)). Named because
// it reads far better than the nested form at every call site that wants
// "are these three directions coplanar / is this tet inverted".
static inline double cad_scalar_triple(CadVec3 a, CadVec3 b, CadVec3 c) { return cad_v3_dot(a, cad_v3_cross(b, c)); }

static inline CadVec4 cad_v4(double x, double y, double z, double w) { CadVec4 r = {x, y, z, w}; return r; }
// The weighted form of a Euclidean point: (w*p, w).
static inline CadVec4 cad_v4_from_weighted(CadVec3 p, double weight) {
    return cad_v4(p.x * weight, p.y * weight, p.z * weight, weight);
}
static inline CadVec4 cad_v4_add(CadVec4 a, CadVec4 b) { return cad_v4(a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w); }
static inline CadVec4 cad_v4_sub(CadVec4 a, CadVec4 b) { return cad_v4(a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w); }
static inline CadVec4 cad_v4_scale(CadVec4 a, double s) { return cad_v4(a.x * s, a.y * s, a.z * s, a.w * s); }
static inline CadVec4 cad_v4_div(CadVec4 a, double s) { return cad_v4(a.x / s, a.y / s, a.z / s, a.w / s); }
// The xyz part on its own -- the *weighted* coordinates, not a point.
static inline CadVec3 cad_v4_weighted(CadVec4 a) { return cad_v3(a.x, a.y, a.z); }
// Perspective divide back to a Euclidean point. A zero weight is a
// malformed control point rather than a point at infinity as far as
// this kernel is concerned; it returns the origin instead of
// infinities, and the validity checks reject it upstream.
static inline CadVec3 cad_v4_project(CadVec4 a) {
    return (a.w != 0.0) ? cad_v3(a.x / a.w, a.y / a.w, a.z / a.w) : cad_v3(0.0, 0.0, 0.0);
}

static inline CadTolerance cad_tolerance_default(void) { CadTolerance t = CAD_TOLERANCE_INIT; return t; }
static inline bool cad_tol_is_zero(const CadTolerance *t, double v) { return fabs(v) <= t->linear; }
static inline bool cad_tol_same_scalar(const CadTolerance *t, double a, double b) { return fabs(a - b) <= t->linear; }
static inline bool cad_tol_same_point3(const CadTolerance *t, CadVec3 a, CadVec3 b) {
    return cad_v3_length_squared(cad_v3_sub(a, b)) <= t->linear * t->linear;
}
static inline bool cad_tol_same_point2(const CadTolerance *t, CadVec2 a, CadVec2 b) {
    return cad_v2_length_squared(cad_v2_sub(a, b)) <= t->linear * t->linear;
}
// Both directions assumed unit-length. Compares the sine of the angle
// between them (the cross product's magnitude) rather than the cosine:
// near parallel, cos is flat to second order and loses most of its
// significant digits, while sin is linear and keeps them.
static inline bool cad_tol_same_direction(const CadTolerance *t, CadVec3 a, CadVec3 b) {
    return cad_v3_length(cad_v3_cross(a, b)) <= t->angular && cad_v3_dot(a, b) > 0.0;
}
static inline bool cad_tol_parallel_direction(const CadTolerance *t, CadVec3 a, CadVec3 b) {
    return cad_v3_length(cad_v3_cross(a, b)) <= t->angular;
}
// Scale-aware equality for a quantity of magnitude ~`scale`.
static inline bool cad_tol_same_relative(const CadTolerance *t, double a, double b, double scale) {
    return fabs(a - b) <= t->linear + t->relative * fabs(scale);
}

static inline CadInterval cad_interval(double lo, double hi) { CadInterval r = {lo, hi}; return r; }
static inline CadInterval cad_interval_empty(void) { return cad_interval(DBL_MAX, -DBL_MAX); }
static inline bool cad_interval_is_empty(CadInterval i) { return i.lo > i.hi; }
static inline double cad_interval_mid(CadInterval i) { return 0.5 * (i.lo + i.hi); }
static inline double cad_interval_width(CadInterval i) { return i.hi - i.lo; }
static inline bool cad_interval_contains(CadInterval i, double v) { return v >= i.lo && v <= i.hi; }
static inline bool cad_interval_overlaps(CadInterval a, CadInterval b) { return a.lo <= b.hi && b.lo <= a.hi; }
static inline void cad_interval_expand(CadInterval *i, double v) {
    if (v < i->lo) i->lo = v;
    if (v > i->hi) i->hi = v;
}
static inline void cad_interval_expand_interval(CadInterval *i, CadInterval o) {
    if (o.lo < i->lo) i->lo = o.lo;
    if (o.hi > i->hi) i->hi = o.hi;
}
// Grow by `d` on both ends -- the tolerance pad applied before an
// overlap test, so two boxes that touch within tolerance are reported
// as overlapping rather than missed.
static inline CadInterval cad_interval_padded(CadInterval i, double d) { return cad_interval(i.lo - d, i.hi + d); }
static inline CadInterval cad_interval_add(CadInterval a, CadInterval b) { return cad_interval(a.lo + b.lo, a.hi + b.hi); }
static inline CadInterval cad_interval_sub(CadInterval a, CadInterval b) { return cad_interval(a.lo - b.hi, a.hi - b.lo); }

static inline CadBox3 cad_box3_empty(void) {
    CadBox3 b = {cad_interval_empty(), cad_interval_empty(), cad_interval_empty()};
    return b;
}
static inline bool cad_box3_is_empty(const CadBox3 *b) {
    return cad_interval_is_empty(b->x) || cad_interval_is_empty(b->y) || cad_interval_is_empty(b->z);
}
static inline void cad_box3_expand(CadBox3 *b, CadVec3 p) {
    cad_interval_expand(&b->x, p.x);
    cad_interval_expand(&b->y, p.y);
    cad_interval_expand(&b->z, p.z);
}
static inline void cad_box3_expand_box(CadBox3 *b, const CadBox3 *o) {
    cad_interval_expand_interval(&b->x, o->x);
    cad_interval_expand_interval(&b->y, o->y);
    cad_interval_expand_interval(&b->z, o->z);
}
static inline bool cad_box3_overlaps(const CadBox3 *a, const CadBox3 *b) {
    return cad_interval_overlaps(a->x, b->x) && cad_interval_overlaps(a->y, b->y) && cad_interval_overlaps(a->z, b->z);
}
static inline bool cad_box3_overlaps_padded(const CadBox3 *a, const CadBox3 *b, double pad) {
    return cad_interval_overlaps(cad_interval_padded(a->x, pad), b->x) &&
           cad_interval_overlaps(cad_interval_padded(a->y, pad), b->y) &&
           cad_interval_overlaps(cad_interval_padded(a->z, pad), b->z);
}
static inline CadVec3 cad_box3_min(const CadBox3 *b) { return cad_v3(b->x.lo, b->y.lo, b->z.lo); }
static inline CadVec3 cad_box3_max(const CadBox3 *b) { return cad_v3(b->x.hi, b->y.hi, b->z.hi); }
static inline CadVec3 cad_box3_center(const CadBox3 *b) {
    return cad_v3(cad_interval_mid(b->x), cad_interval_mid(b->y), cad_interval_mid(b->z));
}
static inline CadVec3 cad_box3_extent(const CadBox3 *b) {
    return cad_v3(cad_interval_width(b->x), cad_interval_width(b->y), cad_interval_width(b->z));
}
// Longest edge -- the natural scale of whatever this box bounds, and
// so the multiplier for any relative tolerance applied to it.
static inline double cad_box3_diagonal(const CadBox3 *b) { return cad_v3_length(cad_box3_extent(b)); }

#endif  // MEP_CAD_MATH_H
