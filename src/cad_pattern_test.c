// Windowless coverage for cad_pattern.h (plans/CAD_FEM_PLAN.md Part E.5).
//
// A PATTERN'S VOLUME IS ITS ONLY HONEST SUMMARY, and for separate copies
// it is exactly n times the seed's -- which is worth checking because the
// two ways of getting it wrong both survive everything else. A copy
// placed on top of another still counts once in a face tally and twice
// here; and a *mirrored* copy is perfectly valid, perfectly watertight,
// and has a negative volume, because a reflection reverses handedness
// and leaves every face pointing into the material. So every body every
// test here produces is validated, tessellated, checked watertight, and
// then checked for a positive volume before its size is looked at.
//
// The merged patterns are checked against inclusion-exclusion, which is
// the only closed form available once copies overlap: two boxes
// overlapping in a slab are 2V - (the slab), three in a row are
// 3V - 2(slab), and so on for a run where only neighbours meet.

#include "cad_pattern.h"

#include "cad_feature.h"
#include "cad_pcurve.h"
#include "cad_tessellate.h"
#include "cad_validate.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/str.h"

static int g_checks = 0;

static void Check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

static void CheckMessage(bool condition, const char *expression, int line, const Str *message) {
    if (!condition && message->len > 0) fprintf(stderr, "  reported: %s\n", str_cstr(message));
    Check(condition, expression, line);
}
#define CHECK_MESSAGE(condition, message) CheckMessage((condition), #condition, __LINE__, &(message))

static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }

static bool Contains(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

static double SolidVolume(const CadModel *model, CadEntityId body) {
    CadValidationReport report;
    cad_validation_report_init(&report);
    const CadValidationOptions vopt = cad_validation_options_default();
    if (!cad_validate_body(model, body, &report, &vopt)) {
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
    const CadTessellationOptions topt = CAD_TESSELLATION_OPTIONS_INIT;
    double result;
    if (!cad_tessellate_body(model, body, &topt, &mesh, &error)) {
        fprintf(stderr, "  could not tessellate: %s\n", str_cstr(&error));
        result = nan("");
    } else if (!cad_tessellation_mesh_is_closed(&mesh)) {
        fprintf(stderr, "  tessellation is not watertight\n");
        result = nan("");
    } else {
        result = cad_tessellation_mesh_signed_volume(&mesh);
    }
    str_free(&error);
    cad_tessellation_mesh_free(&mesh);
    return result;
}

// Every body of a pattern, measured and added up. A copy that came out
// inside out drags the total down by twice its size rather than being
// quietly tolerated.
static double TotalVolume(const CadModel *model, const CadEntityIds *bodies) {
    double total = 0.0;
    for (size_t i = 0; i < bodies->len; ++i) total += SolidVolume(model, bodies->items[i]);
    return total;
}

static CadBox3 BodyExtent(const CadModel *model, CadEntityId body) {
    CadBox3 extent = cad_box3_empty();
    const CadBody *solid = cad_model_body(model, body);
    if (solid == NULL) return extent;
    CadEntityIds vertices = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s < solid->shells.len; ++s) {
        cad_model_vertices_of_shell(model, solid->shells.items[s], &vertices);
        for (size_t v = 0; v < vertices.len; ++v) {
            cad_box3_expand(&extent, cad_model_vertex(model, vertices.items[v])->point);
        }
    }
    free(vertices.items);
    return extent;
}

// cad_plane_from_normal picks its own in-plane axes, which are not the
// world's -- so a test that wants sketch (x, y) to land on world (x, y)
// has to say so.
static void AxisAlignedPlane(CadSketchPlane *plane) {
    cad_plane_from_normal(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), plane);
    plane->x_axis = cad_v3(1.0, 0.0, 0.0);
    plane->y_axis = cad_v3(0.0, 1.0, 0.0);
}

// `model` is initialised here.
static void Seed(CadModel *model, CadEntityId *body, CadVec3 corner, CadVec3 size) {
    cad_model_init(model);
    Str error = STR_INIT;
    const CadPCurveOptions popt = CAD_PCURVE_OPTIONS_INIT;
    Check(cad_make_box(corner, size, model, body), "MakeBox", __LINE__);
    Check(cad_build_all_pcurves(model, &popt, &error), "BuildAllPCurves", __LINE__);
    str_free(&error);
}

