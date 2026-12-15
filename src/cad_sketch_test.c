// Windowless coverage for cad_sketch.h and cad_constraint.h
// (plans/CAD_FEM_PLAN.md Parts D.1 to D.4).
//
// Three oracles, each answering a different question:
//
//   THE JACOBIAN is checked against central finite differences of the
//   residual, for every constraint kind, on configurations chosen to be
//   generic rather than convenient. The derivatives are produced by dual
//   arithmetic, so this is not checking one formula against another --
//   there is only one formula. What it checks is that the residual means
//   what the constraint claims and that every partial lands in the right
//   column, which is exactly where a hand-written Jacobian goes wrong and
//   where an automatic one still can.
//
//   THE SOLUTIONS are checked against closed-form geometry. A triangle
//   with three given sides has angles the law of cosines fixes; a line
//   tangent to a circle is at the radius from its centre; two externally
//   tangent circles have their centres exactly the sum of the radii
//   apart. None of these can be satisfied by a solver that converged to
//   the wrong thing.
//
//   THE DIAGNOSIS is checked by construction. A rectangle with two
//   dimensions is fully constrained and one with one dimension has
//   exactly one degree of freedom; the free direction that reports is
//   then verified to be a real one, by moving along it and finding every
//   residual unchanged to first order. Redundant and conflicting sketches
//   are built to be redundant and conflicting, and the discrimination
//   between them is the point.

#include "cad_sketch.h"

#include "base/array.h"
#include "base/mt19937.h"
#include "base/str.h"
#include "cad_constraint.h"
#include "cad_math.h"
#include "cad_topology.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;

static void Check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }

// std::max's own rule: the first unless the first is less than the second.
static double Max(double a, double b) { return a < b ? b : a; }

// An id list for cad_sketch_constrain: the array and its length.
#define IDS(...) ((const CadSketchId[]){__VA_ARGS__}), (sizeof((const CadSketchId[]){__VA_ARGS__}) / sizeof(CadSketchId))
#define NO_IDS NULL, 0

static const CadConstraintSolveOptions kSolve = CAD_CONSTRAINT_SOLVE_OPTIONS_INIT;

static CadVec2 PointAt(const CadSketch *sketch, CadSketchId id) {
    const CadSketchPoint *point = cad_sketch_get_point(sketch, id);
    Check(point != NULL, "point exists", __LINE__);
    return point->position;
}

static CadSketchId CentreOf(const CadSketch *sketch, CadSketchId entity) {
    return cad_sketch_get_entity(sketch, entity)->points.items[0];
}

// A copy of `src` into `dst` (initialised here).
static void Copy(CadSketch *dst, const CadSketch *src) { cad_sketch_copy(dst, src); }

// Curve3::Length's default tolerance.
static double Length(const CadCurve3 *curve) { return cad_curve3_length(curve, 1e-10); }

// The entity's plane curve into *out (zeroed first); false as the old
// test's null curve was.
static bool CurveOf(const CadSketch *sketch, CadSketchId entity, CadCurve3 *out) {
    memset(out, 0, sizeof *out);
    return cad_sketch_curve(sketch, entity, out);
}

// Replaces *profiles with the sketch's (an initialised list).
static bool ExtractProfiles(const CadSketch *sketch, CadSketchProfiles *profiles, Str *error) {
    cad_sketch_profiles_free(profiles);
    const CadSketchProfiles fresh = {NULL, 0, 0};
    *profiles = fresh;
    str_clear(error);
    return cad_sketch_extract_profiles(sketch, profiles, error);
}

// The residuals (and, when `jacobian` is non-null, the Jacobian) of
// `sketch`, into fresh outputs; on failure they are left empty.
static bool Evaluate(const CadSketch *sketch, const CadSketchParameters *parameters, CadDoubles *residuals,
                     CadMatN *jacobian) {
    const CadDoubles no_doubles = CAD_DOUBLES_INIT;
    *residuals = no_doubles;
    if (jacobian != NULL) {
        const CadMatN no_matrix = CAD_MATN_INIT;
        *jacobian = no_matrix;
    }
    CadInts owners = {NULL, 0, 0};
    Str error = STR_INIT;
    const bool ok =
        cad_evaluate_constraints(sketch, parameters, residuals, jacobian, jacobian != NULL ? &owners : NULL, &error);
    if (!ok) {
        free(residuals->items);
        *residuals = no_doubles;
        if (jacobian != NULL) cad_matn_free(jacobian);
    }
    free(owners.items);
    str_free(&error);
    return ok;
}

// --- The Jacobian oracle ----------------------------------------------

// Worst absolute disagreement between the analytic Jacobian and a central
// difference of the residual, over every entry.
static double JacobianError(const CadSketch *sketch) {
    CadSketchParameters parameters;
    cad_sketch_parameters_build(&parameters, sketch);
    CadDoubles base;
    CadMatN jacobian;
    Check(Evaluate(sketch, &parameters, &base, &jacobian), "evaluate", __LINE__);
    double worst = 0.0;
    if (base.len != 0 && parameters.count != 0) {
        CadDoubles x = CAD_DOUBLES_INIT;
        cad_sketch_parameters_gather(&parameters, sketch, &x);
        double *xp = malloc(x.len * sizeof *xp);
        double *xm = malloc(x.len * sizeof *xm);
        for (int column = 0; column < parameters.count; ++column) {
            const size_t col = (size_t)column;
            const double step = 1e-6 * Max(1.0, fabs(x.items[col]));
            CadSketch forward;
            CadSketch backward;
            Copy(&forward, sketch);
            Copy(&backward, sketch);
            memcpy(xp, x.items, x.len * sizeof *xp);
            memcpy(xm, x.items, x.len * sizeof *xm);
            xp[col] += step;
            xm[col] -= step;
            cad_sketch_parameters_scatter(&parameters, xp, x.len, &forward);
            cad_sketch_parameters_scatter(&parameters, xm, x.len, &backward);
            CadDoubles rp;
            CadDoubles rm;
            Check(Evaluate(&forward, &parameters, &rp, NULL), "evaluate+", __LINE__);
            Check(Evaluate(&backward, &parameters, &rm, NULL), "evaluate-", __LINE__);
            Check(rp.len == base.len && rm.len == base.len, "residual count stable", __LINE__);
            for (size_t row = 0; row < base.len; ++row) {
                const double difference = (rp.items[row] - rm.items[row]) / (2.0 * step);
                worst = Max(worst, fabs(difference - jacobian.a[row * jacobian.cols + col]));
            }
            free(rp.items);
            free(rm.items);
            cad_sketch_free(&forward);
            cad_sketch_free(&backward);
        }
        free(xp);
        free(xm);
        free(x.items);
    }
    cad_matn_free(&jacobian);
    free(base.items);
    cad_sketch_parameters_free(&parameters);
    return worst;
}

// A point moved by a jitter of +-0.35 in each coordinate, x drawn first.
static CadVec2 Shake(Mt19937 *rng, double x, double y) {
    const double dx = mt19937_uniform_real(rng, -0.35, 0.35);
    const double dy = mt19937_uniform_real(rng, -0.35, 0.35);
    return cad_v2(x + dx, y + dy);
}

// The randomised builders, one per constraint kind. Every shaken point is
// drawn in the order the old test's calls drew them (left to right).
typedef void (*Builder)(CadSketch *s, Mt19937 *rng);

static CadSketchId ShakenLine(CadSketch *s, Mt19937 *rng, double x0, double y0, double x1, double y1) {
    const CadVec2 a = Shake(rng, x0, y0);
    const CadVec2 b = Shake(rng, x1, y1);
    return cad_sketch_add_line(s, a, b, false);
}
static CadSketchId ShakenArc(CadSketch *s, Mt19937 *rng) {
    const CadVec2 centre = Shake(rng, 4.2, 2.1);
    const CadVec2 start = Shake(rng, 5.4, 2.6);
    const CadVec2 end = Shake(rng, 3.9, 3.3);
    return cad_sketch_add_arc(s, centre, start, end, true, false);
}
static CadSketchId ShakenPoint(CadSketch *s, Mt19937 *rng, double x, double y) {
    return cad_sketch_add_point(s, Shake(rng, x, y), false);
}
static CadSketchId ShakenCircle(CadSketch *s, Mt19937 *rng, double x, double y, double r) {
    return cad_sketch_add_circle(s, Shake(rng, x, y), r, false);
}

