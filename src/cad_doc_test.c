// Windowless coverage for cad_doc.h (plans/CAD_FEM_PLAN.md Part F.1).
//
// THE ROUND TRIP IS THE WHOLE TEST, and what makes it a real one is that
// the comparison is made on the *rebuilt geometry*, not on the text.
// Writing a document and reading it back to an identical document proves
// only that the writer and the reader agree with each other. Building a
// part, saving it, loading it, rebuilding from scratch, and getting the
// same volume and the same topology counts proves the thing anyone cares
// about: that a `.mepcad` file carries the operations rather than their
// result, and that replaying them reproduces the part.
//
// A second round trip on top of the first is worth its line: writing what
// was read has to give back byte-for-byte the same text, which catches a
// field that the reader quietly drops and the writer then supplies a
// default for -- the failure mode where the first round trip passes and
// the second one is where the loss shows.

#include "cad_doc.h"

#include "base/array.h"
#include "base/str.h"
#include "cad_pcurve.h"
#include "cad_tessellate.h"
#include "cad_validate.h"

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

static void CheckMessage(bool condition, const char *expression, int line, const Str *message) {
    if (!condition && message->len > 0) fprintf(stderr, "  reported: %s\n", str_cstr(message));
    Check(condition, expression, line);
}
#define CHECK_MESSAGE(condition, message) CheckMessage((condition), #condition, __LINE__, (message))

static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }

static bool HasText(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

static bool SameText(const Str *a, const Str *b) { return sv_eq(str_view(a), str_view(b)); }

static bool IntsEqual(const CadInts *a, const CadInts *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; ++i)
        if (a->items[i] != b->items[i]) return false;
    return true;
}
static bool DoublesEqual(const CadDoubles *a, const CadDoubles *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; ++i)
        if (!(a->items[i] == b->items[i])) return false;
    return true;
}
static bool BoolsEqual(const CadBools *a, const CadBools *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; ++i)
        if (a->items[i] != b->items[i]) return false;
    return true;
}

// `out` is initialised here; cad_sketch_plane_free it.
static void AxisAlignedPlane(double z, CadSketchPlane *out) {
    cad_plane_from_normal(cad_v3(0.0, 0.0, z), cad_v3(0.0, 0.0, 1.0), out);
    out->x_axis = cad_v3(1.0, 0.0, 0.0);
    out->y_axis = cad_v3(0.0, 1.0, 0.0);
}

// A sketch on the axis-aligned plane at height z (holding only its origin
// point, as the plane constructor's sketch does). cad_sketch_free it.
static void SketchOnPlane(double z, CadSketch *out) {
    CadSketchPlane plane;
    AxisAlignedPlane(z, &plane);
    cad_sketch_init(out);
    cad_sketch_plane_free(&out->plane);
    cad_sketch_plane_copy(&out->plane, &plane);
    cad_sketch_plane_free(&plane);
}

typedef struct Summary {
    double volume;
    int bodies;
    CadTopologyCounts counts;
} Summary;

// What a rebuilt tree actually produced, measured the way everything else
// in Part E measures it: validated, tessellated, checked watertight.
static Summary Measure(CadFeatureTree *tree) {
    Summary summary;
    memset(&summary, 0, sizeof summary);
    Str error = STR_INIT;
    if (!cad_feature_tree_rebuild(tree, &error)) {
        fprintf(stderr, "  rebuild failed: %s\n", str_cstr(&error));
        for (size_t i = 0; i < tree->features.len; ++i) {
            const CadFeature *feature = &tree->features.items[i];
            const CadFeatureResult *result = cad_feature_tree_result_of(tree, feature->id);
            if (result != NULL && !result->ok) {
                fprintf(stderr, "    feature %d (%s): %s\n", feature->id, str_cstr(&feature->name),
                        str_cstr(&result->error));
            }
        }
        Check(false, "tree->Rebuild", __LINE__);
    }
    const CadModel *model = &tree->model;
    const CadValidationOptions validation = cad_validation_options_default();
    const CadTessellationOptions tessellation = CAD_TESSELLATION_OPTIONS_INIT;
    for (size_t b = 0; b < tree->bodies.len; ++b) {
        const CadEntityId body = tree->bodies.items[b];
        CadValidationReport report;
        cad_validation_report_init(&report);
        Check(cad_validate_body(model, body, &report, &validation), "ValidateBody", __LINE__);
        cad_validation_report_free(&report);
        CadTessellationMesh mesh;
        cad_tessellation_mesh_init(&mesh);
        Check(cad_tessellate_body(model, body, &tessellation, &mesh, &error), "TessellateBody", __LINE__);
        Check(cad_tessellation_mesh_is_closed(&mesh), "mesh.IsClosed()", __LINE__);
        summary.volume += cad_tessellation_mesh_signed_volume(&mesh);
        cad_tessellation_mesh_free(&mesh);
        const CadTopologyCounts counts = cad_model_counts_of_body(model, body);
        summary.counts.vertices += counts.vertices;
        summary.counts.edges += counts.edges;
        summary.counts.faces += counts.faces;
        summary.counts.loops += counts.loops;
        summary.counts.shells += counts.shells;
        summary.counts.holes += counts.holes;
        ++summary.bodies;
    }
    str_free(&error);
    return summary;
}

