// Windowless coverage for cad_nurbs.h (plans/CAD_FEM_PLAN.md Parts A.2
// and A.3).
//
// NURBS code is unusually easy to get *almost* right: a transposed index
// or a dropped term typically yields a curve that still looks like a
// curve, passes through roughly the right region, and is wrong in a way
// no amount of staring at it reveals. So nothing here checks a recorded
// control point or a recorded evaluated value. Every test checks a
// property that a correct implementation must have and an almost-correct
// one will not:
//
//   * Basis functions against cad_nurbs_basis_direct, a literal Cox-de
//     Boor recurrence that shares no code with the fast algorithm.
//   * Partition of unity, which is the defining property of a B-spline
//     basis and fails immediately for a bad knot vector or span index.
//   * Every derivative against central finite differences.
//   * Every shape-preserving operation (knot insertion and removal,
//     degree elevation, splitting, reversal, Bezier decomposition) for
//     *geometric invariance*: the control points may change however they
//     like, but the curve must not move.
//   * An exact circle. A circle is representable as a rational quadratic
//     NURBS and by no polynomial one, so checking that every evaluated
//     point lies at radius exactly 1 tests the rational machinery
//     against geometry whose answer is known in closed form -- and is the
//     single test most likely to catch a confusion between weighted and
//     Euclidean coordinates.

#include "cad_nurbs.h"

#include "cad_math.h"

#include "base/array.h"
#include "base/mt19937.h"
#include "base/str.h"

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

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }
static bool NearVec(CadVec3 a, CadVec3 b, double tol) { return cad_v3_length(cad_v3_sub(a, b)) <= tol; }
static double MaxD(double a, double b) { return a < b ? b : a; }

static void CopyDoubles(CadDoubles *dst, const double *src, size_t n) {
    for (size_t i = 0; i < n; ++i) array_push(dst, src[i]);
}
static void CopyVec4s(CadVec4s *dst, const CadVec4s *src) {
    for (size_t i = 0; i < src->len; ++i) array_push(dst, src->items[i]);
}

static bool Validate(const double *knots, size_t knot_count, int degree, int control_point_count, Str *error) {
    return cad_nurbs_validate_knots(knots, knot_count, degree, control_point_count, error);
}
static bool ErrorMentions(const Str *error, const char *word) {
    return sv_find(str_view(error), sv_from_cstr(word), 0) != SV_NPOS;
}

// A non-trivial test curve: degree 3, 7 control points, a non-uniform
// knot vector with one interior knot of multiplicity 2 (so the curve is
// only C^1 there, exercising the repeated-knot paths), and weights that
// are genuinely not all 1.
typedef struct TestCurve {
    int degree;
    CadDoubles knots;
    CadVec4s control;
} TestCurve;

static void FreeTestCurve(TestCurve *c) {
    array_free(&c->knots);
    array_free(&c->control);
}

static TestCurve MakeTestCurve(bool rational) {
    TestCurve c = {3, CAD_DOUBLES_INIT, {NULL, 0, 0}};
    const double knots[] = {0.0, 0.0, 0.0, 0.0, 0.25, 0.5, 0.5, 1.0, 1.0, 1.0, 1.0};
    CopyDoubles(&c.knots, knots, COUNT_OF(knots));
    const CadVec3 points[7] = {{0.0, 0.0, 0.0},  {1.0, 2.0, 0.5}, {3.0, 1.0, -1.0}, {4.0, -1.0, 0.5},
                               {6.0, 0.5, 1.5}, {7.0, 3.0, 0.0}, {9.0, 1.0, -0.5}};
    const double weights[7] = {1.0, 2.0, 0.5, 1.5, 1.0, 3.0, 1.0};
    for (size_t i = 0; i < 7; ++i) {
        array_push(&c.control, cad_v4_from_weighted(points[i], rational ? weights[i] : 1.0));
    }
    return c;
}

static CadVec4 CurvePoint(int degree, const CadDoubles *knots, const CadVec4s *control, double u) {
    return cad_nurbs_curve_point(degree, knots->items, knots->len, control->items, control->len, u);
}

static CadVec3 EvaluateCurve(const TestCurve *c, double u) {
    return cad_v4_project(CurvePoint(c->degree, &c->knots, &c->control, u));
}

// The standard nine-point rational quadratic representation of the full
// unit circle. Not a construction of this codebase -- it is the textbook
// one, which is what makes it a fair external check.
static TestCurve MakeUnitCircle(void) {
    TestCurve c = {2, CAD_DOUBLES_INIT, {NULL, 0, 0}};
    const double knots[] = {0.0, 0.0, 0.0, 0.25, 0.25, 0.5, 0.5, 0.75, 0.75, 1.0, 1.0, 1.0};
    CopyDoubles(&c.knots, knots, COUNT_OF(knots));
    const double s = sqrt(2.0) / 2.0;
    const CadVec3 points[9] = {{1, 0, 0},   {1, 1, 0},  {0, 1, 0},  {-1, 1, 0}, {-1, 0, 0},
                               {-1, -1, 0}, {0, -1, 0}, {1, -1, 0}, {1, 0, 0}};
    const double weights[9] = {1.0, s, 1.0, s, 1.0, s, 1.0, s, 1.0};
    for (size_t i = 0; i < 9; ++i) array_push(&c.control, cad_v4_from_weighted(points[i], weights[i]));
    return c;
}

