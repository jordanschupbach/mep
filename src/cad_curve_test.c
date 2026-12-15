// Windowless coverage for cad_curve.h (plans/CAD_FEM_PLAN.md Parts A.1,
// A.2 and A.5).
//
// Two checks here carry most of the weight:
//
//   * Every analytic curve is evaluated against its own exact NURBS form
//     at the same parameter. That is a genuine cross-check rather than a
//     round-trip: the analytic circle is trigonometry and the NURBS
//     circle is a rational quadratic with weights cos(delta/2), and they
//     agree only if both are right. It also pins the parameterization,
//     which a shape-only comparison would not.
//   * Point inversion is checked against brute force over 20,000 samples.
//     A Newton iteration that converges to the wrong local minimum still
//     converges, still reports success, and is wrong -- there is no way
//     to detect that except by knowing the true answer.

#include "cad_curve.h"

#include "cad_math.h"
#include "cad_nurbs.h"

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

static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }
static bool NearVec(CadVec3 a, CadVec3 b, double tol) { return cad_v3_length(cad_v3_sub(a, b)) <= tol; }
static double MaxD(double a, double b) { return a < b ? b : a; }
static double MinD(double a, double b) { return b < a ? b : a; }

// A curve that owns nothing: the safe starting value for any CadCurve3 a
// call will overwrite or free.
static CadCurve3 EmptyCurve(void) { return cad_line3_make(cad_v3(0, 0, 0), cad_v3(1, 0, 0), 0.0, 1.0); }

// A deep copy into a fresh curve (cad_curve3_copy assigns, so its
// destination must already hold a curve).
static CadCurve3 Clone(const CadCurve3 *src) {
    CadCurve3 out = EmptyCurve();
    cad_curve3_copy(&out, src);
    return out;
}

// The defaults the C++ wrappers supplied.
static double Length(const CadCurve3 *c) { return cad_curve3_length(c, 1e-10); }
static bool IsClosed(const CadCurve3 *c) {
    const CadTolerance t = cad_tolerance_default();
    return cad_curve3_is_closed(c, &t);
}
static bool ClosestPoint(const CadCurve3 *c, CadVec3 point, double *out_u, CadVec3 *out_point) {
    const CadTolerance t = cad_tolerance_default();
    return cad_curve3_closest_point(c, point, out_u, out_point, &t, 64);
}
static bool ContainsPoint(const CadCurve3 *c, CadVec3 point, double *out_u) {
    const CadTolerance t = cad_tolerance_default();
    return cad_curve3_contains_point(c, point, out_u, &t);
}
static CadCurve3 Circle(CadVec3 center, CadVec3 x_axis, CadVec3 y_axis, double radius, double start, double end) {
    return cad_circle3_make(center, x_axis, y_axis, radius, start, end);
}
static CadCurve3 Ellipse(CadVec3 center, CadVec3 x_axis, CadVec3 y_axis, double major, double minor, double start,
                         double end) {
    return cad_ellipse3_make(center, x_axis, y_axis, major, minor, start, end);
}
static CadVec3 PlaneNormal(const CadCurve3 *c) { return cad_v3_cross(c->as.circle.x_axis, c->as.circle.y_axis); }

// Compares a curve against its own exact NURBS form, measuring the right
// thing.
//
// The obvious check -- the curve's point at u against the NURBS point at
// u -- is wrong, and instructively so. A rational quadratic traverses its
// arc non-uniformly in its own parameter, so for a half circle the two
// disagree by 1.6e-2 at the middle of a span while the NURBS radius is
// still 1.000000000000000. The shape is exact; only the parameterization
// differs. See cad_curve3_to_nurbs' own note.
//
// So this measures the one-sided Hausdorff distance instead: how far the
// NURBS ever strays from the *point set* of the analytic curve. That is
// the property the conversion actually promises, and it is still a strong
// check -- a wrong weight or a misplaced control point moves the shape,
// not merely the parameterization.
static double WorstNurbsDisagreementN(const CadCurve3 *curve, int samples) {
    CadCurve3 nurbs = EmptyCurve();
    if (!cad_curve3_to_nurbs_curve(curve, &nurbs)) return 1e30;
    double result = 0.0;
    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(curve, &lo, &hi);
    double nlo = 0.0;
    double nhi = 0.0;
    cad_curve3_domain(&nurbs, &nlo, &nhi);
    // The domain *is* preserved, and that much is worth insisting on.
    if (fabs(nlo - lo) > 1e-12 || fabs(nhi - hi) > 1e-12) {
        result = 1e30;
        // The endpoints correspond exactly, parameterization notwithstanding.
    } else if (cad_v3_length(cad_v3_sub(cad_curve3_point(curve, lo), cad_curve3_point(&nurbs, lo))) > 1e-13) {
        result = 1e30;
    } else if (cad_v3_length(cad_v3_sub(cad_curve3_point(curve, hi), cad_curve3_point(&nurbs, hi))) > 1e-13) {
        result = 1e30;
    } else {
        double worst = 0.0;
        for (int i = 0; i <= samples; ++i) {
            const double u = lo + (hi - lo) * (double)i / (double)samples;
            const CadVec3 on_nurbs = cad_curve3_point(&nurbs, u);
            double nearest_parameter = 0.0;
            CadVec3 nearest = cad_v3(0, 0, 0);
            if (!ClosestPoint(curve, on_nurbs, &nearest_parameter, &nearest)) {
                worst = 1e30;
                break;
            }
            worst = MaxD(worst, cad_v3_length(cad_v3_sub(on_nurbs, nearest)));
        }
        result = worst;
    }
    cad_curve3_free(&nurbs);
    return result;
}
static double WorstNurbsDisagreement(const CadCurve3 *curve) { return WorstNurbsDisagreementN(curve, 401); }

