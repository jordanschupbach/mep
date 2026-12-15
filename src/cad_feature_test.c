// Windowless coverage for cad_feature.h (plans/CAD_FEM_PLAN.md Parts E.1
// and E.2).
//
// Two oracles, and the split between them is the point.
//
//   EVERY BODY IS CHECKED, not just measured. A feature that builds a
//   solid inside out, or one whose faces are sewn to the wrong
//   neighbours, can still have a plausible volume -- so each result goes
//   through Part B.3's validator and is tessellated and checked
//   watertight before its volume is looked at. The volume is then
//   compared against a closed form: a box is its sides multiplied, a
//   frustum is h/3 * (A1 + A2 + sqrt(A1*A2)), a quarter tube is a
//   quarter of the whole one.
//
//   THE SIGN OF THE VOLUME IS ITSELF A TEST. A solid built with its
//   orientation conventions backwards is perfectly valid, perfectly
//   watertight, and has a negative volume -- which is how the revolve's
//   sweep direction was found to depend on which side of the axis the
//   profile sits, rather than on the sign of the angle alone.
//
// The tree is checked by changing it: a part is built, a dimension is
// altered, and the rebuild has to produce the part the new dimension
// describes. That is the only thing a feature tree is for, and a tree
// that builds correctly once and does not follow a change is no better
// than the solid it produced.

#include "cad_feature.h"

#include "cad_naming.h"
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

// The same, but printing whatever the operation put in `error` first --
// a blend that refuses is much easier to fix when its own sentence is on
// screen rather than just the line number that noticed.
static void check_message(bool condition, const char *expression, int line, const Str *message) {
    if (!condition && message->len > 0) fprintf(stderr, "  reported: %s\n", str_cstr(message));
    check(condition, expression, line);
}
#define CHECK_MESSAGE(condition, message) check_message((condition), #condition, __LINE__, &(message))

static bool near(double a, double b, double tol) { return fabs(a - b) <= tol; }

// Whether `s` contains the literal `lit` (std::string::find != npos).
static bool has(const Str *s, const char *lit) { return sv_find(str_view(s), sv_from_cstr(lit), 0) != SV_NPOS; }

static double min_d(double a, double b) { return (b < a) ? b : a; }
static double max_d(double a, double b) { return (a < b) ? b : a; }

static CadTessellationOptions default_mesh(void) {
    const CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
    return options;
}

// A body's volume, having first insisted that it is a body at all.
// Returns a NaN if it is not, so a caller comparing against an expected
// value fails rather than passing on a zero.
static double solid_volume(const CadModel *model, CadEntityId body, CadTessellationOptions options) {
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
static double solid_volume_default(const CadModel *model, CadEntityId body) {
    return solid_volume(model, body, default_mesh());
}

// A curved blend face is tessellated *inside* the true surface, so a
// fillet's mesh always reads a little under the closed form, and what a
// fillet removes is small enough that the default chording is a fifth of
// the answer. This is fine enough that the deficit is about a five
// hundredth of what a fillet takes away, which is what makes the bound
// below a sharp check rather than a formality, and no finer -- the
// triangulator is quadratic in the number of points, so the setting is
// chosen where the check stops getting usefully sharper rather than
// where it stops being affordable.
static CadTessellationOptions fine_mesh(void) {
    CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
    options.chord_tolerance = 3e-4;
    options.angle_tolerance = 0.02;
    options.max_triangles_per_face = 200000;
    return options;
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

static void rectangle(CadSketch *sketch, CadVec2 lo, CadVec2 hi, bool construction) {
    const CadSketchId a = cad_sketch_add_point(sketch, lo, false);
    const CadSketchId b = cad_sketch_add_point(sketch, cad_v2(hi.x, lo.y), false);
    const CadSketchId c = cad_sketch_add_point(sketch, hi, false);
    const CadSketchId d = cad_sketch_add_point(sketch, cad_v2(lo.x, hi.y), false);
    cad_sketch_add_line_from_points(sketch, a, b, construction);
    cad_sketch_add_line_from_points(sketch, b, c, construction);
    cad_sketch_add_line_from_points(sketch, c, d, construction);
    cad_sketch_add_line_from_points(sketch, d, a, construction);
}

// `out` is initialised here; free it with cad_sketch_plane_free.
static void axis_aligned_plane(double z, CadSketchPlane *out) {
    cad_plane_from_normal(cad_v3(0.0, 0.0, z), cad_v3(0.0, 0.0, 1.0), out);
    // Pinned rather than taken from cad_plane_from_normal's own choice, so
    // that a sketch's x and y are the world's and the expected numbers
    // below can be written down.
    out->x_axis = cad_v3(1.0, 0.0, 0.0);
    out->y_axis = cad_v3(0.0, 1.0, 0.0);
}

// A sketch on a copy of `plane` (the C++ Sketch(plane) constructor).
static void sketch_on(CadSketch *s, const CadSketchPlane *plane) {
    cad_sketch_init(s);
    cad_sketch_plane_free(&s->plane);
    cad_sketch_plane_copy(&s->plane, plane);
}
// A sketch on the axis-aligned plane at height z.
static void sketch_at(CadSketch *s, double z) {
    CadSketchPlane plane;
    axis_aligned_plane(z, &plane);
    sketch_on(s, &plane);
    cad_sketch_plane_free(&plane);
}

static void feature_named(CadFeature *f, const char *name) {
    cad_feature_init(f);
    str_set(&f->name, sv_from_cstr(name));
}

// --- E.2: extrude ------------------------------------------------------

static void test_extrude(void) {
    printf("extrude\n");

    // A square. Exact, because nothing here is curved: every face is
    // planar and the tessellation is the solid.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        rectangle(&sketch, cad_v2(0.0, 0.0), cad_v2(4.0, 4.0), false);
        CadSketchProfile profile;
        cad_sketch_profile_init(&profile);
        Str error = STR_INIT;
        CHECK(cad_select_profile(&sketch, -1, &profile, &error));
        CHECK(profile.outer.len == 4);
        CHECK(profile.holes.len == 0);
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_extrude_profile(&sketch, &profile, cad_v3(0.0, 0.0, 1.0), 3.0, &model, &body, &error));
        CHECK(face_count(&model, body) == 6);
        CHECK(near(solid_volume_default(&model, body), 48.0, 1e-9));
        cad_model_free(&model);
        str_free(&error);
        cad_sketch_profile_free(&profile);
        cad_sketch_free(&sketch);
    }

    // The same square extruded the other way. The near and far caps swap,
    // and with them every orientation in the construction -- a solid
    // built without allowing for that comes out inside out, valid, and
    // with a volume of exactly the wrong sign.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        rectangle(&sketch, cad_v2(0.0, 0.0), cad_v2(4.0, 4.0), false);
        CadSketchProfile profile;
        cad_sketch_profile_init(&profile);
        Str error = STR_INIT;
        CHECK(cad_select_profile(&sketch, -1, &profile, &error));
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_extrude_profile(&sketch, &profile, cad_v3(0.0, 0.0, -1.0), 3.0, &model, &body, &error));
        const double volume = solid_volume_default(&model, body);
        printf("  extruded against the plane normal: %+.9f\n", volume);
        CHECK(near(volume, 48.0, 1e-9));
        cad_model_free(&model);
        str_free(&error);
        cad_sketch_profile_free(&profile);
        cad_sketch_free(&sketch);
    }

    // A circle. The profile comes back as two arcs -- the arrangement
    // cuts every closed curve in half so that it has two endpoints -- and
    // the construction has to put it back together as one face with a
    // seam rather than two half-faces, which is what a cylinder is.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        cad_sketch_add_circle(&sketch, cad_v2(0.0, 0.0), 2.0, false);
        CadSketchProfile profile;
        cad_sketch_profile_init(&profile);
        Str error = STR_INIT;
        CHECK(cad_select_profile(&sketch, -1, &profile, &error));
        CHECK(profile.outer.len == 2);
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_extrude_profile(&sketch, &profile, cad_v3(0.0, 0.0, 1.0), 5.0, &model, &body, &error));
        // Three faces, as cad_make_cylinder builds: one seamed tube and two
        // caps. Four would mean the circle was left in two halves.
        CHECK(face_count(&model, body) == 3);
        const double exact = CAD_PI * 4.0 * 5.0;
        const double volume = solid_volume_default(&model, body);
        printf("  circle extruded: %.6f (exactly %.6f)\n", volume, exact);
        // Below the exact value: the tessellation inscribes the circle.
        CHECK(volume > 0.0 && volume < exact);
        CHECK(near(volume, exact, exact * 0.01));
        cad_model_free(&model);
        str_free(&error);
        cad_sketch_profile_free(&profile);
        cad_sketch_free(&sketch);
    }

    // A plate with a hole. The hole's loop runs the other way round, and
    // a construction that does not notice adds its volume instead of
    // taking it away.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        rectangle(&sketch, cad_v2(0.0, 0.0), cad_v2(6.0, 6.0), false);
        cad_sketch_add_circle(&sketch, cad_v2(3.0, 3.0), 1.5, false);
        CadSketchProfile profile;
        cad_sketch_profile_init(&profile);
        Str error = STR_INIT;
        CHECK(cad_select_profile(&sketch, -1, &profile, &error));
        CHECK(profile.holes.len == 1);
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_extrude_profile(&sketch, &profile, cad_v3(0.0, 0.0, 1.0), 2.0, &model, &body, &error));
        // Two caps, four sides, one seamed tube for the hole.
        CHECK(face_count(&model, body) == 7);
        const double exact = (36.0 - CAD_PI * 2.25) * 2.0;
        const double volume = solid_volume_default(&model, body);
        printf("  plate with a hole: %.6f (exactly %.6f)\n", volume, exact);
        // Above, this time: an inscribed hole is smaller than the real one.
        CHECK(volume > exact);
        CHECK(near(volume, exact, exact * 0.01));
        cad_model_free(&model);
        str_free(&error);
        cad_sketch_profile_free(&profile);
        cad_sketch_free(&sketch);
    }

    // Refusals.
    {
        CadSketch sketch;
        cad_sketch_init(&sketch);
        rectangle(&sketch, cad_v2(0.0, 0.0), cad_v2(4.0, 4.0), false);
        CadSketchProfile profile;
        cad_sketch_profile_init(&profile);
        Str error = STR_INIT;
        CHECK(cad_select_profile(&sketch, -1, &profile, &error));
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(!cad_extrude_profile(&sketch, &profile, cad_v3(0.0, 0.0, 1.0), 0.0, &model, &body, &error));
        CHECK(error.len != 0);
        CHECK(!cad_extrude_profile(&sketch, &profile, cad_v3(1.0, 0.0, 0.0), 3.0, &model, &body, &error));
        CHECK(has(&error, "sketch plane"));
        cad_model_free(&model);
        str_free(&error);
        cad_sketch_profile_free(&profile);
        cad_sketch_free(&sketch);
    }
    {
        CadSketch empty;
        cad_sketch_init(&empty);
        CadSketchProfile profile;
        cad_sketch_profile_init(&profile);
        Str error = STR_INIT;
        CHECK(!cad_select_profile(&empty, -1, &profile, &error));
        CHECK(has(&error, "no closed region"));
        str_free(&error);
        cad_sketch_profile_free(&profile);
        cad_sketch_free(&empty);
    }
}