static void TestKnotVectors(void) {
    Str error = STR_INIT;
    const double k_ok[] = {0, 0, 0, 0, 1, 1, 1, 1};
    CHECK(Validate(k_ok, COUNT_OF(k_ok), 3, 4, &error));
    // Wrong length.
    const double k_short[] = {0, 0, 0, 1, 1, 1};
    CHECK(!Validate(k_short, COUNT_OF(k_short), 3, 4, &error));
    CHECK(ErrorMentions(&error, "entries"));
    // Decreasing.
    const double k_decreasing[] = {0, 0, 0, 0, 1, 0.5, 1, 1};
    CHECK(!Validate(k_decreasing, COUNT_OF(k_decreasing), 3, 4, &error));
    CHECK(ErrorMentions(&error, "non-decreasing"));
    // Interior multiplicity above the degree would disconnect the curve.
    const double k_multiple[] = {0, 0, 0, 0.5, 0.5, 0.5, 1, 1, 1};
    CHECK(!Validate(k_multiple, COUNT_OF(k_multiple), 2, 6, &error));
    CHECK(ErrorMentions(&error, "multiplicity"));
    // Interior multiplicity *equal* to the degree is legal (a C^0 kink).
    const double k_kink[] = {0, 0, 0, 0.5, 0.5, 1, 1, 1};
    CHECK(Validate(k_kink, COUNT_OF(k_kink), 2, 5, &error));
    // Degenerate range.
    const double k_zero[] = {0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(!Validate(k_zero, COUNT_OF(k_zero), 3, 4, &error));

    CadDoubles uniform = CAD_DOUBLES_INIT;
    cad_nurbs_clamped_uniform_knots(3, 7, &uniform);
    CHECK(uniform.len == 11);
    CHECK(Validate(uniform.items, uniform.len, 3, 7, &error));
    CHECK(cad_nurbs_is_clamped(uniform.items, uniform.len, 3));
    CHECK(Near(uniform.items[0], 0.0, 1e-15) && Near(array_last(&uniform), 1.0, 1e-15));
    for (size_t i = 1; i < uniform.len; ++i) CHECK(uniform.items[i] >= uniform.items[i - 1]);

    TestCurve c = MakeTestCurve(true);
    double lo = 0.0;
    double hi = 0.0;
    cad_nurbs_knot_domain(c.knots.items, c.knots.len, c.degree, (int)c.control.len, &lo, &hi);
    CHECK(Near(lo, 0.0, 1e-15) && Near(hi, 1.0, 1e-15));
    CadKnotSpans interior = {NULL, 0, 0};
    cad_nurbs_interior_knots(c.knots.items, c.knots.len, c.degree, (int)c.control.len, &interior);
    // Two interior knots, not three: the knot vector is
    // {0,0,0,0, 0.25, 0.5,0.5, 1,1,1,1}, and the repeated 1s are the
    // clamped domain end rather than an interior knot.
    CHECK(interior.len == 2);
    CHECK(Near(interior.items[0].value, 0.25, 1e-15) && interior.items[0].multiplicity == 1);
    CHECK(Near(interior.items[1].value, 0.5, 1e-15) && interior.items[1].multiplicity == 2);
    // The domain endpoints must never be reported as interior.
    for (size_t i = 0; i < interior.len; ++i) CHECK(interior.items[i].value > lo && interior.items[i].value < hi);

    array_free(&interior);
    FreeTestCurve(&c);
    array_free(&uniform);
    str_free(&error);
}

static void TestBasisFunctions(void) {
    TestCurve c = MakeTestCurve(false);
    const int count = (int)c.control.len;
    Mt19937 rng;
    mt19937_seed(&rng, 11);

    for (int trial = 0; trial < 500; ++trial) {
        // Sample the domain, including its exact endpoints and both sides
        // of the double knot at 0.5, which is where span selection is
        // most easily got wrong.
        double u = mt19937_uniform_real(&rng, 0.0, 1.0);
        if (trial == 0) u = 0.0;
        if (trial == 1) u = 1.0;
        if (trial == 2) u = 0.5;
        if (trial == 3) u = 0.25;
        if (trial == 4) u = nextafter(0.5, 0.0);
        if (trial == 5) u = nextafter(0.5, 1.0);

        const int span = cad_nurbs_find_span(c.degree, c.knots.items, c.knots.len, u, count);
        CHECK(span >= c.degree && span < count);
        // The span really does contain u (with the endpoint convention).
        CHECK(c.knots.items[(size_t)span] <= u || Near(u, 0.0, 0.0));
        CHECK(u <= c.knots.items[(size_t)(span + 1)]);

        double basis[4] = {0.0, 0.0, 0.0, 0.0};  // degree + 1
        cad_nurbs_basis(span, u, c.degree, c.knots.items, basis);

        // Partition of unity, and non-negativity.
        double sum = 0.0;
        for (size_t k = 0; k < (size_t)(c.degree + 1); ++k) {
            const double b = basis[k];
            CHECK(b >= -1e-14);
            sum += b;
        }
        CHECK(Near(sum, 1.0, 1e-13));

        // Against the independent Cox-de Boor recurrence, for every basis
        // function -- including the ones the fast algorithm never
        // computes, which must be zero.
        for (int i = 0; i < count; ++i) {
            const double direct = cad_nurbs_basis_direct(i, c.degree, c.knots.items, c.knots.len, u);
            const int local = i - (span - c.degree);
            const double fast = (local >= 0 && local <= c.degree) ? basis[(size_t)local] : 0.0;
            CHECK(Near(direct, fast, 1e-12));
        }
    }
    FreeTestCurve(&c);
}

static void TestBasisDerivatives(void) {
    TestCurve c = MakeTestCurve(false);
    const int count = (int)c.control.len;
    const double samples[5] = {0.1, 0.25, 0.4, 0.7, 0.9};
    const size_t cols = (size_t)(c.degree + 1);
    for (size_t si = 0; si < 5; ++si) {
        const double u = samples[si];
        const int span = cad_nurbs_find_span(c.degree, c.knots.items, c.knots.len, u, count);
        // ders[k][j] is flat.items[k * cols + j].
        CadDoubles ders = CAD_DOUBLES_INIT;
        cad_nurbs_basis_derivatives(span, u, c.degree, 2, c.knots.items, &ders);
        CHECK(ders.len / cols == 3);

        // Order 0 must reproduce the basis functions themselves.
        double basis[4] = {0.0, 0.0, 0.0, 0.0};
        cad_nurbs_basis(span, u, c.degree, c.knots.items, basis);
        for (int j = 0; j <= c.degree; ++j) {
            CHECK(Near(ders.items[(size_t)j], basis[(size_t)j], 1e-13));
        }

        // Derivatives of a partition of unity sum to zero.
        double first_sum = 0.0;
        double second_sum = 0.0;
        for (int j = 0; j <= c.degree; ++j) {
            first_sum += ders.items[cols + (size_t)j];
            second_sum += ders.items[2 * cols + (size_t)j];
        }
        CHECK(Near(first_sum, 0.0, 1e-10));
        CHECK(Near(second_sum, 0.0, 1e-8));

        // Against central differences of the direct recurrence.
        const double h = 1e-6;
        for (int j = 0; j <= c.degree; ++j) {
            const int global = span - c.degree + j;
            const double plus = cad_nurbs_basis_direct(global, c.degree, c.knots.items, c.knots.len, u + h);
            const double minus = cad_nurbs_basis_direct(global, c.degree, c.knots.items, c.knots.len, u - h);
            const double numeric = (plus - minus) / (2.0 * h);
            CHECK(Near(ders.items[cols + (size_t)j], numeric, 1e-5));
        }
        array_free(&ders);
    }
    FreeTestCurve(&c);
}

static void TestCurveEvaluation(void) {
    for (int rational = 0; rational < 2; ++rational) {
        TestCurve c = MakeTestCurve(rational != 0);
        const int count = (int)c.control.len;
        // Evaluation must equal the direct weighted sum over every basis
        // function -- the definition, computed the slow way.
        const double samples[7] = {0.0, 0.1, 0.25, 0.5, 0.6, 0.95, 1.0};
        for (size_t si = 0; si < 7; ++si) {
            const double u = samples[si];
            CadVec4 direct = cad_v4(0, 0, 0, 0);
            for (int i = 0; i < count; ++i) {
                direct = cad_v4_add(direct, cad_v4_scale(c.control.items[(size_t)i],
                                                         cad_nurbs_basis_direct(i, c.degree, c.knots.items,
                                                                                c.knots.len, u)));
            }
            const CadVec4 fast = CurvePoint(c.degree, &c.knots, &c.control, u);
            CHECK(NearVec(cad_v4_project(direct), cad_v4_project(fast), 1e-11));
        }
        // A clamped curve starts and ends at its first and last control
        // points exactly.
        CHECK(NearVec(EvaluateCurve(&c, 0.0), cad_v4_project(c.control.items[0]), 1e-13));
        CHECK(NearVec(EvaluateCurve(&c, 1.0), cad_v4_project(array_last(&c.control)), 1e-13));
        FreeTestCurve(&c);
    }
}

// The Euclidean derivatives of `c` at u, up to `max_derivative`.
static void CurveDerivatives(const TestCurve *c, double u, int max_derivative, CadVec3s *ders) {
    CadVec4s homogeneous = {NULL, 0, 0};
    cad_nurbs_curve_derivatives(c->degree, c->knots.items, c->knots.len, c->control.items, c->control.len, u,
                                max_derivative, &homogeneous);
    cad_nurbs_rational_derivatives(homogeneous.items, homogeneous.len, max_derivative, ders);
    array_free(&homogeneous);
}

static void TestCurveDerivatives(void) {
    // The rational case is the one that matters: for a non-rational curve
    // the Euclidean derivative is just the projection of the homogeneous
    // one, so a missing quotient-rule correction would go unnoticed.
    for (int rational = 0; rational < 2; ++rational) {
        TestCurve c = MakeTestCurve(rational != 0);
        const double samples[5] = {0.05, 0.2, 0.35, 0.65, 0.9};
        for (size_t si = 0; si < 5; ++si) {
            const double u = samples[si];
            CadVec3s ders = {NULL, 0, 0};
            CurveDerivatives(&c, u, 2, &ders);

            // Order 0 is the point itself.
            CHECK(NearVec(ders.items[0], EvaluateCurve(&c, u), 1e-12));

            const double h = 1e-5;
            const CadVec3 plus = EvaluateCurve(&c, u + h);
            const CadVec3 minus = EvaluateCurve(&c, u - h);
            const CadVec3 centre = EvaluateCurve(&c, u);
            const CadVec3 first_numeric = cad_v3_div(cad_v3_sub(plus, minus), 2.0 * h);
            const CadVec3 second_numeric =
                cad_v3_div(cad_v3_add(cad_v3_sub(plus, cad_v3_scale(centre, 2.0)), minus), h * h);
            CHECK(NearVec(ders.items[1], first_numeric, 1e-6 * (1.0 + cad_v3_length(ders.items[1]))));
            CHECK(NearVec(ders.items[2], second_numeric, 1e-3 * (1.0 + cad_v3_length(ders.items[2]))));
            array_free(&ders);
        }
        // Derivatives above the degree vanish identically.
        CadVec4s high = {NULL, 0, 0};
        cad_nurbs_curve_derivatives(c.degree, c.knots.items, c.knots.len, c.control.items, c.control.len, 0.4,
                                    c.degree + 2, &high);
        for (size_t k = (size_t)c.degree + 1; k < high.len; ++k) {
            CHECK(Near(cad_v3_length(cad_v4_weighted(high.items[k])), 0.0, 1e-15));
        }
        array_free(&high);
        FreeTestCurve(&c);
    }
}

// The exact circle. See this file's header for why this one carries more
// weight than its size suggests.
static void TestExactCircle(void) {
    TestCurve circle = MakeUnitCircle();
    Str error = STR_INIT;
    CHECK(Validate(circle.knots.items, circle.knots.len, circle.degree, (int)circle.control.len, &error));

    double worst_radius = 0.0;
    for (int i = 0; i <= 400; ++i) {
        const double u = (double)i / 400.0;
        const CadVec3 p = EvaluateCurve(&circle, u);
        worst_radius = MaxD(worst_radius, fabs(cad_v3_length(p) - 1.0));
        CHECK(Near(p.z, 0.0, 1e-14));
    }
    printf("  exact circle: worst radius error over 401 samples = %.3e\n", worst_radius);
    CHECK(worst_radius < 1e-14);

    // The quarter-point parameters land on the axes exactly.
    CHECK(NearVec(EvaluateCurve(&circle, 0.0), cad_v3(1, 0, 0), 1e-14));
    CHECK(NearVec(EvaluateCurve(&circle, 0.25), cad_v3(0, 1, 0), 1e-14));
    CHECK(NearVec(EvaluateCurve(&circle, 0.5), cad_v3(-1, 0, 0), 1e-14));
    CHECK(NearVec(EvaluateCurve(&circle, 0.75), cad_v3(0, -1, 0), 1e-14));

    // The tangent is perpendicular to the radius everywhere, and the
    // curvature is exactly 1. Curvature needs the *second* derivative, so
    // this is the test that would catch a missing binomial term in
    // cad_nurbs_rational_derivatives -- a first-derivative-only check
    // would not.
    double worst_curvature = 0.0;
    for (int i = 0; i < 200; ++i) {
        const double u = ((double)i + 0.5) / 200.0;
        CadVec3s ders = {NULL, 0, 0};
        CurveDerivatives(&circle, u, 2, &ders);
        CHECK(Near(cad_v3_dot(ders.items[0], ders.items[1]), 0.0, 1e-12));
        // kappa = |C' x C''| / |C'|^3
        const double speed = cad_v3_length(ders.items[1]);
        const double curvature = cad_v3_length(cad_v3_cross(ders.items[1], ders.items[2])) / (speed * speed * speed);
        worst_curvature = MaxD(worst_curvature, fabs(curvature - 1.0));
        array_free(&ders);
    }
    printf("  exact circle: worst curvature error = %.3e (exact value 1)\n", worst_curvature);
    CHECK(worst_curvature < 1e-9);
    str_free(&error);
    FreeTestCurve(&circle);
}

static bool AgreesWithOriginal(const TestCurve *original, int degree, const CadDoubles *knots,
                               const CadVec4s *control, double tol) {
    double worst = 0.0;
    for (int i = 0; i <= 200; ++i) {
        const double u = (double)i / 200.0;
        const CadVec3 a = EvaluateCurve(original, u);
        const CadVec3 b = cad_v4_project(CurvePoint(degree, knots, control, u));
        worst = MaxD(worst, cad_v3_length(cad_v3_sub(a, b)));
    }
    return worst <= tol;
}

// Every operation in this group must leave the curve where it was.
static void TestShapePreservingOperations(void) {
    TestCurve original = MakeTestCurve(true);

    // --- Knot insertion -------------------------------------------------
    {
        TestCurve w = {original.degree, CAD_DOUBLES_INIT, {NULL, 0, 0}};
        CopyDoubles(&w.knots, original.knots.items, original.knots.len);
        CopyVec4s(&w.control, &original.control);
        CHECK(cad_nurbs_insert_knot(original.degree, &w.knots, &w.control, 0.3, 1));
        CHECK(w.control.len == original.control.len + 1);
        CHECK(w.knots.len == original.knots.len + 1);
        Str error = STR_INIT;
        CHECK(Validate(w.knots.items, w.knots.len, original.degree, (int)w.control.len, &error));
        CHECK(AgreesWithOriginal(&original, original.degree, &w.knots, &w.control, 1e-13));

        // Inserting at an existing knot, and inserting several at once.
        CHECK(cad_nurbs_insert_knot(original.degree, &w.knots, &w.control, 0.25, 2));
        CHECK(AgreesWithOriginal(&original, original.degree, &w.knots, &w.control, 1e-13));
        // Asking past the legal multiplicity is clamped, not refused --
        // 0.5 already has multiplicity 2 and the degree is 3.
        const size_t before = w.control.len;
        CHECK(cad_nurbs_insert_knot(original.degree, &w.knots, &w.control, 0.5, 5));
        CHECK(w.control.len == before + 1);
        CHECK(AgreesWithOriginal(&original, original.degree, &w.knots, &w.control, 1e-13));
        str_free(&error);
        FreeTestCurve(&w);
    }

    // --- Refinement (many knots at once) must match repeated insertion --
    {
        TestCurve refined = {original.degree, CAD_DOUBLES_INIT, {NULL, 0, 0}};
        CopyDoubles(&refined.knots, original.knots.items, original.knots.len);
        CopyVec4s(&refined.control, &original.control);
        const double extra[5] = {0.1, 0.2, 0.3, 0.7, 0.8};
        CHECK(cad_nurbs_refine_knots(original.degree, &refined.knots, &refined.control, extra, 5));
        CHECK(refined.control.len == original.control.len + 5);
        CHECK(AgreesWithOriginal(&original, original.degree, &refined.knots, &refined.control, 1e-13));

        TestCurve one_at_a_time = {original.degree, CAD_DOUBLES_INIT, {NULL, 0, 0}};
        CopyDoubles(&one_at_a_time.knots, original.knots.items, original.knots.len);
        CopyVec4s(&one_at_a_time.control, &original.control);
        for (size_t e = 0; e < 5; ++e) {
            CHECK(cad_nurbs_insert_knot(original.degree, &one_at_a_time.knots, &one_at_a_time.control, extra[e], 1));
        }
        CHECK(one_at_a_time.control.len == refined.control.len);
        for (size_t i = 0; i < refined.control.len; ++i) {
            CHECK(NearVec(cad_v4_project(refined.control.items[i]), cad_v4_project(one_at_a_time.control.items[i]),
                          1e-11));
        }
        FreeTestCurve(&refined);
        FreeTestCurve(&one_at_a_time);
    }

    // --- Knot removal undoes insertion ----------------------------------
    {
        TestCurve w = {original.degree, CAD_DOUBLES_INIT, {NULL, 0, 0}};
        CopyDoubles(&w.knots, original.knots.items, original.knots.len);
        CopyVec4s(&w.control, &original.control);
        CHECK(cad_nurbs_insert_knot(original.degree, &w.knots, &w.control, 0.35, 1));
        const int removed = cad_nurbs_remove_knot(original.degree, &w.knots, &w.control, 0.35, 1, 1e-9);
        CHECK(removed == 1);
        CHECK(w.control.len == original.control.len);
        CHECK(w.knots.len == original.knots.len);
        for (size_t i = 0; i < w.control.len; ++i) {
            CHECK(NearVec(cad_v4_project(w.control.items[i]), cad_v4_project(original.control.items[i]), 1e-9));
        }
        // A knot that is genuinely part of the shape must NOT come out --
        // removing it would move the curve, and silently doing so is the
        // failure this function's tolerance argument exists to prevent.
        TestCurve stubborn = {original.degree, CAD_DOUBLES_INIT, {NULL, 0, 0}};
        CopyDoubles(&stubborn.knots, original.knots.items, original.knots.len);
        CopyVec4s(&stubborn.control, &original.control);
        const int refused = cad_nurbs_remove_knot(original.degree, &stubborn.knots, &stubborn.control, 0.25, 1, 1e-12);
        CHECK(refused == 0);
        CHECK(stubborn.control.len == original.control.len);
        // With an absurdly loose tolerance it will come out, and then the
        // curve really has moved -- which is the caller's choice to make.
        const int forced = cad_nurbs_remove_knot(original.degree, &stubborn.knots, &stubborn.control, 0.25, 1, 1e9);
        CHECK(forced == 1);
        CHECK(stubborn.control.len == original.control.len - 1);
        FreeTestCurve(&w);
        FreeTestCurve(&stubborn);
    }

    // --- Degree elevation ------------------------------------------------
    {
        for (int times = 1; times <= 3; ++times) {
            TestCurve w = {original.degree, CAD_DOUBLES_INIT, {NULL, 0, 0}};
            CopyDoubles(&w.knots, original.knots.items, original.knots.len);
            CopyVec4s(&w.control, &original.control);
            CHECK(cad_nurbs_elevate_degree(&w.degree, &w.knots, &w.control, times));
            CHECK(w.degree == original.degree + times);
            Str error = STR_INIT;
            CHECK(Validate(w.knots.items, w.knots.len, w.degree, (int)w.control.len, &error));
            CHECK(AgreesWithOriginal(&original, w.degree, &w.knots, &w.control, 1e-11));
            // End points are preserved exactly by degree elevation.
            CHECK(NearVec(cad_v4_project(w.control.items[0]), cad_v4_project(original.control.items[0]), 1e-12));
            CHECK(NearVec(cad_v4_project(array_last(&w.control)), cad_v4_project(array_last(&original.control)),
                          1e-12));
            str_free(&error);
            FreeTestCurve(&w);
        }
    }

    // --- Splitting --------------------------------------------------------
    {
        const double split_at = 0.4;
        TestCurve left = {original.degree, CAD_DOUBLES_INIT, {NULL, 0, 0}};
        TestCurve right = {original.degree, CAD_DOUBLES_INIT, {NULL, 0, 0}};
        CHECK(cad_nurbs_split_curve(original.degree, original.knots.items, original.knots.len,
                                    original.control.items, original.control.len, split_at, &left.knots,
                                    &left.control, &right.knots, &right.control));
        Str error = STR_INIT;
        CHECK(Validate(left.knots.items, left.knots.len, original.degree, (int)left.control.len, &error));
        CHECK(Validate(right.knots.items, right.knots.len, original.degree, (int)right.control.len, &error));
        CHECK(cad_nurbs_is_clamped(left.knots.items, left.knots.len, original.degree));
        CHECK(cad_nurbs_is_clamped(right.knots.items, right.knots.len, original.degree));
        for (int i = 0; i <= 100; ++i) {
            const double t = (double)i / 100.0;
            const double ul = t * split_at;
            const double ur = split_at + t * (1.0 - split_at);
            CHECK(NearVec(EvaluateCurve(&left, ul), EvaluateCurve(&original, ul), 1e-12));
            CHECK(NearVec(EvaluateCurve(&right, ur), EvaluateCurve(&original, ur), 1e-12));
        }
        // The two halves meet exactly at the split.
        CHECK(NearVec(cad_v4_project(array_last(&left.control)), cad_v4_project(right.control.items[0]), 1e-13));
        // Splitting outside the open domain is refused.
        CHECK(!cad_nurbs_split_curve(original.degree, original.knots.items, original.knots.len,
                                     original.control.items, original.control.len, 0.0, &left.knots, &left.control,
                                     &right.knots, &right.control));
        CHECK(!cad_nurbs_split_curve(original.degree, original.knots.items, original.knots.len,
                                     original.control.items, original.control.len, 1.0, &left.knots, &left.control,
                                     &right.knots, &right.control));
        str_free(&error);
        FreeTestCurve(&left);
        FreeTestCurve(&right);
    }

    // --- Reversal ---------------------------------------------------------
    {
        TestCurve w = {original.degree, CAD_DOUBLES_INIT, {NULL, 0, 0}};
        CopyDoubles(&w.knots, original.knots.items, original.knots.len);
        CopyVec4s(&w.control, &original.control);
        cad_nurbs_reverse_curve(&w.knots, &w.control);
        Str error = STR_INIT;
        CHECK(Validate(w.knots.items, w.knots.len, original.degree, (int)w.control.len, &error));
        for (int i = 0; i <= 100; ++i) {
            const double u = (double)i / 100.0;
            CHECK(NearVec(EvaluateCurve(&w, 1.0 - u), EvaluateCurve(&original, u), 1e-12));
        }
        // Reversing twice is the identity.
        cad_nurbs_reverse_curve(&w.knots, &w.control);
        CHECK(AgreesWithOriginal(&original, original.degree, &w.knots, &w.control, 1e-13));
        str_free(&error);
        FreeTestCurve(&w);
    }

    // --- Bezier decomposition ---------------------------------------------
    {
        CadBezierSegments bezier = {0, 0, {NULL, 0, 0}, CAD_DOUBLES_INIT};
        cad_nurbs_decompose_curve(original.degree, original.knots.items, original.knots.len, original.control.items,
                                  original.control.len, &bezier);
        const size_t per = (size_t)(original.degree + 1);
        CHECK(bezier.degree == original.degree);
        CHECK(bezier.segment_count != 0);
        // One breakpoint more than segments: no duplicated final segment.
        CHECK(bezier.breakpoints.len == bezier.segment_count + 1);
        // The distinct knot spans of this curve are [0,0.25], [0.25,0.5],
        // [0.5,1], so three segments.
        CHECK(bezier.segment_count == 3);
        // Each segment holds degree + 1 points of the flat array.
        for (size_t s = 0; s < bezier.segment_count; ++s) {
            CHECK((s + 1) * per <= bezier.points.len);
        }
        // Each segment, evaluated as a clamped Bezier over its own
        // parameter interval, reproduces the original curve there.
        for (size_t s = 0; s < bezier.segment_count; ++s) {
            const double a = bezier.breakpoints.items[s];
            const double b = bezier.breakpoints.items[s + 1];
            CadDoubles bezier_knots = CAD_DOUBLES_INIT;
            for (int k = 0; k <= original.degree; ++k) array_push(&bezier_knots, 0.0);
            for (int k = 0; k <= original.degree; ++k) array_push(&bezier_knots, 1.0);
            for (int i = 0; i <= 40; ++i) {
                const double t = (double)i / 40.0;
                const CadVec3 from_segment = cad_v4_project(cad_nurbs_curve_point(
                    original.degree, bezier_knots.items, bezier_knots.len, bezier.points.items + s * per, per, t));
                const CadVec3 from_curve = EvaluateCurve(&original, a + t * (b - a));
                CHECK(NearVec(from_segment, from_curve, 1e-11));
            }
            array_free(&bezier_knots);
        }
        cad_bezier_segments_free(&bezier);
    }
    FreeTestCurve(&original);
}

static double FitError(const CadVec3 *points, size_t count, int degree, const CadDoubles *knots,
                       const CadVec4s *control, const CadDoubles *parameters) {
    double worst = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const CadVec3 on_curve = cad_v4_project(CurvePoint(degree, knots, control, parameters->items[i]));
        worst = MaxD(worst, cad_v3_length(cad_v3_sub(on_curve, points[i])));
    }
    return worst;
}

