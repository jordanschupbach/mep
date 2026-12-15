// Windowless coverage for cad_mass.h (plans/CAD_FEM_PLAN.md Part A.6).
//
// Every check is against a closed-form value from elementary mechanics --
// a sphere's 2/5 m r^2, a cylinder's 1/2 m r^2 about its axis, a torus's
// 2 pi^2 R r^2 volume. That is the right oracle for this file: these are
// among the most thoroughly known quantities in physics, and agreement
// with them exercises the divergence-theorem integration, the surface
// derivatives underneath it, the quadrature, the parallel-axis shift and
// the face orientation convention all at once.
//
// Note what a *sign* error in orientation does: it negates the volume.
// So a positive volume of the right magnitude is itself evidence that
// every face's normal was oriented outward correctly.

#include "cad_mass.h"

#include "cad_math.h"
#include "cad_surface.h"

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

static bool NearRelative(double a, double b, double relative) {
    const double fa = fabs(a);
    const double fb = fabs(b);
    const double scale = fa < fb ? fb : fa;
    if (scale < 1e-12) return fabs(a - b) < 1e-12;
    return fabs(a - b) / scale <= relative;
}
static bool NearVec(CadVec3 a, CadVec3 b, double tol) { return cad_v3_length(cad_v3_sub(a, b)) <= tol; }

static CadSurface Sphere(CadVec3 center, double radius) {
    return cad_sphere_surface_make(center, radius, cad_v3(1, 0, 0), cad_v3(0, 0, 1), 0.0, CAD_TWO_PI, -CAD_HALF_PI,
                                   CAD_HALF_PI);
}

// A flat disc, as a cone of half-angle pi/2: S(u,v) = centre +
// v*(cos u * X + sin u * Y), so u is the angle and v the radius. Using
// the cone for this is not a trick -- a disc genuinely is a degenerate
// cone -- and it means the cap surfaces exercise the same code path the
// cone test does.
static CadSurface MakeDisc(CadVec3 center, CadVec3 axis, double radius) {
    const CadVec3 x_axis =
        cad_v3_length_squared(cad_v3_cross(cad_v3(1, 0, 0), axis)) > 1e-9 ? cad_v3(1, 0, 0) : cad_v3(0, 1, 0);
    return cad_cone_surface_make(center, x_axis, axis, CAD_HALF_PI, 0.0, CAD_TWO_PI, 0.0, radius);
}

// Orients a face outward relative to a point known to be inside the
// solid, so the test never has to reason about each surface's own normal
// convention by hand.
static CadMassFace OrientOutward(const CadSurface *surface, CadVec3 interior) {
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    const double u = 0.5 * (u_lo + u_hi);
    const double v = 0.5 * (v_lo + v_hi);
    const CadVec3 point = cad_surface_point(surface, u, v);
    const CadVec3 normal = cad_surface_normal(surface, u, v);
    CadMassFace face;
    face.surface = surface;
    face.reversed = cad_v3_dot(normal, cad_v3_sub(point, interior)) < 0.0;
    return face;
}

static void TestBox(void) {
    // A box from six planes, deliberately not centred at the origin so
    // the centroid and the parallel-axis shift are both exercised.
    const double a = 2.0, b = 3.0, c = 4.0;
    const CadVec3 min_corner = cad_v3(1.0, -2.0, 0.5);
    const CadVec3 center = cad_v3_add(min_corner, cad_v3_scale(cad_v3(a, b, c), 0.5));

    CadSurface owned[6];
    // Each face as a plane whose parameter rectangle is exactly the face.
    owned[0] = cad_plane_surface_make(min_corner, cad_v3(0, 1, 0), cad_v3(0, 0, 1), 0.0, b, 0.0, c);  // x = min
    owned[1] = cad_plane_surface_make(cad_v3_add(min_corner, cad_v3(a, 0, 0)), cad_v3(0, 1, 0), cad_v3(0, 0, 1), 0.0,
                                      b, 0.0, c);  // x = max
    owned[2] = cad_plane_surface_make(min_corner, cad_v3(1, 0, 0), cad_v3(0, 0, 1), 0.0, a, 0.0, c);  // y = min
    owned[3] = cad_plane_surface_make(cad_v3_add(min_corner, cad_v3(0, b, 0)), cad_v3(1, 0, 0), cad_v3(0, 0, 1), 0.0,
                                      a, 0.0, c);  // y = max
    owned[4] = cad_plane_surface_make(min_corner, cad_v3(1, 0, 0), cad_v3(0, 1, 0), 0.0, a, 0.0, b);  // z = min
    owned[5] = cad_plane_surface_make(cad_v3_add(min_corner, cad_v3(0, 0, c)), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 0.0,
                                      a, 0.0, b);  // z = max

    CadMassFace faces[6];
    for (size_t i = 0; i < 6; ++i) faces[i] = OrientOutward(&owned[i], center);

    CadMassProperties properties;
    CadMassOptions options = CAD_MASS_OPTIONS_INIT;
    options.density = 2.5;
    CHECK(cad_compute_mass_properties(faces, 6, &properties, &options));

    const double expected_volume = a * b * c;
    printf("  box: volume %.12f (exact %.12f)\n", properties.volume, expected_volume);
    CHECK(NearRelative(properties.volume, expected_volume, 1e-12));
    CHECK(NearRelative(properties.area, 2.0 * (a * b + b * c + c * a), 1e-12));
    CHECK(NearVec(properties.centroid, center, 1e-11));
    CHECK(NearRelative(properties.mass, expected_volume * 2.5, 1e-12));

    // I_xx = m(b^2 + c^2)/12 for a box about its own centroid.
    const double mass = properties.mass;
    CHECK(NearRelative(properties.inertia_centroid.m[0][0], mass * (b * b + c * c) / 12.0, 1e-10));
    CHECK(NearRelative(properties.inertia_centroid.m[1][1], mass * (a * a + c * c) / 12.0, 1e-10));
    CHECK(NearRelative(properties.inertia_centroid.m[2][2], mass * (a * a + b * b) / 12.0, 1e-10));
    // A box aligned with the axes has no products of inertia about its
    // centroid -- but it does about the displaced origin, which is what
    // makes the parallel-axis shift worth checking.
    CHECK(fabs(properties.inertia_centroid.m[0][1]) < 1e-9 * mass);
    CHECK(fabs(properties.inertia_centroid.m[1][2]) < 1e-9 * mass);
    CHECK(fabs(properties.inertia_origin.m[0][1] + mass * center.x * center.y) < 1e-9 * mass);
}