static void BuildCoincident(CadSketch *s, Mt19937 *rng) {
    const CadSketchId a = ShakenPoint(s, rng, 1.3, 2.7);
    const CadSketchId b = ShakenPoint(s, rng, -0.6, 1.1);
    cad_sketch_constrain(s, CAD_CONSTRAINT_COINCIDENT, IDS(a, b), NO_IDS, 0.0);
}
static void BuildHorizontalPoints(CadSketch *s, Mt19937 *rng) {
    const CadSketchId a = ShakenPoint(s, rng, 1.3, 2.7);
    const CadSketchId b = ShakenPoint(s, rng, -0.6, 1.1);
    cad_sketch_constrain(s, CAD_CONSTRAINT_HORIZONTAL, IDS(a, b), NO_IDS, 0.0);
}
static void BuildVerticalLine(CadSketch *s, Mt19937 *rng) {
    const CadSketchId line = ShakenLine(s, rng, 1.3, 2.7, -0.6, 1.1);
    cad_sketch_constrain(s, CAD_CONSTRAINT_VERTICAL, NO_IDS, IDS(line), 0.0);
}
static void BuildTwoLines(CadSketch *s, Mt19937 *rng, CadConstraintKind kind, double value) {
    const CadSketchId l1 = ShakenLine(s, rng, 0.4, 0.2, 2.9, 1.3);
    const CadSketchId l2 = ShakenLine(s, rng, 0.1, 2.2, 3.3, 3.9);
    cad_sketch_constrain(s, kind, NO_IDS, IDS(l1, l2), value);
}
static void BuildParallel(CadSketch *s, Mt19937 *rng) { BuildTwoLines(s, rng, CAD_CONSTRAINT_PARALLEL, 0.0); }
static void BuildPerpendicular(CadSketch *s, Mt19937 *rng) {
    BuildTwoLines(s, rng, CAD_CONSTRAINT_PERPENDICULAR, 0.0);
}
static void BuildEqualLines(CadSketch *s, Mt19937 *rng) { BuildTwoLines(s, rng, CAD_CONSTRAINT_EQUAL, 0.0); }
static void BuildEqualCircleArc(CadSketch *s, Mt19937 *rng) {
    const CadSketchId circle = ShakenCircle(s, rng, 1.1, 0.7, 1.37);
    const CadSketchId arc = ShakenArc(s, rng);
    cad_sketch_constrain(s, CAD_CONSTRAINT_EQUAL, NO_IDS, IDS(circle, arc), 0.0);
}
static void BuildConcentric(CadSketch *s, Mt19937 *rng) {
    const CadSketchId c1 = ShakenCircle(s, rng, 1.1, 0.7, 1.37);
    const CadSketchId c2 = ShakenCircle(s, rng, 2.3, 1.9, 0.61);
    cad_sketch_constrain(s, CAD_CONSTRAINT_CONCENTRIC, NO_IDS, IDS(c1, c2), 0.0);
}
static void BuildCollinear(CadSketch *s, Mt19937 *rng) {
    const CadSketchId l1 = ShakenLine(s, rng, 0.4, 0.2, 2.9, 1.3);
    const CadSketchId l2 = ShakenLine(s, rng, 3.4, 1.9, 5.1, 2.7);
    cad_sketch_constrain(s, CAD_CONSTRAINT_COLLINEAR, NO_IDS, IDS(l1, l2), 0.0);
}
static void BuildSymmetric(CadSketch *s, Mt19937 *rng) {
    const CadSketchId axis = ShakenLine(s, rng, 0.2, -1.1, 0.6, 3.4);
    const CadSketchId a = ShakenPoint(s, rng, -1.4, 1.2);
    const CadSketchId b = ShakenPoint(s, rng, 2.1, 0.9);
    cad_sketch_constrain(s, CAD_CONSTRAINT_SYMMETRIC, IDS(a, b), IDS(axis), 0.0);
}
static void BuildPointOnLine(CadSketch *s, Mt19937 *rng) {
    const CadSketchId line = ShakenLine(s, rng, 0.4, 0.2, 2.9, 1.3);
    const CadSketchId p = ShakenPoint(s, rng, 1.8, 1.9);
    cad_sketch_constrain(s, CAD_CONSTRAINT_POINT_ON_OBJECT, IDS(p), IDS(line), 0.0);
}
static void BuildPointOnCircle(CadSketch *s, Mt19937 *rng) {
    const CadSketchId circle = ShakenCircle(s, rng, 1.1, 0.7, 1.37);
    const CadSketchId p = ShakenPoint(s, rng, 2.9, 1.6);
    cad_sketch_constrain(s, CAD_CONSTRAINT_POINT_ON_OBJECT, IDS(p), IDS(circle), 0.0);
}
static void BuildPointOnArc(CadSketch *s, Mt19937 *rng) {
    const CadSketchId arc = ShakenArc(s, rng);
    const CadSketchId p = ShakenPoint(s, rng, 5.9, 3.4);
    cad_sketch_constrain(s, CAD_CONSTRAINT_POINT_ON_OBJECT, IDS(p), IDS(arc), 0.0);
}
static void BuildPointOnEllipse(CadSketch *s, Mt19937 *rng) {
    const CadSketchId ellipse = cad_sketch_add_ellipse(s, Shake(rng, 1.1, 0.7), 2.3, 1.1, 0.37, false);
    const CadSketchId p = ShakenPoint(s, rng, 3.1, 1.6);
    cad_sketch_constrain(s, CAD_CONSTRAINT_POINT_ON_OBJECT, IDS(p), IDS(ellipse), 0.0);
}
static void BuildTangentLineCircle(CadSketch *s, Mt19937 *rng) {
    const CadSketchId line = ShakenLine(s, rng, -1.2, 0.3, 3.4, 1.1);
    const CadSketchId circle = ShakenCircle(s, rng, 1.1, 2.7, 1.37);
    cad_sketch_constrain(s, CAD_CONSTRAINT_TANGENT, NO_IDS, IDS(line, circle), 0.0);
}
static void BuildTangentLineArc(CadSketch *s, Mt19937 *rng) {
    const CadSketchId arc = ShakenArc(s, rng);
    const CadSketchId line = ShakenLine(s, rng, -1.2, 0.3, 3.4, 1.1);
    cad_sketch_constrain(s, CAD_CONSTRAINT_TANGENT, NO_IDS, IDS(line, arc), 0.0);
}
static void BuildTangentExternal(CadSketch *s, Mt19937 *rng) {
    const CadSketchId c1 = ShakenCircle(s, rng, 0.0, 0.0, 1.37);
    const CadSketchId c2 = ShakenCircle(s, rng, 3.7, 1.1, 0.83);
    cad_sketch_constrain(s, CAD_CONSTRAINT_TANGENT, NO_IDS, IDS(c1, c2), 1.0);
}
static void BuildTangentInternal(CadSketch *s, Mt19937 *rng) {
    const CadSketchId c1 = ShakenCircle(s, rng, 0.0, 0.0, 3.37);
    const CadSketchId c2 = ShakenCircle(s, rng, 1.2, 0.4, 0.83);
    cad_sketch_constrain(s, CAD_CONSTRAINT_TANGENT, NO_IDS, IDS(c1, c2), -1.0);
}
static void BuildTwoPoints(CadSketch *s, Mt19937 *rng, CadConstraintKind kind) {
    const CadSketchId a = ShakenPoint(s, rng, 1.3, 2.7);
    const CadSketchId b = ShakenPoint(s, rng, -0.6, 1.1);
    cad_sketch_constrain(s, kind, IDS(a, b), NO_IDS, 2.5);
}
static void BuildDistance(CadSketch *s, Mt19937 *rng) { BuildTwoPoints(s, rng, CAD_CONSTRAINT_DISTANCE); }
static void BuildHorizontalDistance(CadSketch *s, Mt19937 *rng) {
    BuildTwoPoints(s, rng, CAD_CONSTRAINT_HORIZONTAL_DISTANCE);
}
static void BuildVerticalDistance(CadSketch *s, Mt19937 *rng) {
    BuildTwoPoints(s, rng, CAD_CONSTRAINT_VERTICAL_DISTANCE);
}
static void BuildAngle(CadSketch *s, Mt19937 *rng) { BuildTwoLines(s, rng, CAD_CONSTRAINT_ANGLE, 0.6); }
static void BuildRadius(CadSketch *s, Mt19937 *rng) {
    const CadSketchId circle = ShakenCircle(s, rng, 1.1, 0.7, 1.37);
    cad_sketch_constrain(s, CAD_CONSTRAINT_RADIUS, NO_IDS, IDS(circle), 2.0);
}
static void BuildDiameterArc(CadSketch *s, Mt19937 *rng) {
    const CadSketchId arc = ShakenArc(s, rng);
    cad_sketch_constrain(s, CAD_CONSTRAINT_DIAMETER, NO_IDS, IDS(arc), 3.0);
}
static void BuildArcRadius(CadSketch *s, Mt19937 *rng) {
    // Created by AddArc; nothing else to add.
    ShakenArc(s, rng);
}

typedef struct Case {
    const char *name;
    double worst;
} Case;

// Every constraint kind, on a configuration with nothing special about
// it: no axis alignment, no equal lengths, no right angles, nothing at
// the origin. A Jacobian bug that only shows up off the special cases is
// the usual kind.
static void TestJacobians(void) {
    printf("jacobians\n");
    Mt19937 rng;
    mt19937_seed(&rng, 20260924u);

    typedef struct Kind {
        const char *name;
        Builder build;
    } Kind;
    static const Kind kinds[] = {
        {"coincident", BuildCoincident},
        {"horizontal (points)", BuildHorizontalPoints},
        {"vertical (line)", BuildVerticalLine},
        {"parallel", BuildParallel},
        {"perpendicular", BuildPerpendicular},
        {"equal (lines)", BuildEqualLines},
        {"equal (circle and arc)", BuildEqualCircleArc},
        {"concentric", BuildConcentric},
        {"collinear", BuildCollinear},
        {"symmetric", BuildSymmetric},
        {"point on line", BuildPointOnLine},
        {"point on circle", BuildPointOnCircle},
        {"point on arc", BuildPointOnArc},
        {"point on ellipse", BuildPointOnEllipse},
        {"tangent (line and circle)", BuildTangentLineCircle},
        {"tangent (line and arc)", BuildTangentLineArc},
        {"tangent (circles, external)", BuildTangentExternal},
        {"tangent (circles, internal)", BuildTangentInternal},
        {"distance", BuildDistance},
        {"horizontal distance", BuildHorizontalDistance},
        {"vertical distance", BuildVerticalDistance},
        {"angle", BuildAngle},
        {"radius", BuildRadius},
        {"diameter (arc)", BuildDiameterArc},
        {"arc radius (internal)", BuildArcRadius},
    };
    enum { kKindCount = sizeof kinds / sizeof kinds[0] };
    Case cases[kKindCount];
    size_t case_count = 0;

    for (size_t k = 0; k < kKindCount; ++k) {
        // Several randomised configurations per kind, so a derivative
        // that happens to be right at one point does not pass.
        double worst = 0.0;
        for (int trial = 0; trial < 5; ++trial) {
            CadSketch sketch;
            cad_sketch_init(&sketch);
            kinds[k].build(&sketch, &rng);
            worst = Max(worst, JacobianError(&sketch));
            cad_sketch_free(&sketch);
        }
        cases[case_count].name = kinds[k].name;
        cases[case_count].worst = worst;
        ++case_count;
        Check(worst < 1e-6, kinds[k].name, __LINE__);
    }

    double worst = 0.0;
    for (size_t i = 0; i < case_count; ++i) worst = Max(worst, cases[i].worst);
    printf("  %zu constraint kinds, worst analytic-vs-difference disagreement %.3e\n", case_count, worst);
    CHECK(worst < 1e-6);
}