static void TestFitting(void) {
    // Interpolation must pass through every point, exactly.
    CadVec3 points[12];
    for (int i = 0; i < 12; ++i) {
        const double t = (double)i / 11.0;
        points[i] = cad_v3(cos(t * 3.0) * (1.0 + t), sin(t * 4.0), t * t * 2.0 - t);
    }
    const CadParameterization kinds[3] = {CAD_PARAMETERIZATION_UNIFORM, CAD_PARAMETERIZATION_CHORD_LENGTH,
                                          CAD_PARAMETERIZATION_CENTRIPETAL};
    for (size_t ki = 0; ki < 3; ++ki) {
        const CadParameterization kind = kinds[ki];
        for (int degree = 2; degree <= 5; ++degree) {
            CadDoubles knots = CAD_DOUBLES_INIT;
            CadVec4s control = {NULL, 0, 0};
            CHECK(cad_nurbs_interpolate_curve(points, 12, degree, kind, &knots, &control));
            Str error = STR_INIT;
            CHECK(Validate(knots.items, knots.len, degree, (int)control.len, &error));
            CHECK(control.len == 12);
            CadDoubles parameters = CAD_DOUBLES_INIT;
            cad_nurbs_compute_parameters(points, 12, kind, &parameters);
            const double worst = FitError(points, 12, degree, &knots, &control, &parameters);
            CHECK(worst < 1e-10);
            array_free(&parameters);
            str_free(&error);
            array_free(&knots);
            array_free(&control);
        }
    }
    // Parameterization: all three start at 0, end at 1, and increase.
    for (size_t ki = 0; ki < 3; ++ki) {
        CadDoubles parameters = CAD_DOUBLES_INIT;
        cad_nurbs_compute_parameters(points, 12, kinds[ki], &parameters);
        CHECK(Near(parameters.items[0], 0.0, 1e-15));
        CHECK(Near(array_last(&parameters), 1.0, 1e-15));
        for (size_t i = 1; i < parameters.len; ++i) CHECK(parameters.items[i] > parameters.items[i - 1]);
        array_free(&parameters);
    }
    // Too few points for the degree is refused rather than producing a
    // malformed curve.
    CadDoubles knots = CAD_DOUBLES_INIT;
    CadVec4s control = {NULL, 0, 0};
    const CadVec3 two_points[2] = {points[0], points[1]};
    CHECK(!cad_nurbs_interpolate_curve(two_points, 2, 3, CAD_PARAMETERIZATION_CHORD_LENGTH, &knots, &control));
    array_free(&knots);
    array_free(&control);

    // Approximation: fewer control points than data, endpoints exact, and
    // the fit close because the data is smooth.
    CadVec3 dense[201];
    for (int i = 0; i <= 200; ++i) {
        const double t = (double)i / 200.0;
        dense[i] = cad_v3(t * 4.0, sin(t * 6.283185307179586), cos(t * 3.141592653589793));
    }
    CadDoubles fit_knots = CAD_DOUBLES_INIT;
    CadVec4s fit_control = {NULL, 0, 0};
    CHECK(cad_nurbs_approximate_curve(dense, 201, 3, 15, CAD_PARAMETERIZATION_CHORD_LENGTH, &fit_knots,
                                      &fit_control));
    CHECK(fit_control.len == 15);
    CHECK(NearVec(cad_v4_project(fit_control.items[0]), dense[0], 1e-12));
    CHECK(NearVec(cad_v4_project(array_last(&fit_control)), dense[200], 1e-12));
    CadDoubles dense_parameters = CAD_DOUBLES_INIT;
    cad_nurbs_compute_parameters(dense, 201, CAD_PARAMETERIZATION_CHORD_LENGTH, &dense_parameters);
    const double worst_fit = FitError(dense, 201, 3, &fit_knots, &fit_control, &dense_parameters);
    printf("  approximation: 201 points -> 15 control points, worst error %.3e\n", worst_fit);
    CHECK(worst_fit < 5e-3);
    // More control points must fit strictly better.
    CadDoubles finer_knots = CAD_DOUBLES_INIT;
    CadVec4s finer_control = {NULL, 0, 0};
    CHECK(cad_nurbs_approximate_curve(dense, 201, 3, 40, CAD_PARAMETERIZATION_CHORD_LENGTH, &finer_knots,
                                      &finer_control));
    const double finer_worst = FitError(dense, 201, 3, &finer_knots, &finer_control, &dense_parameters);
    CHECK(finer_worst < worst_fit);
    array_free(&fit_knots);
    array_free(&fit_control);
    array_free(&finer_knots);
    array_free(&finer_control);
    array_free(&dense_parameters);
}