// --- E.2: revolve ------------------------------------------------------

// One rectangle revolved about the sketch's y axis: the shape every case
// below shares. Returns the revolve's result and leaves the body in
// `model`, the message in `error`.
static bool revolve_rectangle(CadVec2 lo, CadVec2 hi, double angle, CadModel *model, CadEntityId *body,
                              Str *error) {
    CadSketch sketch;
    cad_sketch_init(&sketch);
    rectangle(&sketch, lo, hi, false);
    CadSketchProfile profile;
    cad_sketch_profile_init(&profile);
    CHECK(cad_select_profile(&sketch, -1, &profile, error));
    const bool ok =
        cad_revolve_profile(&sketch, &profile, cad_v2(0.0, 0.0), cad_v2(0.0, 1.0), angle, model, body, error);
    cad_sketch_profile_free(&profile);
    cad_sketch_free(&sketch);
    return ok;
}

static void test_revolve(void) {
    printf("revolve\n");

    // A rectangle offset from the axis, turned a quarter: a quarter of a
    // tube, whose volume is a quarter of pi*(R^2 - r^2)*h.
    {
        Str error = STR_INIT;
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(revolve_rectangle(cad_v2(2.0, 0.0), cad_v2(3.0, 4.0), CAD_HALF_PI, &model, &body, &error));
        // Four swept sides and two flat ends.
        CHECK(face_count(&model, body) == 6);
        const double exact = CAD_PI * (9.0 - 4.0) * 4.0 * 0.25;
        const double volume = solid_volume_default(&model, body);
        printf("  quarter tube: %.6f (exactly %.6f)\n", volume, exact);
        CHECK(volume > 0.0);
        CHECK(near(volume, exact, exact * 0.01));
        cad_model_free(&model);
        str_free(&error);
    }

    // The same, all the way round. No flat ends at all now: each swept
    // face closes on itself and carries a seam instead.
    {
        Str error = STR_INIT;
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(revolve_rectangle(cad_v2(2.0, 0.0), cad_v2(3.0, 4.0), CAD_TWO_PI, &model, &body, &error));
        CHECK(face_count(&model, body) == 4);
        const double exact = CAD_PI * (9.0 - 4.0) * 4.0;
        const double volume = solid_volume_default(&model, body);
        printf("  whole tube: %.6f (exactly %.6f)\n", volume, exact);
        CHECK(volume > 0.0);
        CHECK(near(volume, exact, exact * 0.01));
        cad_model_free(&model);
        str_free(&error);
    }

    // Mirrored across the axis. The sweep sets off the other way, so
    // every orientation flips -- this is the case that showed the sweep
    // direction cannot be read off the angle's sign alone.
    {
        Str error = STR_INIT;
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(revolve_rectangle(cad_v2(-3.0, 0.0), cad_v2(-2.0, 4.0), CAD_HALF_PI, &model, &body, &error));
        const double exact = CAD_PI * (9.0 - 4.0) * 4.0 * 0.25;
        const double volume = solid_volume_default(&model, body);
        printf("  mirrored quarter tube: %+.6f (exactly %.6f)\n", volume, exact);
        CHECK(volume > 0.0);
        CHECK(near(volume, exact, exact * 0.01));
        cad_model_free(&model);
        str_free(&error);
    }

    // A profile crossing its own axis sweeps through itself. Refused,
    // because the result is not a solid and every later operation would
    // have to cope with that.
    {
        Str error = STR_INIT;
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(!revolve_rectangle(cad_v2(-1.0, 0.0), cad_v2(3.0, 4.0), CAD_PI, &model, &body, &error));
        CHECK(has(&error, "crosses its own axis"));
        cad_model_free(&model);
        str_free(&error);
    }
}

// --- E.2: loft ---------------------------------------------------------

static void test_loft(void) {
    printf("loft\n");
    {
        CadSketch lower;
        cad_sketch_init(&lower);
        rectangle(&lower, cad_v2(-2.0, -2.0), cad_v2(2.0, 2.0), false);
        CadSketch upper;
        sketch_at(&upper, 5.0);
        rectangle(&upper, cad_v2(-1.0, -1.0), cad_v2(1.0, 1.0), false);
        CadSketchProfile profiles[2];
        cad_sketch_profile_init(&profiles[0]);
        cad_sketch_profile_init(&profiles[1]);
        Str error = STR_INIT;
        CHECK(cad_select_profile(&lower, -1, &profiles[0], &error));
        CHECK(cad_select_profile(&upper, -1, &profiles[1], &error));
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        const CadSketch *sketches[2] = {&lower, &upper};
        CHECK(cad_loft_profiles(sketches, 2, profiles, 2, &model, &body, &error));
        CHECK(face_count(&model, body) == 6);
        // A frustum: h/3 * (A1 + A2 + sqrt(A1*A2)). Exact, since every
        // face is planar.
        const double exact = 5.0 / 3.0 * (16.0 + 4.0 + 8.0);
        const double volume = solid_volume_default(&model, body);
        printf("  square frustum: %.9f (exactly %.9f)\n", volume, exact);
        CHECK(near(volume, exact, 1e-9));
        cad_model_free(&model);
        str_free(&error);
        cad_sketch_profile_free(&profiles[0]);
        cad_sketch_profile_free(&profiles[1]);
        cad_sketch_free(&upper);
        cad_sketch_free(&lower);
    }

    // Sections that do not correspond are refused rather than matched by
    // guesswork -- a loft between a triangle and a circle is a real
    // feature and a much larger one, and guessing produces a twisted,
    // self-intersecting result that still validates.
    {
        CadSketch lower;
        cad_sketch_init(&lower);
        rectangle(&lower, cad_v2(-2.0, -2.0), cad_v2(2.0, 2.0), false);
        CadSketch upper;
        sketch_at(&upper, 5.0);
        cad_sketch_add_circle(&upper, cad_v2(0.0, 0.0), 1.0, false);
        CadSketchProfile profiles[2];
        cad_sketch_profile_init(&profiles[0]);
        cad_sketch_profile_init(&profiles[1]);
        Str error = STR_INIT;
        CHECK(cad_select_profile(&lower, -1, &profiles[0], &error));
        CHECK(cad_select_profile(&upper, -1, &profiles[1], &error));
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        const CadSketch *sketches[2] = {&lower, &upper};
        CHECK(!cad_loft_profiles(sketches, 2, profiles, 2, &model, &body, &error));
        CHECK(has(&error, "same number of boundary pieces"));
        cad_model_free(&model);
        str_free(&error);
        cad_sketch_profile_free(&profiles[0]);
        cad_sketch_profile_free(&profiles[1]);
        cad_sketch_free(&upper);
        cad_sketch_free(&lower);
    }
}