// --- D.1 geometry ------------------------------------------------------

static void TestGeometry(void) {
    printf("geometry\n");
    CadSketch sketch;
    cad_sketch_init(&sketch);

    // A line, and its curve.
    {
        const CadSketchId line = cad_sketch_add_line(&sketch, cad_v2(1.0, 2.0), cad_v2(4.0, 6.0), false);
        CadCurve3 curve;
        const bool has = CurveOf(&sketch, line, &curve);
        CHECK(has);
        CHECK(Near(Length(&curve), 5.0, 1e-12));
        cad_curve3_free(&curve);
    }

    // A circle: its curve closes, and its length is the circumference.
    {
        const CadSketchId circle = cad_sketch_add_circle(&sketch, cad_v2(2.0, -1.0), 1.5, false);
        CadCurve3 curve;
        const bool has = CurveOf(&sketch, circle, &curve);
        CHECK(has);
        CHECK(Near(Length(&curve), CAD_TWO_PI * 1.5, 1e-9));
        double radius = 0.0;
        CHECK(cad_sketch_radius(&sketch, circle, &radius));
        CHECK(Near(radius, 1.5, 1e-15));
        cad_curve3_free(&curve);
    }

    // An arc: both endpoints land on it, at the radius from the centre,
    // and it runs the way it was told to. AddArc puts the endpoints on a
    // common circle itself, which is what the radius check confirms.
    {
        const CadVec2 centre = cad_v2(1.0, 1.0);
        const CadSketchId ccw = cad_sketch_add_arc(&sketch, centre, cad_v2(3.0, 1.0), cad_v2(1.0, 2.6), true, false);
        double radius = 0.0;
        CHECK(cad_sketch_radius(&sketch, ccw, &radius));
        CHECK(Near(radius, 2.0, 1e-12));
        const CadSketchEntity *entity = cad_sketch_get_entity(&sketch, ccw);
        CHECK(entity != NULL);
        const CadSketchId end_point = entity->points.items[2];
        CHECK(Near(cad_v2_length(cad_v2_sub(PointAt(&sketch, end_point), centre)), 2.0, 1e-12));

        CadCurve3 curve;
        const bool has = CurveOf(&sketch, ccw, &curve);
        CHECK(has);
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(&curve, &lo, &hi);
        const CadVec3 start = cad_curve3_point(&curve, lo);
        const CadVec3 end = cad_curve3_point(&curve, hi);
        CHECK(Near(start.x, 3.0, 1e-9));
        CHECK(Near(start.y, 1.0, 1e-9));
        CHECK(Near(end.x, PointAt(&sketch, end_point).x, 1e-9));
        CHECK(Near(end.y, PointAt(&sketch, end_point).y, 1e-9));
        // A quarter turn, near enough: the end point is at 90 degrees.
        CHECK(Near(Length(&curve), 2.0 * CAD_HALF_PI, 1e-6));

        // The same three points the other way round trace the rest of
        // the circle, so the two arc lengths add to the whole.
        const CadSketchId cw = cad_sketch_add_arc(&sketch, centre, cad_v2(3.0, 1.0), cad_v2(1.0, 3.0), false, false);
        CadCurve3 other;
        const bool has_other = CurveOf(&sketch, cw, &other);
        CHECK(has_other);
        CHECK(Near(Length(&curve) + Length(&other), CAD_TWO_PI * 2.0, 1e-6));
        cad_curve3_free(&other);
        cad_curve3_free(&curve);
    }

    // An ellipse: its axes come out where they were put.
    {
        const CadSketchId ellipse = cad_sketch_add_ellipse(&sketch, cad_v2(0.0, 0.0), 3.0, 1.0, 0.0, false);
        CadCurve3 curve;
        const bool has = CurveOf(&sketch, ellipse, &curve);
        CHECK(has);
        CHECK(Near(cad_curve3_point(&curve, 0.0).x, 3.0, 1e-12));
        CHECK(Near(cad_curve3_point(&curve, CAD_HALF_PI).y, 1.0, 1e-12));
        cad_curve3_free(&curve);
    }

    // A spline interpolates its first and last control points and stays
    // inside their convex hull, which for a monotone set of points means
    // staying inside their bounding box.
    {
        const CadVec2 control[] = {{0.0, 0.0}, {1.0, 2.0}, {3.0, 2.5}, {4.0, 0.5}};
        const CadSketchId spline = cad_sketch_add_spline(&sketch, control, 4, 3, false);
        CadCurve3 curve;
        const bool has = CurveOf(&sketch, spline, &curve);
        CHECK(has);
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(&curve, &lo, &hi);
        CHECK(Near(cad_curve3_point(&curve, lo).x, 0.0, 1e-12));
        CHECK(Near(cad_curve3_point(&curve, lo).y, 0.0, 1e-12));
        CHECK(Near(cad_curve3_point(&curve, hi).x, 4.0, 1e-12));
        CHECK(Near(cad_curve3_point(&curve, hi).y, 0.5, 1e-12));
        for (int i = 0; i <= 32; ++i) {
            const CadVec3 p = cad_curve3_point(&curve, lo + (hi - lo) * (double)i / 32.0);
            CHECK(p.x >= -1e-9 && p.x <= 4.0 + 1e-9);
            CHECK(p.y >= -1e-9 && p.y <= 2.5 + 1e-9);
        }
        cad_curve3_free(&curve);
    }

    // World curves agree with plane curves mapped through the plane.
    {
        CadSketchPlane plane;
        cad_plane_from_normal(cad_v3(1.0, 2.0, 3.0), cad_v3(1.0, 1.0, 1.0), &plane);
        CadSketch tilted;
        cad_sketch_init(&tilted);
        cad_sketch_plane_free(&tilted.plane);
        cad_sketch_plane_copy(&tilted.plane, &plane);
        const CadSketchId line = cad_sketch_add_line(&tilted, cad_v2(1.0, 2.0), cad_v2(4.0, 6.0), false);
        const CadSketchId circle = cad_sketch_add_circle(&tilted, cad_v2(-1.0, 0.5), 2.0, false);
        const CadSketchId arc =
            cad_sketch_add_arc(&tilted, cad_v2(0.0, 0.0), cad_v2(2.0, 0.0), cad_v2(0.0, 2.0), true, false);
        const CadSketchId ellipse = cad_sketch_add_ellipse(&tilted, cad_v2(1.0, 1.0), 2.0, 1.0, 0.4, false);
        const CadVec2 control[] = {{0.0, 0.0}, {1.0, 2.0}, {3.0, 1.0}};
        const CadSketchId spline = cad_sketch_add_spline(&tilted, control, 3, 2, false);
        const CadSketchId ids[] = {line, circle, arc, ellipse, spline};
        double worst = 0.0;
        for (size_t k = 0; k < 5; ++k) {
            CadCurve3 flat;
            CadCurve3 world;
            const bool has_flat = CurveOf(&tilted, ids[k], &flat);
            memset(&world, 0, sizeof world);
            const bool has_world = cad_sketch_world_curve(&tilted, ids[k], &world);
            CHECK(has_flat && has_world);
            double lo = 0.0;
            double hi = 0.0;
            cad_curve3_domain(&flat, &lo, &hi);
            double wlo = 0.0;
            double whi = 0.0;
            cad_curve3_domain(&world, &wlo, &whi);
            for (int i = 0; i <= 24; ++i) {
                const double f = (double)i / 24.0;
                const CadVec3 a = cad_curve3_point(&flat, lo + f * (hi - lo));
                const CadVec3 b = cad_curve3_point(&world, wlo + f * (whi - wlo));
                worst = Max(worst, cad_v3_length(cad_v3_sub(cad_sketch_plane_to_world(&plane, cad_v2(a.x, a.y)), b)));
            }
            cad_curve3_free(&flat);
            cad_curve3_free(&world);
        }
        printf("  world curves agree with the plane mapping to %.3e\n", worst);
        CHECK(worst < 1e-9);
        // And the plane's own round trip is exact.
        const CadVec2 probe = cad_v2(1.7, -2.3);
        CHECK(cad_v2_length(cad_v2_sub(
                  cad_sketch_plane_to_plane(&plane, cad_sketch_plane_to_world(&plane, probe)), probe)) < 1e-12);
        cad_sketch_free(&tilted);
        cad_sketch_plane_free(&plane);
    }
    cad_sketch_free(&sketch);
}

