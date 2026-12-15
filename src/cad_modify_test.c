// Windowless coverage for cad_modify.h (plans/CAD_FEM_PLAN.md Part E.4).
//
// EVERY ANSWER HERE IS EXACT, and that is the reason this part is
// restricted to planar faces before anything else. A polyhedron
// tessellates without approximation, so a volume can be checked to 1e-9
// rather than to whatever the chording happens to allow -- and the
// closed forms are available:
//
//   offset      a box by d            (a+2d)(b+2d)(c+2d)
//   offset      a prism by d          (A + P d + d^2 sum tan(ext/2)) (h + 2d)
//   draft       a box by angle t      a b h - tan(t)(a+b)h^2 + (4/3)tan(t)^2 h^3
//   shell       a box, sealed         a b c - (a-2t)(b-2t)(c-2t)
//   shell       a box, top opened     a b c - (a-2t)(b-2t)(c-t)
//
// The offset of a non-convex prism is the one worth spelling out, since
// it is the test that a reflex corner is handled rather than merely
// survived: with the corners re-solved as plane meetings -- mitred, not
// rounded -- the area grows by A + P d + d^2 sum over corners of
// tan(exterior/2), and a reflex corner contributes a *negative* term. An
// L has five square corners and one reflex, so that sum is 5 - 1 = 4, and
// a construction that treated the reflex corner like the others would
// come out 2 d^2 too large.

#include "cad_modify.h"

#include "cad_feature.h"
#include "cad_pcurve.h"
#include "cad_tessellate.h"
#include "cad_validate.h"

#include "base/str.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int g_checks = 0;

static void check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static void check_message(bool condition, const char *expression, int line, const Str *message) {
    if (!condition && message->len > 0) fprintf(stderr, "  reported: %s\n", str_cstr(message));
    check(condition, expression, line);
}
#define CHECK_MESSAGE(condition, message) check_message((condition), #condition, __LINE__, &(message))

static bool near(double a, double b, double tol) { return fabs(a - b) <= tol; }

// Whether `s` contains the literal `lit` (std::string::find != npos).
static bool has(const Str *s, const char *lit) { return sv_find(str_view(s), sv_from_cstr(lit), 0) != SV_NPOS; }

// The default options, as the old `{}` arguments were.
static const CadModifyOptions k_modify = {CAD_TOLERANCE_INIT};
static const CadPCurveOptions k_pcurves = CAD_PCURVE_OPTIONS_INIT;

// Validated, tessellated, watertight, and only then measured. A NaN if
// any of that fails, so a caller comparing against an expected value
// fails rather than passing on a zero.
static double solid_volume(const CadModel *model, CadEntityId body) {
    CadValidationReport report;
    cad_validation_report_init(&report);
    const CadValidationOptions vo = cad_validation_options_default();
    if (!cad_validate_body(model, body, &report, &vo)) {
        Str summary = cad_validation_report_summary(&report);
        fprintf(stderr, "  invalid body:\n%s\n", str_cstr(&summary));
        str_free(&summary);
        cad_validation_report_free(&report);
        return nan("");
    }
    cad_validation_report_free(&report);
    const CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
    CadTessellationMesh mesh;
    cad_tessellation_mesh_init(&mesh);
    Str error = STR_INIT;
    if (!cad_tessellate_body(model, body, &options, &mesh, &error)) {
        fprintf(stderr, "  could not tessellate: %s\n", str_cstr(&error));
        str_free(&error);
        cad_tessellation_mesh_free(&mesh);
        return nan("");
    }
    str_free(&error);
    if (!cad_tessellation_mesh_is_closed(&mesh)) {
        fprintf(stderr, "  tessellation is not watertight\n");
        cad_tessellation_mesh_free(&mesh);
        return nan("");
    }
    const double volume = cad_tessellation_mesh_signed_volume(&mesh);
    cad_tessellation_mesh_free(&mesh);
    return volume;
}

static int face_count(const CadModel *model, CadEntityId body) {
    const CadBody *b = cad_model_body(model, body);
    if (b == NULL) return 0;
    int count = 0;
    for (size_t i = 0; i < b->shells.len; ++i) {
        const CadShell *shell = cad_model_shell(model, b->shells.items[i]);
        if (shell != NULL) count += (int)shell->faces.len;
    }
    return count;
}

