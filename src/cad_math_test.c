// Windowless coverage for cad_math.h (plans/CAD_FEM_PLAN.md Part 0.1).
// Pure CPU arithmetic with no backend of any kind, so unlike
// mep-model3d-doc-test this binary links nothing but its own translation
// unit -- no gfx, no X11, no GL.
//
// The interesting tests here are the ones that check a *property* rather
// than a recorded value: a Gauss-Legendre rule of order n integrating
// every polynomial up to degree 2n-1 exactly, a rotation matrix staying
// orthonormal, a transformed normal staying perpendicular to its
// transformed surface under non-uniform scaling. Those catch the whole
// class of algorithm mistakes that a hand-computed expected value cannot,
// because a wrong implementation and a wrong expectation are usually
// wrong the same way.

#include "cad_math.h"

#include "base/mt19937.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int g_checks = 0;

static void Check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

// Element access on a row-major CadMatN.
#define MAT(mat, r, c) ((mat).a[(r) * (mat).cols + (c)])

static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }
static bool Near10(double a, double b) { return Near(a, b, 1e-10); }
static bool NearVec(CadVec3 a, CadVec3 b, double tol) { return cad_v3_length(cad_v3_sub(a, b)) <= tol; }
static bool NearVec10(CadVec3 a, CadVec3 b) { return NearVec(a, b, 1e-10); }
static double MaxD(double a, double b) { return a < b ? b : a; }

static CadVec3 Column3(const CadMat3 *m, size_t i) { return cad_v3(m->m[0][i], m->m[1][i], m->m[2][i]); }

static void TestVectors(void) {
    const CadVec3 a = cad_v3(1.0, 2.0, 3.0);
    const CadVec3 b = cad_v3(4.0, 5.0, 6.0);
    CHECK(Near10(cad_v3_dot(a, b), 32.0));
    CHECK(NearVec10(cad_v3_cross(a, b), cad_v3(-3.0, 6.0, -3.0)));
    CHECK(Near10(cad_v3_length(a), sqrt(14.0)));
    CHECK(Near10(cad_v3_length(cad_v3_normalized(a)), 1.0));
    // Cross product is antisymmetric, and both operands are perpendicular
    // to the result -- the invariants that catch a transposed term.
    CHECK(NearVec10(cad_v3_cross(a, b), cad_v3_neg(cad_v3_cross(b, a))));
    CHECK(Near10(cad_v3_dot(a, cad_v3_cross(a, b)), 0.0));
    CHECK(Near10(cad_v3_dot(b, cad_v3_cross(a, b)), 0.0));

    // Degenerate normalization returns zero rather than NaN: callers in
    // the kernel test the result's length instead of guarding every call.
    const CadVec3 zero = cad_v3(0.0, 0.0, 0.0);
    CHECK(Near10(cad_v3_length(cad_v3_normalized(zero)), 0.0));

    // AnyPerpendicular over every axis, including the cases the naive
    // "always cross with Z" implementation gets wrong.
    const CadVec3 dirs[5] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}, {0.0, 0.0, -1.0}, {1.0, 1.0, 1.0}};
    for (size_t i = 0; i < 5; ++i) {
        const CadVec3 u = cad_v3_normalized(dirs[i]);
        const CadVec3 p = cad_vec3_any_perpendicular(u);
        CHECK(Near(cad_v3_length(p), 1.0, 1e-12));
        CHECK(Near(cad_v3_dot(p, u), 0.0, 1e-12));
    }

    const CadVec2 p2 = cad_v2(3.0, 4.0);
    CHECK(Near10(cad_v2_length(p2), 5.0));
    CHECK(Near10(cad_v2_cross(p2, cad_v2_perp(p2)), 25.0));
    CHECK(Near10(cad_v2_dot(p2, cad_v2_perp(p2)), 0.0));
    CHECK(Near10(cad_scalar_triple(cad_v3(1, 0, 0), cad_v3(0, 1, 0), cad_v3(0, 0, 1)), 1.0));
}

static void TestTolerance(void) {
    const CadTolerance tol = cad_tolerance_default();
    CHECK(cad_tol_same_point3(&tol, cad_v3(0.0, 0.0, 0.0), cad_v3(1e-9, 0.0, 0.0)));
    CHECK(!cad_tol_same_point3(&tol, cad_v3(0.0, 0.0, 0.0), cad_v3(1e-5, 0.0, 0.0)));
    CHECK(cad_tol_same_direction(&tol, cad_v3(1, 0, 0), cad_v3(1, 0, 0)));
    // Antiparallel is parallel but not the same direction -- the
    // distinction every face-orientation test depends on.
    CHECK(!cad_tol_same_direction(&tol, cad_v3(1, 0, 0), cad_v3(-1, 0, 0)));
    CHECK(cad_tol_parallel_direction(&tol, cad_v3(1, 0, 0), cad_v3(-1, 0, 0)));
    // A per-entity tolerance really is per-entity: a looser one accepts
    // what the default rejects. This is the whole point of the struct.
    CadTolerance loose = cad_tolerance_default();
    loose.linear = 1e-3;
    CHECK(cad_tol_same_point3(&loose, cad_v3(0.0, 0.0, 0.0), cad_v3(1e-5, 0.0, 0.0)));
    CHECK(cad_tol_same_relative(&tol, 1000.0, 1000.0 + 1e-8, 1000.0));
}