// A sketch plane attached to a model face follows it through a rebuild
// that changes every dimension -- which is the whole reason the
// attachment goes through Part B.4's naming rather than a face index.
static void TestPlaneAttachment(void) {
    printf("plane attachment\n");
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 3.0, 4.0), &box, &body));

    // The top face: the one whose outward normal points along +z.
    CadEntityId top = CAD_NO_ENTITY;
    Str role = STR_INIT;
    for (size_t f = 0; f < box.faces.len; ++f) {
        const CadFace *face = &box.faces.items[f];
        const CadSurface *surface = cad_model_surface_at(&box, face->surface);
        if (surface == NULL) continue;
        double u0 = 0.0;
        double u1 = 0.0;
        double v0 = 0.0;
        double v1 = 0.0;
        cad_surface_domain(surface, &u0, &u1, &v0, &v1);
        CadVec3 normal = cad_surface_normal(surface, 0.5 * (u0 + u1), 0.5 * (v0 + v1));
        if (face->orientation == CAD_REVERSED) normal = cad_v3_neg(normal);
        if (normal.z > 0.9) {
            top = face->id;
            // The role a face plays is the name the primitive gave it;
            // Part B.4 scores candidates partly on that, so making one up
            // here would be testing a reference no real caller makes.
            str_set(&role, str_view(&face->name));
        }
    }
    CHECK(top != CAD_NO_ENTITY);

    CadSketchPlane plane;
    cad_sketch_plane_init(&plane);
    CHECK(cad_attach_plane_to_face(&box, top, 1, str_view(&role), 0.0, &plane));
    CHECK(plane.attached);
    CHECK(Near(plane.origin.z, 4.0, 1e-12));
    CHECK(Near(cad_sketch_plane_normal(&plane).z, 1.0, 1e-12));

    // The same box, taller and wider. Every dimension differs, so nothing
    // but the name can find the face again.
    CadModel rebuilt;
    cad_model_init(&rebuilt);
    CadEntityId rebuilt_body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(5.0, 7.0, 9.0), &rebuilt, &rebuilt_body));
    const CadNamingOptions naming = CAD_NAMING_OPTIONS_INIT;
    CHECK(cad_reattach_plane(&rebuilt, &plane, &naming) == CAD_RESOLVED);
    CHECK(Near(plane.origin.z, 9.0, 1e-12));
    CHECK(Near(cad_sketch_plane_normal(&plane).z, 1.0, 1e-12));

    // An offset plane stands off the face by exactly the offset.
    CadEntityId rebuilt_top = CAD_NO_ENTITY;
    for (size_t f = 0; f < rebuilt.faces.len; ++f) {
        if (sv_eq(str_view(&rebuilt.faces.items[f].name), str_view(&role))) rebuilt_top = rebuilt.faces.items[f].id;
    }
    CHECK(rebuilt_top != CAD_NO_ENTITY);
    CadSketchPlane offset;
    cad_sketch_plane_init(&offset);
    CHECK(cad_attach_plane_to_face(&rebuilt, rebuilt_top, 1, str_view(&role), 2.5, &offset));
    CHECK(Near(offset.origin.z, 11.5, 1e-12));

    // The frame is stable: attaching twice gives the same axes, so a
    // sketch's own coordinates do not get renumbered by a rebuild.
    CadSketchPlane again;
    cad_sketch_plane_init(&again);
    CHECK(cad_attach_plane_to_face(&rebuilt, rebuilt_top, 1, str_view(&role), 0.0, &again));
    CHECK(cad_v3_length(cad_v3_sub(again.x_axis, plane.x_axis)) < 1e-15);
    CHECK(cad_v3_length(cad_v3_sub(again.y_axis, plane.y_axis)) < 1e-15);

    cad_sketch_plane_free(&again);
    cad_sketch_plane_free(&offset);
    cad_model_free(&rebuilt);
    cad_sketch_plane_free(&plane);
    str_free(&role);
    cad_model_free(&box);
}

// --- D.2 solving, against closed forms ---------------------------------

static void TestSolveTriangle(void) {
    printf("solve: triangle by three sides\n");
    // Three sides fix a triangle up to placement, and the law of cosines
    // fixes its angles. The sketch is anchored by fixing one vertex and
    // making one side horizontal, so the remaining freedom is exactly the
    // triangle's shape -- which the three lengths then determine.
    CadSketch sketch;
    cad_sketch_init(&sketch);
    const CadSketchId a = sketch.origin;
    const CadSketchId b = cad_sketch_add_point(&sketch, cad_v2(3.3, 0.4), false);
    const CadSketchId c = cad_sketch_add_point(&sketch, cad_v2(1.1, 2.9), false);
    const CadSketchId ab = cad_sketch_add_line_from_points(&sketch, a, b, false);
    cad_sketch_add_line_from_points(&sketch, b, c, false);
    cad_sketch_add_line_from_points(&sketch, c, a, false);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL, NO_IDS, IDS(ab), 0.0);
    const double side_ab = 5.0;
    const double side_bc = 4.0;
    const double side_ca = 3.0;
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_DISTANCE, IDS(a, b), NO_IDS, side_ab);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_DISTANCE, IDS(b, c), NO_IDS, side_bc);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_DISTANCE, IDS(c, a), NO_IDS, side_ca);

    CadSketchDiagnosis diagnosis;
    cad_sketch_diagnosis_init(&diagnosis);
    CHECK(cad_solve_sketch(&sketch, &diagnosis, &kSolve));
    CHECK(diagnosis.status == CAD_SKETCH_SOLVED);
    CHECK(diagnosis.degrees_of_freedom == 0);

    const CadVec2 pa = PointAt(&sketch, a);
    const CadVec2 pb = PointAt(&sketch, b);
    const CadVec2 pc = PointAt(&sketch, c);
    CHECK(Near(cad_v2_length(cad_v2_sub(pb, pa)), side_ab, 1e-9));
    CHECK(Near(cad_v2_length(cad_v2_sub(pc, pb)), side_bc, 1e-9));
    CHECK(Near(cad_v2_length(cad_v2_sub(pa, pc)), side_ca, 1e-9));
    // 3-4-5: the angle at C is a right angle, by the law of cosines.
    const double cos_c = (cad_v2_dot(cad_v2_sub(pa, pc), cad_v2_sub(pb, pc))) / (side_ca * side_bc);
    printf("  3-4-5 triangle: cos of the angle opposite the long side is %.3e (exactly 0)\n", cos_c);
    CHECK(fabs(cos_c) < 1e-9);
    cad_sketch_diagnosis_free(&diagnosis);
    cad_sketch_free(&sketch);
}

static void TestSolveRectangle(void) {
    printf("solve: rectangle\n");
    // Four lines joined corner to corner, two told to be horizontal and
    // two vertical, with a width and a height. That is fully constrained
    // once one corner is anchored, and every corner's position is then
    // known exactly.
    CadSketch sketch;
    cad_sketch_init(&sketch);
    const CadSketchId p0 = sketch.origin;
    const CadSketchId p1 = cad_sketch_add_point(&sketch, cad_v2(3.1, 0.2), false);
    const CadSketchId p2 = cad_sketch_add_point(&sketch, cad_v2(2.8, 1.9), false);
    const CadSketchId p3 = cad_sketch_add_point(&sketch, cad_v2(0.3, 2.2), false);
    const CadSketchId bottom = cad_sketch_add_line_from_points(&sketch, p0, p1, false);
    const CadSketchId right = cad_sketch_add_line_from_points(&sketch, p1, p2, false);
    const CadSketchId top = cad_sketch_add_line_from_points(&sketch, p2, p3, false);
    const CadSketchId left = cad_sketch_add_line_from_points(&sketch, p3, p0, false);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL, NO_IDS, IDS(bottom), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL, NO_IDS, IDS(top), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL, NO_IDS, IDS(right), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL, NO_IDS, IDS(left), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL_DISTANCE, IDS(p0, p1), NO_IDS, 4.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL_DISTANCE, IDS(p1, p2), NO_IDS, 2.5);

    CadSketchDiagnosis diagnosis;
    cad_sketch_diagnosis_init(&diagnosis);
    CHECK(cad_solve_sketch(&sketch, &diagnosis, &kSolve));
    CHECK(diagnosis.status == CAD_SKETCH_SOLVED);
    CHECK(diagnosis.degrees_of_freedom == 0);
    CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, p0), cad_v2(0.0, 0.0))) < 1e-9);
    CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, p1), cad_v2(4.0, 0.0))) < 1e-9);
    CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, p2), cad_v2(4.0, 2.5))) < 1e-9);
    CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, p3), cad_v2(0.0, 2.5))) < 1e-9);
    cad_sketch_diagnosis_free(&diagnosis);
    cad_sketch_free(&sketch);
}

// Solves `sketch` with the default options into a fresh diagnosis that
// is freed again: the CHECK(SolveSketch(...)) the old test made with a
// local diagnosis it did not otherwise read.
static bool Solve(CadSketch *sketch) {
    CadSketchDiagnosis diagnosis;
    cad_sketch_diagnosis_init(&diagnosis);
    const bool ok = cad_solve_sketch(sketch, &diagnosis, &kSolve);
    cad_sketch_diagnosis_free(&diagnosis);
    return ok;
}

