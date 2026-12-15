// Windowless coverage for cad_surface.h (plans/CAD_FEM_PLAN.md Parts
// A.1, A.3, A.4 and A.5).
//
// The strongest checks here are the cross-validations. A cylinder can be
// built four ways -- as a cylinder surface, by extruding a circle, by
// revolving a line, and as the NURBS any of those converts to -- and all
// four must agree. Those paths share almost no code: the analytic one is
// trigonometry, the extrusion defers to a curve, the revolution goes
// through the A8.1 control-point construction, and the NURBS through the
// tensor-product de Boor evaluation. Agreement between them is far more
// convincing than any of them matching a value typed into this file.
//
// Curvatures are checked against closed-form values (1/r^2 for a sphere,
// zero Gaussian for a cylinder, cos(v)/(r(R + r cos v)) for a torus),
// which exercises the second fundamental form -- and with it the second
// derivatives, where an error is otherwise invisible.

#include "cad_surface.h"

#include "cad_curve.h"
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

static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }
static bool NearVec(CadVec3 a, CadVec3 b, double tol) { return cad_v3_length(cad_v3_sub(a, b)) <= tol; }
static double MaxD(double a, double b) { return a < b ? b : a; }
static double MinD(double a, double b) { return b < a ? b : a; }

// A surface that owns nothing: the safe starting value for any
// CadSurface a call will overwrite or free.
static CadSurface EmptySurface(void) {
    return cad_plane_surface_make(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), -1.0, 1.0, -1.0, 1.0);
}
// A deep copy into a fresh surface (cad_surface_copy assigns, so its
// destination must already hold a surface).
static CadSurface Clone(const CadSurface *src) {
    CadSurface out = EmptySurface();
    cad_surface_copy(&out, src);
    return out;
}
static CadSurface *NewClone(const CadSurface *src) {
    CadSurface *out = (CadSurface *)malloc(sizeof *out);
    if (out == NULL) abort();
    *out = Clone(src);
    return out;
}

// The defaults the C++ wrappers supplied.
static CadSurface Sphere(CadVec3 center, double radius) {
    return cad_sphere_surface_make(center, radius, cad_v3(1, 0, 0), cad_v3(0, 0, 1), 0.0, CAD_TWO_PI, -CAD_HALF_PI,
                                   CAD_HALF_PI);
}
static CadSurface Torus(CadVec3 center, CadVec3 x_axis, CadVec3 axis, double major, double minor) {
    return cad_torus_surface_make(center, x_axis, axis, major, minor, 0.0, CAD_TWO_PI, 0.0, CAD_TWO_PI);
}
static CadCurve3 Circle(CadVec3 center, CadVec3 x_axis, CadVec3 y_axis, double radius, double start, double end) {
    return cad_circle3_make(center, x_axis, y_axis, radius, start, end);
}
static bool IsClosedU(const CadSurface *s) {
    const CadTolerance t = cad_tolerance_default();
    return cad_surface_is_closed_u(s, &t);
}
static bool IsClosedV(const CadSurface *s) {
    const CadTolerance t = cad_tolerance_default();
    return cad_surface_is_closed_v(s, &t);
}
static double Area(const CadSurface *s) { return cad_surface_area(s, 1e-8); }
static bool ClosestPoint(const CadSurface *s, CadVec3 point, double *out_u, double *out_v, CadVec3 *out_point) {
    const CadTolerance t = cad_tolerance_default();
    return cad_surface_closest_point(s, point, out_u, out_v, out_point, &t, 24);
}
static bool ContainsPoint(const CadSurface *s, CadVec3 point) {
    const CadTolerance t = cad_tolerance_default();
    return cad_surface_contains_point(s, point, NULL, NULL, &t);
}
static CadVec3 Pt(const CadSurface *s, double u, double v) { return cad_surface_point(s, u, v); }

// Every analytic derivative against central differences. The single most
// productive check for this file: the derivative formulas are written by
// hand per surface and a sign slip in one of them is otherwise silent.
static void CheckDerivativesAgainstFiniteDifferences(const CadSurface *surface, const char *name) {
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    double worst_first = 0.0;
    double worst_second = 0.0;
    for (int i = 1; i < 6; ++i) {
        for (int j = 1; j < 6; ++j) {
            const double u = u_lo + (u_hi - u_lo) * (double)i / 6.0;
            const double v = v_lo + (v_hi - v_lo) * (double)j / 6.0;
            const double hu = (u_hi - u_lo) * 1e-5;
            const double hv = (v_hi - v_lo) * 1e-5;
            // ders[k][l] is flat.items[k * 3 + l].
            CadVec3s ders = {NULL, 0, 0};
            cad_surface_derivatives(surface, u, v, 2, &ders);
            CHECK(NearVec(ders.items[0], Pt(surface, u, v), 1e-12));

            const CadVec3 du = cad_v3_div(cad_v3_sub(Pt(surface, u + hu, v), Pt(surface, u - hu, v)), 2.0 * hu);
            const CadVec3 dv = cad_v3_div(cad_v3_sub(Pt(surface, u, v + hv), Pt(surface, u, v - hv)), 2.0 * hv);
            worst_first = MaxD(worst_first, cad_v3_length(cad_v3_sub(ders.items[3], du)) / (1.0 + cad_v3_length(du)));
            worst_first = MaxD(worst_first, cad_v3_length(cad_v3_sub(ders.items[1], dv)) / (1.0 + cad_v3_length(dv)));

            const CadVec3 duu = cad_v3_div(
                cad_v3_add(cad_v3_sub(Pt(surface, u + hu, v), cad_v3_scale(Pt(surface, u, v), 2.0)),
                           Pt(surface, u - hu, v)),
                hu * hu);
            const CadVec3 dvv = cad_v3_div(
                cad_v3_add(cad_v3_sub(Pt(surface, u, v + hv), cad_v3_scale(Pt(surface, u, v), 2.0)),
                           Pt(surface, u, v - hv)),
                hv * hv);
            const CadVec3 duv = cad_v3_div(
                cad_v3_add(cad_v3_sub(cad_v3_sub(Pt(surface, u + hu, v + hv), Pt(surface, u + hu, v - hv)),
                                      Pt(surface, u - hu, v + hv)),
                           Pt(surface, u - hu, v - hv)),
                4.0 * hu * hv);
            worst_second =
                MaxD(worst_second, cad_v3_length(cad_v3_sub(ders.items[6], duu)) / (1.0 + cad_v3_length(duu)));
            worst_second =
                MaxD(worst_second, cad_v3_length(cad_v3_sub(ders.items[2], dvv)) / (1.0 + cad_v3_length(dvv)));
            worst_second =
                MaxD(worst_second, cad_v3_length(cad_v3_sub(ders.items[4], duv)) / (1.0 + cad_v3_length(duv)));
            array_free(&ders);
        }
    }
    printf("  %-22s derivatives vs finite differences: first %.2e, second %.2e\n", name, worst_first, worst_second);
    CHECK(worst_first < 1e-7);
    CHECK(worst_second < 1e-3);
}