static void SeedDefault(CadModel *model, CadEntityId *body) {
    Seed(model, body, cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 3.0, 4.0));
}

static const CadPatternOptions kPatternOptions = CAD_PATTERN_OPTIONS_INIT;

// cad_pattern_body into a fresh `out` (initialised here) and `bodies`.
static bool Pattern(const CadModel *model, CadEntityId body, const CadMat4s *placements, CadPatternCombine combine,
                    CadModel *out, CadEntityIds *bodies, Str *error) {
    cad_model_init(out);
    return cad_pattern_body(model, body, placements->items, placements->len, combine, &kPatternOptions, out, bodies,
                            error);
}

// --- Transform ----------------------------------------------------------

static void TestTransform(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    SeedDefault(&box, &body);
    const double volume = SolidVolume(&box, body);
    CHECK(Near(volume, 24.0, 1e-9));

    // A rigid motion changes nothing measurable.
    Str error = STR_INIT;
    CadModel moved;
    cad_model_init(&moved);
    CadEntityId moved_body = CAD_NO_ENTITY;
    const CadMat4 translation = cad_mat4_translation(cad_v3(10.0, -4.0, 2.5));
    const CadMat4 rotation = cad_mat4_rotation(cad_v3(1.0, 2.0, 3.0), 0.7);
    const CadMat4 rigid = cad_mat4_mul(&translation, &rotation);
    CHECK_MESSAGE(cad_transform_body(&box, body, &rigid, &moved, &moved_body, &error), error);
    CHECK(Near(SolidVolume(&moved, moved_body), 24.0, 1e-9));
    printf("a rigid motion leaves the volume at %.9f\n", SolidVolume(&moved, moved_body));

    // A reflection does not, unless every face is turned round -- and the
    // volume coming out *positive* is the whole content of that claim.
    CadModel mirrored;
    cad_model_init(&mirrored);
    CadEntityId mirrored_body = CAD_NO_ENTITY;
    const CadMat4 reflection = cad_reflection(cad_v3(5.0, 0.0, 0.0), cad_v3(1.0, 0.0, 0.0));
    CHECK_MESSAGE(cad_transform_body(&box, body, &reflection, &mirrored, &mirrored_body, &error), error);
    const double reflected = SolidVolume(&mirrored, mirrored_body);
    printf("a reflection keeps it positive at %.9f\n", reflected);
    CHECK(reflected > 0.0);
    CHECK(Near(reflected, 24.0, 1e-9));
    // And it really did move: the box spanned x in [0,2], so reflecting
    // about x = 5 puts it in [8,10].
    const CadBox3 extent = BodyExtent(&mirrored, mirrored_body);
    CHECK(Near(extent.x.lo, 8.0, 1e-12) && Near(extent.x.hi, 10.0, 1e-12));

    // Reflecting twice about the same plane is the identity.
    CadModel back;
    cad_model_init(&back);
    CadEntityId back_body = CAD_NO_ENTITY;
    const CadMat4 reflection2 = cad_reflection(cad_v3(5.0, 0.0, 0.0), cad_v3(1.0, 0.0, 0.0));
    CHECK_MESSAGE(cad_transform_body(&mirrored, mirrored_body, &reflection2, &back, &back_body, &error), error);
    const CadBox3 again = BodyExtent(&back, back_body);
    CHECK(Near(again.x.lo, 0.0, 1e-12) && Near(again.x.hi, 2.0, 1e-12));
    CHECK(Near(SolidVolume(&back, back_body), 24.0, 1e-9));

    // A degenerate transform is refused rather than producing a body of
    // no thickness.
    CadModel flat;
    cad_model_init(&flat);
    CadEntityId flat_body = CAD_NO_ENTITY;
    const CadMat4 flatten = cad_mat4_scaling(cad_v3(1.0, 1.0, 0.0));
    CHECK(!cad_transform_body(&box, body, &flatten, &flat, &flat_body, &error));
    CHECK(Contains(&error, "flattens"));

    cad_model_free(&flat);
    cad_model_free(&back);
    cad_model_free(&mirrored);
    cad_model_free(&moved);
    cad_model_free(&box);
    str_free(&error);
}

// --- Separate patterns ---------------------------------------------------