static void TestSolveTangency(void) {
    printf("solve: tangency\n");
    // A line through two fixed-ish points, tangent to a circle whose
    // centre is anchored: the radius must come out as the distance from
    // that centre to the line.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        const CadSketchId a = cad_sketch_add_point(&sketch, cad_v2(-3.0, 0.0), true);
        const CadSketchId b = cad_sketch_add_point(&sketch, cad_v2(3.0, 2.0), true);
        const CadSketchId line = cad_sketch_add_line_from_points(&sketch, a, b, false);
        const CadSketchId circle = cad_sketch_add_circle(&sketch, cad_v2(0.0, 4.0), 0.5, false);
        cad_sketch_set_point_fixed(&sketch, CentreOf(&sketch, circle), true);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_TANGENT, NO_IDS, IDS(line, circle), 0.0);

        CHECK(Solve(&sketch));
        const CadVec2 pa = PointAt(&sketch, a);
        const CadVec2 pb = PointAt(&sketch, b);
        const CadVec2 d = cad_v2_sub(pb, pa);
        const CadVec2 centre = cad_v2(0.0, 4.0);
        const double expected = fabs(cad_v2_cross(d, cad_v2_sub(centre, pa))) / cad_v2_length(d);
        double radius = 0.0;
        CHECK(cad_sketch_radius(&sketch, circle, &radius));
        printf("  line/circle: radius %.9f, distance from centre %.9f\n", radius, expected);
        CHECK(Near(radius, expected, 1e-9));
        cad_sketch_free(&sketch);
    }

    // Two circles tangent from the outside: their centres end up exactly
    // the sum of the radii apart.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        const CadSketchId c1 = cad_sketch_add_circle(&sketch, cad_v2(0.0, 0.0), 2.0, false);
        const CadSketchId c2 = cad_sketch_add_circle(&sketch, cad_v2(6.0, 1.0), 1.0, false);
        cad_sketch_set_point_fixed(&sketch, CentreOf(&sketch, c1), true);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_RADIUS, NO_IDS, IDS(c1), 2.0);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_RADIUS, NO_IDS, IDS(c2), 1.0);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_TANGENT, NO_IDS, IDS(c1, c2), 1.0);
        CHECK(Solve(&sketch));
        const CadVec2 centre1 = PointAt(&sketch, CentreOf(&sketch, c1));
        const CadVec2 centre2 = PointAt(&sketch, CentreOf(&sketch, c2));
        CHECK(Near(cad_v2_length(cad_v2_sub(centre2, centre1)), 3.0, 1e-9));
        cad_sketch_free(&sketch);
    }

    // And from the inside: the distance is the difference of the radii.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        const CadSketchId c1 = cad_sketch_add_circle(&sketch, cad_v2(0.0, 0.0), 4.0, false);
        const CadSketchId c2 = cad_sketch_add_circle(&sketch, cad_v2(1.0, 0.5), 1.0, false);
        cad_sketch_set_point_fixed(&sketch, CentreOf(&sketch, c1), true);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_RADIUS, NO_IDS, IDS(c1), 4.0);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_RADIUS, NO_IDS, IDS(c2), 1.0);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_TANGENT, NO_IDS, IDS(c1, c2), -1.0);
        CHECK(Solve(&sketch));
        const CadVec2 centre2 = PointAt(&sketch, CentreOf(&sketch, c2));
        CHECK(Near(cad_v2_length(centre2), 3.0, 1e-9));
        cad_sketch_free(&sketch);
    }
}

// Two lines, the first with both ends fixed, related by `kind`; returns
// the solved direction vectors of both.
static void SolveTwoLines(CadConstraintKind kind, double value, CadVec2 *d1, CadVec2 *d2) {
    CadSketch sketch;
    cad_sketch_init(&sketch);
    const CadSketchId l1 = cad_sketch_add_line(&sketch, cad_v2(0.0, 0.0), cad_v2(2.0, 0.3), false);
    const CadSketchId l2 = cad_sketch_add_line(&sketch, cad_v2(0.0, 1.0), cad_v2(1.5, 2.2), false);
    cad_sketch_set_point_fixed(&sketch, cad_sketch_get_entity(&sketch, l1)->points.items[0], true);
    cad_sketch_set_point_fixed(&sketch, cad_sketch_get_entity(&sketch, l1)->points.items[1], true);
    cad_sketch_constrain(&sketch, kind, NO_IDS, IDS(l1, l2), value);
    CHECK(Solve(&sketch));
    const CadSketchEntity *e1 = cad_sketch_get_entity(&sketch, l1);
    const CadSketchEntity *e2 = cad_sketch_get_entity(&sketch, l2);
    *d1 = cad_v2_sub(PointAt(&sketch, e1->points.items[1]), PointAt(&sketch, e1->points.items[0]));
    *d2 = cad_v2_sub(PointAt(&sketch, e2->points.items[1]), PointAt(&sketch, e2->points.items[0]));
    cad_sketch_free(&sketch);
}

static void TestSolveAssortedConstraints(void) {
    printf("solve: the rest of the kinds\n");

    // Angle, parallel and perpendicular, each checked by measuring the
    // angle the solve produced.
    {
        const double wanted = 0.7;
        CadVec2 d1;
        CadVec2 d2;
        SolveTwoLines(CAD_CONSTRAINT_ANGLE, wanted, &d1, &d2);
        CHECK(Near(atan2(cad_v2_cross(d1, d2), cad_v2_dot(d1, d2)), wanted, 1e-9));
    }
    {
        CadVec2 d1;
        CadVec2 d2;
        SolveTwoLines(CAD_CONSTRAINT_PERPENDICULAR, 0.0, &d1, &d2);
        CHECK(fabs(cad_v2_dot(d1, d2)) / (cad_v2_length(d1) * cad_v2_length(d2)) < 1e-9);
    }
    {
        CadVec2 d1;
        CadVec2 d2;
        SolveTwoLines(CAD_CONSTRAINT_PARALLEL, 0.0, &d1, &d2);
        CHECK(fabs(cad_v2_cross(d1, d2)) / (cad_v2_length(d1) * cad_v2_length(d2)) < 1e-9);
    }

    // Symmetry about a line: the two points end up mirror images.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        const CadSketchId s = cad_sketch_add_point(&sketch, cad_v2(0.0, 0.0), true);
        const CadSketchId e = cad_sketch_add_point(&sketch, cad_v2(0.0, 3.0), true);
        const CadSketchId axis = cad_sketch_add_line_from_points(&sketch, s, e, false);
        const CadSketchId a = cad_sketch_add_point(&sketch, cad_v2(-2.0, 1.0), true);
        const CadSketchId b = cad_sketch_add_point(&sketch, cad_v2(1.4, 1.9), false);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_SYMMETRIC, IDS(a, b), IDS(axis), 0.0);
        CHECK(Solve(&sketch));
        const CadVec2 pb = PointAt(&sketch, b);
        // Mirror of (-2, 1) across the y axis.
        CHECK(Near(pb.x, 2.0, 1e-9));
        CHECK(Near(pb.y, 1.0, 1e-9));
        cad_sketch_free(&sketch);
    }

    // Equal, concentric, collinear and point-on-object.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        const CadSketchId l1 = cad_sketch_add_line(&sketch, cad_v2(0.0, 0.0), cad_v2(3.0, 0.0), false);
        const CadSketchId l2 = cad_sketch_add_line(&sketch, cad_v2(0.0, 2.0), cad_v2(1.0, 2.0), false);
        cad_sketch_set_point_fixed(&sketch, cad_sketch_get_entity(&sketch, l1)->points.items[0], true);
        cad_sketch_set_point_fixed(&sketch, cad_sketch_get_entity(&sketch, l1)->points.items[1], true);
        cad_sketch_set_point_fixed(&sketch, cad_sketch_get_entity(&sketch, l2)->points.items[0], true);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_EQUAL, NO_IDS, IDS(l1, l2), 0.0);
        CHECK(Solve(&sketch));
        const CadSketchEntity *e2 = cad_sketch_get_entity(&sketch, l2);
        CHECK(Near(cad_v2_length(cad_v2_sub(PointAt(&sketch, e2->points.items[1]), PointAt(&sketch, e2->points.items[0]))),
                   3.0, 1e-9));
        cad_sketch_free(&sketch);
    }
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        const CadSketchId c1 = cad_sketch_add_circle(&sketch, cad_v2(1.0, 2.0), 2.0, false);
        const CadSketchId c2 = cad_sketch_add_circle(&sketch, cad_v2(4.0, -1.0), 1.0, false);
        cad_sketch_set_point_fixed(&sketch, CentreOf(&sketch, c1), true);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_CONCENTRIC, NO_IDS, IDS(c1, c2), 0.0);
        CHECK(Solve(&sketch));
        CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, CentreOf(&sketch, c2)), cad_v2(1.0, 2.0))) < 1e-9);
        cad_sketch_free(&sketch);
    }
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        const CadSketchId l1 = cad_sketch_add_line(&sketch, cad_v2(0.0, 0.0), cad_v2(4.0, 2.0), false);
        const CadSketchId l2 = cad_sketch_add_line(&sketch, cad_v2(5.0, 1.0), cad_v2(7.0, 5.0), false);
        cad_sketch_set_point_fixed(&sketch, cad_sketch_get_entity(&sketch, l1)->points.items[0], true);
        cad_sketch_set_point_fixed(&sketch, cad_sketch_get_entity(&sketch, l1)->points.items[1], true);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_COLLINEAR, NO_IDS, IDS(l1, l2), 0.0);
        CHECK(Solve(&sketch));
        const CadSketchEntity *e2 = cad_sketch_get_entity(&sketch, l2);
        const CadVec2 d = cad_v2(4.0, 2.0);
        for (int k = 0; k < 2; ++k) {
            const CadVec2 p = PointAt(&sketch, e2->points.items[(size_t)k]);
            CHECK(fabs(cad_v2_cross(d, p)) / cad_v2_length(d) < 1e-9);
        }
        cad_sketch_free(&sketch);
    }
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        const CadSketchId circle = cad_sketch_add_circle(&sketch, cad_v2(0.0, 0.0), 2.0, false);
        cad_sketch_set_point_fixed(&sketch, CentreOf(&sketch, circle), true);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_RADIUS, NO_IDS, IDS(circle), 2.0);
        const CadSketchId p = cad_sketch_add_point(&sketch, cad_v2(5.0, 0.3), false);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_POINT_ON_OBJECT, IDS(p), IDS(circle), 0.0);
        CHECK(Solve(&sketch));
        CHECK(Near(cad_v2_length(PointAt(&sketch, p)), 2.0, 1e-9));
        cad_sketch_free(&sketch);
    }
    {
        // Point on an ellipse, checked against the implicit equation.
        CadSketch sketch;
        cad_sketch_init(&sketch);
        const CadSketchId ellipse = cad_sketch_add_ellipse(&sketch, cad_v2(0.0, 0.0), 3.0, 1.5, 0.0, false);
        cad_sketch_set_point_fixed(&sketch, CentreOf(&sketch, ellipse), true);
        // The ellipse's own shape is held, or the solver will satisfy
        // "this point is on the ellipse" by moving the ellipse to the
        // point, which is a correct answer to a question nobody meant.
        for (int k = 0; k < 3; ++k) cad_sketch_set_scalar_fixed(&sketch, ellipse, k, true);
        const CadSketchId p = cad_sketch_add_point(&sketch, cad_v2(4.0, 0.9), false);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_POINT_ON_OBJECT, IDS(p), IDS(ellipse), 0.0);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL_DISTANCE, IDS(sketch.origin, p), NO_IDS, 0.9);
        CHECK(Solve(&sketch));
        // Checked against the curve rather than against the equation
        // written out here: the ellipse's axes and rotation are
        // parameters too, so the solver is entitled to have changed them,
        // and an axis-aligned formula would be testing an assumption
        // rather than the constraint.
        const CadVec2 pp = PointAt(&sketch, p);
        CadCurve3 curve;
        const bool has = CurveOf(&sketch, ellipse, &curve);
        CHECK(has);
        double t = 0.0;
        CadVec3 closest = cad_v3(0, 0, 0);
        CadVec3 found;
        const CadTolerance tolerance = CAD_TOLERANCE_INIT;
        const bool ok = cad_curve3_closest_point(&curve, cad_v3(pp.x, pp.y, 0.0), &t, &found, &tolerance, 64);
        if (ok) closest = found;
        CHECK(ok);
        CHECK(cad_v3_length(cad_v3_sub(closest, cad_v3(pp.x, pp.y, 0.0))) < 1e-8);
        cad_curve3_free(&curve);
        cad_sketch_free(&sketch);
    }
}