static void TestInterval(void) {
    const CadInterval a = cad_interval(1.0, 3.0);
    const CadInterval b = cad_interval(-2.0, 4.0);
    CHECK(cad_interval_overlaps(a, b));
    CHECK(!cad_interval_overlaps(a, cad_interval(5.0, 6.0)));
    CHECK(cad_interval_overlaps(cad_interval_padded(a, 3.0), cad_interval(5.0, 6.0)));
    CHECK(Near10(cad_interval_mid(a), 2.0));
    CHECK(Near10(cad_interval_width(a), 2.0));
    const CadInterval sum = cad_interval_add(a, b);
    CHECK(Near10(sum.lo, -1.0) && Near10(sum.hi, 7.0));
    const CadInterval diff = cad_interval_sub(a, b);
    CHECK(Near10(diff.lo, -3.0) && Near10(diff.hi, 5.0));
    // Multiplication across zero is where a sign-case implementation goes
    // wrong: [1,3]*[-2,4] must be [-6,12], not [-2,12].
    const CadInterval prod = cad_interval_mul(a, b);
    CHECK(Near10(prod.lo, -6.0) && Near10(prod.hi, 12.0));
    const CadInterval both_negative = cad_interval_mul(cad_interval(-3.0, -1.0), cad_interval(-4.0, -2.0));
    CHECK(Near10(both_negative.lo, 2.0) && Near10(both_negative.hi, 12.0));

    CadInterval empty = cad_interval_empty();
    CHECK(cad_interval_is_empty(empty));
    cad_interval_expand(&empty, 5.0);
    CHECK(!cad_interval_is_empty(empty) && Near10(empty.lo, 5.0) && Near10(empty.hi, 5.0));

    CadBox3 box = cad_box3_empty();
    CHECK(cad_box3_is_empty(&box));
    cad_box3_expand(&box, cad_v3(0.0, 0.0, 0.0));
    cad_box3_expand(&box, cad_v3(1.0, 2.0, 2.0));
    CHECK(!cad_box3_is_empty(&box));
    CHECK(Near10(cad_box3_diagonal(&box), 3.0));
    CHECK(NearVec10(cad_box3_center(&box), cad_v3(0.5, 1.0, 1.0)));
    CadBox3 other = cad_box3_empty();
    cad_box3_expand(&other, cad_v3(2.0, 2.0, 2.0));
    cad_box3_expand(&other, cad_v3(3.0, 3.0, 3.0));
    CHECK(!cad_box3_overlaps(&box, &other));
    CHECK(cad_box3_overlaps_padded(&box, &other, 1.5));
}

static void TestMat3d(void) {
    const CadTolerance deftol = cad_tolerance_default();
    // A rotation must be orthonormal with determinant +1, and rotating by
    // an angle then by its negative must return the identity.
    const CadVec3 axis = cad_v3_normalized(cad_v3(1.0, 2.0, 3.0));
    const CadMat3 r = cad_mat3_rotation(axis, 0.7);
    CHECK(Near(cad_mat3_determinant(&r), 1.0, 1e-12));
    const CadMat3 rt = cad_mat3_transposed(&r);
    const CadMat3 should_be_identity = cad_mat3_mul(&r, &rt);
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) CHECK(Near(should_be_identity.m[i][j], i == j ? 1.0 : 0.0, 1e-12));
    // The rotation axis itself is fixed by the rotation.
    CHECK(NearVec(cad_mat3_mul_vec(&r, axis), axis, 1e-12));
    const CadMat3 back = cad_mat3_rotation(axis, -0.7);
    CHECK(NearVec(cad_mat3_mul_vec(&back, cad_mat3_mul_vec(&r, cad_v3(1.0, 0.0, 0.0))), cad_v3(1.0, 0.0, 0.0), 1e-12));

    // A known 90-degree rotation about Z, checked against the answer
    // anyone can verify by hand.
    const CadMat3 rz = cad_mat3_rotation(cad_v3(0, 0, 1), CAD_HALF_PI);
    CHECK(NearVec(cad_mat3_mul_vec(&rz, cad_v3(1, 0, 0)), cad_v3(0, 1, 0), 1e-12));

    const CadMat3 general = cad_mat3_from_rows(cad_v3(2, 1, 1), cad_v3(1, 3, 2), cad_v3(1, 0, 0));
    CadMat3 inv = cad_mat3_identity();
    CHECK(cad_mat3_inverse(&general, &inv, &deftol));
    const CadMat3 product = cad_mat3_mul(&general, &inv);
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) CHECK(Near(product.m[i][j], i == j ? 1.0 : 0.0, 1e-12));

    CadVec3 solved = cad_v3(0.0, 0.0, 0.0);
    CHECK(cad_mat3_solve(&general, cad_v3(4, 5, 1), &solved, &deftol));
    CHECK(NearVec(cad_mat3_mul_vec(&general, solved), cad_v3(4, 5, 1), 1e-12));

    // Singular matrices report failure instead of returning infinities.
    const CadMat3 singular = cad_mat3_from_rows(cad_v3(1, 2, 3), cad_v3(2, 4, 6), cad_v3(1, 1, 1));
    CadMat3 unused = cad_mat3_identity();
    CHECK(!cad_mat3_inverse(&singular, &unused, &deftol));

    const CadMat3 cols = cad_mat3_from_columns(cad_v3(1, 2, 3), cad_v3(4, 5, 6), cad_v3(7, 8, 9));
    CHECK(NearVec10(Column3(&cols, 1), cad_v3(4, 5, 6)));
}