// The body's own extent, from its corners. cad_model_bounds unions the
// *surfaces*, which are trimmed a hair wider than their faces so that a
// p-curve cannot land exactly on a domain edge -- close enough for a
// viewport and not close enough for a check written to 1e-12.
static CadBox3 body_extent(const CadModel *model, CadEntityId body) {
    CadBox3 extent = cad_box3_empty();
    const CadBody *solid = cad_model_body(model, body);
    if (solid == NULL) return extent;
    CadEntityIds vertices = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s < solid->shells.len; ++s) {
        vertices.len = 0;
        cad_model_vertices_of_shell(model, solid->shells.items[s], &vertices);
        for (size_t i = 0; i < vertices.len; ++i) {
            cad_box3_expand(&extent, cad_model_vertex(model, vertices.items[i])->point);
        }
    }
    free(vertices.items);
    return extent;
}

// The face of `body` whose outward normal points along `direction`.
static CadEntityId face_facing(const CadModel *model, CadEntityId body, CadVec3 direction) {
    const CadBody *solid = cad_model_body(model, body);
    if (solid == NULL) return CAD_NO_ENTITY;
    for (size_t s = 0; s < solid->shells.len; ++s) {
        const CadShell *shell = cad_model_shell(model, solid->shells.items[s]);
        for (size_t f = 0; f < shell->faces.len; ++f) {
            const CadEntityId face_id = shell->faces.items[f];
            const CadFace *face = cad_model_face(model, face_id);
            const CadSurface *surface = cad_model_surface_at(model, face->surface);
            if (surface == NULL || surface->kind != CAD_SURFACE_PLANE) continue;
            const CadPlaneSurface *plane = &surface->as.plane;
            CadVec3 normal = cad_v3_normalized(cad_v3_cross(plane->x_axis, plane->y_axis));
            if (face->orientation == CAD_REVERSED) normal = cad_v3_scale(normal, -1.0);
            if (cad_v3_dot(normal, cad_v3_normalized(direction)) > 0.999) return face_id;
        }
    }
    return CAD_NO_ENTITY;
}

// The four side faces of a box, in the order +x, -x, +y, -y.
static void box_sides(const CadModel *model, CadEntityId body, CadEntityId sides[4]) {
    sides[0] = face_facing(model, body, cad_v3(1.0, 0.0, 0.0));
    sides[1] = face_facing(model, body, cad_v3(-1.0, 0.0, 0.0));
    sides[2] = face_facing(model, body, cad_v3(0.0, 1.0, 0.0));
    sides[3] = face_facing(model, body, cad_v3(0.0, -1.0, 0.0));
}

// The L-shaped prism used for the reflex-corner tests: 4 by 4 overall,
// 1 thick in each arm, extruded `height`.
static bool make_ell(double height, CadModel *model, CadEntityId *body, Str *error) {
    CadSketchPlane plane;
    cad_plane_from_normal(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), &plane);
    plane.x_axis = cad_v3(1.0, 0.0, 0.0);
    plane.y_axis = cad_v3(0.0, 1.0, 0.0);
    CadSketch sketch;
    cad_sketch_init(&sketch);
    cad_sketch_plane_free(&sketch.plane);
    cad_sketch_plane_copy(&sketch.plane, &plane);
    cad_sketch_plane_free(&plane);
    const CadSketchId a = cad_sketch_add_point(&sketch, cad_v2(0.0, 0.0), false);
    const CadSketchId b = cad_sketch_add_point(&sketch, cad_v2(4.0, 0.0), false);
    const CadSketchId c = cad_sketch_add_point(&sketch, cad_v2(4.0, 1.0), false);
    const CadSketchId d = cad_sketch_add_point(&sketch, cad_v2(1.0, 1.0), false);
    const CadSketchId e = cad_sketch_add_point(&sketch, cad_v2(1.0, 4.0), false);
    const CadSketchId f = cad_sketch_add_point(&sketch, cad_v2(0.0, 4.0), false);
    cad_sketch_add_line_from_points(&sketch, a, b, false);
    cad_sketch_add_line_from_points(&sketch, b, c, false);
    cad_sketch_add_line_from_points(&sketch, c, d, false);
    cad_sketch_add_line_from_points(&sketch, d, e, false);
    cad_sketch_add_line_from_points(&sketch, e, f, false);
    cad_sketch_add_line_from_points(&sketch, f, a, false);
    CadSketchProfile profile;
    cad_sketch_profile_init(&profile);
    bool ok = cad_select_profile(&sketch, -1, &profile, error);
    if (ok) ok = cad_extrude_profile(&sketch, &profile, cad_v3(0.0, 0.0, 1.0), height, model, body, error);
    cad_sketch_profile_free(&profile);
    cad_sketch_free(&sketch);
    return ok;
}