// --- E.1: the tree -----------------------------------------------------

static void test_tree(void) {
    printf("feature tree\n");
    CadFeatureTree tree;
    cad_feature_tree_init(&tree);

    // A 10 x 6 plate, 2 thick.
    CadSketch base;
    cad_sketch_init(&base);
    rectangle(&base, cad_v2(0.0, 0.0), cad_v2(10.0, 6.0), false);
    const int base_sketch = cad_feature_tree_add_sketch(&tree, &base, SV_LIT("base"));
    CadFeature plate;
    feature_named(&plate, "plate");
    plate.kind = CAD_FEATURE_EXTRUDE;
    plate.sketch = base_sketch;
    plate.distance = 2.0;
    const int plate_id = cad_feature_tree_add_feature(&tree, &plate);

    // A hole through it, sketched on the top face's plane and cut all
    // the way -- so that it follows the plate's thickness rather than
    // being a pocket of its own depth.
    CadSketch hole_sketch;
    sketch_at(&hole_sketch, 2.0);
    cad_sketch_add_circle(&hole_sketch, cad_v2(3.0, 3.0), 1.0, false);
    const int hole_sketch_id = cad_feature_tree_add_sketch(&tree, &hole_sketch, SV_LIT("hole sketch"));
    CadFeature hole;
    feature_named(&hole, "hole");
    hole.kind = CAD_FEATURE_EXTRUDE;
    hole.sketch = hole_sketch_id;
    hole.distance = 4.0;
    hole.reverse = true;
    hole.end = CAD_EXTRUDE_THROUGH_ALL;
    hole.combine = CAD_COMBINE_CUT;
    const int hole_id = cad_feature_tree_add_feature(&tree, &hole);

    Str error = STR_INIT;
    if (!cad_feature_tree_rebuild(&tree, &error)) {
        printf("  TREE REBUILD: %.*s\n", (int)(error.len < 400 ? error.len : 400), str_cstr(&error));
    }
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    CHECK(error.len == 0);
    CHECK(cad_feature_tree_result_of(&tree, plate_id)->ok);
    CHECK(cad_feature_tree_result_of(&tree, hole_id)->ok);
    CHECK(near(cad_feature_tree_result_of(&tree, plate_id)->volume, 120.0, 1e-9));
    const double drilled = 120.0 - CAD_PI * 2.0;
    printf("  plate with a through hole: %.6f (exactly %.6f)\n", cad_feature_tree_volume(&tree), drilled);
    CHECK(near(cad_feature_tree_volume(&tree), drilled, drilled * 0.01));

    // The parametric change: thicken the plate and rebuild. The hole is a
    // separate feature that knows nothing about the plate's thickness,
    // and it has to end up going all the way through anyway. This is the
    // whole reason the tree exists rather than the solid.
    cad_feature_tree_get_mutable(&tree, plate_id)->distance = 5.0;
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    const double thicker = 300.0 - CAD_PI * 5.0;
    printf("  after thickening to 5: %.6f (exactly %.6f)\n", cad_feature_tree_volume(&tree), thicker);
    CHECK(near(cad_feature_tree_volume(&tree), thicker, thicker * 0.01));

    // A boss added on top, poking out past the plate.
    CadSketch boss_sketch;
    sketch_at(&boss_sketch, 2.0);
    rectangle(&boss_sketch, cad_v2(7.0, 1.0), cad_v2(9.0, 5.0), false);
    const int boss_sketch_id = cad_feature_tree_add_sketch(&tree, &boss_sketch, SV_LIT("boss sketch"));
    CadFeature boss;
    feature_named(&boss, "boss");
    boss.kind = CAD_FEATURE_EXTRUDE;
    boss.sketch = boss_sketch_id;
    boss.distance = 4.0;
    boss.combine = CAD_COMBINE_ADD;
    const int boss_id = cad_feature_tree_add_feature(&tree, &boss);
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    // The boss spans z from 2 to 6 and the plate 0 to 5, so it adds only
    // the millimetre above the plate's own top.
    const double with_boss = thicker + 2.0 * 4.0 * 1.0;
    printf("  after a boss: %.6f (exactly %.6f)\n", cad_feature_tree_volume(&tree), with_boss);
    CHECK(near(cad_feature_tree_volume(&tree), with_boss, with_boss * 0.01));

    // Suppressing a feature takes it out without removing it, and
    // un-suppressing puts it back exactly.
    cad_feature_tree_get_mutable(&tree, boss_id)->suppressed = true;
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    CHECK(near(cad_feature_tree_volume(&tree), thicker, thicker * 0.01));
    cad_feature_tree_get_mutable(&tree, boss_id)->suppressed = false;
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    CHECK(near(cad_feature_tree_volume(&tree), with_boss, with_boss * 0.01));

    // A feature that cannot build is reported and the rest of the tree is
    // still there. Stopping at the first failure would mean a part with
    // three broken features took three rebuilds to understand.
    CadSketch nothing;
    cad_sketch_init(&nothing);
    const int empty_sketch = cad_feature_tree_add_sketch(&tree, &nothing, SV_LIT("empty"));
    CadFeature broken;
    feature_named(&broken, "broken");
    broken.kind = CAD_FEATURE_EXTRUDE;
    broken.sketch = empty_sketch;
    broken.distance = 1.0;
    const int broken_id = cad_feature_tree_add_feature(&tree, &broken);
    CHECK(!cad_feature_tree_rebuild(&tree, &error));
    CHECK(has(&error, "broken"));
    CHECK(!cad_feature_tree_result_of(&tree, broken_id)->ok);
    CHECK(has(&cad_feature_tree_result_of(&tree, broken_id)->error, "no closed region"));
    // Everything before it survived, and so did the geometry.
    CHECK(cad_feature_tree_result_of(&tree, plate_id)->ok);
    CHECK(cad_feature_tree_result_of(&tree, hole_id)->ok);
    CHECK(cad_feature_tree_result_of(&tree, boss_id)->ok);
    CHECK(near(cad_feature_tree_volume(&tree), with_boss, with_boss * 0.01));
    printf("  a broken feature is reported, and the %zu before it still built\n", tree.features.len - 1);

    // Removing it puts the tree back in order.
    CHECK(cad_feature_tree_remove_feature(&tree, broken_id));
    CHECK(cad_feature_tree_remove_feature(&tree, empty_sketch));
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    CHECK(error.len == 0);

    str_free(&error);
    cad_feature_free(&broken);
    cad_sketch_free(&nothing);
    cad_feature_free(&boss);
    cad_sketch_free(&boss_sketch);
    cad_feature_free(&hole);
    cad_sketch_free(&hole_sketch);
    cad_feature_free(&plate);
    cad_sketch_free(&base);
    cad_feature_tree_free(&tree);
}