// One-sided Hausdorff distance from a surface's own NURBS form back to
// the surface. As with curves, the parameterization inside a span is not
// preserved, so the point set is what is compared.
static double WorstNurbsDisagreement(const CadSurface *surface) {
    int degree_u = 0, degree_v = 0, count_u = 0, count_v = 0;
    CadDoubles knots_u = CAD_DOUBLES_INIT;
    CadDoubles knots_v = CAD_DOUBLES_INIT;
    CadVec4s control = {NULL, 0, 0};
    double result = 0.0;
    if (!cad_surface_to_nurbs(surface, &degree_u, &degree_v, &knots_u, &knots_v, &control, &count_u, &count_v)) {
        result = 1e30;
    } else {
        CadSurface nurbs = EmptySurface();
        Str error = STR_INIT;
        if (!cad_nurbs_surface_create(degree_u, degree_v, knots_u.items, knots_u.len, knots_v.items, knots_v.len,
                                      control.items, control.len, count_u, count_v, &nurbs, &error)) {
            fprintf(stderr, "  NURBS creation failed: %s\n", str_cstr(&error));
            result = 1e30;
        } else {
            double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
            cad_surface_domain(&nurbs, &u_lo, &u_hi, &v_lo, &v_hi);
            double worst = 0.0;
            for (int i = 0; i <= 20 && worst < 1e30; ++i) {
                for (int j = 0; j <= 20; ++j) {
                    const double u = u_lo + (u_hi - u_lo) * (double)i / 20.0;
                    const double v = v_lo + (v_hi - v_lo) * (double)j / 20.0;
                    const CadVec3 on_nurbs = Pt(&nurbs, u, v);
                    double su = 0.0;
                    double sv = 0.0;
                    CadVec3 nearest = cad_v3(0, 0, 0);
                    if (!ClosestPoint(surface, on_nurbs, &su, &sv, &nearest)) {
                        worst = 1e30;
                        break;
                    }
                    worst = MaxD(worst, cad_v3_length(cad_v3_sub(on_nurbs, nearest)));
                }
            }
            result = worst;
        }
        cad_surface_free(&nurbs);
        str_free(&error);
    }
    array_free(&knots_u);
    array_free(&knots_v);
    array_free(&control);
    return result;
}

static void TestPlane(void) {
    const CadSurface plane =
        cad_plane_surface_make(cad_v3(1, 2, 3), cad_v3(1, 0, 0), cad_v3(0, 1, 0), -2.0, 3.0, -1.0, 4.0);
    CHECK(NearVec(Pt(&plane, 0, 0), cad_v3(1, 2, 3), 1e-14));
    CHECK(NearVec(Pt(&plane, 2, -1), cad_v3(3, 1, 3), 1e-14));
    CHECK(NearVec(cad_v3_cross(plane.as.plane.x_axis, plane.as.plane.y_axis), cad_v3(0, 0, 1), 1e-14));
    CHECK(NearVec(cad_surface_normal(&plane, 1.0, 1.0), cad_v3(0, 0, 1), 1e-14));
    CHECK(Near(cad_plane_surface_signed_distance(&plane, cad_v3(0, 0, 8)), 5.0, 1e-13));
    CHECK(Near(Area(&plane), 5.0 * 5.0, 1e-10));
    // A plane is flat in every sense.
    CHECK(Near(cad_surface_gaussian_curvature(&plane, 0.5, 0.5), 0.0, 1e-10));
    CHECK(Near(cad_surface_mean_curvature(&plane, 0.5, 0.5), 0.0, 1e-10));
    // The metric of an orthonormal plane parameterization is the identity.
    double e = 0.0, f = 0.0, g = 0.0;
    cad_surface_first_fundamental_form(&plane, 0.3, -0.2, &e, &f, &g);
    CHECK(Near(e, 1.0, 1e-13) && Near(f, 0.0, 1e-13) && Near(g, 1.0, 1e-13));
    CheckDerivativesAgainstFiniteDifferences(&plane, "plane");
    CHECK(WorstNurbsDisagreement(&plane) < 1e-12);
    CHECK(!IsClosedU(&plane) && !IsClosedV(&plane));
}