static void TestSphere(void) {
    const double radius = 1.7;
    const CadVec3 center = cad_v3(0.5, -1.0, 2.0);
    const CadSurface sphere = Sphere(center, radius);
    CadMassFace faces[1];
    faces[0] = OrientOutward(&sphere, center);

    CadMassProperties properties;
    CadMassOptions options = CAD_MASS_OPTIONS_INIT;
    options.subdivisions = 12;
    CHECK(cad_compute_mass_properties(faces, 1, &properties, &options));

    const double expected_volume = 4.0 / 3.0 * CAD_PI * radius * radius * radius;
    const double expected_area = 4.0 * CAD_PI * radius * radius;
    printf("  sphere: volume %.12f (exact %.12f), area %.12f (exact %.12f)\n", properties.volume, expected_volume,
           properties.area, expected_area);
    CHECK(NearRelative(properties.volume, expected_volume, 1e-10));
    CHECK(NearRelative(properties.area, expected_area, 1e-10));
    CHECK(NearVec(properties.centroid, center, 1e-9));
    // I = 2/5 m r^2 about every axis through the centre.
    const double expected_inertia = 0.4 * properties.mass * radius * radius;
    for (int i = 0; i < 3; ++i) {
        CHECK(NearRelative(properties.inertia_centroid.m[i][i], expected_inertia, 1e-9));
    }
    // Every principal moment is the same: a sphere is isotropic.
    double principal[3];
    cad_mass_principal_moments(&properties, principal);
    for (int i = 0; i < 3; ++i) CHECK(NearRelative(principal[i], expected_inertia, 1e-8));
}

static void TestCylinder(void) {
    const double radius = 1.25;
    const double height = 3.5;
    const CadVec3 base = cad_v3(0, 0, 0);
    const CadVec3 axis = cad_v3(0, 0, 1);
    const CadVec3 center = cad_v3_add(base, cad_v3_scale(axis, height * 0.5));

    const CadSurface tube = cad_cylinder_surface_make(base, cad_v3(1, 0, 0), axis, radius, 0.0, CAD_TWO_PI, 0.0, height);
    const CadSurface bottom = MakeDisc(base, axis, radius);
    const CadSurface top = MakeDisc(cad_v3_add(base, cad_v3_scale(axis, height)), axis, radius);

    CadMassFace faces[3];
    faces[0] = OrientOutward(&tube, center);
    faces[1] = OrientOutward(&bottom, center);
    faces[2] = OrientOutward(&top, center);

    CadMassProperties properties;
    CadMassOptions options = CAD_MASS_OPTIONS_INIT;
    options.subdivisions = 10;
    CHECK(cad_compute_mass_properties(faces, 3, &properties, &options));

    const double expected_volume = CAD_PI * radius * radius * height;
    const double expected_area = 2.0 * CAD_PI * radius * height + 2.0 * CAD_PI * radius * radius;
    printf("  cylinder: volume %.12f (exact %.12f), area %.12f (exact %.12f)\n", properties.volume, expected_volume,
           properties.area, expected_area);
    CHECK(NearRelative(properties.volume, expected_volume, 1e-10));
    CHECK(NearRelative(properties.area, expected_area, 1e-10));
    CHECK(NearVec(properties.centroid, center, 1e-9));
    const double mass = properties.mass;
    // I_zz = m r^2 / 2 about the axis; I_xx = m (3r^2 + h^2) / 12.
    CHECK(NearRelative(properties.inertia_centroid.m[2][2], 0.5 * mass * radius * radius, 1e-9));
    CHECK(NearRelative(properties.inertia_centroid.m[0][0], mass * (3.0 * radius * radius + height * height) / 12.0,
                       1e-9));
    CHECK(NearRelative(properties.inertia_centroid.m[1][1], mass * (3.0 * radius * radius + height * height) / 12.0,
                       1e-9));
}