// --- Offset ------------------------------------------------------------

static void test_offset_box(void) {
    printf("offset a box:\n");
    static const double distances[] = {-0.9, -0.5, -0.1, 0.25, 1.0, 3.0};
    for (size_t i = 0; i < sizeof distances / sizeof distances[0]; ++i) {
        const double d = distances[i];
        CadModel box;
        cad_model_init(&box);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 3.0, 4.0), &box, &body));
        Str error = STR_INIT;
        CHECK(cad_build_all_pcurves(&box, &k_pcurves, &error));
        CadModel out;
        cad_model_init(&out);
        CadEntityId offset = CAD_NO_ENTITY;
        CHECK_MESSAGE(cad_offset_body(&box, body, d, &k_modify, &out, &offset, &error), error);
        const double expected = (2.0 + 2.0 * d) * (3.0 + 2.0 * d) * (4.0 + 2.0 * d);
        const double volume = solid_volume(&out, offset);
        printf("  by %+.2f: %.9f, wanted %.9f\n", d, volume, expected);
        CHECK(near(volume, expected, 1e-9));
        // Topology untouched: that is the claim the whole approach rests on.
        CHECK(face_count(&out, offset) == 6);
        CHECK(cad_model_counts_of_body(&out, offset).vertices == 8);
        CHECK(cad_model_counts_of_body(&out, offset).edges == 12);
        cad_model_free(&out);
        str_free(&error);
        cad_model_free(&box);
    }
}

// The reflex corner. Mitred, so the area picks up d^2 per square corner
// and *loses* d^2 at the reflex one.
static void test_offset_reflex(void) {
    const double area = 4.0 * 1.0 + 3.0 * 1.0;
    const double perimeter = 4.0 + 1.0 + 3.0 + 3.0 + 1.0 + 4.0;
    static const double distances[] = {-0.4, -0.2, 0.3, 0.75, 1.5};
    for (size_t i = 0; i < sizeof distances / sizeof distances[0]; ++i) {
        const double d = distances[i];
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        Str error = STR_INIT;
        CHECK_MESSAGE(make_ell(2.0, &model, &body, &error), error);
        CadModel out;
        cad_model_init(&out);
        CadEntityId offset = CAD_NO_ENTITY;
        CHECK_MESSAGE(cad_offset_body(&model, body, d, &k_modify, &out, &offset, &error), error);
        // Five square corners contribute +d^2 each, the reflex one -d^2.
        const double section = area + perimeter * d + 4.0 * d * d;
        const double expected = section * (2.0 + 2.0 * d);
        const double volume = solid_volume(&out, offset);
        CHECK(near(volume, expected, 1e-9));
        cad_model_free(&out);
        str_free(&error);
        cad_model_free(&model);
    }
    printf("offset an L-prism: the reflex corner subtracts its d^2, at five offsets\n");

    // And the sign of that term is checked on its own, because getting it
    // wrong is the plausible mistake and it is worth failing loudly.
    CadModel model;
    cad_model_init(&model);
    CadEntityId body = CAD_NO_ENTITY;
    Str error = STR_INIT;
    CHECK_MESSAGE(make_ell(2.0, &model, &body, &error), error);
    CadModel out;
    cad_model_init(&out);
    CadEntityId offset = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_offset_body(&model, body, 1.0, &k_modify, &out, &offset, &error), error);
    const double treating_all_corners_alike = (area + perimeter + 6.0) * 4.0;
    CHECK(!near(solid_volume(&out, offset), treating_all_corners_alike, 1e-6));
    cad_model_free(&out);
    str_free(&error);
    cad_model_free(&model);
}