static bool Same(const Summary *a, const Summary *b) {
    return Near(a->volume, b->volume, 1e-9) && a->bodies == b->bodies &&
           a->counts.vertices == b->counts.vertices && a->counts.edges == b->counts.edges &&
           a->counts.faces == b->counts.faces && a->counts.loops == b->counts.loops &&
           a->counts.shells == b->counts.shells && a->counts.holes == b->counts.holes;
}

static void Rectangle(CadSketch *sketch, CadVec2 lo, CadVec2 hi) {
    const CadSketchId a = cad_sketch_add_point(sketch, lo, false);
    const CadSketchId b = cad_sketch_add_point(sketch, cad_v2(hi.x, lo.y), false);
    const CadSketchId c = cad_sketch_add_point(sketch, hi, false);
    const CadSketchId d = cad_sketch_add_point(sketch, cad_v2(lo.x, hi.y), false);
    cad_sketch_add_line_from_points(sketch, a, b, false);
    cad_sketch_add_line_from_points(sketch, b, c, false);
    cad_sketch_add_line_from_points(sketch, c, d, false);
    cad_sketch_add_line_from_points(sketch, d, a, false);
}

// --- Sketches on their own -----------------------------------------------

static void TestSketchRoundTrip(void) {
    // Everything a sketch can hold, so that a field nobody exercised is
    // not a field nobody serialised.
    CadSketch sketch;
    SketchOnPlane(2.5, &sketch);
    sketch.plane.offset = 1.25;
    Rectangle(&sketch, cad_v2(0.0, 0.0), cad_v2(8.0, 5.0));
    const CadSketchId circle = cad_sketch_add_circle(&sketch, cad_v2(4.0, 2.5), 1.5, false);
    const CadSketchId arc = cad_sketch_add_arc(&sketch, cad_v2(1.0, 1.0), cad_v2(2.0, 1.0), cad_v2(1.0, 2.0), false,
                                               false);
    const CadSketchId ellipse = cad_sketch_add_ellipse(&sketch, cad_v2(6.0, 4.0), 1.2, 0.6, 0.4, true);
    const CadVec2 control[] = {{0.0, 0.0}, {1.0, 2.0}, {3.0, -1.0}, {5.0, 1.0}};
    const CadSketchId spline = cad_sketch_add_spline(&sketch, control, 4, 3, false);
    const CadSketchId centre = cad_sketch_add_point(&sketch, cad_v2(4.0, 2.5), true);
    cad_sketch_set_scalar_fixed(&sketch, ellipse, 1, true);
    const CadSketchId dimension = cad_sketch_constrain(&sketch, CAD_CONSTRAINT_RADIUS, NULL, 0, &circle, 1, 1.5);
    const CadSketchId coincident[] = {centre, centre};
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_COINCIDENT, coincident, 2, NULL, 0, 0.0);
    cad_sketch_constrain(&sketch, CAD_CONSTRAINT_POINT_ON_OBJECT, &centre, 1, &spline, 1, 0.0);
    CadSketchConstraint reference;
    cad_sketch_constraint_init(&reference);
    reference.kind = CAD_CONSTRAINT_DISTANCE;
    array_push(&reference.points, centre);
    array_push(&reference.points, sketch.origin);
    reference.value = 4.7;
    reference.driving = false;
    cad_sketch_add_constraint(&sketch, &reference);
    cad_sketch_constraint_free(&reference);

    Str text = STR_INIT;
    cad_doc_write_sketch(&sketch, &text);
    CadSketch back;
    cad_sketch_init(&back);
    Str error = STR_INIT;
    CHECK_MESSAGE(cad_doc_read_sketch(str_view(&text), &back, &error), &error);

    // Ids first, because everything else refers to them.
    CHECK(back.origin == sketch.origin);
    CHECK(back.next_id == sketch.next_id);
    CHECK(back.points.len == sketch.points.len);
    CHECK(back.entities.len == sketch.entities.len);
    CHECK(back.constraints.len == sketch.constraints.len);
    for (size_t i = 0; i < sketch.points.len; ++i) {
        CHECK(back.points.items[i].id == sketch.points.items[i].id);
        CHECK(cad_v2_length(cad_v2_sub(back.points.items[i].position, sketch.points.items[i].position)) < 1e-15);
        CHECK(back.points.items[i].fixed == sketch.points.items[i].fixed);
    }
    for (size_t i = 0; i < sketch.entities.len; ++i) {
        const CadSketchEntity *a = &sketch.entities.items[i];
        const CadSketchEntity *b = &back.entities.items[i];
        CHECK(a->id == b->id && a->kind == b->kind && a->construction == b->construction);
        CHECK(IntsEqual(&a->points, &b->points));
        CHECK(DoublesEqual(&a->scalars, &b->scalars));
        CHECK(BoolsEqual(&a->scalar_fixed, &b->scalar_fixed));
        CHECK(a->arc_ccw == b->arc_ccw && a->degree == b->degree && DoublesEqual(&a->knots, &b->knots));
    }
    for (size_t i = 0; i < sketch.constraints.len; ++i) {
        const CadSketchConstraint *a = &sketch.constraints.items[i];
        const CadSketchConstraint *b = &back.constraints.items[i];
        CHECK(a->id == b->id && a->kind == b->kind && a->driving == b->driving);
        CHECK(IntsEqual(&a->points, &b->points) && IntsEqual(&a->entities, &b->entities));
        CHECK(Near(a->value, b->value, 1e-15));
    }
    // The plane, including the offset a boss standing off a face needs.
    CHECK(cad_v3_length(cad_v3_sub(back.plane.origin, sketch.plane.origin)) < 1e-15);
    CHECK(cad_v3_length(cad_v3_sub(back.plane.x_axis, sketch.plane.x_axis)) < 1e-15);
    CHECK(Near(back.plane.offset, 1.25, 1e-15));
    (void)arc;
    (void)dimension;

    // Writing what was read gives the same text. This is what catches a
    // field the reader drops and the writer then defaults.
    Str rewritten = STR_INIT;
    cad_doc_write_sketch(&back, &rewritten);
    CHECK(SameText(&rewritten, &text));
    str_free(&rewritten);
    printf("sketch round trip: %d points, %d entities, %d constraints, identical on rewrite\n", (int)sketch.points.len,
           (int)sketch.entities.len, (int)sketch.constraints.len);

    // An attached plane carries its Part B.4 name, which is the thing
    // that makes a sketch on a face reopen still attached to that face.
    CadSketch attached;
    SketchOnPlane(0.0, &attached);
    attached.plane.attached = true;
    attached.plane.face.generating_feature = 7;
    str_set(&attached.plane.face.role, SV_LIT("end"));
    attached.plane.face.surface_kind = CAD_SURFACE_CYLINDER;
    attached.plane.face.curve_kind = CAD_CURVE_CIRCLE;
    attached.plane.face.sample_point = cad_v3(1.0, 2.0, 3.0);
    attached.plane.face.sample_direction = cad_v3(0.0, 0.0, 1.0);
    array_clear(&attached.plane.face.neighbour_features);
    array_push(&attached.plane.face.neighbour_features, 1);
    array_push(&attached.plane.face.neighbour_features, 4);
    array_push(&attached.plane.face.neighbour_features, 9);
    attached.plane.face.loop_count = 2;
    attached.plane.face.edge_count = 5;
    CadSketch attached_back;
    cad_sketch_init(&attached_back);
    Str attached_text = STR_INIT;
    cad_doc_write_sketch(&attached, &attached_text);
    CHECK_MESSAGE(cad_doc_read_sketch(str_view(&attached_text), &attached_back, &error), &error);
    str_free(&attached_text);
    CHECK(attached_back.plane.attached);
    CHECK(attached_back.plane.face.generating_feature == 7);
    CHECK(sv_eq_cstr(str_view(&attached_back.plane.face.role), "end"));
    CHECK(attached_back.plane.face.surface_kind == CAD_SURFACE_CYLINDER);
    const CadInts *neighbours = &attached_back.plane.face.neighbour_features;
    CHECK(neighbours->len == 3 && neighbours->items[0] == 1 && neighbours->items[1] == 4 && neighbours->items[2] == 9);
    CHECK(attached_back.plane.face.loop_count == 2);
    CHECK(attached_back.plane.face.edge_count == 5);
    printf("a sketch attached to a face carries its persistent name across\n");

    cad_sketch_free(&attached_back);
    cad_sketch_free(&attached);
    str_free(&error);
    cad_sketch_free(&back);
    str_free(&text);
    cad_sketch_free(&sketch);
}