// A second body rather than a combined one, which is what a multi-body
// part is, and the refusal when there is nothing to combine with.
static void test_multi_body(void) {
    printf("multi-body\n");
    CadFeatureTree tree;
    cad_feature_tree_init(&tree);
    CadSketch first;
    cad_sketch_init(&first);
    rectangle(&first, cad_v2(0.0, 0.0), cad_v2(2.0, 2.0), false);
    const int first_sketch = cad_feature_tree_add_sketch(&tree, &first, SV_LIT("first"));
    CadFeature a;
    feature_named(&a, "a");
    a.kind = CAD_FEATURE_EXTRUDE;
    a.sketch = first_sketch;
    a.distance = 2.0;
    cad_feature_tree_add_feature(&tree, &a);

    CadSketch second;
    cad_sketch_init(&second);
    rectangle(&second, cad_v2(10.0, 10.0), cad_v2(13.0, 13.0), false);
    const int second_sketch = cad_feature_tree_add_sketch(&tree, &second, SV_LIT("second"));
    CadFeature b;
    feature_named(&b, "b");
    b.kind = CAD_FEATURE_EXTRUDE;
    b.sketch = second_sketch;
    b.distance = 2.0;
    b.combine = CAD_COMBINE_NEW_BODY;
    const int b_id = cad_feature_tree_add_feature(&tree, &b);

    Str error = STR_INIT;
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    CHECK(tree.bodies.len == 2);
    CHECK(near(cad_feature_tree_volume(&tree), 8.0 + 18.0, 1e-9));
    printf("  two bodies totalling %.6f\n", cad_feature_tree_volume(&tree));

    // A cut with nothing to cut is refused rather than quietly becoming a
    // new body, which is almost never what was meant.
    CadFeatureTree lonely;
    cad_feature_tree_init(&lonely);
    CadSketch only;
    cad_sketch_init(&only);
    rectangle(&only, cad_v2(0.0, 0.0), cad_v2(2.0, 2.0), false);
    const int only_sketch = cad_feature_tree_add_sketch(&lonely, &only, SV_LIT("only"));
    CadFeature cut;
    feature_named(&cut, "cut");
    cut.kind = CAD_FEATURE_EXTRUDE;
    cut.sketch = only_sketch;
    cut.distance = 2.0;
    cut.combine = CAD_COMBINE_CUT;
    cad_feature_tree_add_feature(&lonely, &cut);
    CHECK(!cad_feature_tree_rebuild(&lonely, &error));
    CHECK(has(&error, "no body to combine with"));
    (void)b_id;

    str_free(&error);
    cad_feature_free(&cut);
    cad_sketch_free(&only);
    cad_feature_tree_free(&lonely);
    cad_feature_free(&b);
    cad_sketch_free(&second);
    cad_feature_free(&a);
    cad_sketch_free(&first);
    cad_feature_tree_free(&tree);
}

// An intersect, and a revolve driven through the tree by a construction
// line -- the axis stays parametric, so moving the line moves the axis.
static void test_revolve_feature_and_intersect(void) {
    printf("revolve feature and intersect\n");
    CadFeatureTree tree;
    cad_feature_tree_init(&tree);
    CadSketch profile;
    cad_sketch_init(&profile);
    rectangle(&profile, cad_v2(2.0, 0.0), cad_v2(3.0, 4.0), false);
    const CadSketchId axis_start = cad_sketch_add_point(&profile, cad_v2(0.0, 0.0), false);
    const CadSketchId axis_end = cad_sketch_add_point(&profile, cad_v2(0.0, 1.0), false);
    const CadSketchId axis = cad_sketch_add_line_from_points(&profile, axis_start, axis_end, true);
    const int sketch_id = cad_feature_tree_add_sketch(&tree, &profile, SV_LIT("profile"));
    CadFeature revolve;
    feature_named(&revolve, "tube");
    revolve.kind = CAD_FEATURE_REVOLVE;
    revolve.sketch = sketch_id;
    revolve.axis_entity = axis;
    revolve.angle = CAD_TWO_PI;
    const int revolve_id = cad_feature_tree_add_feature(&tree, &revolve);

    Str error = STR_INIT;
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    CHECK(error.len == 0);
    const double exact = CAD_PI * (9.0 - 4.0) * 4.0;
    printf("  revolved tube: %.6f (exactly %.6f)\n", cad_feature_tree_volume(&tree), exact);
    CHECK(near(cad_feature_tree_volume(&tree), exact, exact * 0.01));

    // Half a turn instead, by changing one number.
    cad_feature_tree_get_mutable(&tree, revolve_id)->angle = CAD_PI;
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    printf("  half a turn: %.6f (exactly %.6f)\n", cad_feature_tree_volume(&tree), exact * 0.5);
    CHECK(near(cad_feature_tree_volume(&tree), exact * 0.5, exact * 0.01));

    // A revolve with no axis line to turn about says so.
    cad_feature_tree_get_mutable(&tree, revolve_id)->axis_entity = CAD_NO_SKETCH_ID;
    CHECK(!cad_feature_tree_rebuild(&tree, &error));
    CHECK(has(&error, "line in the sketch to turn about"));

    str_free(&error);
    cad_feature_free(&revolve);
    cad_sketch_free(&profile);
    cad_feature_tree_free(&tree);
}


// --- E.2: sweep --------------------------------------------------------

// A 2 x 2 square centred on the sketch origin, swept along `spine`.
static bool sweep_square(const CadCurve3 *spine, int sections, double twist, double end_scale, CadModel *model,
                         CadEntityId *body) {
    CadSketch sketch;
    cad_sketch_init(&sketch);
    rectangle(&sketch, cad_v2(-1.0, -1.0), cad_v2(1.0, 1.0), false);
    CadSketchProfile profile;
    cad_sketch_profile_init(&profile);
    Str error = STR_INIT;
    CHECK(cad_select_profile(&sketch, -1, &profile, &error));
    const bool ok = cad_sweep_profile(&sketch, &profile, spine, sections, twist, end_scale, model, body, &error);
    str_free(&error);
    cad_sketch_profile_free(&profile);
    cad_sketch_free(&sketch);
    return ok;
}

static void test_sweep(void) {
    printf("sweep\n");

    // A straight spine is an extrude by another name, so the volume is
    // exact and says the frames and the ruled surfaces between them line
    // up with what a plain extrude would build.
    {
        CadCurve3 spine = cad_line3_from_points(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 6.0));
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(sweep_square(&spine, 2, 0.0, 1.0, &model, &body));
        CHECK(near(solid_volume_default(&model, body), 24.0, 1e-9));
        cad_model_free(&model);
        cad_curve3_free(&spine);
    }

    // Tapered along a straight spine: a frustum, exact again.
    {
        CadCurve3 spine = cad_line3_from_points(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 6.0));
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(sweep_square(&spine, 2, 0.0, 0.5, &model, &body));
        const double exact = 6.0 / 3.0 * (4.0 + 1.0 + 2.0);
        printf("  tapered: %.9f (exactly %.9f)\n", solid_volume_default(&model, body), exact);
        CHECK(near(solid_volume_default(&model, body), exact, 1e-9));
        cad_model_free(&model);
        cad_curve3_free(&spine);
    }

    // A quarter-circle spine. Pappus gives the volume of a solid of
    // revolution-by-sweeping: the section's area times the distance its
    // centroid travels. That is an independent check -- nothing in the
    // construction knows about it.
    {
        CadCurve3 spine = cad_circle3_make(cad_v3(5.0, 0.0, 0.0), cad_v3(-1.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0),
                                           5.0, 0.0, CAD_HALF_PI);
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(sweep_square(&spine, 24, 0.0, 1.0, &model, &body));
        const double pappus = 4.0 * (CAD_HALF_PI * 5.0);
        const double volume = solid_volume_default(&model, body);
        printf("  bent round a quarter circle: %.6f (Pappus %.6f)\n", volume, pappus);
        CHECK(volume > 0.0);
        CHECK(near(volume, pappus, pappus * 0.01));
        cad_model_free(&model);
        cad_curve3_free(&spine);
    }

    // Twisting about a straight spine moves no area, so Pappus still
    // says the same number -- the sections are chorded by the ruled
    // surfaces between them, which is where the small shortfall comes from.
    {
        CadCurve3 spine = cad_line3_from_points(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 6.0));
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(sweep_square(&spine, 24, CAD_HALF_PI, 1.0, &model, &body));
        const double volume = solid_volume_default(&model, body);
        printf("  twisted a quarter turn: %.6f (24 less the chording)\n", volume);
        CHECK(volume > 0.0 && volume < 24.0);
        CHECK(near(volume, 24.0, 24.0 * 0.05));
        cad_model_free(&model);
        cad_curve3_free(&spine);
    }
}

// The face's resolve status against `model`, with the default options.
static CadResolveStatus resolve_face_status(const CadModel *model, const CadEntityName *name) {
    const CadNamingOptions options = CAD_NAMING_OPTIONS_INIT;
    CadResolveResult result;
    cad_resolve_face(model, name, &options, &result);
    const CadResolveStatus status = result.status;
    cad_resolve_result_free(&result);
    return status;
}