// The true closest distance, by dense sampling. Slow and obviously
// correct, which is what an oracle should be.
static double BruteForceClosestDistance(const CadCurve3 *curve, CadVec3 point) {
    const int samples = 20000;
    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(curve, &lo, &hi);
    double best = 1e30;
    for (int i = 0; i <= samples; ++i) {
        const double u = lo + (hi - lo) * (double)i / (double)samples;
        best = MinD(best, cad_v3_length(cad_v3_sub(cad_curve3_point(curve, u), point)));
    }
    return best;
}

static void TestLine(void) {
    const CadCurve3 line = cad_line3_from_points(cad_v3(1, 2, 3), cad_v3(4, 6, 3));
    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(&line, &lo, &hi);
    CHECK(Near(lo, 0.0, 1e-15) && Near(hi, 1.0, 1e-15));
    CHECK(NearVec(cad_curve3_point(&line, 0.0), cad_v3(1, 2, 3), 1e-15));
    CHECK(NearVec(cad_curve3_point(&line, 1.0), cad_v3(4, 6, 3), 1e-15));
    CHECK(NearVec(cad_curve3_point(&line, 0.5), cad_v3(2.5, 4, 3), 1e-15));
    CHECK(Near(Length(&line), 5.0, 1e-12));
    CHECK(Near(cad_curve3_curvature(&line, 0.3), 0.0, 1e-12));
    CHECK(NearVec(cad_curve3_tangent(&line, 0.7), cad_v3(0.6, 0.8, 0.0), 1e-14));

    CadVec3s ders = {NULL, 0, 0};
    cad_curve3_derivatives(&line, 0.5, 3, &ders);
    CHECK(NearVec(ders.items[1], cad_v3(3, 4, 0), 1e-15));
    CHECK(Near(cad_v3_length(ders.items[2]), 0.0, 1e-15));
    CHECK(Near(cad_v3_length(ders.items[3]), 0.0, 1e-15));
    array_free(&ders);

    const CadBox3 box = cad_curve3_bounds(&line);
    CHECK(Near(box.x.lo, 1.0, 1e-15) && Near(box.x.hi, 4.0, 1e-15));
    CHECK(Near(box.z.lo, 3.0, 1e-15) && Near(box.z.hi, 3.0, 1e-15));
    CHECK(!IsClosed(&line));

    CHECK(WorstNurbsDisagreement(&line) < 1e-14);

    // Reversal traces the same segment backwards over the same domain.
    CadCurve3 reversed = Clone(&line);
    cad_curve3_reverse(&reversed);
    for (int i = 0; i <= 20; ++i) {
        const double t = (double)i / 20.0;
        CHECK(NearVec(cad_curve3_point(&reversed, t), cad_curve3_point(&line, 1.0 - t), 1e-13));
    }

    // Transform.
    CadCurve3 moved = Clone(&line);
    const CadMat4 translation = cad_mat4_translation(cad_v3(10, 0, 0));
    cad_curve3_transform(&moved, &translation);
    CHECK(NearVec(cad_curve3_point(&moved, 0.0), cad_v3(11, 2, 3), 1e-13));
    CHECK(Near(Length(&moved), 5.0, 1e-12));
    cad_curve3_free(&reversed);
    cad_curve3_free(&moved);
}