static void TestMat4d(void) {
    const CadTolerance deftol = cad_tolerance_default();
    const CadMat4 t = cad_mat4_translation(cad_v3(1, 2, 3));
    CHECK(NearVec10(cad_mat4_transform_point(&t, cad_v3(0, 0, 0)), cad_v3(1, 2, 3)));
    // A direction is unaffected by translation; a point is not. Getting
    // these two swapped is the single most common transform bug.
    CHECK(NearVec10(cad_mat4_transform_vector(&t, cad_v3(1, 0, 0)), cad_v3(1, 0, 0)));

    const CadMat4 rot = cad_mat4_rotation(cad_v3(0, 0, 1), CAD_HALF_PI);
    const CadMat4 composed = cad_mat4_mul(&t, &rot);
    CHECK(NearVec(cad_mat4_transform_point(&composed, cad_v3(1, 0, 0)), cad_v3(1, 3, 3), 1e-12));
    CadMat4 inv = cad_mat4_identity();
    CHECK(cad_mat4_inverse(&composed, &inv, &deftol));
    CHECK(NearVec(cad_mat4_transform_point(&inv, cad_mat4_transform_point(&composed, cad_v3(5, 6, 7))),
                  cad_v3(5, 6, 7), 1e-12));

    // Frame() orthonormalizes: given an x hint that is not perpendicular
    // to z (exactly what real STEP files carry), the result must still be
    // an orthonormal frame whose z is the one that was asked for.
    const CadMat4 frame = cad_mat4_frame(cad_v3(1, 1, 1), cad_v3(0, 0, 2), cad_v3(1.0, 0.0, 0.5));
    const CadMat3 lin = cad_mat4_linear_part(&frame);
    for (size_t i = 0; i < 3; ++i) CHECK(Near(cad_v3_length(Column3(&lin, i)), 1.0, 1e-12));
    CHECK(Near(cad_v3_dot(Column3(&lin, 0), Column3(&lin, 1)), 0.0, 1e-12));
    CHECK(Near(cad_v3_dot(Column3(&lin, 1), Column3(&lin, 2)), 0.0, 1e-12));
    CHECK(Near(cad_v3_dot(Column3(&lin, 0), Column3(&lin, 2)), 0.0, 1e-12));
    CHECK(NearVec(Column3(&lin, 2), cad_v3(0, 0, 1), 1e-12));
    CHECK(Near(cad_mat3_determinant(&lin), 1.0, 1e-12));
    // A degenerate x hint (parallel to z) must not produce a garbage
    // frame -- it falls back to an arbitrary perpendicular.
    const CadMat4 degenerate = cad_mat4_frame(cad_v3(0, 0, 0), cad_v3(0, 0, 1), cad_v3(0, 0, 5));
    const CadMat3 degenerate_lin = cad_mat4_linear_part(&degenerate);
    CHECK(Near(cad_mat3_determinant(&degenerate_lin), 1.0, 1e-12));

    // The normal transform under non-uniform scaling: a plane's normal
    // must stay perpendicular to two independent in-plane directions
    // after the transform. TransformVector would fail this, which is the
    // entire reason TransformNormal exists.
    const CadMat4 squash = cad_mat4_scaling(cad_v3(1.0, 4.0, 1.0));
    const CadVec3 normal = cad_v3_normalized(cad_v3(1.0, 1.0, 0.0));
    const CadVec3 in_plane_a = cad_v3_normalized(cad_v3(1.0, -1.0, 0.0));
    const CadVec3 in_plane_b = cad_v3(0.0, 0.0, 1.0);
    const CadVec3 moved_normal = cad_mat4_transform_normal(&squash, normal);
    CHECK(Near(cad_v3_dot(cad_v3_normalized(moved_normal),
                          cad_v3_normalized(cad_mat4_transform_vector(&squash, in_plane_a))),
               0.0, 1e-12));
    CHECK(Near(cad_v3_dot(cad_v3_normalized(moved_normal),
                          cad_v3_normalized(cad_mat4_transform_vector(&squash, in_plane_b))),
               0.0, 1e-12));
    CHECK(fabs(cad_v3_dot(normal, cad_v3_normalized(cad_mat4_transform_vector(&squash, in_plane_a)))) > 0.1);
}