static void TestCylinder(void) {
    const double radius = 2.0;
    const double height = 5.0;
    const CadSurface cylinder =
        cad_cylinder_surface_make(cad_v3(1, -1, 0), cad_v3(1, 0, 0), cad_v3(0, 0, 1), radius, 0.0, CAD_TWO_PI, 0.0,
                                  height);
    // Every point is at the radius from the axis.
    for (int i = 0; i <= 20; ++i) {
        for (int j = 0; j <= 5; ++j) {
            const double u = CAD_TWO_PI * (double)i / 20.0;
            const double v = height * (double)j / 5.0;
            const CadVec3 p = Pt(&cylinder, u, v);
            const CadVec3 radial = cad_v3_sub(p, cad_v3_add(cad_v3(1, -1, 0), cad_v3_scale(cad_v3(0, 0, 1), v)));
            CHECK(Near(cad_v3_length(radial), radius, 1e-13));
            // The normal is radial and outward.
            CHECK(NearVec(cad_surface_normal(&cylinder, u, v), cad_v3_normalized(radial), 1e-11));
        }
    }
    // A cylinder is developable: zero Gaussian curvature, mean curvature
    // 1/(2r) in magnitude.
    CHECK(Near(cad_surface_gaussian_curvature(&cylinder, 1.0, 2.0), 0.0, 1e-9));
    CHECK(Near(fabs(cad_surface_mean_curvature(&cylinder, 1.0, 2.0)), 1.0 / (2.0 * radius), 1e-9));
    CHECK(Near(Area(&cylinder), CAD_TWO_PI * radius * height, 1e-9));
    CHECK(IsClosedU(&cylinder) && !IsClosedV(&cylinder));
    CheckDerivativesAgainstFiniteDifferences(&cylinder, "cylinder");
    const double disagreement = WorstNurbsDisagreement(&cylinder);
    printf("  cylinder vs its NURBS form: %.3e\n", disagreement);
    CHECK(disagreement < 1e-12);

    const CadBox3 box = cad_surface_bounds(&cylinder);
    CHECK(Near(box.x.lo, -1.0, 1e-12) && Near(box.x.hi, 3.0, 1e-12));
    CHECK(Near(box.z.lo, 0.0, 1e-12) && Near(box.z.hi, height, 1e-12));
}

static void TestSphere(void) {
    const double radius = 3.0;
    const CadVec3 center = cad_v3(1, 2, -1);
    const CadSurface sphere = Sphere(center, radius);
    for (int i = 0; i <= 16; ++i) {
        for (int j = 1; j < 16; ++j) {
            const double u = CAD_TWO_PI * (double)i / 16.0;
            const double v = -CAD_HALF_PI + CAD_PI * (double)j / 16.0;
            const CadVec3 p = Pt(&sphere, u, v);
            CHECK(Near(cad_v3_length(cad_v3_sub(p, center)), radius, 1e-12));
            CHECK(NearVec(cad_surface_normal(&sphere, u, v), cad_v3_normalized(cad_v3_sub(p, center)), 1e-10));
            // K = 1/r^2 and |H| = 1/r everywhere on a sphere.
            CHECK(Near(cad_surface_gaussian_curvature(&sphere, u, v), 1.0 / (radius * radius), 1e-8));
            CHECK(Near(fabs(cad_surface_mean_curvature(&sphere, u, v)), 1.0 / radius, 1e-8));
            // Both principal curvatures equal 1/r: every point is umbilic.
            double k1 = 0.0;
            double k2 = 0.0;
            cad_surface_principal_curvatures(&sphere, u, v, &k1, &k2);
            CHECK(Near(fabs(k1), 1.0 / radius, 1e-7));
            CHECK(Near(fabs(k2), 1.0 / radius, 1e-7));
        }
    }
    CHECK(Near(Area(&sphere), 4.0 * CAD_PI * radius * radius, 1e-9));
    CheckDerivativesAgainstFiniteDifferences(&sphere, "sphere");
    const double disagreement = WorstNurbsDisagreement(&sphere);
    printf("  sphere vs its NURBS form: %.3e\n", disagreement);
    CHECK(disagreement < 1e-11);
    const CadBox3 box = cad_surface_bounds(&sphere);
    CHECK(Near(box.x.lo, center.x - radius, 1e-12) && Near(box.x.hi, center.x + radius, 1e-12));
}

static void TestCone(void) {
    const CadSurface cone =
        cad_cone_surface_make(cad_v3(0, 0, 4), cad_v3(1, 0, 0), cad_v3(0, 0, -1), 0.4, 0.0, CAD_TWO_PI, 0.5, 4.0);
    // A cone is developable, like a cylinder.
    CHECK(Near(cad_surface_gaussian_curvature(&cone, 1.0, 2.0), 0.0, 1e-8));
    // Points lie on the cone: the angle from the axis is the half angle.
    for (int i = 0; i <= 8; ++i) {
        for (int j = 1; j <= 4; ++j) {
            const double u = CAD_TWO_PI * (double)i / 8.0;
            const double v = 0.5 + 3.5 * (double)j / 4.0;
            const CadVec3 from_apex = cad_v3_sub(Pt(&cone, u, v), cad_v3(0, 0, 4));
            const double along = cad_v3_dot(from_apex, cad_v3(0, 0, -1));
            const double across = cad_v3_length(cad_v3_sub(from_apex, cad_v3_scale(cad_v3(0, 0, -1), along)));
            CHECK(Near(atan2(across, along), 0.4, 1e-12));
            CHECK(Near(cad_v3_length(from_apex), v, 1e-12));
        }
    }
    CheckDerivativesAgainstFiniteDifferences(&cone, "cone");
    const double disagreement = WorstNurbsDisagreement(&cone);
    printf("  cone vs its NURBS form: %.3e\n", disagreement);
    CHECK(disagreement < 1e-11);
}

static void TestTorus(void) {
    const double major = 3.0;
    const double minor = 1.0;
    const CadSurface torus = Torus(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 0, 1), major, minor);
    for (int i = 0; i <= 12; ++i) {
        for (int j = 0; j <= 12; ++j) {
            const double u = CAD_TWO_PI * (double)i / 12.0;
            const double v = CAD_TWO_PI * (double)j / 12.0;
            const CadVec3 p = Pt(&torus, u, v);
            // Distance from the tube's centre circle is the minor radius.
            const CadVec3 in_plane = cad_v3(p.x, p.y, 0.0);
            const CadVec3 tube_center = cad_v3_scale(cad_v3_normalized(in_plane), major);
            CHECK(Near(cad_v3_length(cad_v3_sub(p, tube_center)), minor, 1e-12));
            // The closed-form Gaussian curvature.
            const double expected = cos(v) / (minor * (major + minor * cos(v)));
            CHECK(Near(cad_surface_gaussian_curvature(&torus, u, v), expected, 1e-7));
        }
    }
    CHECK(Near(Area(&torus), 4.0 * CAD_PI * CAD_PI * major * minor, 1e-8));
    CHECK(IsClosedU(&torus) && IsClosedV(&torus));
    CheckDerivativesAgainstFiniteDifferences(&torus, "torus");
    const double disagreement = WorstNurbsDisagreement(&torus);
    printf("  torus vs its NURBS form: %.3e\n", disagreement);
    CHECK(disagreement < 1e-11);
    const CadBox3 box = cad_surface_bounds(&torus);
    CHECK(Near(box.x.hi, major + minor, 1e-12));
    CHECK(Near(box.z.hi, minor, 1e-12));
}