// --- Naming an edge by its two faces -----------------------------------
//
// The capability Part E.3 will need: a reference that still means the
// same edge after the feature before it changes shape. Checked on its
// own, because a direct edge reference is ambiguous on a box and always
// will be -- Part B.4 is right to say so, and the answer is to name
// something it can tell apart.
static void test_edge_naming(void) {
    printf("naming an edge by its faces\n");
    CadFeatureTree tree;
    cad_feature_tree_init(&tree);
    // Not a cube: its faces have to be distinguishable even if its edges
    // are not.
    CadSketch base;
    cad_sketch_init(&base);
    rectangle(&base, cad_v2(0.0, 0.0), cad_v2(4.0, 7.0), false);
    const int sketch_id = cad_feature_tree_add_sketch(&tree, &base, SV_LIT("base"));
    CadFeature block;
    feature_named(&block, "block");
    block.kind = CAD_FEATURE_EXTRUDE;
    block.sketch = sketch_id;
    block.distance = 4.0;
    const int block_id = cad_feature_tree_add_feature(&tree, &block);

    Str error = STR_INIT;
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    CHECK(near(cad_feature_tree_volume(&tree), 112.0, 1e-9));

    // The vertical edge at the origin corner.
    CadEntityId edge = CAD_NO_ENTITY;
    for (size_t i = 0; i < tree.model.edges.len; ++i) {
        const CadEdge *candidate = &tree.model.edges.items[i];
        const CadCurve3 *curve = cad_model_curve_at(&tree.model, candidate->curve);
        if (curve == NULL) continue;
        const CadVec3 a = cad_curve3_point(curve, candidate->t_start);
        const CadVec3 b = cad_curve3_point(curve, candidate->t_end);
        const CadVec3 direction = cad_v3_normalized(cad_v3_sub(b, a));
        if (fabs(fabs(direction.z) - 1.0) > 1e-9) continue;
        if (fabs(a.x) < 1e-9 && fabs(a.y) < 1e-9) edge = candidate->id;
    }
    CHECK(edge != CAD_NO_ENTITY);
    const CadVec3 before = cad_model_edge_start_point(&tree.model, edge);

    CadEntityName face_a;
    CadEntityName face_b;
    cad_entity_name_init(&face_a);
    cad_entity_name_init(&face_b);
    CHECK(cad_capture_edge_between_faces(&tree.model, edge, block_id, &face_a, &face_b));

    // Both faces resolve on their own, which is the point: a face has a
    // normal, a role and a set of neighbours to be told apart by, and on
    // a block its edges have far less.
    CHECK(resolve_face_status(&tree.model, &face_a) == CAD_RESOLVED);
    CHECK(resolve_face_status(&tree.model, &face_b) == CAD_RESOLVED);

    // So the edge between them resolves -- and keeps resolving after the
    // block changes size, when every id in the model is new.
    CadEntityId found = CAD_NO_ENTITY;
    CHECK(cad_resolve_edge_between_faces(&tree.model, tree.bodies.items[tree.bodies.len - 1], &face_a, &face_b,
                                         &found, &error));
    CHECK(found == edge);

    cad_feature_tree_get_mutable(&tree, block_id)->distance = 10.0;
    CHECK(cad_feature_tree_rebuild(&tree, &error));
    CHECK(near(cad_feature_tree_volume(&tree), 280.0, 1e-9));
    CHECK(cad_resolve_edge_between_faces(&tree.model, tree.bodies.items[tree.bodies.len - 1], &face_a, &face_b,
                                         &found, &error));
    const CadVec3 after = cad_model_edge_start_point(&tree.model, found);
    printf("  after the block grows, the same edge is found again at (%.1f, %.1f, %.1f)\n", after.x, after.y,
           after.z);
    CHECK(cad_v3_length(cad_v3_sub(after, before)) < 1e-9);

    cad_entity_name_free(&face_a);
    cad_entity_name_free(&face_b);
    str_free(&error);
    cad_feature_free(&block);
    cad_sketch_free(&base);
    cad_feature_tree_free(&tree);
}


// --- E.3: fillets and chamfers -----------------------------------------
//
// THE ORACLE IS A CLOSED FORM AND THE TEST IS A SWEEP. Rounding one
// straight edge of a prism with a ball of radius r takes away the
// difference between the corner square and the quarter disc inside it,
// which is (1 - pi/4) * r^2 per unit of edge; a chamfer takes away the
// triangle, r^2/2 per unit. Both are exact, so the check is exact.
//
// The sweep over box sizes is not padding. The boolean-cutter attempt
// that this replaced passed on a 4x4x4 box and failed on 4x5x4, 4x6x4,
// 4x7x4 and 4x9x4 while passing on 4x8x4 -- a pattern that only appears
// if you run more than one size, and the only honest reading of which is
// that the one that passed passed by luck. Anything built here gets the
// same sweep for the same reason.

// How much the mesh can read under the closed form, worked out rather
// than guessed. Chording an arc of angle `sweep` into n segments leaves
// (r^2/2)(sweep - n sin(sweep/n)) of area outside the mesh, and the
// tessellator takes at least sweep/angle_tolerance segments, so the
// deficit is at most (r^2/2) * sweep * angle_tolerance^2 / 6 per unit of
// edge. Checking against that bound rather than a round number means a
// fillet that is the wrong size fails even when it is only slightly
// wrong -- and the bound turns out to be tight, which is itself a sign
// that the difference really is the chording and not something else.
static double chording_bound(double radius, double sweep, double length) {
    const CadTessellationOptions options = fine_mesh();
    // The coarsest step either rule allows. The angle rule caps the step
    // directly; the chord rule caps the sagitta, r(1 - cos(step/2)).
    const double by_chord = 2.0 * acos(max_d(-1.0, 1.0 - options.chord_tolerance / radius));
    const double step = max_d(options.angle_tolerance, by_chord);
    // sweep - n sin(sweep/n) with n = sweep/step, to leading order, and a
    // tenth over for the rounding of n to a whole number of segments.
    return 1.1 * 0.5 * radius * radius * sweep * step * step / 6.0 * length;
}

// The rolling-ball property, checked against the B-rep itself: the blend
// surface is a cylinder of the radius asked for, its axis runs along the
// edge it replaced, it spans exactly the angle between the two faces,
// and that axis sits exactly `radius` from each of the planes the ball
// was rolled between. None of this goes through the tessellator, so none
// of it is limited by how finely the cylinder happens to be chorded --
// which is what makes it the sharp half of the fillet's verification.
static void check_fillet_surface(const CadModel *model, CadEntityId body, double radius, CadVec3 along,
                                 double length, double sweep) {
    CadEntityId blend = CAD_NO_ENTITY;
    const CadBody *solid = cad_model_body(model, body);
    for (size_t s = 0; s < solid->shells.len; ++s) {
        const CadShell *shell = cad_model_shell(model, solid->shells.items[s]);
        for (size_t f = 0; f < shell->faces.len; ++f) {
            const CadEntityId face_id = shell->faces.items[f];
            if (sv_eq_cstr(str_view(&cad_model_face(model, face_id)->name), "fillet")) blend = face_id;
        }
    }
    CHECK(blend != CAD_NO_ENTITY);
    const CadFace *face = cad_model_face(model, blend);
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    const CadSurface *cylinder_surface =
        (surface != NULL && surface->kind == CAD_SURFACE_CYLINDER) ? surface : NULL;
    CHECK(cylinder_surface != NULL);
    const CadCylinderSurface *cylinder = &cylinder_surface->as.cylinder;
    CHECK(near(cylinder->radius, radius, 1e-12));
    CHECK(near(fabs(cad_v3_dot(cylinder->axis, cad_v3_normalized(along))), 1.0, 1e-12));
    double u_lo = 0.0;
    double u_hi = 0.0;
    double v_lo = 0.0;
    double v_hi = 0.0;
    cad_surface_domain(cylinder_surface, &u_lo, &u_hi, &v_lo, &v_hi);
    CHECK(near(u_hi - u_lo, sweep, 1e-12));
    CHECK(near(v_hi - v_lo, length, 1e-12));
    CHECK(near(cad_surface_area(cylinder_surface, 1e-8), radius * sweep * length, 1e-9));

    int tangencies = 0;
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    cad_model_edges_of_face(model, blend, &edges);
    for (size_t i = 0; i < edges.len; ++i) {
        const CadEntityId edge = edges.items[i];
        const CadCurve3 *curve = cad_model_curve_at(model, cad_model_edge(model, edge)->curve);
        if (curve == NULL || curve->kind != CAD_CURVE_LINE) continue;
        faces.len = 0;
        cad_model_faces_of_edge(model, edge, &faces);
        for (size_t j = 0; j < faces.len; ++j) {
            const CadEntityId other = faces.items[j];
            if (other == blend) continue;
            const CadSurface *other_surface = cad_model_surface_at(model, cad_model_face(model, other)->surface);
            const CadSurface *plane =
                (other_surface != NULL && other_surface->kind == CAD_SURFACE_PLANE) ? other_surface : NULL;
            CHECK(plane != NULL);
            CHECK(near(fabs(cad_plane_surface_signed_distance(plane, cylinder->origin)), radius, 1e-12));
            ++tangencies;
        }
    }
    free(faces.items);
    free(edges.items);
    CHECK(tangencies == 2);
}