static void TestMatrixNd(void) {
    CadMatN a = CAD_MATN_INIT;
    cad_matn_resize(&a, 3, 3);
    MAT(a, 0, 0) = 2.0; MAT(a, 0, 1) = 1.0; MAT(a, 0, 2) = 1.0;
    MAT(a, 1, 0) = 1.0; MAT(a, 1, 1) = 3.0; MAT(a, 1, 2) = 2.0;
    MAT(a, 2, 0) = 1.0; MAT(a, 2, 1) = 0.0; MAT(a, 2, 2) = 0.0;
    const double rhs[3] = {4.0, 5.0, 1.0};
    CadDoubles x = CAD_DOUBLES_INIT;
    CHECK(cad_matn_solve_lu(&a, rhs, 3, &x, 1e-14));
    CadDoubles check = CAD_DOUBLES_INIT;
    cad_matn_mul_vec(&a, x.items, x.len, &check);
    for (size_t i = 0; i < 3; ++i) CHECK(Near(check.items[i], rhs[i], 1e-12));

    // Cholesky on a symmetric positive-definite matrix, and its refusal
    // on one that is not -- the refusal is load-bearing, since it is how
    // LevenbergMarquardt detects that its damping is too small.
    CadMatN spd = CAD_MATN_INIT;
    cad_matn_resize(&spd, 3, 3);
    MAT(spd, 0, 0) = 4.0; MAT(spd, 0, 1) = 1.0; MAT(spd, 0, 2) = 1.0;
    MAT(spd, 1, 0) = 1.0; MAT(spd, 1, 1) = 3.0; MAT(spd, 1, 2) = 0.0;
    MAT(spd, 2, 0) = 1.0; MAT(spd, 2, 1) = 0.0; MAT(spd, 2, 2) = 2.0;
    CadDoubles xs = CAD_DOUBLES_INIT;
    CHECK(cad_matn_solve_cholesky(&spd, rhs, 3, &xs, 1e-14));
    CadDoubles check_spd = CAD_DOUBLES_INIT;
    cad_matn_mul_vec(&spd, xs.items, xs.len, &check_spd);
    for (size_t i = 0; i < 3; ++i) CHECK(Near(check_spd.items[i], rhs[i], 1e-12));
    CadMatN indefinite = CAD_MATN_INIT;
    cad_matn_resize(&indefinite, 2, 2);
    MAT(indefinite, 0, 0) = 1.0; MAT(indefinite, 0, 1) = 2.0;
    MAT(indefinite, 1, 0) = 2.0; MAT(indefinite, 1, 1) = 1.0;
    const double small_rhs[2] = {1.0, 1.0};
    CadDoubles unused = CAD_DOUBLES_INIT;
    CHECK(!cad_matn_solve_cholesky(&indefinite, small_rhs, 2, &unused, 1e-14));

    // Least squares: fit y = m*x + c to four exactly-collinear points, so
    // the answer is known and the residual should be zero.
    CadMatN design = CAD_MATN_INIT;
    cad_matn_resize(&design, 4, 2);
    double ys[4];
    for (size_t i = 0; i < 4; ++i) {
        const double xi = (double)i;
        MAT(design, i, 0) = xi;
        MAT(design, i, 1) = 1.0;
        ys[i] = 3.0 * xi + 7.0;
    }
    CadDoubles fit = CAD_DOUBLES_INIT;
    CHECK(cad_matn_solve_least_squares(&design, ys, 4, &fit, 1e-14));
    CHECK(Near(fit.items[0], 3.0, 1e-10));
    CHECK(Near(fit.items[1], 7.0, 1e-10));

    // Over-determined and genuinely inconsistent: the least-squares
    // answer must be the normal-equation solution, not a failure.
    double noisy[4] = {ys[0], ys[1], ys[2], ys[3]};
    noisy[0] += 1.0;
    noisy[3] -= 1.0;
    CadDoubles noisy_fit = CAD_DOUBLES_INIT;
    CHECK(cad_matn_solve_least_squares(&design, noisy, 4, &noisy_fit, 1e-14));
    // Residual must be orthogonal to both columns of the design matrix --
    // the defining property of a least-squares solution.
    CadDoubles predicted = CAD_DOUBLES_INIT;
    cad_matn_mul_vec(&design, noisy_fit.items, noisy_fit.len, &predicted);
    double dot_col0 = 0.0;
    double dot_col1 = 0.0;
    for (size_t i = 0; i < 4; ++i) {
        const double r = noisy[i] - predicted.items[i];
        dot_col0 += r * MAT(design, i, 0);
        dot_col1 += r * MAT(design, i, 1);
    }
    CHECK(Near(dot_col0, 0.0, 1e-10));
    CHECK(Near(dot_col1, 0.0, 1e-10));

    free(x.items);
    free(check.items);
    free(xs.items);
    free(check_spd.items);
    free(unused.items);
    free(fit.items);
    free(noisy_fit.items);
    free(predicted.items);
    cad_matn_free(&a);
    cad_matn_free(&spd);
    cad_matn_free(&indefinite);
    cad_matn_free(&design);
}

// cos(x) - x has its single root near 0.739085133215.
static double CosMinusX(double x, void *ctx) {
    (void)ctx;
    return cos(x) - x;
}
static double CosMinusXDeriv(double x, double *d, void *ctx) {
    (void)ctx;
    *d = -sin(x) - 1.0;
    return cos(x) - x;
}
static double LinearMinus2(double x, void *ctx) {
    (void)ctx;
    return x - 2.0;
}
static double Cubic(double x, double *d, void *ctx) {
    (void)ctx;
    *d = 3.0 * x * x;
    return x * x * x;
}

static void TestRootFinding(void) {
    const CadSolveOptions defopt = CAD_SOLVE_OPTIONS_INIT;
    double root = 0.0;
    CadSolveResult r = cad_newton_bracketed(CosMinusXDeriv, NULL, 0.0, 1.0, &root, &defopt);
    CHECK(r.status == CAD_SOLVE_CONVERGED);
    CHECK(Near(root, 0.7390851332151607, 1e-12));

    double broot = 0.0;
    r = cad_brent_root(CosMinusX, NULL, 0.0, 1.0, &broot, &defopt);
    CHECK(r.status == CAD_SOLVE_CONVERGED);
    CHECK(Near(broot, 0.7390851332151607, 1e-10));

    // No sign change in the bracket is reported, not papered over with an
    // endpoint -- the caller (a curve-parameter search) needs to know.
    double bad = 0.0;
    r = cad_brent_root(CosMinusX, NULL, 2.0, 3.0, &bad, &defopt);
    CHECK(r.status == CAD_SOLVE_DIVERGED);
    r = cad_newton_bracketed(CosMinusXDeriv, NULL, 2.0, 3.0, &bad, &defopt);
    CHECK(r.status == CAD_SOLVE_DIVERGED);

    // An exact root sitting on a bracket endpoint.
    double exact = 0.0;
    r = cad_brent_root(LinearMinus2, NULL, 2.0, 5.0, &exact, &defopt);
    CHECK(r.status == CAD_SOLVE_CONVERGED && Near10(exact, 2.0));

    // A deliberately nasty one for the bisection safety net: x^3 is flat
    // at its root, so the Newton step alone converges only linearly (by a
    // factor of 2/3 per step) and the "not halving fast enough" guard has
    // to take over with bisection or the iteration crawls.
    //
    // Note what a flat root does to the two convergence criteria, because
    // it is not a defect and callers doing point-inversion on a
    // tangentially-touching surface will meet it: stopping at
    // |f| <= 1e-12 means stopping at |x| <= 1e-4, since f is the *cube* of
    // the distance from the root. A residual tolerance cannot locate a
    // triple root more precisely than its own cube root. Only the step
    // criterion can, which is exactly why CadSolveOptions carries both.
    double cube_root = 0.0;
    r = cad_newton_bracketed(Cubic, NULL, -1.0, 2.0, &cube_root, &defopt);
    CHECK(r.status == CAD_SOLVE_CONVERGED);
    CHECK(r.residual <= 1e-12);     // the contract it was asked for
    CHECK(fabs(cube_root) < 1e-3);  // all that residual can imply here

    // Forcing convergence through the step criterion instead pins the
    // root to full precision -- and takes the bisection path the whole
    // way, so this is the real test of the safety net.
    CadSolveOptions step_only = CAD_SOLVE_OPTIONS_INIT;
    step_only.f_tol = 0.0;
    step_only.x_tol = 1e-12;
    r = cad_newton_bracketed(Cubic, NULL, -1.0, 2.0, &cube_root, &step_only);
    CHECK(r.status == CAD_SOLVE_CONVERGED);
    CHECK(Near(cube_root, 0.0, 1e-9));
}