// The cross-validation this file's header describes.
static void TestDerivedSurfacesAgainstAnalytic(void) {
    const double radius = 2.0;
    const double height = 5.0;
    const CadVec3 origin = cad_v3(1, -1, 0);
    const CadVec3 axis = cad_v3(0, 0, 1);
    const CadSurface cylinder =
        cad_cylinder_surface_make(origin, cad_v3(1, 0, 0), axis, radius, 0.0, CAD_TWO_PI, 0.0, height);

    // 1. Extruding a circle gives the same cylinder.
    {
        const CadCurve3 circle = Circle(origin, cad_v3(1, 0, 0), cad_v3(0, 1, 0), radius, 0.0, CAD_TWO_PI);
        CadSurface extrusion =
            cad_extrusion_surface_make(cad_curve3_new_copy(&circle), cad_v3_scale(axis, height), 0.0, 1.0);
        double worst = 0.0;
        for (int i = 0; i <= 24; ++i) {
            for (int j = 0; j <= 8; ++j) {
                const double u = CAD_TWO_PI * (double)i / 24.0;
                const double t = (double)j / 8.0;
                worst = MaxD(worst, cad_v3_length(cad_v3_sub(Pt(&extrusion, u, t), Pt(&cylinder, u, height * t))));
            }
        }
        printf("  extruded circle vs analytic cylinder: %.3e\n", worst);
        CHECK(worst < 1e-13);
        CHECK(IsClosedU(&extrusion) && !IsClosedV(&extrusion));
        CheckDerivativesAgainstFiniteDifferences(&extrusion, "extrusion");
        cad_surface_free(&extrusion);
    }

    // 2. Revolving a line parallel to the axis gives the same cylinder.
    {
        const CadCurve3 line = cad_line3_from_points(cad_v3_add(origin, cad_v3(radius, 0, 0)),
                                                     cad_v3_add(origin, cad_v3(radius, 0, height)));
        CadSurface revolution = cad_revolution_surface_make(cad_curve3_new_copy(&line), origin, axis, 0.0, CAD_TWO_PI);
        double worst = 0.0;
        for (int i = 0; i <= 8; ++i) {
            for (int j = 0; j <= 24; ++j) {
                const double t = (double)i / 8.0;
                const double angle = CAD_TWO_PI * (double)j / 24.0;
                // The revolution's u is the profile parameter, v the angle.
                worst = MaxD(worst,
                             cad_v3_length(cad_v3_sub(Pt(&revolution, t, angle), Pt(&cylinder, angle, height * t))));
            }
        }
        printf("  revolved line vs analytic cylinder:   %.3e\n", worst);
        CHECK(worst < 1e-12);
        CheckDerivativesAgainstFiniteDifferences(&revolution, "revolution");
        // And its NURBS form agrees too -- a third independent path.
        CHECK(WorstNurbsDisagreement(&revolution) < 1e-11);
        cad_surface_free(&revolution);
    }

    // 3. Revolving a meridian arc gives a sphere.
    {
        const CadVec3 center = cad_v3(1, 2, -1);
        const double sphere_radius = 3.0;
        const CadSurface sphere = Sphere(center, sphere_radius);
        // The meridian in the XZ plane, from the south pole to the north.
        const CadCurve3 meridian =
            Circle(center, cad_v3(0, 0, 1), cad_v3(1, 0, 0), sphere_radius, -CAD_HALF_PI, CAD_HALF_PI);
        CadSurface revolution =
            cad_revolution_surface_make(cad_curve3_new_copy(&meridian), center, cad_v3(0, 0, 1), 0.0, CAD_TWO_PI);
        double worst = 0.0;
        for (int i = 1; i < 12; ++i) {
            for (int j = 0; j <= 16; ++j) {
                // The meridian's parameter is the angle from the pole
                // axis; the sphere's v is latitude. They differ by a
                // quarter turn and a sign, so compare point sets rather
                // than pairing parameters blindly.
                const double t = -CAD_HALF_PI + CAD_PI * (double)i / 12.0;
                const double angle = CAD_TWO_PI * (double)j / 16.0;
                const CadVec3 p = Pt(&revolution, t, angle);
                CHECK(Near(cad_v3_length(cad_v3_sub(p, center)), sphere_radius, 1e-11));
                double su = 0.0;
                double sv = 0.0;
                CadVec3 nearest = cad_v3(0, 0, 0);
                CHECK(ClosestPoint(&sphere, p, &su, &sv, &nearest));
                worst = MaxD(worst, cad_v3_length(cad_v3_sub(p, nearest)));
            }
        }
        printf("  revolved meridian vs analytic sphere: %.3e\n", worst);
        CHECK(worst < 1e-9);
        cad_surface_free(&revolution);
    }

    // 4. A ruled surface between two parallel circles is a cylinder too.
    {
        const CadCurve3 bottom = Circle(origin, cad_v3(1, 0, 0), cad_v3(0, 1, 0), radius, 0.0, CAD_TWO_PI);
        const CadCurve3 top =
            Circle(cad_v3_add(origin, cad_v3_scale(axis, height)), cad_v3(1, 0, 0), cad_v3(0, 1, 0), radius, 0.0,
                   CAD_TWO_PI);
        CadSurface ruled = cad_ruled_surface_make(cad_curve3_new_copy(&bottom), cad_curve3_new_copy(&top));
        double worst = 0.0;
        for (int i = 0; i <= 24; ++i) {
            for (int j = 0; j <= 8; ++j) {
                const double t = (double)i / 24.0;
                const double v = (double)j / 8.0;
                worst = MaxD(worst, cad_v3_length(
                                        cad_v3_sub(Pt(&ruled, t, v), Pt(&cylinder, CAD_TWO_PI * t, height * v))));
            }
        }
        printf("  ruled circles vs analytic cylinder:   %.3e\n", worst);
        CHECK(worst < 1e-12);
        cad_surface_free(&ruled);
    }
}

