// Windowless coverage for cad_intersect.h and cad_classify.h
// (plans/CAD_FEM_PLAN.md Parts C.1, C.2 and the classification third of
// C.4).
//
// The defining property of an intersection curve is checkable exactly and
// cheaply: every point on it lies on *both* surfaces. That is asserted
// for every branch of every case below, and it is a far stronger test
// than comparing against a recorded curve -- it cannot be satisfied by a
// curve that is the right shape in the wrong place, or the right place
// with the wrong parameterization.
//
// On top of that, each analytic case has a closed-form answer worth
// checking against directly: a plane through a sphere's centre cuts a
// great circle, an oblique plane cuts a cylinder in an ellipse whose
// minor axis is the cylinder's own radius, and so on. Those pin the
// branch selection, which the on-both-surfaces test alone would not.

#include "cad_intersect.h"

#include "base/mt19937.h"
#include "base/str.h"
#include "cad_classify.h"
#include "cad_math.h"
#include "cad_pcurve.h"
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

static const CadIntersectOptions kOptions = CAD_INTERSECT_OPTIONS_INIT;

// Curve3::Length's default tolerance.
static double Length(const CadCurve3 *curve) { return cad_curve3_length(curve, 1e-10); }

// Surface::ClosestPoint with its defaults (24 coarse samples), leaving
// *on at the origin when the projection fails, as a fresh Vec3d was.
static void SurfaceClosest(const CadSurface *s, CadVec3 p, double *u, double *v, CadVec3 *on) {
    const CadTolerance tolerance = CAD_TOLERANCE_INIT;
    CadVec3 found;
    if (cad_surface_closest_point(s, p, u, v, &found, &tolerance, 24)) *on = found;
}

// The analytic table, run the way the old test's calls ran it: a result
// reused across calls carries only its contact kind into the next one.
static bool Analytic(const CadSurface *a, const CadSurface *b, CadSurfaceIntersection *result) {
    const CadContactKind kind = result->kind;
    cad_surface_intersection_free(result);
    const CadSurfaceIntersection fresh = CAD_SURFACE_INTERSECTION_INIT;
    *result = fresh;
    result->kind = kind;
    return cad_intersect_surfaces_analytic(a, b, result, &kOptions);
}

static CadSurfaceIntersection March(const CadSurface *a, const CadSurface *b) {
    CadSurfaceIntersection result = CAD_SURFACE_INTERSECTION_INIT;
    cad_march_surfaces(a, b, &kOptions, &result);
    return result;
}

static CadSurfaceIntersection General(const CadSurface *a, const CadSurface *b) {
    CadSurfaceIntersection result = CAD_SURFACE_INTERSECTION_INIT;
    cad_intersect_surfaces(a, b, &kOptions, &result);
    return result;
}

// The property every branch must have. Returns the worst distance from
// either surface over the whole branch.
static double WorstOffSurface(const CadSurfaceIntersection *result, const CadSurface *a, const CadSurface *b) {
    double worst = 0.0;
    for (size_t k = 0; k < result->branches.len; ++k) {
        const CadIntersectionBranch *branch = &result->branches.items[k];
        if (branch->curve == NULL) return 1e30;
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(branch->curve, &lo, &hi);
        for (int i = 0; i <= 64; ++i) {
            const double t = lo + (hi - lo) * (double)i / 64.0;
            const CadVec3 p = cad_curve3_point(branch->curve, t);
            double u = 0.0;
            double v = 0.0;
            CadVec3 on_a = cad_v3(0, 0, 0);
            CadVec3 on_b = cad_v3(0, 0, 0);
            SurfaceClosest(a, p, &u, &v, &on_a);
            SurfaceClosest(b, p, &u, &v, &on_b);
            worst = Max(worst, Max(cad_v3_length(cad_v3_sub(p, on_a)), cad_v3_length(cad_v3_sub(p, on_b))));
        }
    }
    return worst;
}

static CadSurface BigPlaneSized(CadVec3 origin, CadVec3 x, CadVec3 y, double half) {
    return cad_plane_surface_make(origin, x, y, -half, half, -half, half);
}
static CadSurface BigPlane(CadVec3 origin, CadVec3 x, CadVec3 y) { return BigPlaneSized(origin, x, y, 20.0); }

// SphereSurface(center, radius) with its default frame and full domain.
static CadSurface Sphere(CadVec3 center, double radius) {
    return cad_sphere_surface_make(center, radius, cad_v3(1, 0, 0), cad_v3(0, 0, 1), 0.0, CAD_TWO_PI, -CAD_HALF_PI,
                                   CAD_HALF_PI);
}

static CadCurveCurveHits IntersectCurves(const CadCurve3 *a, const CadCurve3 *b) {
    CadCurveCurveHits hits = {NULL, 0, 0};
    cad_intersect_curves(a, b, &kOptions, &hits);
    return hits;
}