static void test_offset_refusals(void) {
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 3.0, 4.0), &box, &body));
    Str error = STR_INIT;
    CHECK(cad_build_all_pcurves(&box, &k_pcurves, &error));
    CadModel out;
    cad_model_init(&out);
    CadEntityId offset = CAD_NO_ENTITY;

    // Half of the smallest dimension is exactly where the box closes up.
    CHECK(!cad_offset_body(&box, body, -1.0, &k_modify, &out, &offset, &error));
    printf("offset inwards past the middle is refused: %s\n", str_cstr(&error));
    CHECK(has(&error, "passed through each other") || has(&error, "collapsed"));
    CHECK(!cad_offset_body(&box, body, -2.5, &k_modify, &out, &offset, &error));
    CHECK(error.len != 0);
    CHECK(!cad_offset_body(&box, body, 0.0, &k_modify, &out, &offset, &error));
    CHECK(error.len != 0);

    // A curved face is refused by name rather than approximated.
    CadModel tube;
    cad_model_init(&tube);
    CadEntityId tube_body = CAD_NO_ENTITY;
    CHECK(cad_make_cylinder(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), 2.0, 5.0, &tube, &tube_body));
    CHECK(cad_build_all_pcurves(&tube, &k_pcurves, &error));
    CHECK(!cad_offset_body(&tube, tube_body, 0.5, &k_modify, &out, &offset, &error));
    printf("a curved face is refused: %s\n", str_cstr(&error));
    CHECK(has(&error, "not a plane"));

    cad_model_free(&tube);
    cad_model_free(&out);
    str_free(&error);
    cad_model_free(&box);
}

// --- Draft --------------------------------------------------------------

static void test_draft(void) {
    const double a = 4.0;
    const double b = 6.0;
    const double h = 3.0;
    printf("draft the four sides of a box about its base:\n");
    static const double angles[] = {1.0, 5.0, 12.0, 20.0};
    for (size_t i = 0; i < sizeof angles / sizeof angles[0]; ++i) {
        const double degrees = angles[i];
        CadModel box;
        cad_model_init(&box);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(a, b, h), &box, &body));
        Str error = STR_INIT;
        CHECK(cad_build_all_pcurves(&box, &k_pcurves, &error));
        CadEntityId sides[4];
        box_sides(&box, body, sides);
        for (size_t k = 0; k < 4; ++k) CHECK(sides[k] != CAD_NO_ENTITY);

        const double angle = cad_deg_to_rad(degrees);
        CadModel out;
        cad_model_init(&out);
        CadEntityId drafted = CAD_NO_ENTITY;
        CHECK_MESSAGE(cad_draft_faces(&box, body, sides, 4, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), angle,
                                      &k_modify, &out, &drafted, &error),
                      error);
        // Each section at height z is (a - 2 z tan t) by (b - 2 z tan t),
        // so the volume integrates to this. The base keeps its size --
        // that is what the neutral plane is for -- and the top shrinks.
        const double t = tan(angle);
        const double expected = a * b * h - t * (a + b) * h * h + 4.0 / 3.0 * t * t * h * h * h;
        const double volume = solid_volume(&out, drafted);
        printf("  %4.1f degrees: %.9f, wanted %.9f\n", degrees, volume, expected);
        CHECK(near(volume, expected, 1e-9));
        CHECK(face_count(&out, drafted) == 6);
        // The base is untouched and the top has shrunk by exactly the
        // taper -- which is the statement that the draft turned about the
        // neutral plane and not about anything else.
        const CadBox3 bounds = body_extent(&out, drafted);
        CHECK(near(bounds.x.lo, 0.0, 1e-12) && near(bounds.x.hi, a, 1e-12));
        CHECK(near(bounds.y.lo, 0.0, 1e-12) && near(bounds.y.hi, b, 1e-12));
        CHECK(near(bounds.z.lo, 0.0, 1e-12) && near(bounds.z.hi, h, 1e-12));
        cad_model_free(&out);
        str_free(&error);
        cad_model_free(&box);
    }

    // A negative angle flares instead of tapering, and the same formula
    // says so.
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(a, b, h), &box, &body));
    Str error = STR_INIT;
    CHECK(cad_build_all_pcurves(&box, &k_pcurves, &error));
    CadEntityId sides[4];
    box_sides(&box, body, sides);
    CadModel out;
    cad_model_init(&out);
    CadEntityId drafted = CAD_NO_ENTITY;
    const double angle = cad_deg_to_rad(-8.0);
    CHECK_MESSAGE(cad_draft_faces(&box, body, sides, 4, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), angle,
                                  &k_modify, &out, &drafted, &error),
                  error);
    const double t = tan(angle);
    const double expected = a * b * h - t * (a + b) * h * h + 4.0 / 3.0 * t * t * h * h * h;
    CHECK(near(solid_volume(&out, drafted), expected, 1e-9));
    CHECK(solid_volume(&out, drafted) > a * b * h);
    printf("  and -8 degrees flares it, to %.6f\n", solid_volume(&out, drafted));

    // Drafting one face only tapers one side, so the answer is the
    // trapezoidal prism -- a different formula, which is the point.
    CadModel single;
    cad_model_init(&single);
    CadEntityId single_body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(a, b, h), &single, &single_body));
    CHECK(cad_build_all_pcurves(&single, &k_pcurves, &error));
    const CadEntityId one = face_facing(&single, single_body, cad_v3(1.0, 0.0, 0.0));
    CadModel one_out;
    cad_model_init(&one_out);
    CadEntityId one_drafted = CAD_NO_ENTITY;
    const double small = cad_deg_to_rad(10.0);
    CHECK_MESSAGE(cad_draft_faces(&single, single_body, &one, 1, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0),
                                  small, &k_modify, &one_out, &one_drafted, &error),
                  error);
    const double one_expected = b * (a * h - 0.5 * tan(small) * h * h);
    CHECK(near(solid_volume(&one_out, one_drafted), one_expected, 1e-9));
    printf("  one face alone gives the trapezoidal prism, %.9f\n", solid_volume(&one_out, one_drafted));

    cad_model_free(&one_out);
    cad_model_free(&single);
    cad_model_free(&out);
    str_free(&error);
    cad_model_free(&box);
}