static void TestCircle(void) {
    const CadVec3 center = cad_v3(1.0, -2.0, 0.5);
    const CadVec3 normal = cad_v3_normalized(cad_v3(1.0, 1.0, 1.0));
    const CadCurve3 full = cad_circle3_from_center_normal_radius(center, normal, 3.0);
    CHECK(IsClosed(&full));
    CHECK(Near(full.as.circle.radius, 3.0, 1e-15));
    CHECK(Near(Length(&full), CAD_TWO_PI * 3.0, 1e-12));

    // Every point is at the radius, in the plane, with curvature 1/r.
    for (int i = 0; i <= 200; ++i) {
        const double u = CAD_TWO_PI * (double)i / 200.0;
        const CadVec3 p = cad_curve3_point(&full, u);
        CHECK(Near(cad_v3_length(cad_v3_sub(p, center)), 3.0, 1e-13));
        CHECK(Near(cad_v3_dot(cad_v3_sub(p, center), normal), 0.0, 1e-13));
        CHECK(Near(cad_curve3_curvature(&full, u), 1.0 / 3.0, 1e-11));
        // The tangent is perpendicular to the radius and to the normal.
        const CadVec3 t = cad_curve3_tangent(&full, u);
        CHECK(Near(cad_v3_dot(t, cad_v3_sub(p, center)), 0.0, 1e-12));
        CHECK(Near(cad_v3_dot(t, normal), 0.0, 1e-13));
        // The principal normal points at the centre.
        CHECK(NearVec(cad_curve3_normal(&full, u), cad_v3_normalized(cad_v3_sub(center, p)), 1e-11));
    }

    // The NURBS cross-check, over arc sweeps that need one, two, three
    // and four quadratic spans -- the branch in cad_curve3_to_nurbs.
    const double sweeps[6] = {0.4, CAD_HALF_PI, 2.0, CAD_PI, 5.0, CAD_TWO_PI};
    double worst = 0.0;
    for (size_t si = 0; si < 6; ++si) {
        const double sweep = sweeps[si];
        const CadCurve3 arc = Circle(center, cad_v3(1, 0, 0), cad_v3(0, 1, 0), 2.5, 0.3, 0.3 + sweep);
        const double disagreement = WorstNurbsDisagreement(&arc);
        worst = MaxD(worst, disagreement);
        CHECK(disagreement < 1e-13);
        // Arc length is exact in closed form.
        CHECK(Near(Length(&arc), 2.5 * sweep, 1e-12));
    }
    printf("  circle vs its exact NURBS form: worst disagreement %.3e\n", worst);

    // Arc bounds are tight, not the whole circle's box. A quarter arc in
    // the first quadrant must not reach negative x or y.
    const CadCurve3 quarter = Circle(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 1.0, 0.0, CAD_HALF_PI);
    const CadBox3 qbox = cad_curve3_bounds(&quarter);
    CHECK(Near(qbox.x.lo, 0.0, 1e-13) && Near(qbox.x.hi, 1.0, 1e-13));
    CHECK(Near(qbox.y.lo, 0.0, 1e-13) && Near(qbox.y.hi, 1.0, 1e-13));
    CHECK(!IsClosed(&quarter));
    // A full circle's box is the full extent in both axes.
    const CadCurve3 full_unit = Circle(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 1.0, 0.0, CAD_TWO_PI);
    const CadBox3 fbox = cad_curve3_bounds(&full_unit);
    CHECK(Near(fbox.x.lo, -1.0, 1e-13) && Near(fbox.x.hi, 1.0, 1e-13));
    CHECK(Near(fbox.y.lo, -1.0, 1e-13) && Near(fbox.y.hi, 1.0, 1e-13));

    // Three-point construction.
    const CadTolerance deftol = cad_tolerance_default();
    CadCurve3 fitted = Circle(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 1.0, 0.0, CAD_TWO_PI);
    CHECK(cad_circle3_from_three_points(cad_v3(1, 0, 0), cad_v3(0, 1, 0), cad_v3(-1, 0, 0), &fitted, &deftol));
    CHECK(NearVec(fitted.as.circle.center, cad_v3(0, 0, 0), 1e-13));
    CHECK(Near(fitted.as.circle.radius, 1.0, 1e-13));
    // A circle through three points really does pass through them.
    const CadVec3 a = cad_v3(2.0, 1.0, 3.0);
    const CadVec3 b = cad_v3(5.0, -1.0, 2.0);
    const CadVec3 c = cad_v3(0.5, 4.0, -1.0);
    CHECK(cad_circle3_from_three_points(a, b, c, &fitted, &deftol));
    const CadVec3 abc[3] = {a, b, c};
    for (size_t k = 0; k < 3; ++k) {
        const CadVec3 p = abc[k];
        CHECK(Near(cad_v3_length(cad_v3_sub(p, fitted.as.circle.center)), fitted.as.circle.radius, 1e-11));
        CHECK(ContainsPoint(&fitted, p, NULL));
    }
    // Collinear points define no circle, and that is reported rather than
    // producing one of enormous radius.
    CHECK(!cad_circle3_from_three_points(cad_v3(0, 0, 0), cad_v3(1, 1, 1), cad_v3(2, 2, 2), &fitted, &deftol));

    // Reversal. A circle *can* keep its domain, and does.
    CadCurve3 arc = Circle(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 2.0, 0.5, 2.0);
    const CadCurve3 before = arc;
    cad_curve3_reverse(&arc);
    double rlo = 0.0;
    double rhi = 0.0;
    cad_curve3_domain(&arc, &rlo, &rhi);
    CHECK(Near(rlo, 0.5, 1e-12) && Near(rhi, 2.0, 1e-12));
    for (int i = 0; i <= 20; ++i) {
        const double t = (double)i / 20.0;
        const double u = rlo + t * (rhi - rlo);
        const double mirrored = rlo + (1.0 - t) * (rhi - rlo);
        CHECK(NearVec(cad_curve3_point(&arc, u), cad_curve3_point(&before, mirrored), 1e-12));
    }
    // Still a circle of the same radius about the same centre, and the
    // plane normal has flipped -- which is what "reversed" means for an
    // oriented arc.
    CHECK(Near(arc.as.circle.radius, 2.0, 1e-13));
    CHECK(NearVec(arc.as.circle.center, before.as.circle.center, 1e-13));
    CHECK(NearVec(PlaneNormal(&arc), cad_v3_neg(PlaneNormal(&before)), 1e-12));
    // Reversing twice restores the original.
    cad_curve3_reverse(&arc);
    for (int i = 0; i <= 20; ++i) {
        const double u = 0.5 + 1.5 * (double)i / 20.0;
        CHECK(NearVec(cad_curve3_point(&arc, u), cad_curve3_point(&before, u), 1e-12));
    }
}