static void TestLinearAndGrid(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    SeedDefault(&box, &body);
    Str error = STR_INIT;
    CadMat4s placements = {NULL, 0, 0};

    static const int kCounts[] = {1, 2, 5, 9};
    for (size_t i = 0; i < sizeof kCounts / sizeof kCounts[0]; ++i) {
        const int count = kCounts[i];
        CadModel out;
        CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
        cad_linear_placements(cad_v3(1.0, 0.0, 0.0), 5.0, count, &placements);
        CHECK_MESSAGE(Pattern(&box, body, &placements, CAD_PATTERN_SEPARATE, &out, &bodies, &error), error);
        CHECK((int)bodies.len == count);
        CHECK(Near(TotalVolume(&out, &bodies), 24.0 * count, 1e-9));
        free(bodies.items);
        cad_model_free(&out);
    }
    printf("linear: 1, 2, 5 and 9 copies each total exactly n times the seed\n");

    // The spacing is real, not just the count: nine copies 5 apart span
    // 8*5 + 2 in x.
    CadModel out;
    CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
    cad_linear_placements(cad_v3(1.0, 0.0, 0.0), 5.0, 9, &placements);
    CHECK_MESSAGE(Pattern(&box, body, &placements, CAD_PATTERN_SEPARATE, &out, &bodies, &error), error);
    const CadBox3 first = BodyExtent(&out, bodies.items[0]);
    const CadBox3 last = BodyExtent(&out, bodies.items[bodies.len - 1]);
    CHECK(Near(first.x.lo, 0.0, 1e-12));
    CHECK(Near(last.x.hi, 8.0 * 5.0 + 2.0, 1e-12));
    // The direction is normalised, so its length does not change the step.
    CadModel scaled;
    CadEntityIds scaled_bodies = CAD_ENTITY_IDS_INIT;
    cad_linear_placements(cad_v3(100.0, 0.0, 0.0), 5.0, 9, &placements);
    CHECK_MESSAGE(Pattern(&box, body, &placements, CAD_PATTERN_SEPARATE, &scaled, &scaled_bodies, &error), error);
    CHECK(Near(BodyExtent(&scaled, scaled_bodies.items[scaled_bodies.len - 1]).x.hi, 42.0, 1e-12));

    CadModel grid;
    CadEntityIds grid_bodies = CAD_ENTITY_IDS_INIT;
    cad_grid_placements(cad_v3(1.0, 0.0, 0.0), 5.0, 4, cad_v3(0.0, 1.0, 0.0), 7.0, 3, &placements);
    CHECK_MESSAGE(Pattern(&box, body, &placements, CAD_PATTERN_SEPARATE, &grid, &grid_bodies, &error), error);
    CHECK(grid_bodies.len == 12);
    CHECK(Near(TotalVolume(&grid, &grid_bodies), 24.0 * 12, 1e-9));
    printf("a 4 by 3 grid: 12 bodies, %.6f\n", TotalVolume(&grid, &grid_bodies));

    free(grid_bodies.items);
    cad_model_free(&grid);
    free(scaled_bodies.items);
    cad_model_free(&scaled);
    free(bodies.items);
    cad_model_free(&out);
    free(placements.items);
    cad_model_free(&box);
    str_free(&error);
}