static void test_draft_refusals(void) {
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 6.0, 3.0), &box, &body));
    Str error = STR_INIT;
    CHECK(cad_build_all_pcurves(&box, &k_pcurves, &error));
    CadModel out;
    cad_model_init(&out);
    CadEntityId drafted = CAD_NO_ENTITY;

    // A face square to the pull direction has no hinge to turn about.
    const CadEntityId top = face_facing(&box, body, cad_v3(0.0, 0.0, 1.0));
    CHECK(!cad_draft_faces(&box, body, &top, 1, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), cad_deg_to_rad(5.0),
                           &k_modify, &out, &drafted, &error));
    printf("drafting a face that faces the pull is refused: %s\n", str_cstr(&error));
    CHECK(has(&error, "hinge"));

    // Far enough and the top closes to a point, then past itself.
    CadEntityId sides[4];
    box_sides(&box, body, sides);
    CHECK(!cad_draft_faces(&box, body, sides, 4, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0),
                           cad_deg_to_rad(60.0), &k_modify, &out, &drafted, &error));
    printf("drafting past where the top closes up is refused: %s\n", str_cstr(&error));
    CHECK(!cad_draft_faces(&box, body, NULL, 0, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), cad_deg_to_rad(5.0),
                           &k_modify, &out, &drafted, &error));

    cad_model_free(&out);
    str_free(&error);
    cad_model_free(&box);
}

// --- Shell and thicken ---------------------------------------------------