static double Quad(double x, void *ctx) {
    (void)ctx;
    return (x - 1.5) * (x - 1.5) + 2.0;
}
static double Quartic(double x, void *ctx) {
    (void)ctx;
    return pow(x - 0.3, 4.0) + 1.0;
}
static double DistSqToCircle(double t, void *ctx) {
    const CadVec2 *target = (const CadVec2 *)ctx;
    const CadVec2 on_circle = cad_v2(cos(t), sin(t));
    return cad_v2_length_squared(cad_v2_sub(on_circle, *target));
}

static void TestMinimize(void) {
    const CadSolveOptions defopt = CAD_SOLVE_OPTIONS_INIT;
    // A parabola with its minimum at 1.5, then a case the parabolic fit
    // cannot shortcut.
    double arg = 0.0;
    double val = 0.0;
    CadSolveResult r = cad_brent_minimize(Quad, NULL, -5.0, 10.0, &arg, &val, &defopt);
    CHECK(r.status == CAD_SOLVE_CONVERGED);
    CHECK(Near(arg, 1.5, 1e-7));
    CHECK(Near(val, 2.0, 1e-12));

    r = cad_brent_minimize(Quartic, NULL, -2.0, 2.0, &arg, &val, &defopt);
    CHECK(r.status == CAD_SOLVE_CONVERGED);
    CHECK(Near(arg, 0.3, 1e-3));

    // The shape point-projection actually hits: squared distance from a
    // point to a unit circle, parameterized by angle.
    CadVec2 target = cad_v2(2.0, 0.5);
    r = cad_brent_minimize(DistSqToCircle, &target, -1.0, 1.0, &arg, &val, &defopt);
    CHECK(r.status == CAD_SOLVE_CONVERGED);
    CHECK(Near(arg, atan2(0.5, 2.0), 1e-6));
}

// x^2 + y^2 = 4, x*y = 1.
static void CircleHyperbola(const double *v, size_t n, CadDoubles *r, CadMatN *j, void *ctx) {
    (void)n;
    (void)ctx;
    const double x = v[0];
    const double y = v[1];
    r->items[0] = x * x + y * y - 4.0;
    r->items[1] = x * y - 1.0;
    MAT(*j, 0, 0) = 2.0 * x;
    MAT(*j, 0, 1) = 2.0 * y;
    MAT(*j, 1, 0) = y;
    MAT(*j, 1, 1) = x;
}
static void SingularSystem(const double *v2, size_t n, CadDoubles *r2, CadMatN *j2, void *ctx) {
    (void)n;
    (void)ctx;
    r2->items[0] = v2[0] + v2[1] - 1.0;
    r2->items[1] = 2.0 * v2[0] + 2.0 * v2[1] - 5.0;
    MAT(*j2, 0, 0) = 1.0;
    MAT(*j2, 0, 1) = 1.0;
    MAT(*j2, 1, 0) = 2.0;
    MAT(*j2, 1, 1) = 2.0;
}

static void SetDoubles(CadDoubles *d, size_t n, const double *values) {
    d->items = (double *)malloc(n * sizeof(double));
    if (d->items == NULL) abort();
    d->len = n;
    d->cap = n;
    for (size_t i = 0; i < n; ++i) d->items[i] = values[i];
}

static void TestNewtonSolve(void) {
    const CadSolveOptions defopt = CAD_SOLVE_OPTIONS_INIT;
    // x^2 + y^2 = 4, x*y = 1 -- two residuals, two unknowns, solved from
    // a start near the (1.93, 0.518) branch.
    CadDoubles v = CAD_DOUBLES_INIT;
    const double v0[2] = {2.0, 0.4};
    SetDoubles(&v, 2, v0);
    const CadSolveResult r = cad_newton_solve(CircleHyperbola, NULL, &v, &defopt);
    CHECK(r.status == CAD_SOLVE_CONVERGED);
    CHECK(Near(v.items[0] * v.items[0] + v.items[1] * v.items[1], 4.0, 1e-10));
    CHECK(Near(v.items[0] * v.items[1], 1.0, 1e-10));

    // A singular Jacobian is reported as such rather than producing NaNs.
    CadDoubles w = CAD_DOUBLES_INIT;
    const double w0[2] = {0.0, 0.0};
    SetDoubles(&w, 2, w0);
    CHECK(cad_newton_solve(SingularSystem, NULL, &w, &defopt).status == CAD_SOLVE_SINGULAR);
    free(v.items);
    free(w.items);
}