// --- Whole documents ------------------------------------------------------

// The part is deliberately not a box: a plate with a hole through it, a
// boss on top, and a revolve, so that the tree has several features of
// different kinds referring to each other. `document` is initialised here.
static void BuildPart(CadDoc *document) {
    cad_doc_init(document);
    str_set(&document->title, SV_LIT("bracket"));
    str_set(&document->notes, SV_LIT("a plate, a hole, a boss and a revolved collar"));

    CadSketch outline;
    SketchOnPlane(0.0, &outline);
    Rectangle(&outline, cad_v2(0.0, 0.0), cad_v2(10.0, 6.0));
    const int outline_id = cad_feature_tree_add_sketch(&document->tree, &outline, SV_LIT("outline"));
    cad_sketch_free(&outline);

    CadFeature plate;
    cad_feature_init(&plate);
    plate.kind = CAD_FEATURE_EXTRUDE;
    str_set(&plate.name, SV_LIT("plate"));
    plate.sketch = outline_id;
    plate.distance = 2.0;
    cad_feature_tree_add_feature(&document->tree, &plate);
    cad_feature_free(&plate);

    CadSketch hole;
    SketchOnPlane(0.0, &hole);
    cad_sketch_add_circle(&hole, cad_v2(3.0, 3.0), 1.0, false);
    const int hole_id = cad_feature_tree_add_sketch(&document->tree, &hole, SV_LIT("hole"));
    cad_sketch_free(&hole);

    CadFeature drill;
    cad_feature_init(&drill);
    drill.kind = CAD_FEATURE_EXTRUDE;
    str_set(&drill.name, SV_LIT("hole"));
    drill.sketch = hole_id;
    drill.combine = CAD_COMBINE_CUT;
    drill.end = CAD_EXTRUDE_THROUGH_ALL;
    cad_feature_tree_add_feature(&document->tree, &drill);
    cad_feature_free(&drill);

    // The boss starts *inside* the plate rather than exactly on its top
    // face. Starting it flush would put two coincident faces in front of
    // the union, which Part C.4 does not handle -- a real limitation,
    // recorded there, and not one this test exists to rediscover.
    CadSketch boss;
    SketchOnPlane(1.5, &boss);
    cad_sketch_add_circle(&boss, cad_v2(7.0, 3.0), 1.2, false);
    const int boss_id = cad_feature_tree_add_sketch(&document->tree, &boss, SV_LIT("boss"));
    cad_sketch_free(&boss);

    CadFeature stand;
    cad_feature_init(&stand);
    stand.kind = CAD_FEATURE_EXTRUDE;
    str_set(&stand.name, SV_LIT("boss"));
    stand.sketch = boss_id;
    stand.distance = 3.5;
    stand.combine = CAD_COMBINE_ADD;
    cad_feature_tree_add_feature(&document->tree, &stand);
    cad_feature_free(&stand);
}