static CadCurveSurfaceHits IntersectCurveSurface(const CadCurve3 *curve, const CadSurface *surface) {
    CadCurveSurfaceHits hits = {NULL, 0, 0};
    cad_intersect_curve_surface(curve, surface, &kOptions, &hits);
    return hits;
}

static void TestCurveCurve(void) {
    // Two lines crossing at a known point.
    {
        CadCurve3 a = cad_line3_from_points(cad_v3(-2, 0, 0), cad_v3(2, 0, 0));
        CadCurve3 b = cad_line3_from_points(cad_v3(0, -2, 0), cad_v3(0, 2, 0));
        CadCurveCurveHits hits = IntersectCurves(&a, &b);
        CHECK(hits.len == 1);
        CHECK(hits.items[0].kind == CAD_CONTACT_TRANSVERSAL);
        CHECK(cad_v3_length(cad_v3_sub(hits.items[0].point, cad_v3(0, 0, 0))) < 1e-9);
        CHECK(Near(hits.items[0].t1, 0.5, 1e-6));
        CHECK(Near(hits.items[0].t2, 0.5, 1e-6));
        free(hits.items);
        cad_curve3_free(&a);
        cad_curve3_free(&b);
    }
    // Two lines that pass each other in space without meeting: generic in
    // 3D, and must report nothing rather than the closest approach.
    {
        CadCurve3 a = cad_line3_from_points(cad_v3(-2, 0, 0), cad_v3(2, 0, 0));
        CadCurve3 b = cad_line3_from_points(cad_v3(0, -2, 1), cad_v3(0, 2, 1));
        CadCurveCurveHits hits = IntersectCurves(&a, &b);
        CHECK(hits.len == 0);
        free(hits.items);
        cad_curve3_free(&a);
        cad_curve3_free(&b);
    }
    // Parallel, disjoint.
    {
        CadCurve3 a = cad_line3_from_points(cad_v3(0, 0, 0), cad_v3(1, 0, 0));
        CadCurve3 b = cad_line3_from_points(cad_v3(0, 1, 0), cad_v3(1, 1, 0));
        CadCurveCurveHits hits = IntersectCurves(&a, &b);
        CHECK(hits.len == 0);
        free(hits.items);
        cad_curve3_free(&a);
        cad_curve3_free(&b);
    }
    // A line through a circle: two crossings.
    {
        CadCurve3 circle = cad_circle3_make(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 2.0, 0.0, CAD_TWO_PI);
        CadCurve3 line = cad_line3_from_points(cad_v3(-5, 0, 0), cad_v3(5, 0, 0));
        CadCurveCurveHits hits = IntersectCurves(&circle, &line);
        CHECK(hits.len == 2);
        for (size_t i = 0; i < hits.len; ++i) {
            CHECK(Near(fabs(hits.items[i].point.x), 2.0, 1e-6));
            CHECK(Near(hits.items[i].point.y, 0.0, 1e-6));
        }
        free(hits.items);
        cad_curve3_free(&circle);
        cad_curve3_free(&line);
    }
    // A line tangent to a circle: one hit, reported as tangent. A boolean
    // that treated this as a crossing would produce a zero-width sliver.
    {
        CadCurve3 circle = cad_circle3_make(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 2.0, 0.0, CAD_TWO_PI);
        CadCurve3 line = cad_line3_from_points(cad_v3(-5, 2, 0), cad_v3(5, 2, 0));
        CadCurveCurveHits hits = IntersectCurves(&circle, &line);
        CHECK(hits.len == 1);
        CHECK(hits.items[0].kind == CAD_CONTACT_TANGENT);
        CHECK(cad_v3_length(cad_v3_sub(hits.items[0].point, cad_v3(0, 2, 0))) < 1e-5);
        free(hits.items);
        cad_curve3_free(&circle);
        cad_curve3_free(&line);
    }
    // A curve against itself: coincident over its whole length, reported
    // once rather than as dozens of crossings.
    {
        CadCurve3 a = cad_line3_from_points(cad_v3(0, 0, 0), cad_v3(3, 1, 0));
        CadCurveCurveHits hits = IntersectCurves(&a, &a);
        CHECK(hits.len == 1);
        CHECK(hits.items[0].kind == CAD_CONTACT_COINCIDENT);
        free(hits.items);
        cad_curve3_free(&a);
    }
}