static void TestOffset(void) {
    // Offsetting a sphere gives a larger sphere -- an exactly known
    // answer, which is what makes it worth testing.
    const double radius = 2.0;
    const double distance = 0.75;
    const CadSurface base = Sphere(cad_v3(1, 0, -2), radius);
    CadSurface offset = cad_offset_surface_make(NewClone(&base), distance);
    for (int i = 0; i <= 8; ++i) {
        for (int j = 1; j < 8; ++j) {
            const double u = CAD_TWO_PI * (double)i / 8.0;
            const double v = -CAD_HALF_PI + CAD_PI * (double)j / 8.0;
            CHECK(Near(cad_v3_length(cad_v3_sub(Pt(&offset, u, v), cad_v3(1, 0, -2))), radius + distance, 1e-11));
        }
    }
    // Offsetting inward past the radius of curvature is degenerate, and
    // the type says so rather than producing a folded surface silently.
    const CadSurface inner_base = Sphere(cad_v3(0, 0, 0), radius);
    CadSurface collapsed = cad_offset_surface_make(NewClone(&inner_base), -radius * 1.5);
    CHECK(cad_offset_surface_is_degenerate_at(&collapsed, 1.0, 0.2));
    const CadSurface ok_base = Sphere(cad_v3(0, 0, 0), radius);
    CadSurface fine = cad_offset_surface_make(NewClone(&ok_base), -radius * 0.5);
    CHECK(!cad_offset_surface_is_degenerate_at(&fine, 1.0, 0.2));
    // An offset of a NURBS is not a NURBS; the type refuses rather than
    // approximating behind the caller's back.
    int a = 0, b = 0, c = 0, d = 0;
    CadDoubles ku = CAD_DOUBLES_INIT;
    CadDoubles kv = CAD_DOUBLES_INIT;
    CadVec4s ctrl = {NULL, 0, 0};
    CHECK(!cad_surface_to_nurbs(&offset, &a, &b, &ku, &kv, &ctrl, &c, &d));
    array_free(&ku);
    array_free(&kv);
    array_free(&ctrl);
    cad_surface_free(&offset);
    cad_surface_free(&collapsed);
    cad_surface_free(&fine);
}