static void TestDocumentRoundTrip(void) {
    CadDoc original;
    BuildPart(&original);
    const Summary before = Measure(&original.tree);
    printf("the part: %.6f in %d body, %d faces, %d edges, %d vertices\n", before.volume, before.bodies,
           before.counts.faces, before.counts.edges, before.counts.vertices);
    CHECK(before.volume > 0.0);

    Str text = STR_INIT;
    cad_doc_write(&original, &text);
    CadDoc reopened;
    cad_doc_init(&reopened);
    Str error = STR_INIT;
    CHECK_MESSAGE(cad_doc_read(str_view(&text), &reopened, &error), &error);
    CHECK(sv_eq_cstr(str_view(&reopened.title), "bracket"));
    CHECK(SameText(&reopened.notes, &original.notes));
    CHECK(reopened.tree.features.len == original.tree.features.len);

    // NOT EVALUATED ON LOAD. That is the claim the format exists to make,
    // so it is checked rather than assumed: what came back is a list of
    // operations with no geometry attached until it is replayed.
    CHECK(reopened.tree.bodies.len == 0);
    CHECK(reopened.tree.model.faces.len == 0);

    const Summary after = Measure(&reopened.tree);
    printf("rebuilt from the file: %.6f in %d body, %d faces, %d edges, %d vertices\n", after.volume, after.bodies,
           after.counts.faces, after.counts.edges, after.counts.vertices);
    CHECK(Same(&before, &after));

    // Byte-for-byte on rewrite.
    Str rewritten = STR_INIT;
    cad_doc_write(&reopened, &rewritten);
    CHECK(SameText(&rewritten, &text));
    str_free(&rewritten);
    printf("and rewriting it gives the same %d bytes back\n", (int)text.len);

    // The whole point of keeping the tree: change a number in the
    // reopened document and the part follows, exactly as it would have in
    // the one it was saved from. Four rather than five, so the boss still
    // stands proud of the plate instead of ending flush with it -- see
    // the note in BuildPart.
    for (size_t i = 0; i < reopened.tree.features.len; ++i) {
        const CadFeature *feature = &reopened.tree.features.items[i];
        if (!sv_eq_cstr(str_view(&feature->name), "plate")) continue;
        cad_feature_tree_get_mutable(&reopened.tree, feature->id)->distance = 4.0;
        break;
    }
    for (size_t i = 0; i < original.tree.features.len; ++i) {
        const CadFeature *feature = &original.tree.features.items[i];
        if (!sv_eq_cstr(str_view(&feature->name), "plate")) continue;
        cad_feature_tree_get_mutable(&original.tree, feature->id)->distance = 4.0;
        break;
    }
    const Summary thicker_here = Measure(&original.tree);
    const Summary thicker_there = Measure(&reopened.tree);
    CHECK(Same(&thicker_here, &thicker_there));
    CHECK(thicker_there.volume > after.volume);
    printf("thickened to 4 after reopening: %.6f, the same as thickening the original\n", thicker_there.volume);

    str_free(&error);
    cad_doc_free(&reopened);
    str_free(&text);
    cad_doc_free(&original);
}