static void TestCurveSurface(void) {
    CadSurface sphere = Sphere(cad_v3(0, 0, 0), 2.0);
    // A line through the centre pierces the sphere twice.
    {
        CadCurve3 line = cad_line3_from_points(cad_v3(-6, 0, 0), cad_v3(6, 0, 0));
        CadCurveSurfaceHits hits = IntersectCurveSurface(&line, &sphere);
        CHECK(hits.len == 2);
        for (size_t i = 0; i < hits.len; ++i) {
            const CadCurveSurfaceHit *hit = &hits.items[i];
            CHECK(Near(cad_v3_length(hit->point), 2.0, 1e-8));
            CHECK(hit->kind == CAD_CONTACT_TRANSVERSAL);
            CHECK(cad_v3_length(cad_v3_sub(hit->point, cad_surface_point(&sphere, hit->u, hit->v))) < 1e-8);
        }
        free(hits.items);
        cad_curve3_free(&line);
    }
    // A line that misses entirely.
    {
        CadCurve3 line = cad_line3_from_points(cad_v3(-6, 5, 0), cad_v3(6, 5, 0));
        CadCurveSurfaceHits hits = IntersectCurveSurface(&line, &sphere);
        CHECK(hits.len == 0);
        free(hits.items);
        cad_curve3_free(&line);
    }
    // A line tangent to the sphere: one hit, reported as tangent.
    {
        CadCurve3 line = cad_line3_from_points(cad_v3(-6, 2, 0), cad_v3(6, 2, 0));
        CadCurveSurfaceHits hits = IntersectCurveSurface(&line, &sphere);
        CHECK(hits.len == 1);
        CHECK(hits.items[0].kind == CAD_CONTACT_TANGENT);
        free(hits.items);
        cad_curve3_free(&line);
    }
    // A line through a plane, at a known place.
    {
        CadSurface plane = BigPlane(cad_v3(0, 0, 3), cad_v3(1, 0, 0), cad_v3(0, 1, 0));
        CadCurve3 line = cad_line3_from_points(cad_v3(1, 1, 0), cad_v3(1, 1, 10));
        CadCurveSurfaceHits hits = IntersectCurveSurface(&line, &plane);
        CHECK(hits.len == 1);
        CHECK(cad_v3_length(cad_v3_sub(hits.items[0].point, cad_v3(1, 1, 3))) < 1e-9);
        free(hits.items);
        cad_curve3_free(&line);
        cad_surface_free(&plane);
    }
    cad_surface_free(&sphere);
}

// `name` is carried for the failure message a CHECK would print if this
// ever regresses; it is unused on the passing path. `result` is
// initialised here; cad_surface_intersection_free it.
static void Expect(const char *name, const CadSurface *a, const CadSurface *b, CadContactKind kind, size_t branches,
                   double *worst_overall, CadSurfaceIntersection *result) {
    (void)name;
    const CadSurfaceIntersection fresh = CAD_SURFACE_INTERSECTION_INIT;
    *result = fresh;
    CHECK(Analytic(a, b, result));
    CHECK(result->exact);
    CHECK(result->kind == kind);
    CHECK(result->branches.len == branches);
    const double worst = WorstOffSurface(result, a, b);
    *worst_overall = Max(*worst_overall, worst);
    // Branches must lie on both surfaces. The clip tolerance sets the
    // floor for a line whose end is cut at a face boundary.
    CHECK(worst < 1e-6);
}