static void TestLoftAndSweep(void) {
    // A loft through three circles of different radii must pass through
    // each of them.
    CadCurve3 owned[3];
    const CadCurve3 *sections[3];
    const double radii[3] = {1.0, 2.0, 0.5};
    for (int i = 0; i < 3; ++i) {
        owned[i] = Circle(cad_v3(0, 0, (double)i * 2.0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), radii[i], 0.0, CAD_TWO_PI);
        sections[i] = &owned[i];
    }
    CadSurface lofted = EmptySurface();
    Str error = STR_INIT;
    CHECK(cad_loft_surface(sections, 3, 2, CAD_PARAMETERIZATION_CHORD_LENGTH, &lofted, &error));
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(&lofted, &u_lo, &u_hi, &v_lo, &v_hi);
    // At v = 0 and v = 1 the surface is the first and last section.
    double worst = 0.0;
    for (int i = 0; i <= 24; ++i) {
        const double t = (double)i / 24.0;
        const double u = u_lo + (u_hi - u_lo) * t;
        const CadVec3 bottom = Pt(&lofted, u, v_lo);
        const CadVec3 top = Pt(&lofted, u, v_hi);
        worst = MaxD(worst, fabs(cad_v3_length(cad_v3(bottom.x, bottom.y, 0.0)) - radii[0]));
        worst = MaxD(worst, fabs(cad_v3_length(cad_v3(top.x, top.y, 0.0)) - radii[2]));
        CHECK(Near(bottom.z, 0.0, 1e-9));
        CHECK(Near(top.z, 4.0, 1e-9));
    }
    printf("  loft through 3 circles: end sections reproduced to %.3e\n", worst);
    CHECK(worst < 1e-9);
    cad_surface_free(&lofted);
    // Sections of differing degree must still loft: a circle is a
    // rational quadratic and a line a polynomial linear, and making them
    // compatible is the whole job.
    {
        const CadCurve3 circle = Circle(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 1.0, 0.0, CAD_TWO_PI);
        const CadCurve3 square_ish = Circle(cad_v3(0, 0, 3), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 2.0, 0.0, CAD_TWO_PI);
        const CadCurve3 *two[2] = {&circle, &square_ish};
        CadSurface simple = EmptySurface();
        CHECK(cad_loft_surface(two, 2, 1, CAD_PARAMETERIZATION_UNIFORM, &simple, &error));
        cad_surface_free(&simple);
    }
    // Too few sections is refused.
    const CadCurve3 *one[1] = {sections[0]};
    CadSurface bad = EmptySurface();
    CHECK(!cad_loft_surface(one, 1, 2, CAD_PARAMETERIZATION_UNIFORM, &bad, &error));
    CHECK(error.len != 0);
    cad_surface_free(&bad);

    // Rotation-minimizing frames: orthonormal, aligned with the tangent,
    // and -- the property that distinguishes them from Frenet -- carrying
    // no twist along a curve with an inflection.
    {
        CadCurve3 spine = cad_line3_from_points(cad_v3(0, 0, 0), cad_v3(1, 0, 0));
        CadVec3 points[11];
        for (int i = 0; i <= 10; ++i) {
            const double t = (double)i / 10.0;
            points[i] = cad_v3(t * 10.0, sin(t * 6.0) * 2.0, cos(t * 3.0));
        }
        CHECK(cad_nurbs_curve3_interpolate(points, 11, 3, CAD_PARAMETERIZATION_CENTRIPETAL, &spine));
        double parameters[201];
        for (int i = 0; i <= 200; ++i) parameters[i] = (double)i / 200.0;
        CadFrames frames = {NULL, 0, 0};
        cad_rotation_minimizing_frames(&spine, parameters, 201, cad_v3(0, 0, 0), &frames);
        CHECK(frames.len == 201);
        double worst_orthonormality = 0.0;
        double worst_tangent = 0.0;
        for (size_t i = 0; i < frames.len; ++i) {
            const CadFrame *frame = &frames.items[i];
            worst_orthonormality = MaxD(worst_orthonormality, fabs(cad_v3_length(frame->normal) - 1.0));
            worst_orthonormality = MaxD(worst_orthonormality, fabs(cad_v3_length(frame->binormal) - 1.0));
            worst_orthonormality = MaxD(worst_orthonormality, fabs(cad_v3_dot(frame->normal, frame->tangent)));
            worst_orthonormality = MaxD(worst_orthonormality, fabs(cad_v3_dot(frame->normal, frame->binormal)));
            worst_tangent = MaxD(worst_tangent, cad_v3_length(cad_v3_sub(frame->tangent,
                                                                         cad_curve3_tangent(&spine, frame->parameter))));
            CHECK(NearVec(frame->origin, cad_curve3_point(&spine, frame->parameter), 1e-12));
        }
        printf("  rotation-minimizing frames: orthonormality %.2e, tangent %.2e\n", worst_orthonormality,
               worst_tangent);
        CHECK(worst_orthonormality < 1e-10);
        CHECK(worst_tangent < 1e-10);
        // The defining property: the normal never rotates about the
        // tangent. Measured as the angle swept between consecutive
        // frames after removing the tangent's own rotation -- for a
        // rotation-minimizing frame this is near zero, while a Frenet
        // frame would swing through pi at an inflection.
        double worst_twist = 0.0;
        for (size_t i = 1; i < frames.len; ++i) {
            const CadVec3 previous = frames.items[i - 1].normal;
            const CadVec3 current = frames.items[i].normal;
            const CadVec3 tangent = frames.items[i].tangent;
            // Project the previous normal into the new frame's plane and
            // measure how far it had to turn.
            const CadVec3 projected =
                cad_v3_normalized(cad_v3_sub(previous, cad_v3_scale(tangent, cad_v3_dot(previous, tangent))));
            const double twist =
                atan2(cad_v3_length(cad_v3_cross(projected, current)), cad_v3_dot(projected, current));
            worst_twist = MaxD(worst_twist, twist);
        }
        printf("  rotation-minimizing frames: worst per-step twist %.3e rad\n", worst_twist);
        CHECK(worst_twist < 1e-3);
        array_free(&frames);
        cad_curve3_free(&spine);
    }

    // A sweep of a circle along a straight spine is a cylinder.
    {
        const CadCurve3 spine = cad_line3_from_points(cad_v3(0, 0, 0), cad_v3(0, 0, 6));
        const CadCurve3 profile = Circle(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 1.5, 0.0, CAD_TWO_PI);
        CadSurface swept = EmptySurface();
        CHECK(cad_sweep_surface(&profile, &spine, 8, &swept, &error));
        double su = 0.0, s_hi = 0.0, sv = 0.0, sv_hi = 0.0;
        cad_surface_domain(&swept, &su, &s_hi, &sv, &sv_hi);
        double worst_radius = 0.0;
        for (int i = 0; i <= 16; ++i) {
            for (int j = 0; j <= 8; ++j) {
                const CadVec3 p =
                    Pt(&swept, su + (s_hi - su) * (double)i / 16.0, sv + (sv_hi - sv) * (double)j / 8.0);
                worst_radius = MaxD(worst_radius, fabs(cad_v3_length(cad_v3(p.x, p.y, 0.0)) - 1.5));
            }
        }
        printf("  swept circle along a straight spine: radius error %.3e\n", worst_radius);
        CHECK(worst_radius < 1e-9);
        cad_surface_free(&swept);
    }
    str_free(&error);
}

static void TestSurfaceClosestPoint(void) {
    CadSurface surfaces[4];
    surfaces[0] = cad_plane_surface_make(cad_v3(0, 0, 1), cad_v3(1, 0, 0), cad_v3(0, 1, 0), -4.0, 4.0, -4.0, 4.0);
    surfaces[1] =
        cad_cylinder_surface_make(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 2.0, 0.0, CAD_TWO_PI, -2.0, 2.0);
    surfaces[2] = Sphere(cad_v3(1, 1, 1), 2.0);
    surfaces[3] = Torus(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 3.0, 1.0);

    Mt19937 rng;
    mt19937_seed(&rng, 9876);
    double worst_excess = 0.0;
    int queries = 0;
    for (size_t si = 0; si < 4; ++si) {
        const CadSurface *surface = &surfaces[si];
        double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
        cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
        for (int trial = 0; trial < 40; ++trial) {
            const double qx = mt19937_uniform_real(&rng, -6.0, 6.0);
            const double qy = mt19937_uniform_real(&rng, -6.0, 6.0);
            const double qz = mt19937_uniform_real(&rng, -6.0, 6.0);
            const CadVec3 query = cad_v3(qx, qy, qz);
            double u = 0.0;
            double v = 0.0;
            CadVec3 on_surface = cad_v3(0, 0, 0);
            CHECK(ClosestPoint(surface, query, &u, &v, &on_surface));
            CHECK(NearVec(on_surface, Pt(surface, u, v), 1e-11));
            // Brute force over a dense grid.
            double truth = 1e30;
            const int samples = 300;
            for (int i = 0; i <= samples; ++i) {
                for (int j = 0; j <= samples; ++j) {
                    const double su = u_lo + (u_hi - u_lo) * (double)i / samples;
                    const double svv = v_lo + (v_hi - v_lo) * (double)j / samples;
                    truth = MinD(truth, cad_v3_length_squared(cad_v3_sub(Pt(surface, su, svv), query)));
                }
            }
            truth = sqrt(truth);
            const double found = cad_v3_length(cad_v3_sub(on_surface, query));
            worst_excess = MaxD(worst_excess, found - truth);
            CHECK(found - truth < 1e-5);
            ++queries;
        }
    }
    printf("  surface point inversion: %d queries, worst excess over brute force %.3e\n", queries, worst_excess);

    // A point exactly on a sphere is found to be on it; the centre is not.
    const CadSurface sphere = Sphere(cad_v3(0, 0, 0), 2.0);
    CHECK(ContainsPoint(&sphere, cad_v3(2, 0, 0)));
    CHECK(ContainsPoint(&sphere, cad_v3(0, 0, 2)));
    CHECK(!ContainsPoint(&sphere, cad_v3(0, 0, 0)));
    CHECK(!ContainsPoint(&sphere, cad_v3(5, 0, 0)));
}