// A bicubic test surface with non-uniform knots in both directions and
// genuinely varying weights.
typedef struct TestSurface {
    int degree_u;
    int degree_v;
    CadDoubles knots_u;
    CadDoubles knots_v;
    CadVec4s control;
    int count_u;
    int count_v;
} TestSurface;

static void FreeTestSurface(TestSurface *s) {
    array_free(&s->knots_u);
    array_free(&s->knots_v);
    array_free(&s->control);
}

static TestSurface MakeTestSurface(bool rational) {
    TestSurface s = {3, 2, CAD_DOUBLES_INIT, CAD_DOUBLES_INIT, {NULL, 0, 0}, 6, 5};
    const double ku[] = {0.0, 0.0, 0.0, 0.0, 0.4, 0.7, 1.0, 1.0, 1.0, 1.0};
    const double kv[] = {0.0, 0.0, 0.0, 0.5, 0.5, 1.0, 1.0, 1.0};
    CopyDoubles(&s.knots_u, ku, COUNT_OF(ku));
    CopyDoubles(&s.knots_v, kv, COUNT_OF(kv));
    Mt19937 rng;
    mt19937_seed(&rng, 4242);
    for (int i = 0; i < s.count_u; ++i) {
        for (int j = 0; j < s.count_v; ++j) {
            // x, y, z jitter drawn in that order (the C++ braced initialiser's).
            const double jx = mt19937_uniform_real(&rng, -0.3, 0.3);
            const double jy = mt19937_uniform_real(&rng, -0.3, 0.3);
            const double jz = mt19937_uniform_real(&rng, -0.3, 0.3);
            const CadVec3 p = cad_v3((double)i + jx, (double)j + jy, sin((double)(i * j)) + jz);
            array_push(&s.control, cad_v4_from_weighted(p, rational ? mt19937_uniform_real(&rng, 0.5, 2.0) : 1.0));
        }
    }
    return s;
}