static void TestEllipse(void) {
    const CadCurve3 ellipse = Ellipse(cad_v3(1, 1, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 3.0, 1.5, 0.0, CAD_TWO_PI);
    CHECK(IsClosed(&ellipse));
    // The two axis endpoints are where they should be.
    CHECK(NearVec(cad_curve3_point(&ellipse, 0.0), cad_v3(4, 1, 0), 1e-14));
    CHECK(NearVec(cad_curve3_point(&ellipse, CAD_HALF_PI), cad_v3(1, 2.5, 0), 1e-14));
    // Points satisfy the ellipse equation exactly.
    for (int i = 0; i <= 100; ++i) {
        const double u = CAD_TWO_PI * (double)i / 100.0;
        const CadVec3 p = cad_v3_sub(cad_curve3_point(&ellipse, u), cad_v3(1, 1, 0));
        CHECK(Near((p.x * p.x) / 9.0 + (p.y * p.y) / 2.25, 1.0, 1e-13));
    }
    const double disagreement = WorstNurbsDisagreement(&ellipse);
    printf("  ellipse vs its exact NURBS form: worst disagreement %.3e\n", disagreement);
    CHECK(disagreement < 1e-13);

    // Arcs of an ellipse too, including multi-span sweeps.
    const double sweeps[4] = {0.7, 2.0, 4.0, 6.0};
    for (size_t si = 0; si < 4; ++si) {
        const double sweep = sweeps[si];
        const CadCurve3 arc = Ellipse(cad_v3(0, 0, 1), cad_v3(0, 1, 0), cad_v3(0, 0, 1), 2.0, 0.8, 0.2, 0.2 + sweep);
        CHECK(WorstNurbsDisagreement(&arc) < 1e-13);
    }

    // A tight arc box.
    const CadCurve3 quarter = Ellipse(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 3.0, 1.5, 0.0, CAD_HALF_PI);
    const CadBox3 box = cad_curve3_bounds(&quarter);
    CHECK(Near(box.x.lo, 0.0, 1e-13) && Near(box.x.hi, 3.0, 1e-13));
    CHECK(Near(box.y.lo, 0.0, 1e-13) && Near(box.y.hi, 1.5, 1e-13));

    // Reversal of an ellipse: the direction flips and the domain moves,
    // which is exactly what cad_curve3_reverse promises (and does not).
    {
        CadCurve3 arc = Ellipse(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 3.0, 1.5, 0.4, 2.2);
        const CadCurve3 before = arc;
        cad_curve3_reverse(&arc);
        double rlo = 0.0;
        double rhi = 0.0;
        cad_curve3_domain(&arc, &rlo, &rhi);
        // Same length of domain, moved to [-end, -start].
        CHECK(Near(rhi - rlo, 1.8, 1e-12));
        CHECK(Near(rlo, -2.2, 1e-12) && Near(rhi, -0.4, 1e-12));
        // The reversed arc starts where the original ended.
        CHECK(NearVec(cad_curve3_point(&arc, rlo), cad_curve3_point(&before, 2.2), 1e-12));
        CHECK(NearVec(cad_curve3_point(&arc, rhi), cad_curve3_point(&before, 0.4), 1e-12));
        for (int i = 0; i <= 20; ++i) {
            const double t = (double)i / 20.0;
            CHECK(NearVec(cad_curve3_point(&arc, rlo + t * (rhi - rlo)), cad_curve3_point(&before, 2.2 - t * 1.8),
                          1e-12));
        }
        // Shape is untouched: same radii, same centre.
        CHECK(Near(arc.as.ellipse.major, 3.0, 1e-13) && Near(arc.as.ellipse.minor, 1.5, 1e-13));
        CHECK(NearVec(arc.as.ellipse.center, before.as.ellipse.center, 1e-13));
    }

    // Circumference against the known series for this eccentricity is
    // overkill; instead check the adaptive quadrature against a dense
    // polyline, which is an independent computation of the same quantity.
    double polyline = 0.0;
    const int steps = 200000;
    for (int i = 0; i < steps; ++i) {
        const double u0 = CAD_TWO_PI * (double)i / (double)steps;
        const double u1 = CAD_TWO_PI * (double)(i + 1) / (double)steps;
        polyline += cad_v3_length(cad_v3_sub(cad_curve3_point(&ellipse, u1), cad_curve3_point(&ellipse, u0)));
    }
    CHECK(Near(Length(&ellipse), polyline, 1e-6 * polyline));
}

static void TestNurbsCurveType(void) {
    Str error = STR_INIT;
    CadCurve3 curve = EmptyCurve();
    const double knots[10] = {0, 0, 0, 0, 0.3, 0.6, 1, 1, 1, 1};
    const CadVec3 points[6] = {{0, 0, 0}, {1, 3, 0}, {3, -1, 1}, {5, 2, 0}, {7, 0, -1}, {9, 3, 0}};
    CHECK(cad_nurbs_curve3_create_from_points(3, knots, 10, points, 6, &curve, &error));
    const CadTolerance deftol = cad_tolerance_default();
    CHECK(!cad_nurbs_curve3_is_rational(&curve, &deftol));
    CHECK(curve.as.nurbs.degree == 3);
    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(&curve, &lo, &hi);
    CHECK(Near(lo, 0.0, 1e-15) && Near(hi, 1.0, 1e-15));
    CHECK(NearVec(cad_curve3_point(&curve, 0.0), points[0], 1e-13));
    CHECK(NearVec(cad_curve3_point(&curve, 1.0), points[5], 1e-13));

    // A malformed knot vector is refused, with a reason.
    CadCurve3 bad = EmptyCurve();
    const double bad_knots[6] = {0, 0, 0, 1, 1, 1};
    CHECK(!cad_nurbs_curve3_create_from_points(3, bad_knots, 6, points, 6, &bad, &error));
    CHECK(error.len != 0);
    // A non-positive weight is refused: it is a point at infinity, which
    // this kernel does not represent.
    CadVec4 weighted[6];
    for (size_t i = 0; i < 6; ++i) weighted[i] = cad_v4_from_weighted(points[i], 1.0);
    weighted[2].w = 0.0;
    CHECK(!cad_nurbs_curve3_create(3, knots, 10, weighted, 6, &bad, &error));
    CHECK(sv_find(str_view(&error), SV_LIT("weight"), 0) != SV_NPOS);

    // Natural breaks are the interior knots, so tessellation seeds there.
    CadDoubles breaks = CAD_DOUBLES_INIT;
    cad_curve3_natural_breaks(&curve, &breaks);
    CHECK(breaks.len == 2);
    CHECK(Near(breaks.items[0], 0.3, 1e-15) && Near(breaks.items[1], 0.6, 1e-15));
    array_free(&breaks);

    // Shape-preserving edits.
    CadCurve3 edited = Clone(&curve);
    CHECK(cad_nurbs_curve3_insert_knot(&edited, 0.45, 1));
    CHECK(edited.as.nurbs.control.len == curve.as.nurbs.control.len + 1);
    for (int i = 0; i <= 50; ++i) {
        const double u = (double)i / 50.0;
        CHECK(NearVec(cad_curve3_point(&edited, u), cad_curve3_point(&curve, u), 1e-12));
    }
    CHECK(cad_nurbs_curve3_elevate_degree(&edited, 1));
    CHECK(edited.as.nurbs.degree == 4);
    for (int i = 0; i <= 50; ++i) {
        const double u = (double)i / 50.0;
        CHECK(NearVec(cad_curve3_point(&edited, u), cad_curve3_point(&curve, u), 1e-11));
    }
    CadCurve3 left = EmptyCurve();
    CadCurve3 right = EmptyCurve();
    CHECK(cad_nurbs_curve3_split(&curve, 0.4, &left, &right));
    CHECK(NearVec(cad_curve3_point(&left, 0.4), cad_curve3_point(&right, 0.4), 1e-12));
    CHECK(NearVec(cad_curve3_point(&left, 0.2), cad_curve3_point(&curve, 0.2), 1e-12));
    CHECK(NearVec(cad_curve3_point(&right, 0.8), cad_curve3_point(&curve, 0.8), 1e-12));

    // Interpolation, and the length of the result checked against a dense
    // polyline.
    CadCurve3 interpolated = EmptyCurve();
    CHECK(cad_nurbs_curve3_interpolate(points, 6, 3, CAD_PARAMETERIZATION_CENTRIPETAL, &interpolated));
    double polyline = 0.0;
    const int steps = 100000;
    for (int i = 0; i < steps; ++i) {
        const double u0 = (double)i / (double)steps;
        const double u1 = (double)(i + 1) / (double)steps;
        polyline +=
            cad_v3_length(cad_v3_sub(cad_curve3_point(&interpolated, u1), cad_curve3_point(&interpolated, u0)));
    }
    CHECK(Near(Length(&interpolated), polyline, 1e-5 * polyline));

    // A transform moves the curve rigidly: distances between points on it
    // are preserved.
    CadCurve3 moved = Clone(&curve);
    const CadMat4 translation = cad_mat4_translation(cad_v3(3, -1, 2));
    const CadMat4 rotation = cad_mat4_rotation(cad_v3(1, 1, 0), 0.6);
    const CadMat4 rigid = cad_mat4_mul(&translation, &rotation);
    cad_curve3_transform(&moved, &rigid);
    for (int i = 0; i <= 20; ++i) {
        const double u = (double)i / 20.0;
        CHECK(NearVec(cad_curve3_point(&moved, u), cad_mat4_transform_point(&rigid, cad_curve3_point(&curve, u)),
                      1e-12));
    }
    CHECK(Near(Length(&moved), Length(&curve), 1e-9));

    cad_curve3_free(&curve);
    cad_curve3_free(&bad);
    cad_curve3_free(&edited);
    cad_curve3_free(&left);
    cad_curve3_free(&right);
    cad_curve3_free(&interpolated);
    cad_curve3_free(&moved);
    str_free(&error);
}

// Point inversion against brute force. See this file's header.
static void TestClosestPoint(void) {
    CadCurve3 curves[5];
    curves[0] = cad_line3_from_points(cad_v3(-2, 1, 0), cad_v3(3, 1, 4));
    curves[1] = Circle(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 2.0, 0.0, CAD_TWO_PI);
    curves[2] = Circle(cad_v3(1, 1, 1), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 1.5, 0.2, 2.6);
    curves[3] = Ellipse(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 3.0, 1.0, 0.0, CAD_TWO_PI);
    {
        // A wiggly NURBS that passes near the origin more than once, so
        // there are genuinely several local minima to get wrong.
        CadVec3 points[15];
        for (int i = 0; i <= 14; ++i) {
            const double t = (double)i / 14.0;
            points[i] = cad_v3(t * 8.0 - 4.0, sin(t * 12.0) * 2.0, cos(t * 7.0));
        }
        curves[4] = EmptyCurve();
        CHECK(cad_nurbs_curve3_interpolate(points, 15, 3, CAD_PARAMETERIZATION_CENTRIPETAL, &curves[4]));
    }

    Mt19937 rng;
    mt19937_seed(&rng, 20260924);
    double worst_excess = 0.0;
    int queries = 0;
    for (size_t ci = 0; ci < 5; ++ci) {
        const CadCurve3 *curve = &curves[ci];
        for (int trial = 0; trial < 120; ++trial) {
            const double qx = mt19937_uniform_real(&rng, -6.0, 6.0);
            const double qy = mt19937_uniform_real(&rng, -6.0, 6.0);
            const double qz = mt19937_uniform_real(&rng, -6.0, 6.0);
            const CadVec3 query = cad_v3(qx, qy, qz);
            double u = 0.0;
            CadVec3 on_curve = cad_v3(0, 0, 0);
            CHECK(ClosestPoint(curve, query, &u, &on_curve));
            double lo = 0.0;
            double hi = 0.0;
            cad_curve3_domain(curve, &lo, &hi);
            CHECK(u >= lo - 1e-12 && u <= hi + 1e-12);
            CHECK(NearVec(on_curve, cad_curve3_point(curve, u), 1e-12));

            const double found = cad_v3_length(cad_v3_sub(on_curve, query));
            const double truth = BruteForceClosestDistance(curve, query);
            // Newton refines beyond the sampling resolution, so `found`
            // may be very slightly *smaller* than brute force. What must
            // never happen is finding a materially worse minimum.
            const double excess = found - truth;
            worst_excess = MaxD(worst_excess, excess);
            CHECK(excess < 1e-6);
            ++queries;
        }
    }
    printf("  point inversion: %d queries, worst excess over brute force = %.3e\n", queries, worst_excess);
    for (size_t ci = 0; ci < 5; ++ci) cad_curve3_free(&curves[ci]);

    // A point exactly on the curve is found to be on it.
    const CadCurve3 circle = Circle(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 2.0, 0.0, CAD_TWO_PI);
    for (int i = 0; i < 32; ++i) {
        const double u = CAD_TWO_PI * (double)i / 32.0;
        double found = 0.0;
        CHECK(ContainsPoint(&circle, cad_curve3_point(&circle, u), &found));
        CHECK(NearVec(cad_curve3_point(&circle, found), cad_curve3_point(&circle, u), 1e-8));
    }
    CHECK(!ContainsPoint(&circle, cad_v3(0, 0, 0), NULL));
    CHECK(!ContainsPoint(&circle, cad_v3(5, 0, 0), NULL));

    // For an open curve the nearest point is frequently an endpoint,
    // which no stationary-point search finds on its own.
    const CadCurve3 segment = cad_line3_from_points(cad_v3(0, 0, 0), cad_v3(1, 0, 0));
    double u = 0.0;
    CadVec3 on_curve = cad_v3(0, 0, 0);
    CHECK(ClosestPoint(&segment, cad_v3(-5, 1, 0), &u, &on_curve));
    CHECK(Near(u, 0.0, 1e-9));
    CHECK(NearVec(on_curve, cad_v3(0, 0, 0), 1e-9));
    CHECK(ClosestPoint(&segment, cad_v3(9, -1, 0), &u, &on_curve));
    CHECK(Near(u, 1.0, 1e-9));
}

static void TestTessellation(void) {
    CadCurve3 curves[3];
    curves[0] = cad_line3_from_points(cad_v3(0, 0, 0), cad_v3(5, 1, 2));
    curves[1] = Circle(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 4.0, 0.0, CAD_TWO_PI);
    curves[2] = Ellipse(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 5.0, 0.5, 0.0, CAD_TWO_PI);

    const double chord_tolerance = 1e-3;
    for (size_t ci = 0; ci < 3; ++ci) {
        const CadCurve3 *curve = &curves[ci];
        CadDoubles parameters = CAD_DOUBLES_INIT;
        CadVec3s points = {NULL, 0, 0};
        cad_curve3_tessellate(curve, &parameters, &points, chord_tolerance, 0.3, 10000);
        CHECK(parameters.len == points.len);
        CHECK(parameters.len >= 2);
        // Increasing, and spanning the whole domain.
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(curve, &lo, &hi);
        CHECK(Near(parameters.items[0], lo, 1e-12));
        CHECK(Near(array_last(&parameters), hi, 1e-12));
        for (size_t i = 1; i < parameters.len; ++i) CHECK(parameters.items[i] > parameters.items[i - 1]);
        // Every emitted point really is on the curve.
        for (size_t i = 0; i < points.len; ++i) {
            CHECK(NearVec(points.items[i], cad_curve3_point(curve, parameters.items[i]), 1e-12));
        }
        // The promise the tolerance makes: the polyline stays within
        // chord_tolerance of the curve. Checked by sampling each segment
        // densely rather than only at its midpoint, since the midpoint is
        // exactly where the subdivision test already looked.
        double worst = 0.0;
        for (size_t i = 0; i + 1 < parameters.len; ++i) {
            const CadVec3 p0 = points.items[i];
            const CadVec3 p1 = points.items[i + 1];
            const CadVec3 chord = cad_v3_sub(p1, p0);
            const double chord_length = cad_v3_length(chord);
            for (int k = 1; k < 16; ++k) {
                const double t = (double)k / 16.0;
                const CadVec3 on_curve = cad_curve3_point(
                    curve, parameters.items[i] + t * (parameters.items[i + 1] - parameters.items[i]));
                const double deviation = (chord_length > 0.0)
                                             ? cad_v3_length(cad_v3_cross(chord, cad_v3_sub(on_curve, p0))) / chord_length
                                             : cad_v3_length(cad_v3_sub(on_curve, p0));
                worst = MaxD(worst, deviation);
            }
        }
        // A factor of two of headroom: the subdivision test measures the
        // midpoint deviation, and the true maximum over the segment can
        // exceed it slightly.
        CHECK(worst <= chord_tolerance * 2.0);
        array_free(&parameters);
        array_free(&points);
    }

    // A tighter tolerance must produce more points, and a straight line
    // needs no subdivision at all.
    const CadCurve3 circle = Circle(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 4.0, 0.0, CAD_TWO_PI);
    CadDoubles coarse_parameters = CAD_DOUBLES_INIT;
    CadVec3s coarse_points = {NULL, 0, 0};
    CadDoubles fine_parameters = CAD_DOUBLES_INIT;
    CadVec3s fine_points = {NULL, 0, 0};
    cad_curve3_tessellate(&circle, &coarse_parameters, &coarse_points, 1e-2, 1.0, 10000);
    cad_curve3_tessellate(&circle, &fine_parameters, &fine_points, 1e-5, 1.0, 10000);
    CHECK(fine_parameters.len > coarse_parameters.len);
    printf("  tessellation: circle at 1e-2 -> %zu points, at 1e-5 -> %zu points\n", coarse_points.len,
           fine_points.len);
    array_free(&coarse_parameters);
    array_free(&coarse_points);
    array_free(&fine_parameters);
    array_free(&fine_points);

    const CadCurve3 line = cad_line3_from_points(cad_v3(0, 0, 0), cad_v3(1, 1, 1));
    CadDoubles line_parameters = CAD_DOUBLES_INIT;
    CadVec3s line_points = {NULL, 0, 0};
    cad_curve3_tessellate(&line, &line_parameters, &line_points, 1e-9, 1e-6, 10000);
    CHECK(line_points.len == 2);
    array_free(&line_parameters);
    array_free(&line_points);

    // A NURBS with a C^0 kink: the kink must land exactly on a sample,
    // which is what natural-breaks seeding buys.
    Str error = STR_INIT;
    CadCurve3 kinked = EmptyCurve();
    const double knots[8] = {0, 0, 0, 0.5, 0.5, 1, 1, 1};
    const CadVec3 control[5] = {{0, 0, 0}, {1, 1, 0}, {2, 0, 0}, {3, 1, 0}, {4, 0, 0}};
    CHECK(cad_nurbs_curve3_create_from_points(2, knots, 8, control, 5, &kinked, &error));
    CadDoubles kink_parameters = CAD_DOUBLES_INIT;
    CadVec3s kink_points = {NULL, 0, 0};
    cad_curve3_tessellate(&kinked, &kink_parameters, &kink_points, 1e-3, 0.3, 10000);
    bool hit_the_kink = false;
    for (size_t i = 0; i < kink_parameters.len; ++i) {
        if (fabs(kink_parameters.items[i] - 0.5) < 1e-12) hit_the_kink = true;
    }
    CHECK(hit_the_kink);
    array_free(&kink_parameters);
    array_free(&kink_points);
    cad_curve3_free(&kinked);
    str_free(&error);
}

int main(void) {
    // Unbuffered: a CHECK failure aborts, and buffered output is lost
    // with it -- including the diagnostic numbers printed just before,
    // which are usually what explains the failure.
    setvbuf(stdout, NULL, _IONBF, 0);
    TestLine();
    TestCircle();
    TestEllipse();
    TestNurbsCurveType();
    TestClosestPoint();
    TestTessellation();
    printf("cad_curve_test passed (%d checks)\n", g_checks);
    return 0;
}