static void test_thicken(void) {
    const double a = 4.0;
    const double b = 6.0;
    const double c = 5.0;
    printf("hollow a box, sealed:\n");
    static const double walls[] = {0.2, 0.5, 1.0, 1.9};
    for (size_t i = 0; i < sizeof walls / sizeof walls[0]; ++i) {
        const double t = walls[i];
        CadModel box;
        cad_model_init(&box);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(a, b, c), &box, &body));
        Str error = STR_INIT;
        CHECK(cad_build_all_pcurves(&box, &k_pcurves, &error));
        CadModel out;
        cad_model_init(&out);
        CadEntityId shelled = CAD_NO_ENTITY;
        CHECK_MESSAGE(cad_shell_body(&box, body, NULL, 0, t, &k_modify, &out, &shelled, &error), error);
        const double expected = a * b * c - (a - 2 * t) * (b - 2 * t) * (c - 2 * t);
        const double volume = solid_volume(&out, shelled);
        printf("  wall %.1f: %.9f, wanted %.9f\n", t, volume, expected);
        CHECK(near(volume, expected, 1e-9));
        // Twelve faces in two shells, the inner one a void.
        CHECK(face_count(&out, shelled) == 12);
        const CadBody *solid = cad_model_body(&out, shelled);
        CHECK(solid->shells.len == 2);
        CHECK(cad_model_shell(&out, solid->shells.items[0])->is_outer);
        CHECK(!cad_model_shell(&out, solid->shells.items[1])->is_outer);
        // The outside is untouched: hollowing takes nothing off the
        // outside, which a construction that offset the whole body
        // instead of carrying a void would get wrong.
        const CadBox3 bounds = body_extent(&out, shelled);
        CHECK(near(bounds.x.hi - bounds.x.lo, a, 1e-12));
        CHECK(near(bounds.z.hi - bounds.z.lo, c, 1e-12));
        cad_model_free(&out);
        str_free(&error);
        cad_model_free(&box);
    }
}

static void test_shell_open_face(void) {
    const double a = 4.0;
    const double b = 6.0;
    const double c = 5.0;
    printf("shell a box with the top opened:\n");
    static const double walls[] = {0.25, 0.75, 1.5};
    for (size_t i = 0; i < sizeof walls / sizeof walls[0]; ++i) {
        const double t = walls[i];
        CadModel box;
        cad_model_init(&box);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(a, b, c), &box, &body));
        Str error = STR_INIT;
        CHECK(cad_build_all_pcurves(&box, &k_pcurves, &error));
        const CadEntityId top = face_facing(&box, body, cad_v3(0.0, 0.0, 1.0));
        CHECK(top != CAD_NO_ENTITY);
        CadModel out;
        cad_model_init(&out);
        CadEntityId shelled = CAD_NO_ENTITY;
        CHECK_MESSAGE(cad_shell_body(&box, body, &top, 1, t, &k_modify, &out, &shelled, &error), error);
        // The cavity runs all the way up to the opened face rather than
        // stopping a wall short of it, so its height is c - t, not c - 2t.
        const double expected = a * b * c - (a - 2 * t) * (b - 2 * t) * (c - t);
        const double volume = solid_volume(&out, shelled);
        printf("  wall %.2f: %.9f, wanted %.9f\n", t, volume, expected);
        CHECK(near(volume, expected, 1e-9));
        // Five outer faces, five inner, and the rim: one shell, eleven
        // faces, and the rim is the only one with a hole in it.
        CHECK(face_count(&out, shelled) == 11);
        CHECK(cad_model_body(&out, shelled)->shells.len == 1);
        int with_holes = 0;
        const CadShell *shell = cad_model_shell(&out, cad_model_body(&out, shelled)->shells.items[0]);
        for (size_t f = 0; f < shell->faces.len; ++f) {
            if (cad_model_face(&out, shell->faces.items[f])->loops.len > 1) ++with_holes;
        }
        CHECK(with_holes == 1);
        cad_model_free(&out);
        str_free(&error);
        cad_model_free(&box);
    }

    // Two faces opened: a tube, open at both ends.
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(a, b, c), &box, &body));
    Str error = STR_INIT;
    CHECK(cad_build_all_pcurves(&box, &k_pcurves, &error));
    const double t = 0.5;
    CadModel out;
    cad_model_init(&out);
    CadEntityId shelled = CAD_NO_ENTITY;
    const CadEntityId ends[2] = {face_facing(&box, body, cad_v3(0.0, 0.0, 1.0)),
                                 face_facing(&box, body, cad_v3(0.0, 0.0, -1.0))};
    CHECK_MESSAGE(cad_shell_body(&box, body, ends, 2, t, &k_modify, &out, &shelled, &error), error);
    const double expected = a * b * c - (a - 2 * t) * (b - 2 * t) * c;
    printf("  open at both ends: %.9f, wanted %.9f\n", solid_volume(&out, shelled), expected);
    CHECK(near(solid_volume(&out, shelled), expected, 1e-9));
    CHECK(face_count(&out, shelled) == 10);
    cad_model_free(&out);
    str_free(&error);
    cad_model_free(&box);
}

