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

#ifdef __cplusplus
#include <cstring>
// C++ value semantics for a C struct that owns memory and that C++ callers
// hold by value (C_MIGRATION_PLAN.md, the shared-struct pattern): declare
// the special members inside the struct with CAD_VALUE_MEMBERS(T), define
// them after the C prototypes with CAD_VALUE_DEFS(T, prefix), which runs
// prefix_init / prefix_copy (dst initialised there) / prefix_free. A move
// takes the bytes and re-initialises the source.
#define CAD_VALUE_MEMBERS(T)  \
    T();                      \
    T(const T &o);            \
    T(T &&o) noexcept;        \
    T &operator=(const T &o); \
    T &operator=(T &&o) noexcept; \
    ~T();
// A struct whose members construct themselves with an allocation (one
// holding a CadSketch by value) names, as `pre`, a statement releasing
// what they built: it runs at the start of every constructor body, before
// the C init/copy overwrites the members.
#define CAD_VALUE_DEFS(T, prefix) CAD_VALUE_DEFS_PRE(T, prefix, (void)0)
#define CAD_VALUE_DEFS_PRE(T, prefix, pre)                                                   \
    inline T::T() {                                                                          \
        pre;                                                                                 \
        prefix##_init(this);                                                                 \
    }                                                                                        \
    inline T::T(const T &o) {                                                                \
        pre;                                                                                 \
        prefix##_copy(this, &o);                                                             \
    }                                                                                        \
    inline T::T(T &&o) noexcept {                                                            \
        pre;                                                                                 \
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o);     \
        prefix##_init(&o);                                                                   \
    }                                                                                        \
    inline T &T::operator=(const T &o) {                                                     \
        if (this != &o) {                                                                    \
            T copy(o);                                                                       \
            *this = static_cast<T &&>(copy);                                                 \
        }                                                                                    \
        return *this;                                                                        \
    }                                                                                        \
    inline T &T::operator=(T &&o) noexcept {                                                 \
        if (this != &o) {                                                                    \
            prefix##_free(this);                                                             \
            std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o); \
            prefix##_init(&o);                                                               \
        }                                                                                    \
        return *this;                                                                        \
    }                                                                                        \
    inline T::~T() { prefix##_free(this); }
#endif

#ifdef __cplusplus
extern "C" {
#endif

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

#ifndef __cplusplus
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
#endif  // !__cplusplus

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ value types stay, with their inline members (the 30-odd
// including units are written against them); everything that was
// out of line goes through the C above. Each type has the same layout as
// its C twin, and ToC/FromC copy between them.
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <limits>
#include <utility>
#include <vector>

namespace cad {

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kTwoPi = 6.28318530717958647692;
inline constexpr double kHalfPi = 1.57079632679489661923;
inline constexpr double kEps = std::numeric_limits<double>::epsilon();

inline double Square(double x) { return x * x; }
inline double Clamp(double x, double lo, double hi) { return x < lo ? lo : (x > hi ? hi : x); }
inline double DegToRad(double d) { return d * (kPi / 180.0); }
inline double RadToDeg(double r) { return r * (180.0 / kPi); }

struct Vec2d {
    double x = 0.0, y = 0.0;

    constexpr Vec2d() = default;
    constexpr Vec2d(double xx, double yy) : x(xx), y(yy) {}

    double &operator[](std::size_t i) { return i == 0 ? x : y; }
    const double &operator[](std::size_t i) const { return i == 0 ? x : y; }

    Vec2d operator-() const { return {-x, -y}; }
    Vec2d operator+(const Vec2d &o) const { return {x + o.x, y + o.y}; }
    Vec2d operator-(const Vec2d &o) const { return {x - o.x, y - o.y}; }
    Vec2d operator*(double s) const { return {x * s, y * s}; }
    Vec2d operator/(double s) const { return {x / s, y / s}; }
    Vec2d &operator+=(const Vec2d &o) { x += o.x; y += o.y; return *this; }
    Vec2d &operator-=(const Vec2d &o) { x -= o.x; y -= o.y; return *this; }
    Vec2d &operator*=(double s) { x *= s; y *= s; return *this; }
    Vec2d &operator/=(double s) { x /= s; y /= s; return *this; }

    double Dot(const Vec2d &o) const { return x * o.x + y * o.y; }
    double Cross(const Vec2d &o) const { return x * o.y - y * o.x; }
    double LengthSquared() const { return x * x + y * y; }
    double Length() const { return std::sqrt(LengthSquared()); }
    Vec2d Perp() const { return {-y, x}; }
    Vec2d Normalized() const {
        const double len = Length();
        return len > 0.0 ? Vec2d{x / len, y / len} : Vec2d{0.0, 0.0};
    }
};

inline Vec2d operator*(double s, const Vec2d &v) { return v * s; }

struct Vec3d {
    double x = 0.0, y = 0.0, z = 0.0;

    constexpr Vec3d() = default;
    constexpr Vec3d(double xx, double yy, double zz) : x(xx), y(yy), z(zz) {}

    double &operator[](std::size_t i) { return i == 0 ? x : (i == 1 ? y : z); }
    const double &operator[](std::size_t i) const { return i == 0 ? x : (i == 1 ? y : z); }

    Vec3d operator-() const { return {-x, -y, -z}; }
    Vec3d operator+(const Vec3d &o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3d operator-(const Vec3d &o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3d operator*(double s) const { return {x * s, y * s, z * s}; }
    Vec3d operator/(double s) const { return {x / s, y / s, z / s}; }
    Vec3d &operator+=(const Vec3d &o) { x += o.x; y += o.y; z += o.z; return *this; }
    Vec3d &operator-=(const Vec3d &o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
    Vec3d &operator*=(double s) { x *= s; y *= s; z *= s; return *this; }
    Vec3d &operator/=(double s) { x /= s; y /= s; z /= s; return *this; }

    double Dot(const Vec3d &o) const { return x * o.x + y * o.y + z * o.z; }
    Vec3d Cross(const Vec3d &o) const {
        return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x};
    }
    double LengthSquared() const { return x * x + y * y + z * z; }
    double Length() const { return std::sqrt(LengthSquared()); }
    Vec3d Normalized() const {
        const double len = Length();
        return len > 0.0 ? Vec3d{x / len, y / len, z / len} : Vec3d{0.0, 0.0, 0.0};
    }
    inline Vec3d AnyPerpendicular() const;
};

inline Vec3d operator*(double s, const Vec3d &v) { return v * s; }

struct Vec4d {
    double x = 0.0, y = 0.0, z = 0.0, w = 1.0;

    constexpr Vec4d() = default;
    constexpr Vec4d(double xx, double yy, double zz, double ww) : x(xx), y(yy), z(zz), w(ww) {}
    static Vec4d FromWeighted(const Vec3d &p, double weight) {
        return {p.x * weight, p.y * weight, p.z * weight, weight};
    }

    double &operator[](std::size_t i) { return i == 0 ? x : (i == 1 ? y : (i == 2 ? z : w)); }
    const double &operator[](std::size_t i) const { return i == 0 ? x : (i == 1 ? y : (i == 2 ? z : w)); }

    Vec4d operator+(const Vec4d &o) const { return {x + o.x, y + o.y, z + o.z, w + o.w}; }
    Vec4d operator-(const Vec4d &o) const { return {x - o.x, y - o.y, z - o.z, w - o.w}; }
    Vec4d operator*(double s) const { return {x * s, y * s, z * s, w * s}; }
    Vec4d operator/(double s) const { return {x / s, y / s, z / s, w / s}; }
    Vec4d &operator+=(const Vec4d &o) { x += o.x; y += o.y; z += o.z; w += o.w; return *this; }
    Vec4d &operator-=(const Vec4d &o) { x -= o.x; y -= o.y; z -= o.z; w -= o.w; return *this; }

    Vec3d Weighted() const { return {x, y, z}; }
    Vec3d Project() const { return (w != 0.0) ? Vec3d{x / w, y / w, z / w} : Vec3d{}; }
};

inline Vec4d operator*(double s, const Vec4d &v) { return v * s; }

inline double ScalarTriple(const Vec3d &a, const Vec3d &b, const Vec3d &c) {
    return a.Dot(b.Cross(c));
}

struct Tolerance {
    double linear = 1e-7;
    double angular = 1e-9;
    double relative = 1e-12;

    bool IsZero(double v) const { return std::fabs(v) <= linear; }
    bool SameScalar(double a, double b) const { return std::fabs(a - b) <= linear; }
    bool SamePoint(const Vec3d &a, const Vec3d &b) const {
        return (a - b).LengthSquared() <= linear * linear;
    }
    bool SamePoint(const Vec2d &a, const Vec2d &b) const {
        return (a - b).LengthSquared() <= linear * linear;
    }
    bool SameDirection(const Vec3d &a, const Vec3d &b) const {
        return a.Cross(b).Length() <= angular && a.Dot(b) > 0.0;
    }
    bool ParallelDirection(const Vec3d &a, const Vec3d &b) const {
        return a.Cross(b).Length() <= angular;
    }
    bool SameRelative(double a, double b, double scale) const {
        return std::fabs(a - b) <= linear + relative * std::fabs(scale);
    }
};

struct Interval {
    double lo = 0.0, hi = 0.0;

    constexpr Interval() = default;
    constexpr explicit Interval(double v) : lo(v), hi(v) {}
    constexpr Interval(double l, double h) : lo(l), hi(h) {}

    static Interval Empty() {
        return {std::numeric_limits<double>::max(), std::numeric_limits<double>::lowest()};
    }
    bool IsEmpty() const { return lo > hi; }
    double Mid() const { return 0.5 * (lo + hi); }
    double Width() const { return hi - lo; }
    bool Contains(double v) const { return v >= lo && v <= hi; }
    bool Overlaps(const Interval &o) const { return lo <= o.hi && o.lo <= hi; }
    void Expand(double v) {
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    void Expand(const Interval &o) {
        if (o.lo < lo) lo = o.lo;
        if (o.hi > hi) hi = o.hi;
    }
    Interval Padded(double d) const { return {lo - d, hi + d}; }

    Interval operator+(const Interval &o) const { return {lo + o.lo, hi + o.hi}; }
    Interval operator-(const Interval &o) const { return {lo - o.hi, hi - o.lo}; }
    inline Interval operator*(const Interval &o) const;
};

struct Box3d {
    Interval x = Interval::Empty();
    Interval y = Interval::Empty();
    Interval z = Interval::Empty();

    bool IsEmpty() const { return x.IsEmpty() || y.IsEmpty() || z.IsEmpty(); }
    void Expand(const Vec3d &p) {
        x.Expand(p.x);
        y.Expand(p.y);
        z.Expand(p.z);
    }
    void Expand(const Box3d &o) {
        x.Expand(o.x);
        y.Expand(o.y);
        z.Expand(o.z);
    }
    bool Overlaps(const Box3d &o) const { return x.Overlaps(o.x) && y.Overlaps(o.y) && z.Overlaps(o.z); }
    bool Overlaps(const Box3d &o, double pad) const {
        return x.Padded(pad).Overlaps(o.x) && y.Padded(pad).Overlaps(o.y) && z.Padded(pad).Overlaps(o.z);
    }
    Vec3d Min() const { return {x.lo, y.lo, z.lo}; }
    Vec3d Max() const { return {x.hi, y.hi, z.hi}; }
    Vec3d Center() const { return {x.Mid(), y.Mid(), z.Mid()}; }
    Vec3d Extent() const { return {x.Width(), y.Width(), z.Width()}; }
    double Diagonal() const { return Extent().Length(); }
};

struct Mat3d {
    double m[3][3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};

    static Mat3d Identity() { return {}; }
    static inline Mat3d Zero();
    static inline Mat3d FromColumns(const Vec3d &c0, const Vec3d &c1, const Vec3d &c2);
    static inline Mat3d FromRows(const Vec3d &r0, const Vec3d &r1, const Vec3d &r2);
    static inline Mat3d Rotation(const Vec3d &axis, double angle);

    Vec3d Column(std::size_t i) const { return {m[0][i], m[1][i], m[2][i]}; }
    Vec3d Row(std::size_t i) const { return {m[i][0], m[i][1], m[i][2]}; }

    inline Vec3d operator*(const Vec3d &v) const;
    inline Mat3d operator*(const Mat3d &o) const;
    inline Mat3d operator+(const Mat3d &o) const;
    inline Mat3d operator*(double s) const;

    inline double Determinant() const;
    inline Mat3d Transposed() const;
    inline bool Inverse(Mat3d *out, const Tolerance &tol = {}) const;
    inline bool Solve(const Vec3d &b, Vec3d *out, const Tolerance &tol = {}) const;
};

struct Mat4d {
    double m[4][4] = {{1.0, 0.0, 0.0, 0.0},
                      {0.0, 1.0, 0.0, 0.0},
                      {0.0, 0.0, 1.0, 0.0},
                      {0.0, 0.0, 0.0, 1.0}};

    static Mat4d Identity() { return {}; }
    static inline Mat4d Translation(const Vec3d &t);
    static inline Mat4d Scaling(const Vec3d &s);
    static inline Mat4d Rotation(const Vec3d &axis, double angle);
    static inline Mat4d Frame(const Vec3d &origin, const Vec3d &z_axis, const Vec3d &x_axis);

    inline Mat3d LinearPart() const;
    Vec3d TranslationPart() const { return {m[0][3], m[1][3], m[2][3]}; }

    inline Mat4d operator*(const Mat4d &o) const;
    inline Vec3d TransformPoint(const Vec3d &p) const;
    inline Vec3d TransformVector(const Vec3d &v) const;
    inline Vec3d TransformNormal(const Vec3d &n) const;
    inline double LinearDeterminant() const;
    inline bool Inverse(Mat4d *out, const Tolerance &tol = {}) const;
};

// --- Conversions to and from the C types (same layout, copied). ---
inline CadVec3 ToC(const Vec3d &v) { return CadVec3{v.x, v.y, v.z}; }
inline Vec3d FromC(const CadVec3 &v) { return Vec3d{v.x, v.y, v.z}; }
inline CadVec2 ToC(const Vec2d &v) { return CadVec2{v.x, v.y}; }
inline Vec2d FromC(const CadVec2 &v) { return Vec2d{v.x, v.y}; }
inline CadVec4 ToC(const Vec4d &v) { return CadVec4{v.x, v.y, v.z, v.w}; }
inline Vec4d FromC(const CadVec4 &v) { return Vec4d{v.x, v.y, v.z, v.w}; }
inline CadTolerance ToC(const Tolerance &t) { return CadTolerance{t.linear, t.angular, t.relative}; }
inline Tolerance FromC(const CadTolerance &t) {
    Tolerance r;
    r.linear = t.linear;
    r.angular = t.angular;
    r.relative = t.relative;
    return r;
}
inline CadInterval ToC(const Interval &i) { return CadInterval{i.lo, i.hi}; }
inline Interval FromC(const CadInterval &i) { return Interval{i.lo, i.hi}; }
inline CadBox3 ToC(const Box3d &b) { return CadBox3{ToC(b.x), ToC(b.y), ToC(b.z)}; }
inline Box3d FromC(const CadBox3 &b) {
    Box3d r;
    r.x = FromC(b.x);
    r.y = FromC(b.y);
    r.z = FromC(b.z);
    return r;
}
inline CadMat3 ToC(const Mat3d &a) {
    CadMat3 r;
    for (std::size_t i = 0; i < 3; ++i)
        for (std::size_t j = 0; j < 3; ++j) r.m[i][j] = a.m[i][j];
    return r;
}
inline Mat3d FromC(const CadMat3 &a) {
    Mat3d r;
    for (std::size_t i = 0; i < 3; ++i)
        for (std::size_t j = 0; j < 3; ++j) r.m[i][j] = a.m[i][j];
    return r;
}
inline CadMat4 ToC(const Mat4d &a) {
    CadMat4 r;
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t j = 0; j < 4; ++j) r.m[i][j] = a.m[i][j];
    return r;
}
inline Mat4d FromC(const CadMat4 &a) {
    Mat4d r;
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t j = 0; j < 4; ++j) r.m[i][j] = a.m[i][j];
    return r;
}

static_assert(sizeof(Vec2d) == sizeof(CadVec2) && sizeof(Vec3d) == sizeof(CadVec3) &&
                  sizeof(Vec4d) == sizeof(CadVec4) && sizeof(Interval) == sizeof(CadInterval) &&
                  sizeof(Box3d) == sizeof(CadBox3) && sizeof(Mat3d) == sizeof(CadMat3) &&
                  sizeof(Mat4d) == sizeof(CadMat4) && sizeof(Tolerance) == sizeof(CadTolerance),
              "cad_math's C++ types and their C twins must keep one layout");

inline Vec3d Vec3d::AnyPerpendicular() const { return FromC(cad_vec3_any_perpendicular(ToC(*this))); }
inline Interval Interval::operator*(const Interval &o) const { return FromC(cad_interval_mul(ToC(*this), ToC(o))); }

inline Mat3d Mat3d::Zero() { return FromC(cad_mat3_zero()); }
inline Mat3d Mat3d::FromColumns(const Vec3d &c0, const Vec3d &c1, const Vec3d &c2) {
    return FromC(cad_mat3_from_columns(ToC(c0), ToC(c1), ToC(c2)));
}
inline Mat3d Mat3d::FromRows(const Vec3d &r0, const Vec3d &r1, const Vec3d &r2) {
    return FromC(cad_mat3_from_rows(ToC(r0), ToC(r1), ToC(r2)));
}
inline Mat3d Mat3d::Rotation(const Vec3d &axis, double angle) { return FromC(cad_mat3_rotation(ToC(axis), angle)); }
inline Vec3d Mat3d::operator*(const Vec3d &v) const {
    const CadMat3 a = ToC(*this);
    return FromC(cad_mat3_mul_vec(&a, ToC(v)));
}
inline Mat3d Mat3d::operator*(const Mat3d &o) const {
    const CadMat3 a = ToC(*this), b = ToC(o);
    return FromC(cad_mat3_mul(&a, &b));
}
inline Mat3d Mat3d::operator+(const Mat3d &o) const {
    const CadMat3 a = ToC(*this), b = ToC(o);
    return FromC(cad_mat3_add(&a, &b));
}
inline Mat3d Mat3d::operator*(double s) const {
    const CadMat3 a = ToC(*this);
    return FromC(cad_mat3_scale(&a, s));
}
inline double Mat3d::Determinant() const {
    const CadMat3 a = ToC(*this);
    return cad_mat3_determinant(&a);
}
inline Mat3d Mat3d::Transposed() const {
    const CadMat3 a = ToC(*this);
    return FromC(cad_mat3_transposed(&a));
}
inline bool Mat3d::Inverse(Mat3d *out, const Tolerance &tol) const {
    const CadMat3 a = ToC(*this);
    const CadTolerance t = ToC(tol);
    CadMat3 r;
    if (!cad_mat3_inverse(&a, &r, &t)) return false;
    *out = FromC(r);
    return true;
}
inline bool Mat3d::Solve(const Vec3d &b, Vec3d *out, const Tolerance &tol) const {
    const CadMat3 a = ToC(*this);
    const CadTolerance t = ToC(tol);
    CadVec3 r;
    if (!cad_mat3_solve(&a, ToC(b), &r, &t)) return false;
    *out = FromC(r);
    return true;
}

inline Mat4d Mat4d::Translation(const Vec3d &t) { return FromC(cad_mat4_translation(ToC(t))); }
inline Mat4d Mat4d::Scaling(const Vec3d &s) { return FromC(cad_mat4_scaling(ToC(s))); }
inline Mat4d Mat4d::Rotation(const Vec3d &axis, double angle) { return FromC(cad_mat4_rotation(ToC(axis), angle)); }
inline Mat4d Mat4d::Frame(const Vec3d &origin, const Vec3d &z_axis, const Vec3d &x_axis) {
    return FromC(cad_mat4_frame(ToC(origin), ToC(z_axis), ToC(x_axis)));
}
inline Mat3d Mat4d::LinearPart() const {
    const CadMat4 a = ToC(*this);
    return FromC(cad_mat4_linear_part(&a));
}
inline Mat4d Mat4d::operator*(const Mat4d &o) const {
    const CadMat4 a = ToC(*this), b = ToC(o);
    return FromC(cad_mat4_mul(&a, &b));
}
inline Vec3d Mat4d::TransformPoint(const Vec3d &p) const {
    const CadMat4 a = ToC(*this);
    return FromC(cad_mat4_transform_point(&a, ToC(p)));
}
inline Vec3d Mat4d::TransformVector(const Vec3d &v) const {
    const CadMat4 a = ToC(*this);
    return FromC(cad_mat4_transform_vector(&a, ToC(v)));
}
inline Vec3d Mat4d::TransformNormal(const Vec3d &n) const {
    const CadMat4 a = ToC(*this);
    return FromC(cad_mat4_transform_normal(&a, ToC(n)));
}
inline double Mat4d::LinearDeterminant() const {
    const CadMat4 a = ToC(*this);
    return cad_mat4_linear_determinant(&a);
}
inline bool Mat4d::Inverse(Mat4d *out, const Tolerance &tol) const {
    const CadMat4 a = ToC(*this);
    const CadTolerance t = ToC(tol);
    CadMat4 r;
    if (!cad_mat4_inverse(&a, &r, &t)) return false;
    *out = FromC(r);
    return true;
}

namespace math_detail {
inline std::vector<double> Take(CadDoubles &d) {
    std::vector<double> v(d.items, d.items + d.len);
    std::free(d.items);
    d = CadDoubles{nullptr, 0, 0};
    return v;
}
// A C array holding `v` (the caller frees it).
inline CadDoubles Give(const std::vector<double> &v) {
    CadDoubles d{static_cast<double *>(std::malloc((v.empty() ? 1 : v.size()) * sizeof(double))), v.size(),
                 v.empty() ? 1 : v.size()};
    for (std::size_t i = 0; i < v.size(); ++i) d.items[i] = v[i];
    return d;
}
}  // namespace math_detail

class MatrixNd {
public:
    MatrixNd() = default;
    MatrixNd(std::size_t rows, std::size_t cols) : rows_(rows), cols_(cols), a_(rows * cols, 0.0) {}

    std::size_t Rows() const { return rows_; }
    std::size_t Cols() const { return cols_; }
    double &operator()(std::size_t r, std::size_t c) { return a_[r * cols_ + c]; }
    double operator()(std::size_t r, std::size_t c) const { return a_[r * cols_ + c]; }

    void Fill(double v) { a_.assign(a_.size(), v); }
    void SetIdentity() {
        CadMatN v = View();
        cad_matn_set_identity(&v);
    }
    MatrixNd Transposed() const {
        const CadMatN v = View();
        CadMatN out = CAD_MATN_INIT;
        cad_matn_transposed(&v, &out);
        return Adopt(out);
    }
    MatrixNd operator*(const MatrixNd &o) const {
        const CadMatN a = View(), b = o.View();
        CadMatN out = CAD_MATN_INIT;
        cad_matn_mul(&a, &b, &out);
        return Adopt(out);
    }
    std::vector<double> operator*(const std::vector<double> &v) const {
        const CadMatN a = View();
        CadDoubles out = CAD_DOUBLES_INIT;
        cad_matn_mul_vec(&a, v.data(), v.size(), &out);
        return math_detail::Take(out);
    }

    bool SolveLU(const std::vector<double> &b, std::vector<double> *out, double tol = 1e-14) const {
        return Solve(cad_matn_solve_lu, b, out, tol);
    }
    bool SolveCholesky(const std::vector<double> &b, std::vector<double> *out, double tol = 1e-14) const {
        return Solve(cad_matn_solve_cholesky, b, out, tol);
    }
    bool SolveLeastSquares(const std::vector<double> &b, std::vector<double> *out, double tol = 1e-14) const {
        return Solve(cad_matn_solve_least_squares, b, out, tol);
    }

    // A C view of this matrix: valid while it lives and keeps its size.
    CadMatN View() const { return CadMatN{rows_, cols_, a_.empty() ? nullptr : const_cast<double *>(a_.data())}; }
    // Takes a C matrix's storage (freeing it).
    static MatrixNd Adopt(CadMatN &c) {
        MatrixNd m;
        m.rows_ = c.rows;
        m.cols_ = c.cols;
        if (c.a != nullptr) m.a_.assign(c.a, c.a + c.rows * c.cols);
        cad_matn_free(&c);
        return m;
    }

private:
    using SolveFn = bool (*)(const CadMatN *, const double *, std::size_t, CadDoubles *, double);
    bool Solve(SolveFn fn, const std::vector<double> &b, std::vector<double> *out, double tol) const {
        const CadMatN a = View();
        CadDoubles x = CAD_DOUBLES_INIT;
        const bool ok = fn(&a, b.data(), b.size(), &x, tol);
        if (ok) *out = math_detail::Take(x);
        else std::free(x.items);
        return ok;
    }

    std::size_t rows_ = 0, cols_ = 0;
    std::vector<double> a_;
};

inline bool Svd(const MatrixNd &a, MatrixNd *u, std::vector<double> *s, MatrixNd *v) {
    const CadMatN ca = a.View();
    CadMatN cu = CAD_MATN_INIT, cv = CAD_MATN_INIT;
    CadDoubles cs = CAD_DOUBLES_INIT;
    if (!cad_svd(&ca, u != nullptr ? &cu : nullptr, &cs, v != nullptr ? &cv : nullptr)) return false;
    *s = math_detail::Take(cs);
    if (u != nullptr) *u = MatrixNd::Adopt(cu);
    if (v != nullptr) *v = MatrixNd::Adopt(cv);
    return true;
}

inline int MatrixRank(const MatrixNd &a, double relative_tolerance = 1e-10) {
    const CadMatN ca = a.View();
    return cad_matrix_rank(&ca, relative_tolerance);
}

inline int NullSpace(const MatrixNd &a, std::vector<std::vector<double>> *basis, double relative_tolerance = 1e-10) {
    const CadMatN ca = a.View();
    CadMatN rows = CAD_MATN_INIT;
    const int count = cad_null_space(&ca, &rows, relative_tolerance);
    basis->clear();
    for (std::size_t r = 0; r < rows.rows; ++r) basis->emplace_back(rows.a + r * rows.cols, rows.a + (r + 1) * rows.cols);
    cad_matn_free(&rows);
    return count;
}

enum class SolveStatus { Converged, MaxIterations, Diverged, Singular };

struct SolveResult {
    SolveStatus status = SolveStatus::MaxIterations;
    int iterations = 0;
    double residual = 0.0;
    bool Ok() const { return status == SolveStatus::Converged; }
};

struct SolveOptions {
    int max_iterations = 100;
    double f_tol = 1e-12;
    double x_tol = 1e-12;
};

namespace math_detail {
inline CadSolveOptions ToC(const SolveOptions &o) { return CadSolveOptions{o.max_iterations, o.f_tol, o.x_tol}; }
inline SolveResult FromC(const CadSolveResult &r) {
    SolveResult out;
    switch (r.status) {
        case CAD_SOLVE_CONVERGED: out.status = SolveStatus::Converged; break;
        case CAD_SOLVE_MAX_ITERATIONS: out.status = SolveStatus::MaxIterations; break;
        case CAD_SOLVE_DIVERGED: out.status = SolveStatus::Diverged; break;
        case CAD_SOLVE_SINGULAR: out.status = SolveStatus::Singular; break;
    }
    out.iterations = r.iterations;
    out.residual = r.residual;
    return out;
}
using ScalarFn = std::function<double(double)>;
using ScalarDerivFn = std::function<double(double, double *)>;
using ResidualFn = std::function<void(const std::vector<double> &, std::vector<double> *, MatrixNd *)>;
inline double CallScalar(double x, void *ctx) { return (*static_cast<const ScalarFn *>(ctx))(x); }
inline double CallScalarDeriv(double x, double *deriv, void *ctx) {
    return (*static_cast<const ScalarDerivFn *>(ctx))(x, deriv);
}
// The residual callback through C: r and j go over as C++ containers,
// and come back at whatever size the callback left them.
inline void CallResidual(const double *x, std::size_t n, CadDoubles *r, CadMatN *j, void *ctx) {
    const std::vector<double> xv(x, x + n);
    std::vector<double> rv(r->items, r->items + r->len);
    CadMatN jv = *j;
    MatrixNd jm = MatrixNd::Adopt(jv);
    (*static_cast<const ResidualFn *>(ctx))(xv, &rv, &jm);
    std::free(r->items);
    *r = Give(rv);
    *j = CAD_MATN_INIT;
    cad_matn_resize(j, jm.Rows(), jm.Cols());
    for (std::size_t a = 0; a < jm.Rows(); ++a)
        for (std::size_t b = 0; b < jm.Cols(); ++b) j->a[a * jm.Cols() + b] = jm(a, b);
}
}  // namespace math_detail

inline SolveResult NewtonBracketed(const std::function<double(double, double *)> &f, double a, double b, double *root,
                                   const SolveOptions &opt = {}) {
    const CadSolveOptions o = math_detail::ToC(opt);
    return math_detail::FromC(
        cad_newton_bracketed(math_detail::CallScalarDeriv, const_cast<math_detail::ScalarDerivFn *>(&f), a, b, root, &o));
}

inline SolveResult BrentRoot(const std::function<double(double)> &f, double a, double b, double *root,
                             const SolveOptions &opt = {}) {
    const CadSolveOptions o = math_detail::ToC(opt);
    return math_detail::FromC(
        cad_brent_root(math_detail::CallScalar, const_cast<math_detail::ScalarFn *>(&f), a, b, root, &o));
}

inline SolveResult BrentMinimize(const std::function<double(double)> &f, double a, double b, double *arg_min,
                                 double *min_value, const SolveOptions &opt = {}) {
    const CadSolveOptions o = math_detail::ToC(opt);
    return math_detail::FromC(cad_brent_minimize(math_detail::CallScalar, const_cast<math_detail::ScalarFn *>(&f), a,
                                                 b, arg_min, min_value, &o));
}

inline SolveResult NewtonSolve(
    const std::function<void(const std::vector<double> &, std::vector<double> *, MatrixNd *)> &residual_and_jacobian,
    std::vector<double> *x, const SolveOptions &opt = {}) {
    const CadSolveOptions o = math_detail::ToC(opt);
    CadDoubles cx = math_detail::Give(*x);
    const CadSolveResult r = cad_newton_solve(
        math_detail::CallResidual, const_cast<math_detail::ResidualFn *>(&residual_and_jacobian), &cx, &o);
    *x = math_detail::Take(cx);
    return math_detail::FromC(r);
}

inline SolveResult LevenbergMarquardt(
    const std::function<void(const std::vector<double> &, std::vector<double> *, MatrixNd *)> &residual_and_jacobian,
    std::vector<double> *x, std::size_t residual_count, const SolveOptions &opt = {}, double lambda0 = 1e-3) {
    const CadSolveOptions o = math_detail::ToC(opt);
    CadDoubles cx = math_detail::Give(*x);
    const CadSolveResult r =
        cad_levenberg_marquardt(math_detail::CallResidual, const_cast<math_detail::ResidualFn *>(&residual_and_jacobian),
                                &cx, residual_count, &o, lambda0);
    *x = math_detail::Take(cx);
    return math_detail::FromC(r);
}

inline void GaussLegendreRule(int n, std::vector<double> *nodes, std::vector<double> *weights) {
    CadDoubles cn = CAD_DOUBLES_INIT, cw = CAD_DOUBLES_INIT;
    cad_gauss_legendre_rule(n, &cn, &cw);
    *nodes = math_detail::Take(cn);
    *weights = math_detail::Take(cw);
}

inline double GaussLegendre(const std::function<double(double)> &f, double a, double b, int n) {
    return cad_gauss_legendre(math_detail::CallScalar, const_cast<math_detail::ScalarFn *>(&f), a, b, n);
}

inline double AdaptiveQuadrature(const std::function<double(double)> &f, double a, double b, double abs_tol = 1e-10,
                                 int max_depth = 24, double *out_error = nullptr) {
    return cad_adaptive_quadrature(math_detail::CallScalar, const_cast<math_detail::ScalarFn *>(&f), a, b, abs_tol,
                                   max_depth, out_error);
}

}  // namespace cad
#endif

#endif  // MEP_CAD_MATH_H