static void TestCircular(void) {
    // A box standing off the axis, so the copies do not overlap.
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    Seed(&box, &body, cad_v3(10.0, -1.0, 0.0), cad_v3(2.0, 2.0, 3.0));
    Str error = STR_INIT;
    CadMat4s placements = {NULL, 0, 0};

    static const int kCounts[] = {2, 3, 6, 12};
    for (size_t i = 0; i < sizeof kCounts / sizeof kCounts[0]; ++i) {
        const int count = kCounts[i];
        CadModel out;
        CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
        cad_circular_placements(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), count, CAD_TWO_PI, true, &placements);
        CHECK_MESSAGE(Pattern(&box, body, &placements, CAD_PATTERN_SEPARATE, &out, &bodies, &error), error);
        CHECK((int)bodies.len == count);
        CHECK(Near(TotalVolume(&out, &bodies), 12.0 * count, 1e-9));
        // Every copy stays the same distance from the axis.
        for (size_t j = 0; j < bodies.len; ++j) {
            const CadBox3 extent = BodyExtent(&out, bodies.items[j]);
            const double radius = hypot(cad_interval_mid(extent.x), cad_interval_mid(extent.y));
            CHECK(Near(radius, 11.0, 1e-9));
        }
        free(bodies.items);
        cad_model_free(&out);
    }
    printf("circular, closed: 2, 3, 6 and 12 about the z axis, each copy still 11 from it\n");

    // `close` is the whole ambiguity of a circular pattern. Six copies
    // spanning a full turn step by 60 degrees; six copies with one at
    // each end of a full turn would put the sixth on top of the first,
    // which is why the open form is meant for a partial sweep.
    CadMat4s closed = {NULL, 0, 0};
    CadMat4s open = {NULL, 0, 0};
    cad_circular_placements(cad_v3(0.0, 0.0, 0.0), cad_v3(0, 0, 1), 6, CAD_TWO_PI, true, &closed);
    cad_circular_placements(cad_v3(0.0, 0.0, 0.0), cad_v3(0, 0, 1), 6, CAD_HALF_PI, false, &open);
    CadModel a;
    CadEntityIds a_bodies = CAD_ENTITY_IDS_INIT;
    CHECK_MESSAGE(Pattern(&box, body, &closed, CAD_PATTERN_SEPARATE, &a, &a_bodies, &error), error);
    CHECK(a_bodies.len == 6);
    CadModel b;
    CadEntityIds b_bodies = CAD_ENTITY_IDS_INIT;
    CHECK_MESSAGE(Pattern(&box, body, &open, CAD_PATTERN_SEPARATE, &b, &b_bodies, &error), error);
    CHECK(b_bodies.len == 6);
    // The open form's last copy is at the full 90 degrees: the seed's
    // centre was on +x, so the last one's is on +y.
    const CadBox3 last = BodyExtent(&b, b_bodies.items[b_bodies.len - 1]);
    CHECK(Near(cad_interval_mid(last.x), 0.0, 1e-9));
    CHECK(Near(cad_interval_mid(last.y), 11.0, 1e-9));
    printf("circular, open: six copies over 90 degrees put the last one on the y axis\n");

    // A closed full turn asked for with `close` false doubles up on the
    // seed, and that duplicate is dropped rather than handed to a boolean
    // that cannot resolve it.
    CadModel doubled;
    CadEntityIds doubled_bodies = CAD_ENTITY_IDS_INIT;
    cad_circular_placements(cad_v3(0.0, 0.0, 0.0), cad_v3(0, 0, 1), 7, CAD_TWO_PI, false, &placements);
    CHECK_MESSAGE(Pattern(&box, body, &placements, CAD_PATTERN_SEPARATE, &doubled, &doubled_bodies, &error), error);
    CHECK(doubled_bodies.len == 6);
    printf("and a full turn with a copy at each end drops the repeat: 7 asked, 6 placed\n");

    free(doubled_bodies.items);
    cad_model_free(&doubled);
    free(b_bodies.items);
    cad_model_free(&b);
    free(a_bodies.items);
    cad_model_free(&a);
    free(open.items);
    free(closed.items);
    free(placements.items);
    cad_model_free(&box);
    str_free(&error);
}

static void TestMirror(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    Seed(&box, &body, cad_v3(1.0, 0.0, 0.0), cad_v3(2.0, 3.0, 4.0));
    Str error = STR_INIT;
    CadMat4s placements = {NULL, 0, 0};
    CadModel out;
    CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
    cad_mirror_placements(cad_v3(0.0, 0.0, 0.0), cad_v3(1.0, 0.0, 0.0), &placements);
    CHECK_MESSAGE(Pattern(&box, body, &placements, CAD_PATTERN_SEPARATE, &out, &bodies, &error), error);
    CHECK(bodies.len == 2);
    // Both positive, both the same size: a mirrored copy that kept its
    // handedness would show here as -24 and a total of 0.
    CHECK(Near(SolidVolume(&out, bodies.items[0]), 24.0, 1e-9));
    CHECK(Near(SolidVolume(&out, bodies.items[1]), 24.0, 1e-9));
    CHECK(Near(TotalVolume(&out, &bodies), 48.0, 1e-9));
    const CadBox3 reflected = BodyExtent(&out, bodies.items[1]);
    CHECK(Near(reflected.x.lo, -3.0, 1e-12) && Near(reflected.x.hi, -1.0, 1e-12));
    printf("mirror: both copies %.6f, the reflection in x [%.1f, %.1f]\n", SolidVolume(&out, bodies.items[1]),
           reflected.x.lo, reflected.x.hi);

    // Mirroring something that straddles the plane puts the copy on top
    // of the original. Separately that is legal; merged it is the
    // coincident-face case, and is reported.
    CadEntityId straddling = CAD_NO_ENTITY;
    CadModel centred;
    Seed(&centred, &straddling, cad_v3(-1.0, 0.0, 0.0), cad_v3(2.0, 3.0, 4.0));
    CadModel overlap;
    CadEntityIds overlap_bodies = CAD_ENTITY_IDS_INIT;
    cad_mirror_placements(cad_v3(0.0, 0.0, 0.0), cad_v3(1.0, 0.0, 0.0), &placements);
    CHECK_MESSAGE(Pattern(&centred, straddling, &placements, CAD_PATTERN_SEPARATE, &overlap, &overlap_bodies, &error),
                  error);
    CHECK(overlap_bodies.len == 2);

    free(overlap_bodies.items);
    cad_model_free(&overlap);
    cad_model_free(&centred);
    free(bodies.items);
    cad_model_free(&out);
    free(placements.items);
    cad_model_free(&box);
    str_free(&error);
}