static void test_shell_reflex_and_refusals(void) {
    // An L again, hollowed: the reflex corner's inner wall is the one
    // that closes up first, so this is where a wall that is too thick
    // shows itself.
    CadModel model;
    cad_model_init(&model);
    CadEntityId body = CAD_NO_ENTITY;
    Str error = STR_INIT;
    CHECK_MESSAGE(make_ell(3.0, &model, &body, &error), error);
    CadModel out;
    cad_model_init(&out);
    CadEntityId shelled = CAD_NO_ENTITY;
    const double t = 0.3;
    CHECK_MESSAGE(cad_shell_body(&model, body, NULL, 0, t, &k_modify, &out, &shelled, &error), error);
    const double area = 7.0;
    const double perimeter = 16.0;
    const double inner_section = area - perimeter * t + 4.0 * t * t;
    const double expected = area * 3.0 - inner_section * (3.0 - 2.0 * t);
    printf("hollow an L-prism: %.9f, wanted %.9f\n", solid_volume(&out, shelled), expected);
    CHECK(near(solid_volume(&out, shelled), expected, 1e-9));

    // The arms are 1 thick, so a wall of 0.5 leaves nothing.
    CHECK(!cad_shell_body(&model, body, NULL, 0, 0.6, &k_modify, &out, &shelled, &error));
    printf("a wall thicker than the part is refused: %s\n", str_cstr(&error));
    CHECK(error.len != 0);
    CHECK(!cad_shell_body(&model, body, NULL, 0, -1.0, &k_modify, &out, &shelled, &error));
    const CadEntityId missing = 999;
    CHECK(!cad_shell_body(&model, body, &missing, 1, 0.2, &k_modify, &out, &shelled, &error));
    CHECK(has(&error, "not in this body"));

    // A hollow body carries its cavity as a second shell, and re-solving
    // one of those means re-solving both. That is the same routine run
    // twice and is not wired up, so a sealed hollow body fed back in is
    // refused by name rather than quietly losing its cavity -- which is
    // what a version that only looked at the first shell would do.
    CadModel box;
    cad_model_init(&box);
    CadEntityId box_body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 4.0, 4.0), &box, &box_body));
    CHECK(cad_build_all_pcurves(&box, &k_pcurves, &error));
    CadModel hollow;
    cad_model_init(&hollow);
    CadEntityId hollow_body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_shell_body(&box, box_body, NULL, 0, 0.5, &k_modify, &hollow, &hollow_body, &error), error);
    CadModel again;
    cad_model_init(&again);
    CadEntityId again_body = CAD_NO_ENTITY;
    CHECK(!cad_offset_body(&hollow, hollow_body, 0.1, &k_modify, &again, &again_body, &error));
    printf("offsetting an already-hollow body is refused: %s\n", str_cstr(&error));
    CHECK(has(&error, "one shell"));
    // But one opened at a face is a single shell, so that one composes.
    const CadEntityId lid = face_facing(&box, box_body, cad_v3(0.0, 0.0, 1.0));
    CadModel open_box;
    cad_model_init(&open_box);
    CadEntityId open_body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_shell_body(&box, box_body, &lid, 1, 0.5, &k_modify, &open_box, &open_body, &error), error);
    CadModel grown;
    cad_model_init(&grown);
    CadEntityId grown_body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_offset_body(&open_box, open_body, 0.25, &k_modify, &grown, &grown_body, &error), error);
    CHECK(solid_volume(&grown, grown_body) > solid_volume(&open_box, open_body));
    {
        // Two calls in one printf's arguments: the old binary (clang)
        // evaluated them left to right, so they are drawn in that order.
        const double grown_volume = solid_volume(&grown, grown_body);
        const double open_volume = solid_volume(&open_box, open_body);
        printf("an opened shell is one shell, so it offsets: %.6f from %.6f\n", grown_volume, open_volume);
    }

    cad_model_free(&grown);
    cad_model_free(&open_box);
    cad_model_free(&again);
    cad_model_free(&hollow);
    cad_model_free(&box);
    cad_model_free(&out);
    str_free(&error);
    cad_model_free(&model);
}