static CadEntityId edge_between_points(const CadModel *model, CadEntityId body, CadVec3 a, CadVec3 b) {
    const CadBody *solid = cad_model_body(model, body);
    if (solid == NULL) return CAD_NO_ENTITY;
    CadEntityId result = CAD_NO_ENTITY;
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s < solid->shells.len && result == CAD_NO_ENTITY; ++s) {
        edges.len = 0;
        cad_model_edges_of_shell(model, solid->shells.items[s], &edges);
        for (size_t i = 0; i < edges.len; ++i) {
            const CadEntityId edge_id = edges.items[i];
            const CadVec3 p = cad_model_edge_start_point(model, edge_id);
            const CadVec3 q = cad_model_edge_end_point(model, edge_id);
            if ((cad_v3_length(cad_v3_sub(p, a)) < 1e-9 && cad_v3_length(cad_v3_sub(q, b)) < 1e-9) ||
                (cad_v3_length(cad_v3_sub(p, b)) < 1e-9 && cad_v3_length(cad_v3_sub(q, a)) < 1e-9)) {
                result = edge_id;
                break;
            }
        }
    }
    free(edges.items);
    return result;
}

static CadBlendOptions blend_options(CadBlendKind kind, double radius) {
    CadBlendOptions options = CAD_BLEND_OPTIONS_INIT;
    options.kind = kind;
    options.radius = radius;
    return options;
}

static void test_fillet_box(void) {
    printf("fillet, swept over box sizes:\n");
    const double r = 0.75;
    for (int depth = 4; depth <= 9; ++depth) {
        const double d = (double)depth;
        CadModel box;
        cad_model_init(&box);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, d, 4.0), &box, &body));
        // The vertical edge at the origin, between the x = 0 and y = 0
        // faces. Convex, four units long.
        const CadEntityId edge = edge_between_points(&box, body, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 4.0));
        CHECK(edge != CAD_NO_ENTITY);

        const CadBlendOptions options = blend_options(CAD_BLEND_FILLET, r);
        CadModel out;
        cad_model_init(&out);
        CadEntityId blended = CAD_NO_ENTITY;
        Str error = STR_INIT;
        CHECK_MESSAGE(cad_blend_edge(&box, body, edge, &options, &out, &blended, &error), error);

        const double expected = 4.0 * d * 4.0 - (1.0 - CAD_PI / 4.0) * r * r * 4.0;
        const double volume = solid_volume(&out, blended, fine_mesh());
        const double bound = chording_bound(r, CAD_PI / 2.0, 4.0);
        printf("  4 x %.0f x 4: %.6f, wanted %.6f (chording allows %.6f under)\n", d, volume, expected, bound);
        // Never over: a mesh inside a convex surface cannot enclose more
        // than the solid does.
        CHECK(volume <= expected + 1e-9);
        CHECK(volume >= expected - bound);
        check_fillet_surface(&out, blended, r, cad_v3(0.0, 0.0, 1.0), 4.0, CAD_PI / 2.0);
        // One face gained, and the two it was cut into are still there.
        CHECK(face_count(&out, blended) == 7);
        str_free(&error);
        cad_model_free(&out);
        cad_model_free(&box);
    }

    // The radius matters, which is worth one check of its own: a formula
    // that ignored it would still pass a single-radius sweep.
    static const double radii[] = {0.25, 0.5, 1.0, 1.9};
    for (size_t i = 0; i < sizeof radii / sizeof radii[0]; ++i) {
        const double radius = radii[i];
        CadModel box;
        cad_model_init(&box);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 5.0, 4.0), &box, &body));
        const CadEntityId edge = edge_between_points(&box, body, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 4.0));
        const CadBlendOptions options = blend_options(CAD_BLEND_FILLET, radius);
        CadModel out;
        cad_model_init(&out);
        CadEntityId blended = CAD_NO_ENTITY;
        Str error = STR_INIT;
        CHECK_MESSAGE(cad_blend_edge(&box, body, edge, &options, &out, &blended, &error), error);
        const double expected = 80.0 - (1.0 - CAD_PI / 4.0) * radius * radius * 4.0;
        const double volume = solid_volume(&out, blended, fine_mesh());
        CHECK(volume <= expected + 1e-9);
        CHECK(volume >= expected - chording_bound(radius, CAD_PI / 2.0, 4.0));
        check_fillet_surface(&out, blended, radius, cad_v3(0.0, 0.0, 1.0), 4.0, CAD_PI / 2.0);
        str_free(&error);
        cad_model_free(&out);
        cad_model_free(&box);
    }
    printf("  radii 0.25 through 1.9 all match the closed form\n");
}

static void test_chamfer_box(void) {
    const double setback = 0.8;
    for (int depth = 4; depth <= 9; ++depth) {
        const double d = (double)depth;
        CadModel box;
        cad_model_init(&box);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, d, 4.0), &box, &body));
        const CadEntityId edge = edge_between_points(&box, body, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 4.0));
        const CadBlendOptions options = blend_options(CAD_BLEND_CHAMFER, setback);
        CadModel out;
        cad_model_init(&out);
        CadEntityId blended = CAD_NO_ENTITY;
        Str error = STR_INIT;
        CHECK_MESSAGE(cad_blend_edge(&box, body, edge, &options, &out, &blended, &error), error);
        const double expected = 4.0 * d * 4.0 - 0.5 * setback * setback * 4.0;
        CHECK(near(solid_volume(&out, blended, fine_mesh()), expected, 1e-9));
        str_free(&error);
        cad_model_free(&out);
        cad_model_free(&box);
    }
    printf("chamfer: the same sweep, exact to 1e-9 (the cut is flat, so there is nothing to "
           "tessellate away)\n");
}

// A concave edge adds material instead of removing it, and it is the same
// construction with one sign changed -- so the test is the same closed
// form with the sign changed, and a fillet that had the convexity test
// backwards would come out low by exactly twice the difference.
static void test_fillet_concave(void) {
    CadSketch sketch;
    sketch_at(&sketch, 0.0);
    // An L: 4 wide, 4 tall, 1 thick. The reflex corner is at (1, 1).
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
    Str error = STR_INIT;
    CHECK_MESSAGE(cad_select_profile(&sketch, -1, &profile, &error), error);

    const double height = 3.0;
    CadModel model;
    cad_model_init(&model);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_extrude_profile(&sketch, &profile, cad_v3(0.0, 0.0, 1.0), height, &model, &body, &error),
                  error);
    const double base = 4.0 * 1.0 + 3.0 * 1.0;
    CHECK(near(solid_volume(&model, body, fine_mesh()), base * height, 1e-6));

    const double r = 0.4;
    const CadEntityId edge = edge_between_points(&model, body, cad_v3(1.0, 1.0, 0.0), cad_v3(1.0, 1.0, height));
    CHECK(edge != CAD_NO_ENTITY);
    const CadBlendOptions options = blend_options(CAD_BLEND_FILLET, r);
    CadModel out;
    cad_model_init(&out);
    CadEntityId blended = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_blend_edge(&model, body, edge, &options, &out, &blended, &error), error);

    const double expected = base * height + (1.0 - CAD_PI / 4.0) * r * r * height;
    const double volume = solid_volume(&out, blended, fine_mesh());
    printf("concave fillet on an L: %.6f, wanted %.6f (the corner gains %.6f)\n", volume, expected,
           expected - base * height);
    // A concave blend's mesh reads *over*, not under: the chords now cut
    // across material that the true surface leaves out. The sign of that
    // is the same statement as the sign of the volume change, so getting
    // the convexity test backwards fails here twice.
    CHECK(volume >= expected - 1e-9);
    CHECK(volume <= expected + chording_bound(r, CAD_PI / 2.0, height));
    check_fillet_surface(&out, blended, r, cad_v3(0.0, 0.0, 1.0), height, CAD_PI / 2.0);

    cad_model_free(&out);
    cad_model_free(&model);
    str_free(&error);
    cad_sketch_profile_free(&profile);
    cad_sketch_free(&sketch);
}