// --- D.3 diagnosis and dragging ----------------------------------------

// Builds a rectangle anchored at the origin with `dimensions` of its two
// dimensional constraints applied, so the tests below can ask for a
// sketch with a known number of degrees of freedom. `sketch` is
// initialised here; `corners`, when non-null, gets the four corner ids.
static void BuildRectangle(int dimensions, CadSketch *sketch, CadSketchId *corners) {
    cad_sketch_init(sketch);
    const CadSketchId p0 = sketch->origin;
    const CadSketchId p1 = cad_sketch_add_point(sketch, cad_v2(3.1, 0.2), false);
    const CadSketchId p2 = cad_sketch_add_point(sketch, cad_v2(2.8, 1.9), false);
    const CadSketchId p3 = cad_sketch_add_point(sketch, cad_v2(0.3, 2.2), false);
    const CadSketchId bottom = cad_sketch_add_line_from_points(sketch, p0, p1, false);
    const CadSketchId right = cad_sketch_add_line_from_points(sketch, p1, p2, false);
    const CadSketchId top = cad_sketch_add_line_from_points(sketch, p2, p3, false);
    const CadSketchId left = cad_sketch_add_line_from_points(sketch, p3, p0, false);
    cad_sketch_constrain(sketch, CAD_CONSTRAINT_HORIZONTAL, NO_IDS, IDS(bottom), 0.0);
    cad_sketch_constrain(sketch, CAD_CONSTRAINT_HORIZONTAL, NO_IDS, IDS(top), 0.0);
    cad_sketch_constrain(sketch, CAD_CONSTRAINT_VERTICAL, NO_IDS, IDS(right), 0.0);
    cad_sketch_constrain(sketch, CAD_CONSTRAINT_VERTICAL, NO_IDS, IDS(left), 0.0);
    if (dimensions >= 1) cad_sketch_constrain(sketch, CAD_CONSTRAINT_HORIZONTAL_DISTANCE, IDS(p0, p1), NO_IDS, 4.0);
    if (dimensions >= 2) cad_sketch_constrain(sketch, CAD_CONSTRAINT_VERTICAL_DISTANCE, IDS(p1, p2), NO_IDS, 2.5);
    if (corners != NULL) {
        corners[0] = p0;
        corners[1] = p1;
        corners[2] = p2;
        corners[3] = p3;
    }
}

static bool ContainsId(const CadInts *ids, CadSketchId id) {
    for (size_t i = 0; i < ids->len; ++i)
        if (ids->items[i] == id) return true;
    return false;
}

static void TestDiagnosis(void) {
    printf("diagnosis\n");

    // Fully constrained.
    {
        CadSketch sketch;
        BuildRectangle(2, &sketch, NULL);
        CadSketchDiagnosis diagnosis;
        cad_sketch_diagnosis_init(&diagnosis);
        CHECK(cad_solve_sketch(&sketch, &diagnosis, &kSolve));
        CHECK(diagnosis.status == CAD_SKETCH_SOLVED);
        CHECK(diagnosis.degrees_of_freedom == 0);
        CHECK(diagnosis.free_directions.rows == 0);
        CHECK(diagnosis.redundant.len == 0);
        CHECK(diagnosis.conflicting.len == 0);
        cad_sketch_diagnosis_free(&diagnosis);
        cad_sketch_free(&sketch);
    }

    // One dimension short: exactly one degree of freedom, and the free
    // direction it reports is a real one. "Real" is checked rather than
    // assumed: move along it and every residual must be unchanged to
    // first order, which is what being in the null space means.
    {
        CadSketch sketch;
        BuildRectangle(1, &sketch, NULL);
        CadSketchDiagnosis diagnosis;
        cad_sketch_diagnosis_init(&diagnosis);
        CHECK(cad_solve_sketch(&sketch, &diagnosis, &kSolve));
        CHECK(diagnosis.status == CAD_SKETCH_UNDER_CONSTRAINED);
        CHECK(diagnosis.degrees_of_freedom == 1);
        CHECK(diagnosis.free_directions.rows == 1);

        CadSketchParameters parameters;
        cad_sketch_parameters_build(&parameters, &sketch);
        CadDoubles before;
        CHECK(Evaluate(&sketch, &parameters, &before, NULL));
        CadDoubles x = CAD_DOUBLES_INIT;
        cad_sketch_parameters_gather(&parameters, &sketch, &x);
        const double step = 1e-5;
        for (size_t i = 0; i < x.len; ++i) x.items[i] += step * diagnosis.free_directions.a[i];
        CadSketch nudged;
        Copy(&nudged, &sketch);
        cad_sketch_parameters_scatter(&parameters, x.items, x.len, &nudged);
        CadDoubles after;
        CHECK(Evaluate(&nudged, &parameters, &after, NULL));
        double worst = 0.0;
        for (size_t i = 0; i < before.len; ++i) worst = Max(worst, fabs(after.items[i] - before.items[i]));
        printf("  moving %g along the reported free direction changes the residuals by %.3e\n", step, worst);
        // Second order in the step, so far below the step itself.
        CHECK(worst < step * 1e-3);
        free(after.items);
        cad_sketch_free(&nudged);
        free(x.items);
        free(before.items);
        cad_sketch_parameters_free(&parameters);
        cad_sketch_diagnosis_free(&diagnosis);
        cad_sketch_free(&sketch);
    }

    // No dimensions at all: two degrees of freedom (width and height).
    {
        CadSketch sketch;
        BuildRectangle(0, &sketch, NULL);
        CadSketchDiagnosis diagnosis;
        cad_sketch_diagnosis_init(&diagnosis);
        CHECK(cad_solve_sketch(&sketch, &diagnosis, &kSolve));
        CHECK(diagnosis.status == CAD_SKETCH_UNDER_CONSTRAINED);
        CHECK(diagnosis.degrees_of_freedom == 2);
        cad_sketch_diagnosis_free(&diagnosis);
        cad_sketch_free(&sketch);
    }

    // Redundant: a diagonal dimension consistent with the width and
    // height. The sketch still solves, and the extra constraint is named
    // rather than silently tolerated.
    {
        CadSketchId corners[4];
        CadSketch sketch;
        BuildRectangle(2, &sketch, corners);
        const double diagonal = sqrt(4.0 * 4.0 + 2.5 * 2.5);
        const CadSketchId extra =
            cad_sketch_constrain(&sketch, CAD_CONSTRAINT_DISTANCE, IDS(corners[0], corners[2]), NO_IDS, diagonal);
        CadSketchDiagnosis diagnosis;
        cad_sketch_diagnosis_init(&diagnosis);
        CHECK(cad_solve_sketch(&sketch, &diagnosis, &kSolve));
        CHECK(diagnosis.status == CAD_SKETCH_REDUNDANT);
        CHECK(diagnosis.conflicting.len == 0);
        CHECK(diagnosis.redundant.len != 0);
        CHECK(ContainsId(&diagnosis.redundant, extra));
        // And it really did solve: the geometry is the rectangle asked for.
        CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, corners[2]), cad_v2(4.0, 2.5))) < 1e-8);
        printf("  redundant: %zu constraint(s) named, residual %.3e\n", diagnosis.redundant.len,
               diagnosis.residual_norm);
        cad_sketch_diagnosis_free(&diagnosis);
        cad_sketch_free(&sketch);
    }

    // Conflicting: the same diagonal, wrong. Rank-deficient in exactly
    // the same way; what differs is that the dependency is also present
    // in the residual.
    {
        CadSketchId corners[4];
        CadSketch sketch;
        BuildRectangle(2, &sketch, corners);
        const CadSketchId extra =
            cad_sketch_constrain(&sketch, CAD_CONSTRAINT_DISTANCE, IDS(corners[0], corners[2]), NO_IDS, 9.0);
        CadSketchDiagnosis diagnosis;
        cad_sketch_diagnosis_init(&diagnosis);
        CHECK(cad_solve_sketch(&sketch, &diagnosis, &kSolve));
        CHECK(diagnosis.status == CAD_SKETCH_CONFLICTING);
        CHECK(diagnosis.conflicting.len != 0);
        CHECK(ContainsId(&diagnosis.conflicting, extra));
        printf("  conflicting: %zu constraint(s) named, residual %.3e\n", diagnosis.conflicting.len,
               diagnosis.residual_norm);
        cad_sketch_diagnosis_free(&diagnosis);
        cad_sketch_free(&sketch);
    }

    // Two rectangles that share nothing are two clusters, and solving
    // them together gives the same answer as solving each alone.
    {
        CadSketch sketch;
        BuildRectangle(2, &sketch, NULL);
        const CadSketchId q0 = cad_sketch_add_point(&sketch, cad_v2(10.0, 10.0), true);
        const CadSketchId q1 = cad_sketch_add_point(&sketch, cad_v2(13.1, 10.2), false);
        const CadSketchId q2 = cad_sketch_add_point(&sketch, cad_v2(12.8, 11.9), false);
        const CadSketchId q3 = cad_sketch_add_point(&sketch, cad_v2(10.3, 12.2), false);
        const CadSketchId b2 = cad_sketch_add_line_from_points(&sketch, q0, q1, false);
        const CadSketchId r2 = cad_sketch_add_line_from_points(&sketch, q1, q2, false);
        const CadSketchId t2 = cad_sketch_add_line_from_points(&sketch, q2, q3, false);
        const CadSketchId l2 = cad_sketch_add_line_from_points(&sketch, q3, q0, false);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL, NO_IDS, IDS(b2), 0.0);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL, NO_IDS, IDS(t2), 0.0);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL, NO_IDS, IDS(r2), 0.0);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL, NO_IDS, IDS(l2), 0.0);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL_DISTANCE, IDS(q0, q1), NO_IDS, 6.0);
        cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL_DISTANCE, IDS(q1, q2), NO_IDS, 1.5);

        CadSketch decomposed;
        Copy(&decomposed, &sketch);
        CadSketchDiagnosis with_clusters;
        cad_sketch_diagnosis_init(&with_clusters);
        CadConstraintSolveOptions clustered = CAD_CONSTRAINT_SOLVE_OPTIONS_INIT;
        clustered.decompose = true;
        CHECK(cad_solve_sketch(&decomposed, &with_clusters, &clustered));

        CadSketch monolithic;
        Copy(&monolithic, &sketch);
        CadSketchDiagnosis without;
        cad_sketch_diagnosis_init(&without);
        CadConstraintSolveOptions single = CAD_CONSTRAINT_SOLVE_OPTIONS_INIT;
        single.decompose = false;
        CHECK(cad_solve_sketch(&monolithic, &without, &single));

        CHECK(with_clusters.clusters == 2);
        CHECK(with_clusters.status == CAD_SKETCH_SOLVED);
        CHECK(without.status == CAD_SKETCH_SOLVED);
        double worst = 0.0;
        for (size_t i = 0; i < decomposed.points.len; ++i) {
            const CadSketchPoint *point = &decomposed.points.items[i];
            const CadSketchPoint *other = cad_sketch_get_point(&monolithic, point->id);
            CHECK(other != NULL);
            worst = Max(worst, cad_v2_length(cad_v2_sub(point->position, other->position)));
        }
        printf("  clustering: %d clusters, agreeing with the single solve to %.3e\n", with_clusters.clusters, worst);
        CHECK(worst < 1e-8);
        CHECK(cad_v2_length(cad_v2_sub(PointAt(&decomposed, q2), cad_v2(16.0, 11.5))) < 1e-8);
        cad_sketch_diagnosis_free(&without);
        cad_sketch_free(&monolithic);
        cad_sketch_diagnosis_free(&with_clusters);
        cad_sketch_free(&decomposed);
        cad_sketch_free(&sketch);
    }
}