static void TestAnalyticTable(void) {
    const double big = 20.0;
    CadSurface xy = BigPlaneSized(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), big);
    CadSurface xz = BigPlaneSized(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 0, 1), big);
    CadSurface sphere = Sphere(cad_v3(0, 0, 0), 2.0);
    CadSurface cylinder =
        cad_cylinder_surface_make(cad_v3(0, 0, -5), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 1.5, 0.0, CAD_TWO_PI, 0.0, 10.0);
    CadSurface torus = cad_torus_surface_make(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 3.0, 1.0, 0.0,
                                              CAD_TWO_PI, 0.0, CAD_TWO_PI);
    CadSurface cone =
        cad_cone_surface_make(cad_v3(0, 0, 6), cad_v3(1, 0, 0), cad_v3(0, 0, -1), 0.5, 0.0, CAD_TWO_PI, 0.1, 8.0);

    double worst_overall = 0.0;

    // plane/plane
    {
        CadSurfaceIntersection result;
        Expect("plane/plane", &xy, &xz, CAD_CONTACT_TRANSVERSAL, 1, &worst_overall, &result);
        CHECK(result.branches.items[0].curve->kind == CAD_CURVE_LINE);
        // The x axis.
        for (int i = 0; i <= 8; ++i) {
            const CadVec3 p = cad_curve3_point(result.branches.items[0].curve, (double)i / 8.0);
            CHECK(Near(p.y, 0.0, 1e-9) && Near(p.z, 0.0, 1e-9));
        }
        cad_surface_intersection_free(&result);
    }
    // Parallel and coincident planes are distinguished -- a boolean must
    // merge coincident faces rather than intersect them.
    {
        CadSurfaceIntersection result = CAD_SURFACE_INTERSECTION_INIT;
        CadSurface shifted = BigPlane(cad_v3(0, 0, 1), cad_v3(1, 0, 0), cad_v3(0, 1, 0));
        CHECK(Analytic(&xy, &shifted, &result));
        CHECK(result.kind == CAD_CONTACT_NONE);
        CHECK(Analytic(&xy, &xy, &result));
        CHECK(result.kind == CAD_CONTACT_COINCIDENT);
        cad_surface_free(&shifted);
        cad_surface_intersection_free(&result);
    }
    // plane/sphere through the centre: a great circle.
    {
        CadSurfaceIntersection result;
        Expect("plane/sphere", &xy, &sphere, CAD_CONTACT_TRANSVERSAL, 1, &worst_overall, &result);
        CHECK(result.branches.items[0].curve->kind == CAD_CURVE_CIRCLE);
        CHECK(result.branches.items[0].closed);
        CHECK(Near(Length(result.branches.items[0].curve), CAD_TWO_PI * 2.0, 1e-9));
        cad_surface_intersection_free(&result);
    }
    // Offset: a smaller circle of exactly the predicted radius.
    {
        CadSurface offset = BigPlane(cad_v3(0, 0, 1), cad_v3(1, 0, 0), cad_v3(0, 1, 0));
        CadSurfaceIntersection result;
        Expect("plane/sphere offset", &offset, &sphere, CAD_CONTACT_TRANSVERSAL, 1, &worst_overall, &result);
        const double expected = sqrt(4.0 - 1.0);
        CHECK(Near(Length(result.branches.items[0].curve), CAD_TWO_PI * expected, 1e-9));
        cad_surface_intersection_free(&result);
        cad_surface_free(&offset);
    }
    // Tangent and miss are their own outcomes, not degenerate circles.
    {
        CadSurfaceIntersection result = CAD_SURFACE_INTERSECTION_INIT;
        CadSurface touching = BigPlane(cad_v3(0, 0, 2), cad_v3(1, 0, 0), cad_v3(0, 1, 0));
        CHECK(Analytic(&touching, &sphere, &result));
        CHECK(result.kind == CAD_CONTACT_TANGENT);
        CHECK(result.branches.len == 0);
        CadSurface missing = BigPlane(cad_v3(0, 0, 9), cad_v3(1, 0, 0), cad_v3(0, 1, 0));
        CHECK(Analytic(&missing, &sphere, &result));
        CHECK(result.kind == CAD_CONTACT_NONE);
        cad_surface_free(&missing);
        cad_surface_free(&touching);
        cad_surface_intersection_free(&result);
    }
    // sphere/sphere
    {
        CadSurface other = Sphere(cad_v3(3, 0, 0), 2.0);
        CadSurfaceIntersection result;
        Expect("sphere/sphere", &sphere, &other, CAD_CONTACT_TRANSVERSAL, 1, &worst_overall, &result);
        // Centres 3 apart, both radius 2: the circle sits at x = 1.5 with
        // radius sqrt(4 - 2.25).
        const double expected = sqrt(4.0 - 2.25);
        CHECK(Near(Length(result.branches.items[0].curve), CAD_TWO_PI * expected, 1e-9));
        for (int i = 0; i <= 8; ++i) {
            const CadVec3 p = cad_curve3_point(result.branches.items[0].curve, CAD_TWO_PI * (double)i / 8.0);
            CHECK(Near(p.x, 1.5, 1e-9));
        }
        cad_surface_intersection_free(&result);
        cad_surface_free(&other);
    }
    // plane/cylinder, all three branches of the case analysis.
    {
        CadSurfaceIntersection perpendicular;
        Expect("plane/cyl perp", &xy, &cylinder, CAD_CONTACT_TRANSVERSAL, 1, &worst_overall, &perpendicular);
        CHECK(perpendicular.branches.items[0].curve->kind == CAD_CURVE_CIRCLE);
        CHECK(Near(Length(perpendicular.branches.items[0].curve), CAD_TWO_PI * 1.5, 1e-9));

        CadSurfaceIntersection parallel;
        Expect("plane/cyl parallel", &xz, &cylinder, CAD_CONTACT_TRANSVERSAL, 2, &worst_overall, &parallel);
        for (size_t i = 0; i < parallel.branches.len; ++i) {
            CHECK(parallel.branches.items[i].curve->kind == CAD_CURVE_LINE);
        }

        // Oblique: an ellipse whose minor semi-axis is the cylinder's
        // radius and whose major is that over |normal . axis|.
        CadSurface tilted = BigPlaneSized(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3_normalized(cad_v3(0, 1, 1)), big);
        CadSurfaceIntersection oblique;
        Expect("plane/cyl oblique", &tilted, &cylinder, CAD_CONTACT_TRANSVERSAL, 1, &worst_overall, &oblique);
        CHECK(oblique.branches.items[0].curve->kind == CAD_CURVE_ELLIPSE);
        const CadCurve3 *ellipse =
            oblique.branches.items[0].curve->kind == CAD_CURVE_ELLIPSE ? oblique.branches.items[0].curve : NULL;
        CHECK(ellipse != NULL);
        CHECK(Near(ellipse->as.ellipse.minor, 1.5, 1e-9));
        // The plane's normal is (0,-1,1)/sqrt(2), so |n.axis| = 1/sqrt(2).
        CHECK(Near(ellipse->as.ellipse.major, 1.5 * sqrt(2.0), 1e-9));
        cad_surface_intersection_free(&oblique);
        cad_surface_free(&tilted);
        cad_surface_intersection_free(&parallel);
        cad_surface_intersection_free(&perpendicular);
    }
    // plane/cone perpendicular: a circle whose radius follows the half
    // angle and the distance from the apex.
    {
        CadSurfaceIntersection result;
        Expect("plane/cone perp", &xy, &cone, CAD_CONTACT_TRANSVERSAL, 1, &worst_overall, &result);
        CHECK(Near(Length(result.branches.items[0].curve), CAD_TWO_PI * 6.0 * tan(0.5), 1e-8));
        cad_surface_intersection_free(&result);
    }
    // plane/torus: two concentric circles, and two tube circles.
    {
        CadSurfaceIntersection perpendicular;
        Expect("plane/torus perp", &xy, &torus, CAD_CONTACT_TRANSVERSAL, 2, &worst_overall, &perpendicular);
        double lengths[2] = {Length(perpendicular.branches.items[0].curve),
                             Length(perpendicular.branches.items[1].curve)};
        if (lengths[0] > lengths[1]) {
            const double swap = lengths[0];
            lengths[0] = lengths[1];
            lengths[1] = swap;
        }
        CHECK(Near(lengths[0], CAD_TWO_PI * 2.0, 1e-8));  // R - r
        CHECK(Near(lengths[1], CAD_TWO_PI * 4.0, 1e-8));  // R + r

        CadSurfaceIntersection through_axis;
        Expect("plane/torus axis", &xz, &torus, CAD_CONTACT_TRANSVERSAL, 2, &worst_overall, &through_axis);
        for (size_t i = 0; i < through_axis.branches.len; ++i) {
            CHECK(Near(Length(through_axis.branches.items[i].curve), CAD_TWO_PI * 1.0, 1e-8));
        }
        cad_surface_intersection_free(&through_axis);
        cad_surface_intersection_free(&perpendicular);
    }
    // cylinder/cylinder, parallel axes.
    {
        CadSurface other = cad_cylinder_surface_make(cad_v3(2, 0, -5), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 1.5, 0.0,
                                                     CAD_TWO_PI, 0.0, 10.0);
        CadSurfaceIntersection result;
        Expect("cyl/cyl parallel", &cylinder, &other, CAD_CONTACT_TRANSVERSAL, 2, &worst_overall, &result);
        cad_surface_intersection_free(&result);
        CadSurfaceIntersection coaxial = CAD_SURFACE_INTERSECTION_INIT;
        CHECK(Analytic(&cylinder, &cylinder, &coaxial));
        CHECK(coaxial.kind == CAD_CONTACT_COINCIDENT);
        cad_surface_intersection_free(&coaxial);
        cad_surface_free(&other);
    }
    // Coaxial sphere and cylinder: two circles.
    {
        CadSurface narrow = cad_cylinder_surface_make(cad_v3(0, 0, -5), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 1.0, 0.0,
                                                      CAD_TWO_PI, 0.0, 10.0);
        CadSurfaceIntersection result;
        Expect("sphere/cyl coaxial", &sphere, &narrow, CAD_CONTACT_TRANSVERSAL, 2, &worst_overall, &result);
        for (size_t i = 0; i < result.branches.len; ++i) {
            CHECK(Near(Length(result.branches.items[i].curve), CAD_TWO_PI * 1.0, 1e-8));
        }
        cad_surface_intersection_free(&result);
        cad_surface_free(&narrow);
    }
    printf("  analytic table: worst distance from either surface over all branches = %.2e\n", worst_overall);

    // A pair with no closed form is declined by the table and picked up
    // by the general marcher, which reports itself as inexact so a caller
    // can tell which path produced the answer.
    {
        CadSurface skew = cad_cylinder_surface_make(cad_v3(0, 0, 0), cad_v3(0, 0, 1), cad_v3(1, 0, 0), 1.0, 0.0,
                                                    CAD_TWO_PI, -5.0, 5.0);
        CadSurfaceIntersection result = CAD_SURFACE_INTERSECTION_INIT;
        CHECK(!Analytic(&cylinder, &skew, &result));
        CadSurfaceIntersection general = General(&cylinder, &skew);
        CHECK(!general.exact);
        CHECK(general.branches.len != 0);
        CHECK(WorstOffSurface(&general, &cylinder, &skew) < 1e-4);
        cad_surface_intersection_free(&general);
        cad_surface_intersection_free(&result);
        cad_surface_free(&skew);
    }
    cad_surface_free(&cone);
    cad_surface_free(&torus);
    cad_surface_free(&cylinder);
    cad_surface_free(&sphere);
    cad_surface_free(&xz);
    cad_surface_free(&xy);
}