static CadVec4 SurfacePoint(const TestSurface *s, const CadDoubles *knots_u, const CadDoubles *knots_v,
                            const CadVec4s *control, int count_u, int count_v, double u, double v) {
    return cad_nurbs_surface_point(s->degree_u, s->degree_v, knots_u->items, knots_u->len, knots_v->items,
                                   knots_v->len, control->items, count_u, count_v, u, v);
}

static CadVec3 EvaluateSurface(const TestSurface *s, double u, double v) {
    return cad_v4_project(SurfacePoint(s, &s->knots_u, &s->knots_v, &s->control, s->count_u, s->count_v, u, v));
}

static void TestSurfaceEvaluation(void) {
    for (int rational = 0; rational < 2; ++rational) {
        TestSurface s = MakeTestSurface(rational != 0);
        Str error = STR_INIT;
        CHECK(Validate(s.knots_u.items, s.knots_u.len, s.degree_u, s.count_u, &error));
        CHECK(Validate(s.knots_v.items, s.knots_v.len, s.degree_v, s.count_v, &error));

        // Against the full double sum over every basis function pair.
        const double samples[4] = {0.0, 0.3, 0.75, 1.0};
        for (size_t ui = 0; ui < 4; ++ui) {
            const double u = samples[ui];
            for (size_t vi = 0; vi < 4; ++vi) {
                const double v = samples[vi];
                CadVec4 direct = cad_v4(0, 0, 0, 0);
                for (int i = 0; i < s.count_u; ++i) {
                    const double bu = cad_nurbs_basis_direct(i, s.degree_u, s.knots_u.items, s.knots_u.len, u);
                    if (bu == 0.0) continue;
                    for (int j = 0; j < s.count_v; ++j) {
                        const double bv = cad_nurbs_basis_direct(j, s.degree_v, s.knots_v.items, s.knots_v.len, v);
                        direct = cad_v4_add(direct,
                                            cad_v4_scale(s.control.items[cad_nurbs_surface_index(i, j, s.count_v)],
                                                         bu * bv));
                    }
                }
                CHECK(NearVec(cad_v4_project(direct), EvaluateSurface(&s, u, v), 1e-11));
            }
        }
        // Corners coincide with corner control points.
        CHECK(NearVec(EvaluateSurface(&s, 0.0, 0.0),
                      cad_v4_project(s.control.items[cad_nurbs_surface_index(0, 0, s.count_v)]), 1e-12));
        CHECK(NearVec(
            EvaluateSurface(&s, 1.0, 1.0),
            cad_v4_project(s.control.items[cad_nurbs_surface_index(s.count_u - 1, s.count_v - 1, s.count_v)]),
            1e-12));
        str_free(&error);
        FreeTestSurface(&s);
    }
}