// A right angle is the one case where the fillet's setback along each
// face happens to equal its radius, and a construction that quietly
// assumed that would pass every test above. So: an equilateral prism,
// whose faces meet at 60 degrees, on a plane tilted away from all three
// axes so that nothing lines up with anything.
//
// For an edge whose faces meet at an interior angle a, the ball sits
// r/tan(a/2) back along each face and sweeps through pi - a, so it takes
// away r^2/tan(a/2) - r^2 (pi - a)/2 per unit of edge. At a = pi/2 that
// is the (1 - pi/4) r^2 used above; at a = pi/3 it is (sqrt(3) - pi/3)
// r^2, which is more than twice as much.
static void test_fillet_wedge(void) {
    CadSketchPlane plane;
    cad_plane_from_normal(cad_v3(1.0, 2.0, 3.0), cad_v3_normalized(cad_v3(1.0, 2.0, 3.0)), &plane);
    CadSketch sketch;
    sketch_on(&sketch, &plane);
    cad_sketch_plane_free(&plane);
    const double side = 6.0;
    const double h = side * sqrt(3.0) / 2.0;
    // The apex at the origin of the sketch, so its world position is the
    // plane's own origin and the edge to blend is easy to name.
    const CadVec2 apex = {0.0, 0.0};
    const CadVec2 left = {-side / 2.0, -h};
    const CadVec2 right = {side / 2.0, -h};
    const CadSketchId a = cad_sketch_add_point(&sketch, apex, false);
    const CadSketchId b = cad_sketch_add_point(&sketch, right, false);
    const CadSketchId c = cad_sketch_add_point(&sketch, left, false);
    cad_sketch_add_line_from_points(&sketch, a, b, false);
    cad_sketch_add_line_from_points(&sketch, b, c, false);
    cad_sketch_add_line_from_points(&sketch, c, a, false);

    CadSketchProfile profile;
    cad_sketch_profile_init(&profile);
    Str error = STR_INIT;
    CHECK_MESSAGE(cad_select_profile(&sketch, -1, &profile, &error), error);

    const double length = 5.0;
    const CadVec3 normal = cad_sketch_plane_normal(&sketch.plane);
    CadModel model;
    cad_model_init(&model);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_extrude_profile(&sketch, &profile, normal, length, &model, &body, &error), error);
    const double base = 0.5 * side * h;
    CHECK(near(solid_volume(&model, body, fine_mesh()), base * length, 1e-9));

    const CadVec3 bottom = cad_sketch_plane_to_world(&sketch.plane, apex);
    const CadEntityId edge =
        edge_between_points(&model, body, bottom, cad_v3_add(bottom, cad_v3_scale(normal, length)));
    CHECK(edge != CAD_NO_ENTITY);

    const double r = 0.5;
    const CadBlendOptions options = blend_options(CAD_BLEND_FILLET, r);
    CadModel out;
    cad_model_init(&out);
    CadEntityId blended = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_blend_edge(&model, body, edge, &options, &out, &blended, &error), error);

    const double interior = CAD_PI / 3.0;
    const double sweep = CAD_PI - interior;
    const double removed = (r * r / tan(interior / 2.0) - r * r * sweep / 2.0) * length;
    const double expected = base * length - removed;
    const double volume = solid_volume(&out, blended, fine_mesh());
    printf("60-degree edge on a tilted prism: %.6f, wanted %.6f (took away %.6f, which is "
           "%.2f times what a right angle would)\n",
           volume, expected, removed, removed / ((1.0 - CAD_PI / 4.0) * r * r * length));
    CHECK(volume <= expected + 1e-9);
    CHECK(volume >= expected - chording_bound(r, sweep, length));
    // And the setback really is not the radius: 0.5 / tan(30 degrees).
    check_fillet_surface(&out, blended, r, normal, length, sweep);
    CHECK(near(r / tan(interior / 2.0), 0.8660254037844387, 1e-12));

    // The chamfer on the same edge, where `radius` means the setback
    // itself rather than a ball radius, so it takes away the triangle
    // with two sides of that length and the angle between them.
    const CadBlendOptions flat = blend_options(CAD_BLEND_CHAMFER, 0.8);
    CadModel cut;
    cad_model_init(&cut);
    CadEntityId cut_body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_blend_edge(&model, body, edge, &flat, &cut, &cut_body, &error), error);
    const double chamfer_area = 0.5 * flat.radius * flat.radius * sin(interior);
    CHECK(near(solid_volume(&cut, cut_body, fine_mesh()), base * length - chamfer_area * length, 1e-9));
    printf("  and the chamfer takes away exactly the triangle, to 1e-9\n");

    cad_model_free(&cut);
    cad_model_free(&out);
    cad_model_free(&model);
    str_free(&error);
    cad_sketch_profile_free(&profile);
    cad_sketch_free(&sketch);
}

// Several edges at once. They are carried across the rebuilds by the face
// pair each lies between, which is the whole reason Part B.4's naming was
// built before Part E.3 needed it.
static void test_blend_several_edges(void) {
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 6.0, 4.0), &box, &body));
    const CadEntityId edges[4] = {
        edge_between_points(&box, body, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 4.0)),
        edge_between_points(&box, body, cad_v3(4.0, 0.0, 0.0), cad_v3(4.0, 0.0, 4.0)),
        edge_between_points(&box, body, cad_v3(4.0, 6.0, 0.0), cad_v3(4.0, 6.0, 4.0)),
        edge_between_points(&box, body, cad_v3(0.0, 6.0, 0.0), cad_v3(0.0, 6.0, 4.0)),
    };
    for (size_t i = 0; i < 4; ++i) CHECK(edges[i] != CAD_NO_ENTITY);

    const double r = 0.6;
    const CadBlendOptions options = blend_options(CAD_BLEND_FILLET, r);
    CadModel out;
    cad_model_init(&out);
    CadEntityId blended = CAD_NO_ENTITY;
    Str error = STR_INIT;
    CHECK_MESSAGE(cad_blend_edges(&box, body, edges, 4, &options, &out, &blended, &error), error);

    const double expected = 96.0 - 4.0 * (1.0 - CAD_PI / 4.0) * r * r * 4.0;
    const double volume = solid_volume(&out, blended, fine_mesh());
    printf("all four vertical edges rounded: %.6f, wanted %.6f\n", volume, expected);
    CHECK(volume <= expected + 1e-9);
    CHECK(volume >= expected - 4.0 * chording_bound(r, CAD_PI / 2.0, 4.0));
    CHECK(face_count(&out, blended) == 10);

    str_free(&error);
    cad_model_free(&out);
    cad_model_free(&box);
}

// What it refuses, and that it says why. A blend that quietly produced a
// self-intersecting solid when the radius does not fit would be far worse
// than one that stops, so the refusals are tested as carefully as the
// successes.
static void test_blend_refusals(void) {
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 5.0, 4.0), &box, &body));
    const CadEntityId edge = edge_between_points(&box, body, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 4.0));

    CadModel out;
    cad_model_init(&out);
    CadEntityId blended = CAD_NO_ENTITY;
    Str error = STR_INIT;

    const CadBlendOptions too_big = blend_options(CAD_BLEND_FILLET, 4.5);  // wider than the 4-unit face it would trim
    CHECK(!cad_blend_edge(&box, body, edge, &too_big, &out, &blended, &error));
    printf("refused an oversized radius: %s\n", str_cstr(&error));
    CHECK(has(&error, "too large"));

    const CadBlendOptions negative = blend_options(CAD_BLEND_FILLET, -1.0);
    CHECK(!cad_blend_edge(&box, body, edge, &negative, &out, &blended, &error));
    CHECK(error.len != 0);

    // A cylinder's rim: a closed circular edge, between a plane and a
    // cylinder. Refused twice over, and by name.
    CadModel tube;
    cad_model_init(&tube);
    CadEntityId tube_body = CAD_NO_ENTITY;
    CHECK(cad_make_cylinder(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), 2.0, 5.0, &tube, &tube_body));
    CadEntityId curved = CAD_NO_ENTITY;
    {
        const CadBody *tb = cad_model_body(&tube, tube_body);
        CadEntityIds shell_edges = CAD_ENTITY_IDS_INIT;
        for (size_t s = 0; s < tb->shells.len; ++s) {
            shell_edges.len = 0;
            cad_model_edges_of_shell(&tube, tb->shells.items[s], &shell_edges);
            for (size_t i = 0; i < shell_edges.len; ++i) {
                const CadEntityId e = shell_edges.items[i];
                const CadCurve3 *c = cad_model_curve_at(&tube, cad_model_edge(&tube, e)->curve);
                if (c != NULL && c->kind == CAD_CURVE_CIRCLE) curved = e;
            }
        }
        free(shell_edges.items);
    }
    CHECK(curved != CAD_NO_ENTITY);
    const CadBlendOptions options = blend_options(CAD_BLEND_FILLET, 0.3);
    CHECK(!cad_blend_edge(&tube, tube_body, curved, &options, &out, &blended, &error));
    printf("refused a curved edge: %s\n", str_cstr(&error));
    CHECK(has(&error, "straight") || has(&error, "closed"));

    // Two edges that meet at a corner. The first blend eats the corner
    // vertex the second one needed, and what used to be the flat face
    // across that end is now the first blend's cylinder -- so the second
    // is refused rather than attempted, which is the honest answer until
    // vertex blends exist.
    CadModel corner_box;
    cad_model_init(&corner_box);
    CadEntityId corner_body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 5.0, 4.0), &corner_box, &corner_body));
    const CadEntityId touching[2] = {
        edge_between_points(&corner_box, corner_body, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 4.0)),
        edge_between_points(&corner_box, corner_body, cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 0.0, 0.0)),
    };
    for (size_t i = 0; i < 2; ++i) CHECK(touching[i] != CAD_NO_ENTITY);
    const CadBlendOptions pair = blend_options(CAD_BLEND_FILLET, 0.5);
    CHECK(!cad_blend_edges(&corner_box, corner_body, touching, 2, &pair, &out, &blended, &error));
    printf("refused two edges meeting at a corner: %s\n", str_cstr(&error));
    CHECK(has(&error, "blend 2 of 2"));

    cad_model_free(&corner_box);
    cad_model_free(&tube);
    str_free(&error);
    cad_model_free(&out);
    cad_model_free(&box);
}