static void TestSketchDriven(void) {
    CadSketch sketch;
    cad_sketch_init(&sketch);
    cad_sketch_plane_free(&sketch.plane);
    AxisAlignedPlane(&sketch.plane);
    const CadSketchId a = cad_sketch_add_point(&sketch, cad_v2(0.0, 0.0), false);
    const CadSketchId b = cad_sketch_add_point(&sketch, cad_v2(6.0, 0.0), false);
    const CadSketchId c = cad_sketch_add_point(&sketch, cad_v2(6.0, 8.0), false);
    const CadSketchId d = cad_sketch_add_point(&sketch, cad_v2(-4.0, 5.0), false);

    CadMat4s placements = {NULL, 0, 0};
    Str error = STR_INIT;
    const CadSketchId abcd[] = {a, b, c, d};
    CHECK_MESSAGE(cad_sketch_placements(&sketch, abcd, 4, &placements, &error), error);
    CHECK(placements.len == 4);

    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    Seed(&box, &body, cad_v3(0.0, 0.0, 0.0), cad_v3(1.0, 1.0, 1.0));
    CadModel out;
    CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
    CHECK_MESSAGE(Pattern(&box, body, &placements, CAD_PATTERN_SEPARATE, &out, &bodies, &error), error);
    CHECK(bodies.len == 4);
    CHECK(Near(TotalVolume(&out, &bodies), 4.0, 1e-9));
    printf("sketch-driven: a copy at each of four sketch points, %.6f total\n", TotalVolume(&out, &bodies));

    // Moving the sketch point moves the copy, which is the only reason to
    // drive a pattern from a sketch rather than from four numbers.
    cad_sketch_set_point_position(&sketch, c, cad_v2(20.0, 1.0));
    CadMat4s again = {NULL, 0, 0};
    CHECK_MESSAGE(cad_sketch_placements(&sketch, abcd, 4, &again, &error), error);
    CadModel moved;
    CadEntityIds moved_bodies = CAD_ENTITY_IDS_INIT;
    CHECK_MESSAGE(Pattern(&box, body, &again, CAD_PATTERN_SEPARATE, &moved, &moved_bodies, &error), error);
    CHECK(Near(BodyExtent(&moved, moved_bodies.items[2]).x.lo, 20.0, 1e-9));
    CHECK(Near(TotalVolume(&moved, &moved_bodies), 4.0, 1e-9));

    // One point is a pattern of one thing, which is not a pattern.
    const CadSketchId just_a[] = {a};
    CHECK(!cad_sketch_placements(&sketch, just_a, 1, &placements, &error));
    CHECK(Contains(&error, "at least two"));
    const CadSketchId a_missing[] = {a, 999};
    CHECK(!cad_sketch_placements(&sketch, a_missing, 2, &placements, &error));
    CHECK(Contains(&error, "does not exist"));

    free(moved_bodies.items);
    cad_model_free(&moved);
    free(again.items);
    free(bodies.items);
    cad_model_free(&out);
    cad_model_free(&box);
    free(placements.items);
    str_free(&error);
    cad_sketch_free(&sketch);
}

// --- Merged patterns -----------------------------------------------------