static void Rosenbrock(const double *v, size_t n, CadDoubles *r, CadMatN *j, void *ctx) {
    (void)n;
    (void)ctx;
    const double x = v[0];
    const double y = v[1];
    r->items[0] = 10.0 * (y - x * x);
    r->items[1] = 1.0 - x;
    MAT(*j, 0, 0) = -20.0 * x;
    MAT(*j, 0, 1) = 10.0;
    MAT(*j, 1, 0) = -1.0;
    MAT(*j, 1, 1) = 0.0;
}
static void Under(const double *v2, size_t n, CadDoubles *r2, CadMatN *j2, void *ctx) {
    (void)n;
    (void)ctx;
    r2->items[0] = v2[0] + v2[1] - 3.0;
    MAT(*j2, 0, 0) = 1.0;
    MAT(*j2, 0, 1) = 1.0;
}
static void Over(const double *v3, size_t n, CadDoubles *r3, CadMatN *j3, void *ctx) {
    (void)n;
    (void)ctx;
    r3->items[0] = v3[0] - 1.0;
    r3->items[1] = v3[0] - 2.0;
    r3->items[2] = v3[0] - 3.0;
    MAT(*j3, 0, 0) = 1.0;
    MAT(*j3, 1, 0) = 1.0;
    MAT(*j3, 2, 0) = 1.0;
}
static void IgnoresSecond(const double *v4, size_t n, CadDoubles *r4, CadMatN *j4, void *ctx) {
    (void)n;
    (void)ctx;
    r4->items[0] = v4[0] - 5.0;
    MAT(*j4, 0, 0) = 1.0;
    MAT(*j4, 0, 1) = 0.0;
}

static void TestLevenbergMarquardt(void) {
    const CadSolveOptions defopt = CAD_SOLVE_OPTIONS_INIT;
    // Rosenbrock in least-squares form: the standard torture test for an
    // LM driver, whose narrow curved valley defeats plain Gauss-Newton
    // from this starting point.
    CadDoubles v = CAD_DOUBLES_INIT;
    const double v0[2] = {-1.2, 1.0};
    SetDoubles(&v, 2, v0);
    CadSolveOptions opt = CAD_SOLVE_OPTIONS_INIT;
    opt.max_iterations = 200;
    const CadSolveResult r = cad_levenberg_marquardt(Rosenbrock, NULL, &v, 2, &opt, 1e-3);
    CHECK(r.status == CAD_SOLVE_CONVERGED);
    CHECK(Near(v.items[0], 1.0, 1e-5));
    CHECK(Near(v.items[1], 1.0, 1e-5));

    // Under-determined: one residual, two parameters. This is the normal
    // state of a sketch that is not yet fully constrained, so it must
    // converge to *some* point on the solution line rather than fail --
    // which is exactly what Marquardt's damped diagonal buys.
    CadDoubles w = CAD_DOUBLES_INIT;
    const double w0[2] = {0.0, 0.0};
    SetDoubles(&w, 2, w0);
    const CadSolveResult ru = cad_levenberg_marquardt(Under, NULL, &w, 1, &defopt, 1e-3);
    CHECK(ru.status == CAD_SOLVE_CONVERGED);
    CHECK(Near(w.items[0] + w.items[1], 3.0, 1e-8));

    // Over-determined and inconsistent: three residuals demanding
    // contradictory things of one parameter. The right outcome is the
    // least-squares compromise (the mean, here 2.0) reported with a
    // non-zero residual, not a claim of success.
    CadDoubles u = CAD_DOUBLES_INIT;
    const double u0[1] = {0.0};
    SetDoubles(&u, 1, u0);
    const CadSolveResult ro = cad_levenberg_marquardt(Over, NULL, &u, 3, &opt, 1e-3);
    CHECK(Near(u.items[0], 2.0, 1e-6));
    CHECK(ro.residual > 1.0);
    CHECK(!(ro.status == CAD_SOLVE_CONVERGED));

    // A parameter no residual depends on: the zero-diagonal fallback in
    // the damping must keep the system solvable rather than singular.
    CadDoubles z = CAD_DOUBLES_INIT;
    const double z0[2] = {0.0, 9.0};
    SetDoubles(&z, 2, z0);
    const CadSolveResult rz = cad_levenberg_marquardt(IgnoresSecond, NULL, &z, 1, &defopt, 1e-3);
    CHECK(rz.status == CAD_SOLVE_CONVERGED);
    CHECK(Near(z.items[0], 5.0, 1e-8));
    free(v.items);
    free(w.items);
    free(u.items);
    free(z.items);
}

static double PowDegree(double x, void *ctx) { return pow(x, (double)*(const int *)ctx); }
static double Sin(double x, void *ctx) {
    (void)ctx;
    return sin(x);
}
static double Gaussian(double x, void *ctx) {
    (void)ctx;
    return exp(-x * x);
}
static double Abs(double x, void *ctx) {
    (void)ctx;
    return fabs(x);
}
static double NarrowPeak(double x, void *ctx) {
    (void)ctx;
    return 1.0 / (1.0 + 10000.0 * x * x);
}