static void TestPCurveOnSurface(void) {
    // The intersection of a plane and a sphere, expressed back in the
    // sphere's own parameters, must map to the same circle.
    CadSurface plane = BigPlane(cad_v3(0, 0, 1), cad_v3(1, 0, 0), cad_v3(0, 1, 0));
    CadSurface sphere = Sphere(cad_v3(0, 0, 0), 2.0);
    CadSurfaceIntersection result = CAD_SURFACE_INTERSECTION_INIT;
    CHECK(Analytic(&plane, &sphere, &result));
    CHECK(result.branches.len == 1);

    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(result.branches.items[0].curve, &lo, &hi);
    CadCurve3 pcurve;
    memset(&pcurve, 0, sizeof pcurve);
    CHECK(cad_build_pcurve_on_surface(&sphere, result.branches.items[0].curve, lo, hi, &kOptions, &pcurve));
    double p_lo = 0.0;
    double p_hi = 0.0;
    cad_curve3_domain(&pcurve, &p_lo, &p_hi);
    double worst = 0.0;
    for (int i = 0; i <= 32; ++i) {
        const double t = p_lo + (p_hi - p_lo) * (double)i / 32.0;
        const CadVec2 uv = cad_pcurve_point(&pcurve, t);
        const CadVec3 p = cad_surface_point(&sphere, uv.x, uv.y);
        // On the plane, and at the right height.
        worst = Max(worst, fabs(p.z - 1.0));
    }
    printf("  p-curve of an intersection on its surface: worst deviation %.2e\n", worst);
    CHECK(worst < 1e-6);
    cad_curve3_free(&pcurve);
    cad_surface_intersection_free(&result);
    cad_surface_free(&sphere);
    cad_surface_free(&plane);
}