static void TestMerge(void) {
    // The copies have to overlap *transversally*. Stepping a box along
    // one axis leaves its four other faces coplanar with the neighbour's,
    // which is the coincident-face case Part C.4 does not handle -- so
    // the step here is diagonal, and then consecutive copies meet in an
    // ordinary box of overlap and nothing is shared.
    const CadVec3 size = {2.0, 3.0, 4.0};
    const CadVec3 step = {1.5, 0.7, 0.3};
    const double single = size.x * size.y * size.z;
    // [0,2]x[0,3]x[0,4] against the same shifted by `step`.
    const double overlap = (size.x - step.x) * (size.y - step.y) * (size.z - step.z);
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    Seed(&box, &body, cad_v3(0.0, 0.0, 0.0), size);
    Str error = STR_INIT;
    CadMat4s placements = {NULL, 0, 0};

    printf("merged, boxes overlapping their neighbours diagonally:\n");
    static const int kCounts[] = {2, 3, 4};
    for (size_t i = 0; i < sizeof kCounts / sizeof kCounts[0]; ++i) {
        const int count = kCounts[i];
        CadModel out;
        CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
        cad_linear_placements(step, cad_v3_length(step), count, &placements);
        CHECK_MESSAGE(Pattern(&box, body, &placements, CAD_PATTERN_MERGE, &out, &bodies, &error), error);
        CHECK(bodies.len == 1);
        // Only neighbours meet -- copy i and copy i+2 are already clear of
        // each other in x -- so inclusion-exclusion stops at the first term.
        const double expected = single * count - overlap * (count - 1);
        const double volume = SolidVolume(&out, bodies.items[0]);
        printf("  %d copies: %.9f, wanted %.9f\n", count, volume, expected);
        // Looser than the exact checks above, and for a reason worth
        // naming: a merged body's edges were *computed*, by intersecting
        // surfaces to a tolerance, rather than carried across unchanged.
        // The separate patterns are exact because nothing was solved.
        CHECK(Near(volume, expected, 1e-6));
        CHECK(Near(BodyExtent(&out, bodies.items[0]).x.hi, step.x * (count - 1) + size.x, 1e-6));
        free(bodies.items);
        cad_model_free(&out);
    }

    // And the case that does not work, stated rather than hidden: copies
    // that merely abut share a whole face, and Part C.4 says so by name.
    // The separate form still gives the caller something usable.
    CadModel touching;
    CadEntityIds touching_bodies = CAD_ENTITY_IDS_INIT;
    cad_linear_placements(cad_v3(1.0, 0.0, 0.0), size.x, 3, &placements);
    CHECK(!Pattern(&box, body, &placements, CAD_PATTERN_MERGE, &touching, &touching_bodies, &error));
    printf("  abutting copies are refused: %s\n", str_cstr(&error));
    CHECK(Contains(&error, "coincident face"));
    CHECK(Contains(&error, "copy 2 of 3"));
    CadModel apart;
    CadEntityIds apart_bodies = CAD_ENTITY_IDS_INIT;
    cad_linear_placements(cad_v3(1.0, 0.0, 0.0), size.x, 3, &placements);
    CHECK_MESSAGE(Pattern(&box, body, &placements, CAD_PATTERN_SEPARATE, &apart, &apart_bodies, &error), error);
    CHECK(Near(TotalVolume(&apart, &apart_bodies), single * 3, 1e-9));

    free(apart_bodies.items);
    cad_model_free(&apart);
    free(touching_bodies.items);
    cad_model_free(&touching);
    free(placements.items);
    cad_model_free(&box);
    str_free(&error);
}

static void TestRefusals(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    SeedDefault(&box, &body);
    Str error = STR_INIT;
    CadModel out;
    CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
    CadMat4s placements = {NULL, 0, 0};
    CHECK(!Pattern(&box, body, &placements, CAD_PATTERN_SEPARATE, &out, &bodies, &error));
    CHECK(Contains(&error, "at least one"));
    cad_model_free(&out);
    cad_linear_placements(cad_v3(1, 0, 0), 5.0, 3, &placements);
    CHECK(!Pattern(&box, 999, &placements, CAD_PATTERN_SEPARATE, &out, &bodies, &error));
    CHECK(Contains(&error, "no such body"));
    // Counts below one produce no placements, which the pattern then
    // refuses rather than silently returning nothing.
    cad_linear_placements(cad_v3(1, 0, 0), 5.0, 0, &placements);
    CHECK(placements.len == 0);
    cad_circular_placements(cad_v3(0.0, 0.0, 0.0), cad_v3(0, 0, 1), 0, CAD_TWO_PI, true, &placements);
    CHECK(placements.len == 0);
    cad_circular_placements(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 0.0), 4, CAD_TWO_PI, true, &placements);
    CHECK(placements.len == 0);

    free(placements.items);
    free(bodies.items);
    cad_model_free(&out);
    cad_model_free(&box);
    str_free(&error);
}