static void TestDragging(void) {
    printf("dragging\n");
    // A rectangle with a width but no height: dragging a top corner
    // upwards should change the height and nothing else, and the
    // constraints must still hold afterwards.
    CadSketchId corners[4];
    CadSketch sketch;
    BuildRectangle(1, &sketch, corners);
    CadSketchDiagnosis diagnosis;
    cad_sketch_diagnosis_init(&diagnosis);
    CHECK(cad_solve_sketch(&sketch, &diagnosis, &kSolve));
    CHECK(diagnosis.degrees_of_freedom == 1);

    CHECK(cad_drag_point(&sketch, corners[2], cad_v2(4.0, 6.0), &diagnosis, &kSolve));
    CHECK(diagnosis.status == CAD_SKETCH_UNDER_CONSTRAINED);
    CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, corners[2]), cad_v2(4.0, 6.0))) < 1e-7);
    CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, corners[3]), cad_v2(0.0, 6.0))) < 1e-7);
    CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, corners[1]), cad_v2(4.0, 0.0))) < 1e-7);
    CHECK(diagnosis.residual_norm < 1e-8);

    // Dragging sideways cannot change the width, which is dimensioned:
    // the corner follows in y and stays put in x.
    CHECK(cad_drag_point(&sketch, corners[2], cad_v2(9.0, 3.0), &diagnosis, &kSolve));
    CHECK(Near(PointAt(&sketch, corners[2]).x, 4.0, 1e-7));
    CHECK(Near(PointAt(&sketch, corners[2]).y, 3.0, 1e-7));
    CHECK(diagnosis.residual_norm < 1e-8);

    // A fully constrained sketch cannot be dragged anywhere, and says so
    // by leaving the geometry alone rather than by distorting it.
    CadSketch rigid;
    BuildRectangle(2, &rigid, corners);
    CHECK(cad_solve_sketch(&rigid, &diagnosis, &kSolve));
    const CadVec2 before = PointAt(&rigid, corners[2]);
    CHECK(cad_drag_point(&rigid, corners[2], cad_v2(9.0, 9.0), &diagnosis, &kSolve));
    CHECK(cad_v2_length(cad_v2_sub(PointAt(&rigid, corners[2]), before)) < 1e-7);

    printf("  a dimensioned width holds while the height follows the pointer\n");
    cad_sketch_free(&rigid);
    cad_sketch_diagnosis_free(&diagnosis);
    cad_sketch_free(&sketch);
}

// --- D.4 profile extraction --------------------------------------------

static void Square(CadSketch *sketch, CadVec2 corner, double side) {
    const CadSketchId a = cad_sketch_add_point(sketch, corner, false);
    const CadSketchId b = cad_sketch_add_point(sketch, cad_v2_add(corner, cad_v2(side, 0.0)), false);
    const CadSketchId c = cad_sketch_add_point(sketch, cad_v2_add(corner, cad_v2(side, side)), false);
    const CadSketchId d = cad_sketch_add_point(sketch, cad_v2_add(corner, cad_v2(0.0, side)), false);
    cad_sketch_add_line_from_points(sketch, a, b, false);
    cad_sketch_add_line_from_points(sketch, b, c, false);
    cad_sketch_add_line_from_points(sketch, c, d, false);
    cad_sketch_add_line_from_points(sketch, d, a, false);
}