static void TestIsoCurves(void) {
    const CadSurface torus = Torus(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 3.0, 1.0);

    // At a span boundary the NURBS and analytic parameters agree exactly,
    // and the isocurve is the analytic one to machine precision. This is
    // the check that pins the correspondence rather than merely bounding
    // its error.
    for (int fix_u = 0; fix_u < 2; ++fix_u) {
        const double boundary = CAD_HALF_PI;  // a span boundary of the 4-arc construction
        CadCurve3 iso = cad_line3_from_points(cad_v3(0, 0, 0), cad_v3(1, 0, 0));
        CHECK(cad_surface_iso_curve(&torus, fix_u != 0, boundary, &iso));
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(&iso, &lo, &hi);
        double worst = 0.0;
        for (int i = 0; i <= 20; ++i) {
            const double t = lo + (hi - lo) * (double)i / 20.0;
            const CadVec3 on_curve = cad_curve3_point(&iso, t);
            double su = 0.0;
            double sv = 0.0;
            CadVec3 nearest = cad_v3(0, 0, 0);
            CHECK(ClosestPoint(&torus, on_curve, &su, &sv, &nearest));
            const double held = (fix_u != 0) ? su : sv;
            worst = MaxD(worst, fabs(held - boundary));
        }
        printf("  isocurve at a span boundary (%s): parameter error %.2e\n", fix_u != 0 ? "u" : "v", worst);
        CHECK(worst < 1e-7);
        cad_curve3_free(&iso);
    }

    for (int fix_u = 0; fix_u < 2; ++fix_u) {
        const double fixed = 1.1;
        CadCurve3 iso = cad_line3_from_points(cad_v3(0, 0, 0), cad_v3(1, 0, 0));
        CHECK(cad_surface_iso_curve(&torus, fix_u != 0, fixed, &iso));
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(&iso, &lo, &hi);
        // Pairing parameters would be wrong here for the same reason it
        // is wrong for curves: the isocurve comes out of the surface's
        // NURBS form, whose parameterization inside a span differs from
        // the analytic one. What must hold is the geometric property --
        // every point of the isocurve lies on the surface, at the fixed
        // parameter value it was extracted at.
        double worst_off_surface = 0.0;
        double worst_parameter = 0.0;
        for (int i = 0; i <= 40; ++i) {
            const double t = lo + (hi - lo) * (double)i / 40.0;
            const CadVec3 on_curve = cad_curve3_point(&iso, t);
            double su = 0.0;
            double sv = 0.0;
            CadVec3 nearest = cad_v3(0, 0, 0);
            CHECK(ClosestPoint(&torus, on_curve, &su, &sv, &nearest));
            worst_off_surface = MaxD(worst_off_surface, cad_v3_length(cad_v3_sub(on_curve, nearest)));
            const double held = (fix_u != 0) ? su : sv;
            worst_parameter = MaxD(worst_parameter, fabs(held - fixed));
        }
        printf("  isocurve (%s fixed at %.2f): off surface %.2e, parameter drift %.2e\n", fix_u != 0 ? "u" : "v",
               fixed, worst_off_surface, worst_parameter);
        // Exactly on the surface -- the property that matters.
        CHECK(worst_off_surface < 1e-10);
        // The parameter drift is the known NURBS-vs-analytic mismatch
        // inside a span, bounded by roughly 1% of a quarter turn for this
        // construction. Asserting a bound rather than zero, because zero
        // is not achievable and pretending otherwise would be the bug.
        CHECK(worst_parameter < 0.05);
        cad_curve3_free(&iso);
    }
}