// Replaces the first `from` in `s` with `to`; the position, or SV_NPOS.
static size_t ReplaceFirst(Str *s, const char *from, const char *to) {
    const size_t at = sv_find(str_view(s), sv_from_cstr(from), 0);
    if (at == SV_NPOS) return at;
    str_erase(s, at, strlen(from));
    str_insert(s, at, sv_from_cstr(to));
    return at;
}

static void TestVersionAndRefusals(void) {
    CadDoc document;
    BuildPart(&document);
    Str text = STR_INIT;
    cad_doc_write(&document, &text);
    Str error = STR_INIT;

    int version = -1;
    CHECK_MESSAGE(cad_doc_version(str_view(&text), &version, &error), &error);
    CHECK(version == CAD_DOCUMENT_VERSION);

    // A file from a newer mep is refused by name, not half-read. This is
    // the only thing versioning buys, and it only works if it was there
    // from the first release.
    Str future = str_from(str_view(&text));
    const size_t at = ReplaceFirst(&future, "\"version\":1", "\"version\":99");
    CHECK(at != SV_NPOS);
    CadDoc out;
    cad_doc_init(&out);
    CHECK(!cad_doc_read(str_view(&future), &out, &error));
    printf("a document from the future: %s\n", str_cstr(&error));
    CHECK(HasText(&error, "newer mep"));
    CHECK(out.tree.features.len == 0);

    // Not a document at all.
    CHECK(!cad_doc_read(SV_LIT("this is not JSON"), &out, &error));
    CHECK(HasText(&error, "did not parse"));
    CHECK(!cad_doc_read(SV_LIT("{\"format\":\"something-else\"}"), &out, &error));
    CHECK(HasText(&error, "not a .mepcad"));
    CHECK(!cad_doc_read(SV_LIT("{\"format\":\"mepcad\"}"), &out, &error));
    CHECK(HasText(&error, "which version"));

    // An unknown kind is named rather than defaulted, because defaulting
    // it would open the file as a different shape.
    Str broken = str_from(str_view(&text));
    const size_t kind_at = ReplaceFirst(&broken, "\"kind\":\"extrude\"", "\"kind\":\"wormhole\"");
    CHECK(kind_at != SV_NPOS);
    CHECK(!cad_doc_read(str_view(&broken), &out, &error));
    printf("an unknown feature kind: %s\n", str_cstr(&error));
    CHECK(HasText(&error, "wormhole"));

    CadSketch not_a_sketch;
    cad_sketch_init(&not_a_sketch);
    CHECK(!cad_doc_read_sketch(SV_LIT("{\"format\":\"mepcad\"}"), &not_a_sketch, &error));
    CHECK(HasText(&error, "not a sketch"));
    CHECK(!cad_doc_read_sketch(SV_LIT("}{"), &not_a_sketch, &error));
    CHECK(HasText(&error, "did not parse"));

    cad_sketch_free(&not_a_sketch);
    str_free(&broken);
    cad_doc_free(&out);
    str_free(&future);
    str_free(&error);
    str_free(&text);
    cad_doc_free(&document);
}