static void TestSurfaceDerivatives(void) {
    for (int rational = 0; rational < 2; ++rational) {
        TestSurface s = MakeTestSurface(rational != 0);
        const double samples[3] = {0.2, 0.55, 0.85};
        for (size_t ui = 0; ui < 3; ++ui) {
            const double u = samples[ui];
            for (size_t vi = 0; vi < 3; ++vi) {
                const double v = samples[vi];
                // Homogeneous and Euclidean derivatives, both flat:
                // ders[k][l] is items[k * side + l].
                const size_t side = 3;
                CadVec4s homogeneous = {NULL, 0, 0};
                cad_nurbs_surface_derivatives(s.degree_u, s.degree_v, s.knots_u.items, s.knots_u.len,
                                              s.knots_v.items, s.knots_v.len, s.control.items, s.count_u, s.count_v,
                                              u, v, 2, &homogeneous);
                CadVec4View rows[3];
                for (size_t k = 0; k < side; ++k) {
                    rows[k].data = homogeneous.items + k * side;
                    rows[k].len = side;
                }
                CadVec3s ders = {NULL, 0, 0};
                cad_nurbs_rational_surface_derivatives(rows, side, 2, &ders);
                const CadVec3 d00 = ders.items[0];
                const CadVec3 d01 = ders.items[1];
                const CadVec3 d10 = ders.items[side];
                const CadVec3 d11 = ders.items[side + 1];

                CHECK(NearVec(d00, EvaluateSurface(&s, u, v), 1e-12));

                const double h = 1e-5;
                const CadVec3 du_numeric =
                    cad_v3_div(cad_v3_sub(EvaluateSurface(&s, u + h, v), EvaluateSurface(&s, u - h, v)), 2.0 * h);
                const CadVec3 dv_numeric =
                    cad_v3_div(cad_v3_sub(EvaluateSurface(&s, u, v + h), EvaluateSurface(&s, u, v - h)), 2.0 * h);
                CHECK(NearVec(d10, du_numeric, 1e-5 * (1.0 + cad_v3_length(d10))));
                CHECK(NearVec(d01, dv_numeric, 1e-5 * (1.0 + cad_v3_length(d01))));

                // The mixed partial -- the term the surface rational
                // correction is most likely to get wrong, since it is the
                // only one where both binomial sums interact.
                const double hm = 1e-4;
                const CadVec3 mixed_numeric = cad_v3_div(
                    cad_v3_add(cad_v3_sub(cad_v3_sub(EvaluateSurface(&s, u + hm, v + hm),
                                                     EvaluateSurface(&s, u + hm, v - hm)),
                                          EvaluateSurface(&s, u - hm, v + hm)),
                               EvaluateSurface(&s, u - hm, v - hm)),
                    4.0 * hm * hm);
                CHECK(NearVec(d11, mixed_numeric, 1e-2 * (1.0 + cad_v3_length(d11))));

                // A surface normal from the two tangents must be non-zero
                // on a non-degenerate patch.
                CHECK(cad_v3_length(cad_v3_cross(d10, d01)) > 1e-6);
                array_free(&ders);
                array_free(&homogeneous);
            }
        }
        FreeTestSurface(&s);
    }
}