// Reflections, which are the one transform that does not simply move a
// surface about.
//
// A surface stored as an axis and one reference direction recovers its
// second direction with a cross product, and a cross product comes out
// the other way round when handedness reverses. So the reflected surface
// traces the same points with its angle running backwards, and its
// trimmed domain has to say so -- otherwise the surface is right as a
// *set* and wrong as a parameterization, which nothing notices until a
// trimmed face asks where its boundary went. That is exactly how it was
// found: Part E.5's mirror pattern produced a filleted block whose
// cylindrical face reported a boundary enclosing no area at all.
//
// A plane keeps both of its axes, so its parameters survive untouched.
// The two behaviours are opposite and both are checked here, because a
// caller correcting for one has to know which it is dealing with.
static void TestReflection(void) {
    const CadVec3 point = cad_v3(1.0, 2.0, -0.5);
    const CadVec3 normal = cad_v3(0.3, -0.8, 0.52);
    const CadVec3 n = cad_v3_normalized(normal);
    const double offset = cad_v3_dot(point, n);
    CadMat4 reflect = cad_mat4_identity();
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const double ni = i == 0 ? n.x : (i == 1 ? n.y : n.z);
            const double nj = j == 0 ? n.x : (j == 1 ? n.y : n.z);
            // Two statements, so the subtraction cannot be contracted into
            // an FMA (which an optimising build then constant-folds fused,
            // moving m[1][1] by an ulp).
            const double twice_ninj = 2.0 * ni * nj;
            reflect.m[i][j] = (i == j ? 1.0 : 0.0) - twice_ninj;
        }
    }
    reflect.m[0][3] = 2.0 * offset * n.x;
    reflect.m[1][3] = 2.0 * offset * n.y;
    reflect.m[2][3] = 2.0 * offset * n.z;
    CHECK(cad_mat4_linear_determinant(&reflect) < 0.0);
    CHECK(Near(cad_mat4_linear_determinant(&reflect), -1.0, 1e-12));

    // A plane's parameters survive a reflection unchanged.
    {
        const CadSurface plane =
            cad_plane_surface_make(cad_v3(1.0, 1.0, 1.0), cad_v3(1.0, 0.0, 0.0), cad_v3(0.0, 1.0, 0.0), -2.0, 3.0,
                                   -1.0, 4.0);
        CadSurface moved = Clone(&plane);
        cad_surface_transform(&moved, &reflect);
        const double us[3] = {-1.5, 0.0, 2.0};
        const double vs[3] = {-0.5, 1.0, 3.5};
        for (size_t ui = 0; ui < 3; ++ui) {
            for (size_t vi = 0; vi < 3; ++vi) {
                const double u = us[ui];
                const double v = vs[vi];
                CHECK(cad_v3_length(cad_v3_sub(Pt(&moved, u, v),
                                               cad_mat4_transform_point(&reflect, Pt(&plane, u, v)))) < 1e-12);
            }
        }
        cad_surface_free(&moved);
    }

    // Everything parameterized by an angle has that angle run backwards,
    // and its domain moves with it.
    typedef struct Case {
        const char *name;
        CadSurface surface;
    } Case;
    Case cases[4];
    cases[0].name = "cylinder";
    cases[0].surface = cad_cylinder_surface_make(cad_v3(0.5, -1.0, 2.0), cad_v3(1.0, 0.0, 0.0),
                                                 cad_v3(0.0, 0.0, 1.0), 2.0, 0.3, 2.1, -1.0, 3.0);
    cases[1].name = "sphere";
    cases[1].surface = cad_sphere_surface_make(cad_v3(-1.0, 0.5, 1.0), 1.75, cad_v3(1.0, 0.0, 0.0),
                                               cad_v3(0.0, 0.0, 1.0), 0.4, 2.6, -0.9, 1.1);
    cases[2].name = "cone";
    cases[2].surface = cad_cone_surface_make(cad_v3(0.0, 0.0, 3.0), cad_v3(1.0, 0.0, 0.0), cad_v3(0.0, 0.0, -1.0),
                                             0.4, 0.2, 2.4, 0.5, 2.5);
    cases[3].name = "torus";
    cases[3].surface = cad_torus_surface_make(cad_v3(1.0, 1.0, 0.0), cad_v3(1.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0),
                                              3.0, 0.75, 0.1, 1.9, -0.7, 2.2);

    for (size_t ci = 0; ci < 4; ++ci) {
        const Case *entry = &cases[ci];
        double u_lo = 0.0;
        double u_hi = 0.0;
        double v_lo = 0.0;
        double v_hi = 0.0;
        cad_surface_domain(&entry->surface, &u_lo, &u_hi, &v_lo, &v_hi);
        CadSurface moved = Clone(&entry->surface);
        cad_surface_transform(&moved, &reflect);
        double mu_lo = 0.0;
        double mu_hi = 0.0;
        double mv_lo = 0.0;
        double mv_hi = 0.0;
        cad_surface_domain(&moved, &mu_lo, &mu_hi, &mv_lo, &mv_hi);
        // The angle runs backwards, so the trimmed range is negated end
        // for end. Everything else is left alone.
        CHECK(Near(mu_lo, -u_hi, 1e-12));
        CHECK(Near(mu_hi, -u_lo, 1e-12));
        CHECK(Near(mv_lo, v_lo, 1e-12));
        CHECK(Near(mv_hi, v_hi, 1e-12));
        // And the negated parameter names the reflected point, which is
        // the statement that makes the domain above correct rather than
        // merely consistent.
        double worst = 0.0;
        for (int i = 0; i <= 6; ++i) {
            for (int j = 0; j <= 6; ++j) {
                const double u = u_lo + (u_hi - u_lo) * (double)i / 6.0;
                const double v = v_lo + (v_hi - v_lo) * (double)j / 6.0;
                const CadVec3 expected = cad_mat4_transform_point(&reflect, Pt(&entry->surface, u, v));
                worst = MaxD(worst, cad_v3_length(cad_v3_sub(Pt(&moved, -u, v), expected)));
            }
        }
        printf("  %-9s reflected: worst point error %.3e over its domain\n", entry->name, worst);
        CHECK(worst < 1e-12);
        // And the reported bounds actually cover it. An axis-aligned box
        // does not survive a reflection about a slanted plane as the same
        // box, so this asks the only thing that is true of it: that the
        // surface is inside what it claims.
        const CadBox3 after = cad_surface_bounds(&moved);
        CHECK(!cad_box3_is_empty(&after));
        for (int i = 0; i <= 6; ++i) {
            for (int j = 0; j <= 6; ++j) {
                const double u = mu_lo + (mu_hi - mu_lo) * (double)i / 6.0;
                const double v = mv_lo + (mv_hi - mv_lo) * (double)j / 6.0;
                const CadVec3 p = Pt(&moved, u, v);
                CHECK(p.x >= after.x.lo - 1e-9 && p.x <= after.x.hi + 1e-9);
                CHECK(p.y >= after.y.lo - 1e-9 && p.y <= after.y.hi + 1e-9);
                CHECK(p.z >= after.z.lo - 1e-9 && p.z <= after.z.hi + 1e-9);
            }
        }
        cad_surface_free(&moved);
    }
    printf("reflection: a plane keeps its parameters, an angle reverses, domains follow\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestPlane();
    TestCylinder();
    TestSphere();
    TestCone();
    TestTorus();
    TestReflection();
    TestDerivedSurfacesAgainstAnalytic();
    TestOffset();
    TestLoftAndSweep();
    TestSurfaceClosestPoint();
    TestIsoCurves();
    printf("cad_surface_test passed (%d checks)\n", g_checks);
    return 0;
}