static void TestEmptyAndSuppressed(void) {
    // An empty document is a document.
    CadDoc empty;
    cad_doc_init(&empty);
    Str error = STR_INIT;
    CadDoc back;
    cad_doc_init(&back);
    Str empty_text = STR_INIT;
    cad_doc_write(&empty, &empty_text);
    CHECK_MESSAGE(cad_doc_read(str_view(&empty_text), &back, &error), &error);
    CHECK(back.tree.features.len == 0);
    Str back_text = STR_INIT;
    cad_doc_write(&back, &back_text);
    Str empty_again = STR_INIT;
    cad_doc_write(&empty, &empty_again);
    CHECK(SameText(&back_text, &empty_again));
    str_free(&empty_again);
    str_free(&back_text);
    str_free(&empty_text);

    // Suppression is part of the document, and it has to survive on both
    // kinds of feature -- a sketch and an operation -- because they take
    // different paths back in. Both of the things called "boss" are
    // suppressed here: the sketch that holds its profile and the extrude
    // that uses it. What is left is the plate with its hole, which still
    // builds.
    CadDoc document;
    BuildPart(&document);
    for (size_t i = 0; i < document.tree.features.len; ++i) {
        const CadFeature *feature = &document.tree.features.items[i];
        if (sv_eq_cstr(str_view(&feature->name), "boss"))
            cad_feature_tree_get_mutable(&document.tree, feature->id)->suppressed = true;
    }
    const Summary suppressed = Measure(&document.tree);
    CadDoc reopened;
    cad_doc_init(&reopened);
    Str text = STR_INIT;
    cad_doc_write(&document, &text);
    CHECK_MESSAGE(cad_doc_read(str_view(&text), &reopened, &error), &error);
    str_free(&text);
    int suppressed_count = 0;
    for (size_t i = 0; i < reopened.tree.features.len; ++i) {
        if (reopened.tree.features.items[i].suppressed) ++suppressed_count;
    }
    CHECK(suppressed_count == 2);
    int suppressed_sketches = 0;
    for (size_t i = 0; i < reopened.tree.features.len; ++i) {
        const CadFeature *feature = &reopened.tree.features.items[i];
        if (feature->suppressed && feature->kind == CAD_FEATURE_SKETCH) ++suppressed_sketches;
    }
    CHECK(suppressed_sketches == 1);
    const Summary reopened_suppressed = Measure(&reopened.tree);
    CHECK(Same(&suppressed, &reopened_suppressed));
    printf("suppression survives, on a feature and on a sketch\n");

    cad_doc_free(&reopened);
    cad_doc_free(&document);
    cad_doc_free(&back);
    str_free(&error);
    cad_doc_free(&empty);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestSketchRoundTrip();
    TestDocumentRoundTrip();
    TestVersionAndRefusals();
    TestEmptyAndSuppressed();
    printf("cad_doc_test passed (%d checks)\n", g_checks);
    return 0;
}