static void TestSurfaceOperations(void) {
    TestSurface s = MakeTestSurface(true);

    // Isocurves must agree with the surface along their own line.
    for (int fix_u = 0; fix_u < 2; ++fix_u) {
        const double fixed[3] = {0.0, 0.45, 1.0};
        for (size_t fi = 0; fi < 3; ++fi) {
            const double f = fixed[fi];
            TestCurve iso = {0, CAD_DOUBLES_INIT, {NULL, 0, 0}};
            CHECK(cad_nurbs_surface_iso_curve(s.degree_u, s.degree_v, s.knots_u.items, s.knots_u.len,
                                              s.knots_v.items, s.knots_v.len, s.control.items, s.count_u, s.count_v,
                                              fix_u != 0, f, &iso.degree, &iso.knots, &iso.control));
            CHECK(iso.degree == (fix_u != 0 ? s.degree_v : s.degree_u));
            for (int i = 0; i <= 50; ++i) {
                const double t = (double)i / 50.0;
                const CadVec3 from_curve = EvaluateCurve(&iso, t);
                const CadVec3 from_surface = (fix_u != 0) ? EvaluateSurface(&s, f, t) : EvaluateSurface(&s, t, f);
                CHECK(NearVec(from_curve, from_surface, 1e-11));
            }
            FreeTestCurve(&iso);
        }
    }

    // Surface knot insertion, in each direction, must leave the surface
    // unmoved while adding exactly one row or column.
    for (int in_u = 0; in_u < 2; ++in_u) {
        CadDoubles knots_u = CAD_DOUBLES_INIT;
        CadDoubles knots_v = CAD_DOUBLES_INIT;
        CadVec4s control = {NULL, 0, 0};
        CopyDoubles(&knots_u, s.knots_u.items, s.knots_u.len);
        CopyDoubles(&knots_v, s.knots_v.items, s.knots_v.len);
        CopyVec4s(&control, &s.control);
        int count_u = s.count_u;
        int count_v = s.count_v;
        CHECK(cad_nurbs_insert_knot_surface(s.degree_u, s.degree_v, &knots_u, &knots_v, &control, &count_u, &count_v,
                                            in_u != 0, 0.35, 1));
        if (in_u != 0) {
            CHECK(count_u == s.count_u + 1);
            CHECK(count_v == s.count_v);
        } else {
            CHECK(count_u == s.count_u);
            CHECK(count_v == s.count_v + 1);
        }
        CHECK(control.len == (size_t)(count_u * count_v));
        Str error = STR_INIT;
        CHECK(Validate(knots_u.items, knots_u.len, s.degree_u, count_u, &error));
        CHECK(Validate(knots_v.items, knots_v.len, s.degree_v, count_v, &error));
        double worst = 0.0;
        for (int i = 0; i <= 25; ++i) {
            for (int j = 0; j <= 25; ++j) {
                const double u = (double)i / 25.0;
                const double v = (double)j / 25.0;
                const CadVec3 after =
                    cad_v4_project(SurfacePoint(&s, &knots_u, &knots_v, &control, count_u, count_v, u, v));
                worst = MaxD(worst, cad_v3_length(cad_v3_sub(after, EvaluateSurface(&s, u, v))));
            }
        }
        CHECK(worst < 1e-12);
        str_free(&error);
        array_free(&knots_u);
        array_free(&knots_v);
        array_free(&control);
    }
    FreeTestSurface(&s);
}

int main(void) {
    TestKnotVectors();
    TestBasisFunctions();
    TestBasisDerivatives();
    TestCurveEvaluation();
    TestCurveDerivatives();
    TestExactCircle();
    TestShapePreservingOperations();
    TestFitting();
    TestSurfaceEvaluation();
    TestSurfaceDerivatives();
    TestSurfaceOperations();
    printf("cad_nurbs_test passed (%d checks)\n", g_checks);
    return 0;
}