// --- The operations compose ---------------------------------------------

static void test_compose(void) {
    // Draft, then shell, then offset: each reads the body the one before
    // it produced, which is the only real test that these leave behind an
    // ordinary body rather than something only their own code can read.
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(6.0, 6.0, 4.0), &box, &body));
    Str error = STR_INIT;
    CHECK(cad_build_all_pcurves(&box, &k_pcurves, &error));
    CadEntityId sides[4];
    box_sides(&box, body, sides);
    const double angle = cad_deg_to_rad(6.0);
    CadModel drafted;
    cad_model_init(&drafted);
    CadEntityId drafted_body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_draft_faces(&box, body, sides, 4, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), angle,
                                  &k_modify, &drafted, &drafted_body, &error),
                  error);
    const double t = tan(angle);
    const double after_draft = 36.0 * 4.0 - t * 12.0 * 16.0 + 4.0 / 3.0 * t * t * 64.0;
    CHECK(near(solid_volume(&drafted, drafted_body), after_draft, 1e-9));

    const CadEntityId top = face_facing(&drafted, drafted_body, cad_v3(0.0, 0.0, 1.0));
    CHECK(top != CAD_NO_ENTITY);
    CadModel shelled;
    cad_model_init(&shelled);
    CadEntityId shelled_body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_shell_body(&drafted, drafted_body, &top, 1, 0.4, &k_modify, &shelled, &shelled_body, &error),
                  error);
    // Exactly, not just "smaller": the cavity is the drafted box with
    // every kept face moved in along its own normal -- so its sides move
    // by w/cos(t), not by w -- running from the raised floor up to the
    // opened top, which makes it a frustum of known size.
    const double wall = 0.4;
    const double floor_at = wall;
    const double inset = 2.0 * wall / cos(angle);
    const double bottom_side = 6.0 - inset - 2.0 * floor_at * t;
    const double top_side = 6.0 - inset - 2.0 * 4.0 * t;
    const double cavity =
        (4.0 - floor_at) / 3.0 * (bottom_side * bottom_side + top_side * top_side + bottom_side * top_side);
    const double hollow = solid_volume(&shelled, shelled_body);
    printf("drafted then shelled: %.9f, wanted %.9f\n", hollow, after_draft - cavity);
    CHECK(near(hollow, after_draft - cavity, 1e-9));
    CHECK(face_count(&shelled, shelled_body) == 11);

    // And offsetting the drafted box grows it by the right amount --
    // checked against the same integral with each face moved out by d
    // along its own normal, which for a tapered side means the section
    // grows by 2d/cos(t) rather than by 2d.
    const double d = 0.3;
    CadModel grown;
    cad_model_init(&grown);
    CadEntityId grown_body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_offset_body(&drafted, drafted_body, d, &k_modify, &grown, &grown_body, &error), error);
    // Offsetting a tapered side moves its plane along its own normal, so
    // the section grows by 2d/cos(t) rather than by 2d -- and the base
    // drops by d, where the taper has not yet narrowed it, which is worth
    // another 2 d tan(t). Leaving that second term out is an easy mistake
    // and costs 2% here, which is why the check is written to 1e-9.
    const double height = 4.0 + 2.0 * d;
    const double grown_bottom = 6.0 + 2.0 * d / cos(angle) + 2.0 * d * t;
    const double grown_top = grown_bottom - 2.0 * t * height;
    const double expected =
        height / 3.0 * (grown_bottom * grown_bottom + grown_top * grown_top + grown_bottom * grown_top);
    printf("drafted then offset: %.9f, wanted %.9f\n", solid_volume(&grown, grown_body), expected);
    CHECK(near(solid_volume(&grown, grown_body), expected, 1e-9));

    cad_model_free(&grown);
    cad_model_free(&shelled);
    cad_model_free(&drafted);
    str_free(&error);
    cad_model_free(&box);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_offset_box();
    test_offset_reflex();
    test_offset_refusals();
    test_draft();
    test_draft_refusals();
    test_thicken();
    test_shell_open_face();
    test_shell_reflex_and_refusals();
    test_compose();
    printf("cad_modify_test passed (%d checks)\n", g_checks);
    return 0;
}