// Part C.3. The marcher has an unusually good oracle available: on every
// pair the analytic table also handles, the two must agree. That is a
// genuine cross-check between a closed form and a numerical walk sharing
// no code at all.
static void TestMarcher(void) {
    const double big = 8.0;
    CadSurface sphere = Sphere(cad_v3(0, 0, 0), 2.0);

    typedef struct AgreementCase {
        const char *name;
        const CadSurface *a;
        const CadSurface *b;
    } AgreementCase;
    CadSurface cutting = BigPlaneSized(cad_v3(0, 0, 0.5), cad_v3(1, 0, 0), cad_v3(0, 1, 0), big);
    CadSurface other = Sphere(cad_v3(3, 0, 0), 2.0);
    const AgreementCase agreement[2] = {
        {"plane/sphere", &cutting, &sphere},
        {"sphere/sphere", &sphere, &other},
    };
    const CadTolerance tolerance = CAD_TOLERANCE_INIT;
    for (int which = 0; which < 2; ++which) {
        const AgreementCase *c = &agreement[which];
        CadSurfaceIntersection exact = CAD_SURFACE_INTERSECTION_INIT;
        CHECK(Analytic(c->a, c->b, &exact));
        CHECK(exact.branches.len == 1);
        CadSurfaceIntersection marched = March(c->a, c->b);
        CHECK(!marched.exact);
        CHECK(marched.kind == CAD_CONTACT_TRANSVERSAL);
        // One curve, not several: a branch split at a seam would show up
        // here as two, which is exactly how the seam bug announced itself.
        CHECK(marched.branches.len == 1);
        CHECK(marched.branches.items[0].closed);
        CHECK(marched.branches.items[0].pcurve_a != NULL);
        CHECK(marched.branches.items[0].pcurve_b != NULL);

        // Same length as the closed form, and every marched point on the
        // closed-form curve.
        const double exact_length = Length(exact.branches.items[0].curve);
        const double marched_length = Length(marched.branches.items[0].curve);
        double worst = 0.0;
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(marched.branches.items[0].curve, &lo, &hi);
        for (int k = 0; k <= 64; ++k) {
            const CadVec3 p = cad_curve3_point(marched.branches.items[0].curve, lo + (hi - lo) * (double)k / 64.0);
            double t = 0.0;
            CadVec3 nearest = cad_v3(0, 0, 0);
            CadVec3 found;
            const bool ok = cad_curve3_closest_point(exact.branches.items[0].curve, p, &t, &found, &tolerance, 64);
            if (ok) nearest = found;
            CHECK(ok);
            worst = Max(worst, cad_v3_length(cad_v3_sub(p, nearest)));
        }
        printf("  marcher vs analytic (%s): length %.6f against %.6f, deviation %.2e\n", c->name, marched_length,
               exact_length, worst);
        CHECK(fabs(marched_length - exact_length) < exact_length * 1e-4);
        CHECK(worst < 1e-5);
        cad_surface_intersection_free(&marched);
        cad_surface_intersection_free(&exact);
    }

    // A pair with no closed form at all: two cylinders crossing at right
    // angles. Nothing to compare against, so the defining property is
    // checked instead -- every point on both surfaces -- along with the
    // branch count, which is two closed curves for a rod passing through
    // a rod.
    {
        CadSurface upright = cad_cylinder_surface_make(cad_v3(0, 0, -4), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 1.5, 0.0,
                                                       CAD_TWO_PI, 0.0, 8.0);
        CadSurface across = cad_cylinder_surface_make(cad_v3(-4, 0, 0), cad_v3(0, 1, 0), cad_v3(1, 0, 0), 1.0, 0.0,
                                                      CAD_TWO_PI, 0.0, 8.0);
        CadSurfaceIntersection declined = CAD_SURFACE_INTERSECTION_INIT;
        CHECK(!Analytic(&upright, &across, &declined));
        CadSurfaceIntersection marched = General(&upright, &across);
        CHECK(marched.kind == CAD_CONTACT_TRANSVERSAL);
        CHECK(marched.branches.len == 2);
        double worst = 0.0;
        for (size_t b = 0; b < marched.branches.len; ++b) {
            const CadIntersectionBranch *branch = &marched.branches.items[b];
            CHECK(branch->closed);
            double lo = 0.0;
            double hi = 0.0;
            cad_curve3_domain(branch->curve, &lo, &hi);
            for (int k = 0; k <= 64; ++k) {
                const CadVec3 p = cad_curve3_point(branch->curve, lo + (hi - lo) * (double)k / 64.0);
                double u = 0.0;
                double v = 0.0;
                CadVec3 on_a = cad_v3(0, 0, 0);
                CadVec3 on_b = cad_v3(0, 0, 0);
                SurfaceClosest(&upright, p, &u, &v, &on_a);
                SurfaceClosest(&across, p, &u, &v, &on_b);
                worst = Max(worst, Max(cad_v3_length(cad_v3_sub(p, on_a)), cad_v3_length(cad_v3_sub(p, on_b))));
            }
        }
        printf("  marcher, two crossing cylinders: 2 closed branches, worst off-surface %.2e\n", worst);
        CHECK(worst < 1e-5);
        cad_surface_intersection_free(&marched);
        cad_surface_intersection_free(&declined);
        cad_surface_free(&across);
        cad_surface_free(&upright);
    }

    // A cylinder through a sphere gives two closed rims, one at each end.
    {
        CadSurface bore = cad_cylinder_surface_make(cad_v3(0.5, 0, -4), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 1.0, 0.0,
                                                    CAD_TWO_PI, 0.0, 8.0);
        CadSurfaceIntersection marched = March(&sphere, &bore);
        CHECK(marched.branches.len == 2);
        for (size_t b = 0; b < marched.branches.len; ++b) CHECK(marched.branches.items[b].closed);
        cad_surface_intersection_free(&marched);
        cad_surface_free(&bore);
    }

    // A tangential contact is reported as Tangent, not as "no
    // intersection". The surfaces genuinely touch -- there are seed
    // points -- and telling a boolean they are disjoint would be worse
    // than telling it the answer is unavailable.
    {
        CadSurface tangent = cad_cylinder_surface_make(cad_v3(1, 0, -4), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 1.0, 0.0,
                                                       CAD_TWO_PI, 0.0, 8.0);
        CadSurfaceIntersection marched = March(&sphere, &tangent);
        CHECK(marched.kind == CAD_CONTACT_TANGENT);
        CHECK(marched.branches.len == 0);
        CHECK(sv_find(str_view(&marched.note), SV_LIT("tangential or singular"), 0) != SV_NPOS);
        printf("  marcher, tangential case: refused with a reason rather than a wrong curve\n");
        cad_surface_intersection_free(&marched);
        cad_surface_free(&tangent);
    }

    // Surfaces that do not meet at all: no seeds, no branches.
    {
        CadSurface far_away = Sphere(cad_v3(50, 0, 0), 1.0);
        CadSurfaceIntersection marched = March(&sphere, &far_away);
        CHECK(marched.kind == CAD_CONTACT_NONE);
        CHECK(marched.branches.len == 0);
        cad_surface_intersection_free(&marched);
        cad_surface_free(&far_away);
    }
    cad_surface_free(&other);
    cad_surface_free(&cutting);
    cad_surface_free(&sphere);
}