static void TestQuadrature(void) {
    // The property that actually defines a Gauss-Legendre rule: order n
    // integrates every polynomial of degree <= 2n-1 exactly. Checking
    // this across orders catches a wrong node, a wrong weight and a
    // broken symmetry all at once, which no single recorded value would.
    for (int n = 1; n <= 16; ++n) {
        CadDoubles nodes = CAD_DOUBLES_INIT;
        CadDoubles weights = CAD_DOUBLES_INIT;
        cad_gauss_legendre_rule(n, &nodes, &weights);
        CHECK(nodes.len == (size_t)n);
        CHECK(weights.len == (size_t)n);
        // Weights sum to the length of [-1,1].
        double weight_sum = 0.0;
        for (size_t k = 0; k < weights.len; ++k) {
            const double w = weights.items[k];
            CHECK(w > 0.0);
            weight_sum += w;
        }
        CHECK(Near(weight_sum, 2.0, 1e-12));
        // Nodes are symmetric about zero and strictly increasing.
        for (size_t i = 0; i < nodes.len; ++i) {
            CHECK(Near(nodes.items[i], -nodes.items[nodes.len - 1 - i], 1e-14));
            if (i > 0) CHECK(nodes.items[i] > nodes.items[i - 1]);
            CHECK(nodes.items[i] > -1.0 && nodes.items[i] < 1.0);
        }
        for (int degree = 0; degree <= 2 * n - 1; ++degree) {
            const double expected = (degree % 2 == 1) ? 0.0 : 2.0 / ((double)degree + 1.0);
            int captured_degree = degree;
            const double got = cad_gauss_legendre(PowDegree, &captured_degree, -1.0, 1.0, n);
            CHECK(Near(got, expected, 1e-11));
        }
        free(nodes.items);
        free(weights.items);
    }

    // Integration over a non-symmetric interval, so the [a,b] mapping is
    // exercised rather than just the reference rule.
    const double sin_integral = cad_gauss_legendre(Sin, NULL, 0.0, CAD_PI, 12);
    CHECK(Near(sin_integral, 2.0, 1e-12));

    // Adaptive quadrature on a smooth integrand...
    double err = 0.0;
    double got = cad_adaptive_quadrature(Gaussian, NULL, -3.0, 3.0, 1e-12, 30, &err);
    // sqrt(pi)*erf(3), to full double precision.
    CHECK(Near(got, 1.7724146965190422, 1e-10));
    CHECK(err < 1e-9);

    // ...and on one with a kink at the origin, where a fixed rule of any
    // order is badly wrong and adaptivity is the whole point. |x| over
    // [-1,2] is 0.5 + 2.0.
    got = cad_adaptive_quadrature(Abs, NULL, -1.0, 2.0, 1e-10, 40, &err);
    CHECK(Near(got, 2.5, 1e-8));

    // A peak narrow enough that a 15-point panel over the whole range
    // would miss it entirely: 1/(1 + 10000*x^2) over [-1,1], whose exact
    // value is atan(100)/50.
    got = cad_adaptive_quadrature(NarrowPeak, NULL, -1.0, 1.0, 1e-12, 40, &err);
    CHECK(Near(got, atan(100.0) / 50.0, 1e-9));
}

// --- SVD, rank and null space -----------------------------------------
//
// The decomposition is checked by its defining properties rather than
// against recorded numbers: U and V orthonormal, A reconstructed from
// U*S*V^T, and the singular values matching the square roots of the
// eigenvalues of A^T*A, which for the small cases here are known in
// closed form. Rank and null space are then checked against constructions
// whose answers are known by design -- a matrix built as an outer product
// has rank one, a matrix with a repeated row has a null direction that
// can be written down.
static void Reconstruct(const CadMatN *u, const CadDoubles *s, const CadMatN *v, size_t m, size_t n, CadMatN *out) {
    cad_matn_resize(out, m, n);
    for (size_t i = 0; i < m; ++i) {
        for (size_t j = 0; j < n; ++j) {
            double sum = 0.0;
            for (size_t k = 0; k < s->len; ++k) sum += MAT(*u, i, k) * s->items[k] * MAT(*v, j, k);
            MAT(*out, i, j) = sum;
        }
    }
}
static double WorstDifference(const CadMatN *x, const CadMatN *y) {
    double worst = 0.0;
    for (size_t i = 0; i < x->rows; ++i) {
        for (size_t j = 0; j < x->cols; ++j) worst = MaxD(worst, fabs(MAT(*x, i, j) - MAT(*y, i, j)));
    }
    return worst;
}
static double OrthonormalityError(const CadMatN *q, size_t columns) {
    double worst = 0.0;
    for (size_t a = 0; a < columns; ++a) {
        for (size_t b = 0; b < columns; ++b) {
            double dot = 0.0;
            for (size_t i = 0; i < q->rows; ++i) dot += MAT(*q, i, a) * MAT(*q, i, b);
            worst = MaxD(worst, fabs(dot - (a == b ? 1.0 : 0.0)));
        }
    }
    return worst;
}