// --- Composing with the rest of Part E -----------------------------------

static void TestComposeWithFeatures(void) {
    // A filleted, shelled block, patterned. The point is not the number
    // at the end but that a pattern reads whatever Parts E.1 to E.4
    // produced without knowing anything about it.
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    Str error = STR_INIT;
    const CadPCurveOptions popt = CAD_PCURVE_OPTIONS_INIT;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 4.0, 4.0), &box, &body));
    CHECK(cad_build_all_pcurves(&box, &popt, &error));

    CadEntityId edge = CAD_NO_ENTITY;
    const CadBody *solid = cad_model_body(&box, body);
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s < solid->shells.len; ++s) {
        cad_model_edges_of_shell(&box, solid->shells.items[s], &edges);
        for (size_t i = 0; i < edges.len; ++i) {
            const CadEntityId candidate = edges.items[i];
            const CadVec3 p = cad_model_edge_start_point(&box, candidate);
            const CadVec3 q = cad_model_edge_end_point(&box, candidate);
            if (cad_v3_length(cad_v3_sub(p, cad_v3(0.0, 0.0, 0.0))) < 1e-9 &&
                cad_v3_length(cad_v3_sub(q, cad_v3(0.0, 0.0, 4.0))) < 1e-9) {
                edge = candidate;
            }
        }
    }
    free(edges.items);
    CHECK(edge != CAD_NO_ENTITY);
    CadBlendOptions blend = CAD_BLEND_OPTIONS_INIT;
    blend.radius = 0.75;
    CadModel rounded;
    cad_model_init(&rounded);
    CadEntityId rounded_body = CAD_NO_ENTITY;
    CHECK_MESSAGE(cad_blend_edge(&box, body, edge, &blend, &rounded, &rounded_body, &error), error);
    const double one = SolidVolume(&rounded, rounded_body);
    CHECK(one > 0.0);

    CadMat4s placements = {NULL, 0, 0};
    CadModel out;
    CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
    cad_grid_placements(cad_v3(1, 0, 0), 6.0, 3, cad_v3(0, 1, 0), 6.0, 2, &placements);
    CHECK_MESSAGE(Pattern(&rounded, rounded_body, &placements, CAD_PATTERN_SEPARATE, &out, &bodies, &error), error);
    CHECK(bodies.len == 6);
    CHECK(Near(TotalVolume(&out, &bodies), one * 6.0, 1e-6));
    printf("a filleted block patterned 3 by 2: %.6f, which is 6 x %.6f\n", TotalVolume(&out, &bodies), one);

    // And mirrored, where the fillet is what makes the reflection worth
    // checking: a curved face reflected without turning round is exactly
    // how a mirror bug hides.
    CadModel mirrored;
    CadEntityIds mirrored_bodies = CAD_ENTITY_IDS_INIT;
    cad_mirror_placements(cad_v3(-2.0, 0.0, 0.0), cad_v3(1, 0, 0), &placements);
    CHECK_MESSAGE(
        Pattern(&rounded, rounded_body, &placements, CAD_PATTERN_SEPARATE, &mirrored, &mirrored_bodies, &error),
        error);
    CHECK(mirrored_bodies.len == 2);
    CHECK(Near(SolidVolume(&mirrored, mirrored_bodies.items[1]), one, 1e-6));
    CHECK(SolidVolume(&mirrored, mirrored_bodies.items[1]) > 0.0);
    printf("and mirrored, the rounded copy is still %.6f\n", SolidVolume(&mirrored, mirrored_bodies.items[1]));

    free(mirrored_bodies.items);
    cad_model_free(&mirrored);
    free(bodies.items);
    cad_model_free(&out);
    free(placements.items);
    cad_model_free(&rounded);
    cad_model_free(&box);
    str_free(&error);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestTransform();
    TestLinearAndGrid();
    TestCircular();
    TestMirror();
    TestSketchDriven();
    TestMerge();
    TestRefusals();
    TestComposeWithFeatures();
    printf("cad_pattern_test passed (%d checks)\n", g_checks);
    return 0;
}