static void TestTorus(void) {
    const double major = 3.0;
    const double minor = 0.8;
    const CadSurface torus = cad_torus_surface_make(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 0, 1), major, minor,
                                                    0.0, CAD_TWO_PI, 0.0, CAD_TWO_PI);
    CadMassFace faces[1];
    // A torus has no interior point on its axis, so orientation is set
    // from a point inside the tube instead.
    faces[0] = OrientOutward(&torus, cad_v3(-major, 0, 0));

    CadMassProperties properties;
    CadMassOptions options = CAD_MASS_OPTIONS_INIT;
    options.subdivisions = 16;
    CHECK(cad_compute_mass_properties(faces, 1, &properties, &options));

    const double expected_volume = 2.0 * CAD_PI * CAD_PI * major * minor * minor;
    const double expected_area = 4.0 * CAD_PI * CAD_PI * major * minor;
    printf("  torus: volume %.12f (exact %.12f), area %.12f (exact %.12f)\n", properties.volume, expected_volume,
           properties.area, expected_area);
    CHECK(NearRelative(properties.volume, expected_volume, 1e-9));
    CHECK(NearRelative(properties.area, expected_area, 1e-9));
    CHECK(NearVec(properties.centroid, cad_v3(0, 0, 0), 1e-8));
    const double mass = properties.mass;
    // I_zz = m(R^2 + 3r^2/4) about the symmetry axis, and
    // I_xx = I_yy = m(4R^2 + 5r^2)/8 about a diameter.
    CHECK(NearRelative(properties.inertia_centroid.m[2][2], mass * (major * major + 0.75 * minor * minor), 1e-8));
    CHECK(NearRelative(properties.inertia_centroid.m[0][0], mass * (4.0 * major * major + 5.0 * minor * minor) / 8.0,
                       1e-8));
}

// Orientation is load-bearing: reversing every face must negate the
// volume exactly, which is the property the boolean checks in Part C.5
// will depend on.
static void TestOrientation(void) {
    const CadSurface sphere = Sphere(cad_v3(0, 0, 0), 1.0);
    CadMassFace outward;
    outward.surface = &sphere;
    outward.reversed = false;
    CadMassFace inward = outward;
    inward.reversed = true;

    CadMassProperties a;
    CadMassProperties b;
    CadMassOptions options = CAD_MASS_OPTIONS_INIT;
    options.subdivisions = 10;
    CHECK(cad_compute_mass_properties(&outward, 1, &a, &options));
    CHECK(cad_compute_mass_properties(&inward, 1, &b, &options));
    CHECK(NearRelative(a.volume, -b.volume, 1e-12));
    CHECK(a.volume > 0.0);
    // Area is unsigned, so it is unaffected.
    CHECK(NearRelative(a.area, b.area, 1e-12));

    // A null face is rejected rather than silently skipped.
    CadMassFace null_face;
    null_face.surface = NULL;
    null_face.reversed = false;
    CadMassProperties unused;
    CHECK(!cad_compute_mass_properties(&null_face, 1, &unused, &options));
}

// Convergence: refining the quadrature must approach the exact value, and
// a planar solid must already be exact at the coarsest setting because
// its integrand is a polynomial the Gauss rule integrates exactly.
static void TestConvergence(void) {
    const double radius = 1.0;
    const CadSurface sphere = Sphere(cad_v3(0, 0, 0), radius);
    CadMassFace faces[1];
    faces[0].surface = &sphere;
    faces[0].reversed = false;
    const double exact = 4.0 / 3.0 * CAD_PI;
    double previous_error = 1e30;
    const int levels[4] = {1, 2, 4, 8};
    for (size_t li = 0; li < 4; ++li) {
        const int subdivisions = levels[li];
        CadMassOptions options = CAD_MASS_OPTIONS_INIT;
        options.subdivisions = subdivisions;
        options.quadrature_order = 4;
        CadMassProperties properties;
        CHECK(cad_compute_mass_properties(faces, 1, &properties, &options));
        const double error = fabs(properties.volume - exact);
        printf("  sphere volume at %2d subdivisions: error %.3e\n", subdivisions, error);
        CHECK(error < previous_error);
        previous_error = error;
    }
    CHECK(previous_error < 1e-10);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestBox();
    TestSphere();
    TestCylinder();
    TestTorus();
    TestOrientation();
    TestConvergence();
    printf("cad_mass_test passed (%d checks)\n", g_checks);
    return 0;
}