// Rounding one edge must not disturb any other. The quickest way to say
// that precisely: every face the blend did not touch is still exactly
// where it was, and the two it did touch shrank by exactly the setback.
static void test_blend_is_local(void) {
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 7.0, 4.0), &box, &body));
    const CadEntityId edge = edge_between_points(&box, body, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 4.0));
    const CadBlendOptions options = blend_options(CAD_BLEND_FILLET, 0.5);
    CadModel out;
    cad_model_init(&out);
    CadEntityId blended = CAD_NO_ENTITY;
    Str error = STR_INIT;
    CHECK_MESSAGE(cad_blend_edge(&box, body, edge, &options, &out, &blended, &error), error);

    // The far corner is untouched, and so is the whole extent.
    const CadBox3 bounds = cad_model_bounds(&out);
    CHECK(near(bounds.x.lo, 0.0, 1e-12) && near(bounds.y.lo, 0.0, 1e-12));
    CHECK(near(bounds.x.hi, 4.0, 1e-12) && near(bounds.y.hi, 7.0, 1e-12));
    CHECK(edge_between_points(&out, blended, cad_v3(4.0, 7.0, 0.0), cad_v3(4.0, 7.0, 4.0)) != CAD_NO_ENTITY);
    // The corner vertex is gone, replaced by the two tangent points.
    CHECK(edge_between_points(&out, blended, cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 4.0)) == CAD_NO_ENTITY);
    CHECK(edge_between_points(&out, blended, cad_v3(0.0, 0.5, 0.0), cad_v3(0.0, 0.5, 4.0)) != CAD_NO_ENTITY);
    CHECK(edge_between_points(&out, blended, cad_v3(0.5, 0.0, 0.0), cad_v3(0.5, 0.0, 4.0)) != CAD_NO_ENTITY);
    printf("the blend is local: the far edges, and the body's extent, are untouched\n");

    // And it composes: blending the rounded body again still works, so a
    // blend is an ordinary operation on an ordinary body rather than
    // something only a primitive survives.
    const CadEntityId next = edge_between_points(&out, blended, cad_v3(4.0, 0.0, 0.0), cad_v3(4.0, 0.0, 4.0));
    CHECK(next != CAD_NO_ENTITY);
    CadModel twice;
    cad_model_init(&twice);
    CadEntityId twice_body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_blend_edge(&out, blended, next, &options, &twice, &twice_body, &error), error);
    const double expected = 112.0 - 2.0 * (1.0 - CAD_PI / 4.0) * 0.25 * 4.0;
    const double volume = solid_volume(&twice, twice_body, fine_mesh());
    CHECK(volume <= expected + 1e-9);
    CHECK(volume >= expected - 2.0 * chording_bound(0.5, CAD_PI / 2.0, 4.0));

    cad_model_free(&twice);
    str_free(&error);
    cad_model_free(&out);
    cad_model_free(&box);
}

// Part B.4, after the sweep: a name captured from a model must resolve
// on that same model. Not "usually", not "on simple shapes" -- always,
// because the entity it names is right there and unchanged.
static void test_an_exact_name_always_resolves(void) {
    printf("every face of an L-bracket names itself unambiguously:\n");
    // AN L-BRACKET, because a box cannot show this. `cad_resolve_face`
    // requires the best candidate to beat the runner-up by 15% of its
    // score -- sound when choosing between approximations, and wrong
    // when one candidate matched *exactly*. On a box the runners-up
    // score far lower and the margin never bites. On an L the held face
    // scored 1.000000 against 0.873604, a gap of 12.6%, and a support
    // attached to it came back ambiguous against the very model it had
    // been captured from.
    CadModel a;
    CadModel b;
    cad_model_init(&a);
    cad_model_init(&b);
    CadEntityId big = CAD_NO_ENTITY;
    CadEntityId cut = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(10, 6, 4), &a, &big));
    CHECK(cad_make_box(cad_v3(4, -1, 2), cad_v3(7, 8, 3), &b, &cut));
    const CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
    Str error = STR_INIT;
    CHECK(cad_build_all_pcurves(&a, &pcurve_options, &error));
    CHECK(cad_build_all_pcurves(&b, &pcurve_options, &error));
    CadModel ell;
    cad_model_init(&ell);
    CadBooleanReport boolean;
    cad_boolean_report_init(&boolean);
    const CadBooleanOptions boolean_options = CAD_BOOLEAN_OPTIONS_INIT;
    CHECK_MESSAGE(cad_boolean_operation(&a, big, &b, cut, CAD_BOOLEAN_DIFFERENCE, &ell, &boolean, &boolean_options),
                  boolean.error);
    CHECK(cad_build_all_pcurves(&ell, &pcurve_options, &error));

    int resolved = 0;
    int wrong = 0;
    int ambiguous = 0;
    double worst_margin = 1.0;
    const CadNamingOptions naming_options = CAD_NAMING_OPTIONS_INIT;
    for (size_t i = 0; i < ell.faces.len; ++i) {
        const CadFace *face = &ell.faces.items[i];
        // Captured exactly as `fem::FaceTarget` captures it, which is the
        // path that matters: the face's own role, and no generating
        // feature, because a body from a boolean has no feature tree.
        CadEntityName name;
        cad_capture_face_name(&ell, face->id, -1, str_view(&face->name), &name);
        CadResolveResult found;
        cad_resolve_face(&ell, &name, &naming_options, &found);
        if (found.status != CAD_RESOLVED) {
            ++ambiguous;
            printf("  face %lld: %s\n", (long long)face->id, str_cstr(&found.explanation));
            cad_resolve_result_free(&found);
            cad_entity_name_free(&name);
            continue;
        }
        ++resolved;
        // AND IT RESOLVES TO THE RIGHT FACE, which is the half a status
        // check leaves out: a rule that resolved everything to the same
        // face would pass a count.
        if (found.entity != face->id) ++wrong;
        worst_margin = min_d(worst_margin, found.score);
        cad_resolve_result_free(&found);
        cad_entity_name_free(&name);
    }
    printf("  %d of %d faces resolved, %d to the wrong face, %d ambiguous;"
           " lowest score %.6f\n",
           resolved, (int)ell.faces.len, wrong, ambiguous, worst_margin);
    CHECK(resolved == (int)ell.faces.len);
    CHECK(wrong == 0);
    CHECK(ambiguous == 0);
    // Every one of them matched exactly, which is why the dominance
    // margin should never have been consulted for any of them -- and is
    // the whole content of the fix. A face captured from a model and
    // looked up in that same, unchanged model is not an approximation
    // being chosen between.
    CHECK(worst_margin >= 1.0 - 1e-9);

    cad_boolean_report_free(&boolean);
    cad_model_free(&ell);
    str_free(&error);
    cad_model_free(&b);
    cad_model_free(&a);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_extrude();
    test_revolve();
    test_loft();
    test_sweep();
    test_tree();
    test_multi_body();
    test_revolve_feature_and_intersect();
    test_edge_naming();
    test_fillet_box();
    test_chamfer_box();
    test_fillet_concave();
    test_fillet_wedge();
    test_blend_several_edges();
    test_blend_refusals();
    test_blend_is_local();
    test_an_exact_name_always_resolves();
    printf("cad_feature_test passed (%d checks)\n", g_checks);
    return 0;
}