static bool BuildPCurves(CadModel *model) {
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    Str error = STR_INIT;
    const bool ok = cad_build_all_pcurves(model, &options, &error);
    str_free(&error);
    return ok;
}

static CadPointClass Classify(const CadModel *model, CadEntityId body, CadVec3 point) {
    const CadClassifyOptions options = CAD_CLASSIFY_OPTIONS_INIT;
    return cad_classify_point(model, body, point, &options);
}

static CadRayHits CastRay(const CadModel *model, CadEntityId body, CadVec3 origin, CadVec3 direction) {
    const CadClassifyOptions options = CAD_CLASSIFY_OPTIONS_INIT;
    CadRayHits hits = {NULL, 0, 0};
    cad_cast_ray(model, body, origin, direction, &options, &hits);
    return hits;
}

// The classification third of C.4.
static void TestClassification(void) {
    typedef struct Case {
        const char *name;
        CadVec3 inside;
        CadVec3 outside;
        CadVec3 boundary;
    } Case;
    for (int which = 0; which < 4; ++which) {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        Case c;
        memset(&c, 0, sizeof c);
        switch (which) {
            case 0: {
                CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(2, 3, 4), &model, &body));
                const Case box = {"box", {1, 1.5, 2}, {5, 5, 5}, {1, 1.5, 0}};
                c = box;
                break;
            }
            case 1: {
                CHECK(cad_make_cylinder(cad_v3(0, 0, 0), cad_v3(0, 0, 1), 1.5, 4.0, &model, &body));
                const Case cylinder = {"cylinder", {0.3, 0.2, 2.0}, {5, 0, 2}, {1.5, 0, 2.0}};
                c = cylinder;
                break;
            }
            case 2: {
                CHECK(cad_make_sphere(cad_v3(0, 0, 0), 2.0, &model, &body));
                const Case sphere = {"sphere", {0.4, -0.3, 0.2}, {5, 0, 0}, {0, 0, 2.0}};
                c = sphere;
                break;
            }
            default: {
                CHECK(cad_make_torus(cad_v3(0, 0, 0), cad_v3(0, 0, 1), 3.0, 1.0, &model, &body));
                // Inside the tube; outside is on the axis, which is the
                // case a naive "inside the bounding box" test gets wrong.
                const Case torus = {"torus", {3.0, 0.0, 0.5}, {0, 0, 0}, {4.0, 0, 0}};
                c = torus;
                break;
            }
        }
        CHECK(BuildPCurves(&model));

        CHECK(Classify(&model, body, c.inside) == CAD_POINT_INSIDE);
        CHECK(Classify(&model, body, c.outside) == CAD_POINT_OUTSIDE);
        CHECK(Classify(&model, body, c.boundary) == CAD_POINT_BOUNDARY);
        printf("  classification: %-9s inside/outside/boundary all correct\n", c.name);
        cad_model_free(&model);
    }

    // A ray from well outside a convex solid must cross its boundary an
    // even number of times, and from inside an odd number -- the property
    // the parity argument rests on.
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(2, 2, 2), &model, &body));
        CHECK(BuildPCurves(&model));
        CadRayHits from_outside = CastRay(&model, body, cad_v3(-5, 1.0, 1.0), cad_v3(1, 0, 0));
        CHECK(from_outside.len == 2);
        CHECK(from_outside.items[0].distance < from_outside.items[1].distance);
        // The first hit's outward normal opposes the ray; the second
        // agrees with it. That is what entering and leaving mean.
        CHECK(cad_v3_dot(from_outside.items[0].normal, cad_v3(1, 0, 0)) < 0.0);
        CHECK(cad_v3_dot(from_outside.items[1].normal, cad_v3(1, 0, 0)) > 0.0);
        CadRayHits from_inside = CastRay(&model, body, cad_v3(1.0, 1.0, 1.0), cad_v3(1, 0, 0));
        CHECK(from_inside.len == 1);
        free(from_inside.items);
        free(from_outside.items);
        cad_model_free(&model);
    }

    // Randomised: for a sphere, the analytic answer is known for every
    // point, so classification can be checked exhaustively rather than at
    // a handful of places.
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        const double radius = 2.0;
        CHECK(cad_make_sphere(cad_v3(0.5, -0.25, 0.75), radius, &model, &body));
        CHECK(BuildPCurves(&model));
        Mt19937 rng;
        mt19937_seed(&rng, 424242u);
        int agreed = 0;
        int tested = 0;
        for (int trial = 0; trial < 120; ++trial) {
            // Drawn x, y, z in order.
            const double x = mt19937_uniform_real(&rng, -4.0, 4.5);
            const double y = mt19937_uniform_real(&rng, -4.0, 4.5);
            const double z = mt19937_uniform_real(&rng, -4.0, 4.5);
            const CadVec3 p = cad_v3(x, y, z);
            const double distance = cad_v3_length(cad_v3_sub(p, cad_v3(0.5, -0.25, 0.75)));
            // Skip points near the surface: those are the Boundary case,
            // which the analytic comparison does not cover.
            if (fabs(distance - radius) < 0.05) continue;
            ++tested;
            const CadPointClass classified = Classify(&model, body, p);
            const CadPointClass expected = (distance < radius) ? CAD_POINT_INSIDE : CAD_POINT_OUTSIDE;
            if (classified == expected) {
                ++agreed;
            } else {
                printf("    MISMATCH at (%.4f, %.4f, %.4f), |d-r| = %.4f, got %d want %d\n", p.x, p.y, p.z,
                       distance - radius, (int)classified, (int)expected);
            }
        }
        printf("  classification: %d of %d random points against the analytic sphere\n", agreed, tested);
        CHECK(tested > 100);
        CHECK(agreed == tested);
        cad_model_free(&model);
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestCurveCurve();
    TestCurveSurface();
    TestAnalyticTable();
    TestPCurveOnSurface();
    TestMarcher();
    TestClassification();
    printf("cad_intersect_test passed (%d checks)\n", g_checks);
    return 0;
}