static void TestSvd(void) {
    // A diagonal matrix: the singular values are the absolute diagonal
    // entries, in descending order, and nothing else can be true.
    {
        CadMatN a = CAD_MATN_INIT;
        cad_matn_resize(&a, 3, 3);
        MAT(a, 0, 0) = 2.0;
        MAT(a, 1, 1) = -5.0;
        MAT(a, 2, 2) = 0.5;
        CadDoubles s = CAD_DOUBLES_INIT;
        CHECK(cad_svd(&a, NULL, &s, NULL));
        CHECK(s.len == 3);
        CHECK(Near(s.items[0], 5.0, 1e-12));
        CHECK(Near(s.items[1], 2.0, 1e-12));
        CHECK(Near(s.items[2], 0.5, 1e-12));
        free(s.items);
        cad_matn_free(&a);
    }

    // Random matrices, tall, square and wide, checked by reconstruction
    // and orthonormality. The wide case is the one a sketch produces and
    // the one that goes through the transpose path.
    {
        Mt19937 rng;
        mt19937_seed(&rng, 20260924);
        double worst_reconstruction = 0.0;
        double worst_orthonormal = 0.0;
        for (int trial = 0; trial < 60; ++trial) {
            const size_t m = 1 + (size_t)(mt19937_next(&rng) % 7);
            const size_t n = 1 + (size_t)(mt19937_next(&rng) % 7);
            CadMatN a = CAD_MATN_INIT;
            cad_matn_resize(&a, m, n);
            for (size_t i = 0; i < m; ++i) {
                for (size_t j = 0; j < n; ++j) MAT(a, i, j) = mt19937_uniform_real(&rng, -3.0, 3.0);
            }
            CadMatN u = CAD_MATN_INIT;
            CadMatN v = CAD_MATN_INIT;
            CadDoubles s = CAD_DOUBLES_INIT;
            CHECK(cad_svd(&a, &u, &s, &v));
            CHECK(s.len == (m < n ? m : n));
            for (size_t k = 0; k + 1 < s.len; ++k) CHECK(s.items[k] >= s.items[k + 1] - 1e-12);
            CadMatN rebuilt = CAD_MATN_INIT;
            Reconstruct(&u, &s, &v, m, n, &rebuilt);
            worst_reconstruction = MaxD(worst_reconstruction, WorstDifference(&a, &rebuilt));
            // Only the columns with a non-zero singular value are
            // determined; the rest are deliberately left at zero.
            size_t determined = 0;
            while (determined < s.len && s.items[determined] > s.items[0] * 1e-12) ++determined;
            worst_orthonormal = MaxD(worst_orthonormal, OrthonormalityError(&u, determined));
            worst_orthonormal = MaxD(worst_orthonormal, OrthonormalityError(&v, determined));
            cad_matn_free(&rebuilt);
            cad_matn_free(&u);
            cad_matn_free(&v);
            free(s.items);
            cad_matn_free(&a);
        }
        printf("  svd: 60 random shapes, reconstruction %.3e, orthonormality %.3e\n", worst_reconstruction,
               worst_orthonormal);
        CHECK(worst_reconstruction < 1e-12);
        CHECK(worst_orthonormal < 1e-12);
    }

    // Rank, on matrices whose rank is known by construction.
    {
        // An outer product has rank one however large it is.
        CadMatN outer = CAD_MATN_INIT;
        cad_matn_resize(&outer, 5, 4);
        const double left[5] = {1.0, 2.0, -1.0, 0.5, 3.0};
        const double right[4] = {2.0, -1.0, 4.0, 0.25};
        for (size_t i = 0; i < 5; ++i) {
            for (size_t j = 0; j < 4; ++j) MAT(outer, i, j) = left[i] * right[j];
        }
        CHECK(cad_matrix_rank(&outer, 1e-10) == 1);

        CadMatN identity = CAD_MATN_INIT;
        cad_matn_resize(&identity, 4, 4);
        cad_matn_set_identity(&identity);
        CHECK(cad_matrix_rank(&identity, 1e-10) == 4);

        // A duplicated row adds no rank.
        CadMatN repeated = CAD_MATN_INIT;
        cad_matn_resize(&repeated, 3, 3);
        MAT(repeated, 0, 0) = 1.0;
        MAT(repeated, 0, 1) = 2.0;
        MAT(repeated, 1, 1) = 1.0;
        MAT(repeated, 2, 0) = 1.0;
        MAT(repeated, 2, 1) = 2.0;
        CHECK(cad_matrix_rank(&repeated, 1e-10) == 2);

        CadMatN zero = CAD_MATN_INIT;
        cad_matn_resize(&zero, 3, 3);
        CHECK(cad_matrix_rank(&zero, 1e-10) == 0);
        cad_matn_free(&outer);
        cad_matn_free(&identity);
        cad_matn_free(&repeated);
        cad_matn_free(&zero);
    }

    // The null space, checked the only way that means anything: every
    // basis vector must be annihilated by the matrix, the basis must be
    // orthonormal, and its size must be the rank-nullity count.
    {
        Mt19937 rng;
        mt19937_seed(&rng, 7771);
        double worst_annihilation = 0.0;
        for (int trial = 0; trial < 40; ++trial) {
            const size_t m = 1 + (size_t)(mt19937_next(&rng) % 5);
            const size_t n = 1 + (size_t)(mt19937_next(&rng) % 6);
            CadMatN a = CAD_MATN_INIT;
            cad_matn_resize(&a, m, n);
            for (size_t i = 0; i < m; ++i) {
                for (size_t j = 0; j < n; ++j) MAT(a, i, j) = mt19937_uniform_real(&rng, -2.0, 2.0);
            }
            // Force a dependency half the time, so the null space is not
            // always the trivial "wide matrix" one.
            if (m >= 2 && (trial % 2) == 0) {
                for (size_t j = 0; j < n; ++j) MAT(a, m - 1, j) = 2.0 * MAT(a, 0, j);
            }
            CadMatN basis = CAD_MATN_INIT;
            const int count = cad_null_space(&a, &basis, 1e-10);
            CHECK(count >= 0);
            CHECK((int)n - cad_matrix_rank(&a, 1e-10) == count);
            for (size_t b = 0; b < basis.rows; ++b) {
                const double *direction = basis.a + b * basis.cols;
                CadDoubles image = CAD_DOUBLES_INIT;
                cad_matn_mul_vec(&a, direction, basis.cols, &image);
                for (size_t k = 0; k < image.len; ++k) worst_annihilation = MaxD(worst_annihilation, fabs(image.items[k]));
                double norm = 0.0;
                for (size_t k = 0; k < basis.cols; ++k) norm += direction[k] * direction[k];
                CHECK(Near(norm, 1.0, 1e-10));
                free(image.items);
            }
            for (size_t i = 0; i < basis.rows; ++i) {
                for (size_t j = i + 1; j < basis.rows; ++j) {
                    double dot = 0.0;
                    for (size_t k = 0; k < n; ++k) dot += MAT(basis, i, k) * MAT(basis, j, k);
                    CHECK(fabs(dot) < 1e-10);
                }
            }
            cad_matn_free(&basis);
            cad_matn_free(&a);
        }
        printf("  null space: 40 random matrices, worst |A*x| over the basis %.3e\n", worst_annihilation);
        CHECK(worst_annihilation < 1e-11);
    }
}

int main(void) {
    TestVectors();
    TestTolerance();
    TestInterval();
    TestMat3d();
    TestMat4d();
    TestMatrixNd();
    TestRootFinding();
    TestMinimize();
    TestNewtonSolve();
    TestLevenbergMarquardt();
    TestQuadrature();
    TestSvd();
    printf("cad_math_test passed (%d checks)\n", g_checks);
    return 0;
}