static void TestProfiles(void) {
    printf("profiles\n");
    CadSketchProfiles profiles = {NULL, 0, 0};
    Str error = STR_INIT;

    // One square: one profile, its own area.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        Square(&sketch, cad_v2(0.0, 0.0), 4.0);
        CHECK(ExtractProfiles(&sketch, &profiles, &error));
        CHECK(profiles.len == 1);
        CHECK(profiles.items[0].holes.len == 0);
        CHECK(Near(profiles.items[0].area, 16.0, 1e-9));
        CHECK(profiles.items[0].outer.len == 4);
        cad_sketch_free(&sketch);
    }

    // A circle inside a square: one profile with a hole, and the area is
    // the difference. Reporting it as two profiles would be the obvious
    // wrong answer, and an extrude built on it would fill the hole.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        Square(&sketch, cad_v2(0.0, 0.0), 6.0);
        cad_sketch_add_circle(&sketch, cad_v2(3.0, 3.0), 1.5, false);
        CHECK(ExtractProfiles(&sketch, &profiles, &error));
        // The square with the circular hole, and the disc itself: both
        // are genuine regions of the arrangement, and which one an
        // extrude wants is the caller's business.
        CHECK(profiles.len == 2);
        double washer = 0.0;
        double disc = 0.0;
        for (size_t i = 0; i < profiles.len; ++i) {
            const CadSketchProfile *profile = &profiles.items[i];
            if (profile->holes.len == 0) {
                disc = profile->area;
            } else {
                washer = profile->area;
                CHECK(profile->holes.len == 1);
            }
        }
        printf("  washer %.6f (exactly %.6f), disc %.6f (exactly %.6f)\n", washer, 36.0 - CAD_PI * 2.25, disc,
               CAD_PI * 2.25);
        CHECK(Near(disc, CAD_PI * 2.25, 1e-3));
        CHECK(Near(washer, 36.0 - CAD_PI * 2.25, 1e-3));
        cad_sketch_free(&sketch);
    }

    // Two squares side by side: two profiles, neither a hole in the other.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        Square(&sketch, cad_v2(0.0, 0.0), 2.0);
        Square(&sketch, cad_v2(5.0, 0.0), 3.0);
        CHECK(ExtractProfiles(&sketch, &profiles, &error));
        CHECK(profiles.len == 2);
        double total = 0.0;
        for (size_t i = 0; i < profiles.len; ++i) {
            CHECK(profiles.items[i].holes.len == 0);
            total += profiles.items[i].area;
        }
        CHECK(Near(total, 4.0 + 9.0, 1e-9));
        cad_sketch_free(&sketch);
    }

    // Two overlapping squares: the arrangement cuts them into three
    // regions -- each one's own part and the shared part -- and each
    // curve appears in more than one, split where they cross.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        Square(&sketch, cad_v2(0.0, 0.0), 4.0);
        Square(&sketch, cad_v2(2.0, 2.0), 4.0);
        CHECK(ExtractProfiles(&sketch, &profiles, &error));
        CHECK(profiles.len == 3);
        double total = 0.0;
        for (size_t i = 0; i < profiles.len; ++i) total += profiles.items[i].area;
        // The two L-shapes and the overlap: 12 + 12 + 4.
        printf("  two overlapping squares: %zu regions totalling %.9f (exactly 28)\n", profiles.len, total);
        CHECK(Near(total, 28.0, 1e-9));
        cad_sketch_free(&sketch);
    }

    // Construction geometry is not part of any profile.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        Square(&sketch, cad_v2(0.0, 0.0), 4.0);
        cad_sketch_add_line(&sketch, cad_v2(-1.0, 2.0), cad_v2(5.0, 2.0), true);
        CHECK(ExtractProfiles(&sketch, &profiles, &error));
        CHECK(profiles.len == 1);
        CHECK(Near(profiles.items[0].area, 16.0, 1e-9));
        // Without the construction flag the same line would cut the
        // square in two, which is the check that the flag is doing
        // something rather than being ignored.
        CadSketch cut;
        cad_sketch_init(&cut);
        Square(&cut, cad_v2(0.0, 0.0), 4.0);
        cad_sketch_add_line(&cut, cad_v2(-1.0, 2.0), cad_v2(5.0, 2.0), false);
        CHECK(ExtractProfiles(&cut, &profiles, &error));
        CHECK(profiles.len == 2);
        cad_sketch_free(&cut);
        cad_sketch_free(&sketch);
    }

    // Open geometry has no profile, and that is not an error.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        cad_sketch_add_line(&sketch, cad_v2(0.0, 0.0), cad_v2(2.0, 0.0), false);
        cad_sketch_add_line(&sketch, cad_v2(2.0, 0.0), cad_v2(2.0, 2.0), false);
        CHECK(ExtractProfiles(&sketch, &profiles, &error));
        CHECK(profiles.len == 0);
        CHECK(error.len == 0);
        cad_sketch_free(&sketch);
    }

    // A profile made of arcs and lines: a slot, whose area is known.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        const double half = 3.0;
        const double radius = 1.0;
        cad_sketch_add_line(&sketch, cad_v2(-half, radius), cad_v2(half, radius), false);
        cad_sketch_add_line(&sketch, cad_v2(half, -radius), cad_v2(-half, -radius), false);
        cad_sketch_add_arc(&sketch, cad_v2(half, 0.0), cad_v2(half, radius), cad_v2(half, -radius), false, false);
        cad_sketch_add_arc(&sketch, cad_v2(-half, 0.0), cad_v2(-half, -radius), cad_v2(-half, radius), false, false);
        CHECK(ExtractProfiles(&sketch, &profiles, &error));
        CHECK(profiles.len == 1);
        const double exact = 2.0 * half * 2.0 * radius + CAD_PI * radius * radius;
        printf("  slot: %.6f (exactly %.6f)\n", profiles.items[0].area, exact);
        CHECK(Near(profiles.items[0].area, exact, 2e-3));
        cad_sketch_free(&sketch);
    }
    str_free(&error);
    cad_sketch_profiles_free(&profiles);
}

// A whole sketch, drawn the way one would be: geometry placed roughly,
// constrained, solved, and then extruded-ready. This is the test that
// would catch the parts working and the whole not.
static void TestEndToEnd(void) {
    printf("end to end\n");
    CadSketch sketch;
    cad_sketch_init(&sketch);
    const CadSketchId p0 = sketch.origin;
    const CadSketchId p1 = cad_sketch_add_point(&sketch, cad_v2(9.3, 0.7), false);
    const CadSketchId p2 = cad_sketch_add_point(&sketch, cad_v2(9.1, 5.2), false);
    const CadSketchId p3 = cad_sketch_add_point(&sketch, cad_v2(0.4, 4.8), false);
    const CadSketchId bottom = cad_sketch_add_line_from_points(&sketch, p0, p1, false);
    const CadSketchId right = cad_sketch_add_line_from_points(&sketch, p1, p2, false);
    const CadSketchId top = cad_sketch_add_line_from_points(&sketch, p2, p3, false);
    const CadSketchId left = cad_sketch_add_line_from_points(&sketch, p3, p0, false);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL, NO_IDS, IDS(bottom), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL, NO_IDS, IDS(top), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL, NO_IDS, IDS(right), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL, NO_IDS, IDS(left), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL_DISTANCE, IDS(p0, p1), NO_IDS, 10.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL_DISTANCE, IDS(p1, p2), NO_IDS, 6.0);

    // Two holes, placed roughly, constrained to be equal and to sit on a
    // construction centreline at fixed distances from the left edge.
    const CadSketchId centreline = cad_sketch_add_line(&sketch, cad_v2(0.0, 2.7), cad_v2(10.0, 3.3), true);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL, NO_IDS, IDS(centreline), 0.0);
    // Its ends are pinned to the plate's sides, which is what a user
    // would do and what makes the sketch fully constrained: without it
    // the line can slide along itself, and the diagnosis correctly
    // reports the two degrees of freedom that leaves.
    const CadSketchId line_start = cad_sketch_get_entity(&sketch, centreline)->points.items[0];
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_POINT_ON_OBJECT, IDS(line_start), IDS(left), 0.0);
    const CadSketchId line_end = cad_sketch_get_entity(&sketch, centreline)->points.items[1];
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_POINT_ON_OBJECT, IDS(line_end), IDS(right), 0.0);
    const CadSketchId hole_a = cad_sketch_add_circle(&sketch, cad_v2(2.4, 2.9), 0.8, false);
    const CadSketchId hole_b = cad_sketch_add_circle(&sketch, cad_v2(7.7, 3.1), 1.2, false);
    const CadSketchId centre_a = CentreOf(&sketch, hole_a);
    const CadSketchId centre_b = CentreOf(&sketch, hole_b);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_POINT_ON_OBJECT, IDS(centre_a), IDS(centreline), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_POINT_ON_OBJECT, IDS(centre_b), IDS(centreline), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_EQUAL, NO_IDS, IDS(hole_a, hole_b), 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_RADIUS, NO_IDS, IDS(hole_a), 1.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_VERTICAL_DISTANCE, IDS(p0, centre_a), NO_IDS, 3.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL_DISTANCE, IDS(p0, centre_a), NO_IDS, 2.5);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_HORIZONTAL_DISTANCE, IDS(centre_a, centre_b), NO_IDS, 5.0);
    // A reference dimension, which measures rather than constrains.
    CadSketchConstraint reference_dimension;
    cad_sketch_constraint_init(&reference_dimension);
    reference_dimension.kind = CAD_CONSTRAINT_DISTANCE;
    array_push(&reference_dimension.points, p0);
    array_push(&reference_dimension.points, p2);
    reference_dimension.value = 0.0;
    reference_dimension.driving = false;
    const CadSketchId reference = cad_sketch_add_constraint(&sketch, &reference_dimension);
    cad_sketch_constraint_free(&reference_dimension);

    CadSketchDiagnosis diagnosis;
    cad_sketch_diagnosis_init(&diagnosis);
    CHECK(cad_solve_sketch(&sketch, &diagnosis, &kSolve));
    CHECK(diagnosis.status == CAD_SKETCH_SOLVED);
    CHECK(diagnosis.degrees_of_freedom == 0);
    CHECK(diagnosis.residual_norm < 1e-8);

    CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, p2), cad_v2(10.0, 6.0))) < 1e-8);
    CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, centre_a), cad_v2(2.5, 3.0))) < 1e-8);
    CHECK(cad_v2_length(cad_v2_sub(PointAt(&sketch, centre_b), cad_v2(7.5, 3.0))) < 1e-8);
    double radius_b = 0.0;
    CHECK(cad_sketch_radius(&sketch, hole_b, &radius_b));
    CHECK(Near(radius_b, 1.0, 1e-9));

    // The reference dimension now reports the diagonal.
    const CadSketchConstraint *measured = cad_sketch_get_constraint(&sketch, reference);
    CHECK(measured != NULL);
    CHECK(Near(measured->value, sqrt(100.0 + 36.0), 1e-8));

    // And the profile is the plate with two holes.
    CadSketchProfiles profiles = {NULL, 0, 0};
    Str error = STR_INIT;
    CHECK(ExtractProfiles(&sketch, &profiles, &error));
    const CadSketchProfile *plate = NULL;
    for (size_t i = 0; i < profiles.len; ++i) {
        if (profiles.items[i].holes.len == 2) plate = &profiles.items[i];
    }
    CHECK(plate != NULL);
    const double exact = 60.0 - 2.0 * CAD_PI;
    printf("  plate with two holes: %.6f (exactly %.6f), %d dof, solved in %d iterations\n", plate->area, exact,
           diagnosis.degrees_of_freedom, diagnosis.iterations);
    CHECK(Near(plate->area, exact, 5e-3));
    str_free(&error);
    cad_sketch_profiles_free(&profiles);
    cad_sketch_diagnosis_free(&diagnosis);
    cad_sketch_free(&sketch);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestJacobians();
    TestGeometry();
    TestPlaneAttachment();
    TestSolveTriangle();
    TestSolveRectangle();
    TestSolveTangency();
    TestSolveAssortedConstraints();
    TestDiagnosis();
    TestDragging();
    TestProfiles();
    TestEndToEnd();
    printf("cad_sketch_test passed (%d checks)\n", g_checks);
    return 0;
}
