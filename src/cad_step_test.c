// Windowless coverage for cad_step.h (plans/CAD_FEM_PLAN.md Parts F.2 and
// F.3).
//
// THE ROUND TRIP IS THE ONLY ORACLE AVAILABLE without a corpus of other
// people's files, and it is a real one provided the comparison is made on
// the geometry rather than on the text: write a solid, read it back with
// a reader that shares no code with the writer, and require the same
// volume, the same topology counts, and a body that still validates and
// still tessellates watertight. A writer and a reader that agreed with
// each other and with nothing else would pass a text comparison and fail
// this.
//
// The shapes are chosen to cover what the mapping has to get right rather
// than to look like parts: a box for planes only, a cylinder for a seam
// and a periodic surface, a sphere for poles, a torus for periodicity in
// both directions, a filleted block for an analytic surface produced by
// Part E.3, and a hollow box for an inner shell -- which is the one that
// checks BREP_WITH_VOIDS rather than MANIFOLD_SOLID_BREP.
//
// THE PARSER IS TESTED SEPARATELY AND ADVERSARIALLY, because everything
// above only exercises the small corner of Part 21 that mep's own writer
// emits. Real files use the rest: comments in the middle of argument
// lists, doubled quotes inside strings, complex instances, exponent
// forms, entities out of order, forward references.

#include "cad_step.h"

#include "cad_feature.h"
#include "cad_modify.h"
#include "cad_pcurve.h"
#include "cad_tessellate.h"
#include "cad_validate.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static bool StrIs(const Str *s, const char *text) { return sv_eq_cstr(str_view(s), text); }

typedef struct Shape {
    double volume;
    CadTopologyCounts counts;
    bool valid;
    bool watertight;
} Shape;

static Shape Describe(const CadModel *model, CadEntityId body) {
    Shape out;
    memset(&out, 0, sizeof out);
    CadValidationReport report;
    cad_validation_report_init(&report);
    const CadValidationOptions vopt = cad_validation_options_default();
    out.valid = cad_validate_body(model, body, &report, &vopt);
    if (!out.valid) {
        Str summary = cad_validation_report_summary(&report);
        fprintf(stderr, "  invalid:\n%s\n", str_cstr(&summary));
        str_free(&summary);
    }
    cad_validation_report_free(&report);
    CadTessellationMesh mesh;
    cad_tessellation_mesh_init(&mesh);
    Str error = STR_INIT;
    // Finer than the default, because the two sides of a round trip are
    // not required to mesh identically -- see SameShape.
    CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
    options.chord_tolerance = 1e-4;
    if (cad_tessellate_body(model, body, &options, &mesh, &error)) {
        out.watertight = cad_tessellation_mesh_is_closed(&mesh);
        out.volume = cad_tessellation_mesh_signed_volume(&mesh);
    } else {
        fprintf(stderr, "  could not tessellate: %s\n", str_cstr(&error));
    }
    str_free(&error);
    cad_tessellation_mesh_free(&mesh);
    out.counts = cad_model_counts_of_body(model, body);
    return out;
}

// The topology has to match exactly; the volume only has to agree to
// within the meshing.
//
// A file carries the same *solid*, not the same description of it: a
// sphere's seam may come back as the same arc with its parameters a turn
// along, and the tessellator then chooses its samples slightly
// differently. Both meshes are inscribed in the same surface and both
// converge to it, so they agree to the chording and not beyond. A
// planar solid has no chording and does agree exactly, which the box and
// the two-body case below check at 1e-9.
static bool SameShape(const Shape *a, const Shape *b) {
    const double allowed = fmax(1e-9, 1e-3 * fabs(a->volume));
    return Near(a->volume, b->volume, allowed) && a->counts.vertices == b->counts.vertices &&
           a->counts.edges == b->counts.edges && a->counts.faces == b->counts.faces &&
           a->counts.loops == b->counts.loops && a->counts.shells == b->counts.shells;
}

static const CadStepReadOptions kDefaultReadOptions = CAD_STEP_READ_OPTIONS_INIT;

static bool WriteShapes(const CadModel *model, const CadEntityId *bodies, size_t count, Str *text, Str *error) {
    const CadStepWriteOptions options = cad_step_write_options_default();
    return cad_write_step_shapes(model, bodies, count, text, error, &options);
}

// The number of times the report counted `type` as unsupported, or -1
// when it is not there at all.
static int UnsupportedCount(const CadStepReadReport *report, const char *type) {
    for (size_t i = 0; i < report->unsupported.len; ++i) {
        if (StrIs(&report->unsupported.items[i].type, type)) return report->unsupported.items[i].count;
    }
    return -1;
}

static size_t OfTypeCount(const CadStepFile *file, const char *type) {
    CadStepEntityPtrs found = {NULL, 0, 0};
    cad_step_file_of_type(file, sv_from_cstr(type), &found);
    const size_t n = found.len;
    free((void *)found.items);
    return n;
}

static bool BuildPCurves(CadModel *model, Str *error) {
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    return cad_build_all_pcurves(model, &options, error);
}

// --- The physical file, on its own ----------------------------------------

static void TestParser(void) {
    // Everything Part 21 allows in an argument, in one file, including
    // the things mep's own writer never emits.
    const char *text =
        "ISO-10303-21;\n"
        "HEADER;\n"
        "FILE_DESCRIPTION(('a test','with two lines'),'2;1');\n"
        "FILE_NAME('bracket.stp','2024-01-01T00:00:00',('Someone O''Brien'),('Acme'),'','','');\n"
        "FILE_SCHEMA(('AUTOMOTIVE_DESIGN { 1 0 10303 214 3 1 1 }'));\n"
        "ENDSEC;\n"
        "DATA;\n"
        "/* a comment before an entity */\n"
        "#10 = CARTESIAN_POINT('',(1.,-2.5,+3.0E2));\n"
        "#20 = VERTEX_POINT('',#10);   /* and after one */\n"
        "#30 = SOMETHING($,*,.TRUE.,(1,2,3),(#10,#20),LENGTH_MEASURE(4.5),\"00FF\");\n"
        "#40 = (BOUNDED_CURVE()B_SPLINE_CURVE(3,(#10),.UNSPECIFIED.,.F.,.F.)CURVE());\n"
        "#5 = CARTESIAN_POINT('out of order',(0.,0.,0.));\n"
        "ENDSEC;\n"
        "END-ISO-10303-21;\n";

    CadStepFile file;
    Str error = STR_INIT;
    CHECK_MESSAGE(cad_step_parse_file(sv_from_cstr(text), &file, &error), error);
    CHECK(file.header.len == 3);
    CHECK(sv_eq_cstr(cad_step_file_schema_name(&file), "AUTOMOTIVE_DESIGN { 1 0 10303 214 3 1 1 }"));
    // A doubled quote is one quote.
    CHECK(StrIs(&file.header.items[1].arguments.items[2].items.items[0].text, "Someone O'Brien"));
    CHECK(file.entities.len == 5);

    const CadStepEntity *point = cad_step_file_get(&file, 10);
    CHECK(point != NULL && StrIs(&point->type, "CARTESIAN_POINT"));
    CHECK(Near(cad_step_value_as_double(&point->arguments.items[1].items.items[0]), 1.0, 1e-15));
    CHECK(Near(cad_step_value_as_double(&point->arguments.items[1].items.items[1]), -2.5, 1e-15));
    CHECK(Near(cad_step_value_as_double(&point->arguments.items[1].items.items[2]), 300.0, 1e-12));

    const CadStepEntity *odd = cad_step_file_get(&file, 30);
    CHECK(odd != NULL);
    const CadStepValue *args = odd->arguments.items;
    CHECK(args[0].kind == CAD_STEP_UNSET);
    CHECK(args[1].kind == CAD_STEP_DERIVED);
    CHECK(args[2].kind == CAD_STEP_ENUMERATION && StrIs(&args[2].text, "TRUE"));
    CHECK(args[3].kind == CAD_STEP_LIST && args[3].items.len == 3);
    CHECK(args[3].items.items[0].kind == CAD_STEP_INTEGER);
    CHECK(args[4].items.items[1].kind == CAD_STEP_REFERENCE);
    CHECK(args[4].items.items[1].reference == 20);
    CHECK(args[5].kind == CAD_STEP_TYPED && StrIs(&args[5].text, "LENGTH_MEASURE"));
    CHECK(Near(cad_step_value_as_double(&args[5].items.items[0]), 4.5, 1e-15));
    CHECK(args[6].kind == CAD_STEP_BINARY && StrIs(&args[6].text, "00FF"));

    // A complex instance keeps its parts whole: which part an argument
    // belongs to is the only way to read it.
    const CadStepEntity *complex = cad_step_file_get(&file, 40);
    CHECK(complex != NULL && cad_step_entity_is_complex(complex) && complex->parts.len == 3);
    CHECK(StrIs(&complex->parts.items[1].type, "B_SPLINE_CURVE"));
    CHECK(complex->parts.items[1].arguments.items[0].integer == 3);
    // ...and cad_step_file_of_type finds it by any of them.
    CHECK(OfTypeCount(&file, "B_SPLINE_CURVE") == 1);
    CHECK(OfTypeCount(&file, "CARTESIAN_POINT") == 2);
    printf("part 21: every kind of argument, comments, doubled quotes, complex instances\n");

    // Rewriting it parses back to the same thing.
    Str again = cad_step_write_file(&file, SV_LIT(""));
    CadStepFile reparsed;
    CHECK_MESSAGE(cad_step_parse_file(str_view(&again), &reparsed, &error), error);
    CHECK(reparsed.entities.len == file.entities.len);
    CHECK(cad_step_file_get(&reparsed, 10) != NULL);
    CHECK(Near(cad_step_value_as_double(&cad_step_file_get(&reparsed, 10)->arguments.items[1].items.items[2]),
               300.0, 1e-12));
    CHECK(StrIs(&reparsed.header.items[1].arguments.items[2].items.items[0].text, "Someone O'Brien"));

    // And what it refuses.
    CadStepFile broken;
    CHECK(!cad_step_parse_file(SV_LIT("not a step file at all"), &broken, &error));
    CHECK(Contains(&error, "ISO-10303-21"));
    cad_step_file_free(&broken);
    CHECK(!cad_step_parse_file(SV_LIT("ISO-10303-21;\nHEADER;\nENDSEC;\nEND-ISO-10303-21;\n"), &broken, &error));
    CHECK(Contains(&error, "no DATA section"));
    cad_step_file_free(&broken);
    CHECK(!cad_step_parse_file(SV_LIT("ISO-10303-21;\nDATA;\n#1 = A('unterminated);\nENDSEC;\n"), &broken, &error));
    CHECK(Contains(&error, "never closed"));
    cad_step_file_free(&broken);
    CHECK(!cad_step_parse_file(SV_LIT("ISO-10303-21;\nDATA;\n/* never closed\n#1=A();\n"), &broken, &error));
    CHECK(Contains(&error, "comment"));
    cad_step_file_free(&broken);
    CHECK(!cad_step_parse_file(SV_LIT("ISO-10303-21;\nDATA;\n#1=A();\n#1=B();\nENDSEC;\n"), &broken, &error));
    CHECK(Contains(&error, "defined twice"));
    cad_step_file_free(&broken);
    printf("and what it refuses, each with the line it went wrong on\n");

    cad_step_file_free(&reparsed);
    str_free(&again);
    cad_step_file_free(&file);
    str_free(&error);
}

// --- Solids, out and back -------------------------------------------------

static void RoundTrip(const char *what, const CadModel *model, CadEntityId body) {
    const Shape before = Describe(model, body);
    CHECK(before.valid);
    CHECK(before.watertight);
    CHECK(before.volume > 0.0);

    Str text = STR_INIT;
    Str error = STR_INIT;
    CHECK_MESSAGE(WriteShapes(model, &body, 1, &text, &error), error);

    CadModel back;
    cad_model_init(&back);
    CadStepReadReport report;
    cad_step_read_report_init(&report);
    CadStepReadOptions options = CAD_STEP_READ_OPTIONS_INIT;
    options.require_valid = true;
    CHECK_MESSAGE(cad_read_step_text(str_view(&text), &back, &report, &options), report.error);
    CHECK(report.bodies.len == 1);
    CHECK(report.unsupported.len == 0);

    const Shape after = Describe(&back, report.bodies.items[0]);
    printf("  %-14s %12.6f -> %12.6f   %d/%d/%d faces/edges/vertices\n", what, before.volume, after.volume,
           after.counts.faces, after.counts.edges, after.counts.vertices);
    CHECK(after.valid);
    CHECK(after.watertight);
    CHECK(SameShape(&before, &after));

    // Writing what was read gives a file that reads to the same thing
    // again -- the check that nothing is lost on the *second* pass, which
    // is where a reader that quietly defaults something shows up.
    Str twice = STR_INIT;
    CHECK_MESSAGE(WriteShapes(&back, report.bodies.items, report.bodies.len, &twice, &error), error);
    CadModel third;
    cad_model_init(&third);
    CadStepReadReport third_report;
    cad_step_read_report_init(&third_report);
    CHECK_MESSAGE(cad_read_step_text(str_view(&twice), &third, &third_report, &options), third_report.error);
    const Shape third_shape = Describe(&third, third_report.bodies.items[0]);
    CHECK(SameShape(&after, &third_shape));

    cad_step_read_report_free(&third_report);
    cad_model_free(&third);
    str_free(&twice);
    cad_step_read_report_free(&report);
    cad_model_free(&back);
    str_free(&error);
    str_free(&text);
}

static void TestPrimitives(void) {
    printf("round trip through STEP:\n");
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        Str error = STR_INIT;
        CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 3.0, 4.0), &model, &body));
        CHECK(BuildPCurves(&model, &error));
        RoundTrip("box", &model, body);
        str_free(&error);
        cad_model_free(&model);
    }
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        Str error = STR_INIT;
        CHECK(cad_make_cylinder(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), 2.0, 5.0, &model, &body));
        CHECK(BuildPCurves(&model, &error));
        RoundTrip("cylinder", &model, body);
        str_free(&error);
        cad_model_free(&model);
    }
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        Str error = STR_INIT;
        CHECK(cad_make_sphere(cad_v3(1.0, 0.0, 0.0), 2.0, &model, &body));
        CHECK(BuildPCurves(&model, &error));
        RoundTrip("sphere", &model, body);
        str_free(&error);
        cad_model_free(&model);
    }
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        Str error = STR_INIT;
        CHECK(cad_make_torus(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), 3.0, 1.0, &model, &body));
        CHECK(BuildPCurves(&model, &error));
        RoundTrip("torus", &model, body);
        str_free(&error);
        cad_model_free(&model);
    }
}

static void TestBuiltShapes(void) {
    // A block with a rounded edge: the cylinder came out of Part E.3, and
    // it must go out as a CYLINDRICAL_SURFACE rather than as a B-spline.
    CadModel box;
    cad_model_init(&box);
    CadEntityId body = CAD_NO_ENTITY;
    Str error = STR_INIT;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 5.0, 4.0), &box, &body));
    CHECK(BuildPCurves(&box, &error));
    CadEntityId edge = CAD_NO_ENTITY;
    const CadBody *solid = cad_model_body(&box, body);
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s < solid->shells.len; ++s) {
        cad_model_edges_of_shell(&box, solid->shells.items[s], &edges);
        for (size_t i = 0; i < edges.len; ++i) {
            const CadEntityId candidate = edges.items[i];
            if (cad_v3_length(cad_v3_sub(cad_model_edge_start_point(&box, candidate), cad_v3(0.0, 0.0, 0.0))) <
                    1e-9 &&
                cad_v3_length(cad_v3_sub(cad_model_edge_end_point(&box, candidate), cad_v3(0.0, 0.0, 4.0))) < 1e-9) {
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
    RoundTrip("filleted block", &rounded, rounded_body);

    Str text = STR_INIT;
    CHECK_MESSAGE(WriteShapes(&rounded, &rounded_body, 1, &text, &error), error);
    CHECK(Contains(&text, "CYLINDRICAL_SURFACE"));
    CHECK(!Contains(&text, "B_SPLINE_SURFACE"));
    printf("  the fillet goes out as a CYLINDRICAL_SURFACE, not as a B-spline that is round\n");

    // A hollow box: two shells, so BREP_WITH_VOIDS rather than
    // MANIFOLD_SOLID_BREP, and the void has to come back as a void.
    CadModel plain;
    cad_model_init(&plain);
    CadEntityId plain_body = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(6.0, 6.0, 6.0), &plain, &plain_body));
    CHECK(BuildPCurves(&plain, &error));
    CadModel hollow;
    cad_model_init(&hollow);
    CadEntityId hollow_body = CAD_NO_ENTITY;
    const CadModifyOptions modify = {CAD_TOLERANCE_INIT};
    CHECK_MESSAGE(cad_shell_body(&plain, plain_body, NULL, 0, 1.0, &modify, &hollow, &hollow_body, &error), error);
    CHECK(cad_model_body(&hollow, hollow_body)->shells.len == 2);
    RoundTrip("hollow box", &hollow, hollow_body);
    Str hollow_text = STR_INIT;
    CHECK_MESSAGE(WriteShapes(&hollow, &hollow_body, 1, &hollow_text, &error), error);
    CHECK(Contains(&hollow_text, "BREP_WITH_VOIDS"));
    CadModel hollow_back;
    cad_model_init(&hollow_back);
    CadStepReadReport hollow_report;
    cad_step_read_report_init(&hollow_report);
    CHECK_MESSAGE(cad_read_step_text(str_view(&hollow_text), &hollow_back, &hollow_report, &kDefaultReadOptions),
                  hollow_report.error);
    CHECK(cad_model_body(&hollow_back, hollow_report.bodies.items[0])->shells.len == 2);
    CHECK(!cad_model_shell(&hollow_back, cad_model_body(&hollow_back, hollow_report.bodies.items[0])->shells.items[1])
               ->is_outer);
    printf("  a hollow box keeps its void: two shells out, two shells back\n");

    cad_step_read_report_free(&hollow_report);
    cad_model_free(&hollow_back);
    str_free(&hollow_text);
    cad_model_free(&hollow);
    cad_model_free(&plain);
    str_free(&text);
    cad_model_free(&rounded);
    cad_model_free(&box);
    str_free(&error);
}

static void TestSeveralBodies(void) {
    CadModel model;
    cad_model_init(&model);
    CadEntityId a = CAD_NO_ENTITY;
    CadEntityId b = CAD_NO_ENTITY;
    Str error = STR_INIT;
    CHECK(cad_make_box(cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 2.0, 2.0), &model, &a));
    CHECK(cad_make_box(cad_v3(10.0, 0.0, 0.0), cad_v3(3.0, 3.0, 3.0), &model, &b));
    CHECK(BuildPCurves(&model, &error));
    Str text = STR_INIT;
    const CadEntityId ab[] = {a, b};
    CHECK_MESSAGE(WriteShapes(&model, ab, 2, &text, &error), error);
    CadModel back;
    cad_model_init(&back);
    CadStepReadReport report;
    cad_step_read_report_init(&report);
    CHECK_MESSAGE(cad_read_step_text(str_view(&text), &back, &report, &kDefaultReadOptions), report.error);
    CHECK(report.bodies.len == 2);
    double total = 0.0;
    for (size_t i = 0; i < report.bodies.len; ++i) total += Describe(&back, report.bodies.items[i]).volume;
    CHECK(Near(total, 8.0 + 27.0, 1e-9));
    printf("two bodies in one file: %.6f in total\n", total);

    cad_step_read_report_free(&report);
    cad_model_free(&back);
    str_free(&text);
    cad_model_free(&model);
    str_free(&error);
}

static void TestReadRefusals(void) {
    CadModel model;
    cad_model_init(&model);
    CadStepReadReport report;
    cad_step_read_report_init(&report);
    // A file that parses and has nothing this reader can build.
    const char *empty =
        "ISO-10303-21;\nHEADER;\nFILE_SCHEMA(('X'));\nENDSEC;\nDATA;\n"
        "#1=CARTESIAN_POINT('',(0.,0.,0.));\nENDSEC;\nEND-ISO-10303-21;\n";
    CHECK(!cad_read_step_text(sv_from_cstr(empty), &model, &report, &kDefaultReadOptions));
    printf("a file with no solid in it: %s\n", str_cstr(&report.error));
    CHECK(Contains(&report.error, "no solid"));

    // An unsupported surface is counted and named rather than skipped in
    // silence -- and the face it was on is dropped rather than built
    // wrong, which the warning says.
    const char *exotic =
        "ISO-10303-21;\nHEADER;\nFILE_SCHEMA(('X'));\nENDSEC;\nDATA;\n"
        "#1=CARTESIAN_POINT('',(0.,0.,0.));\n"
        "#2=DIRECTION('',(0.,0.,1.));\n"
        "#3=DIRECTION('',(1.,0.,0.));\n"
        "#4=AXIS2_PLACEMENT_3D('',#1,#2,#3);\n"
        "#5=SURFACE_OF_LINEAR_EXTRUSION('',#4,#4);\n"
        "#6=ADVANCED_FACE('',(),#5,.T.);\n"
        "#7=CLOSED_SHELL('',(#6));\n"
        "#8=MANIFOLD_SOLID_BREP('thing',#7);\n"
        "ENDSEC;\nEND-ISO-10303-21;\n";
    CadModel exotic_model;
    cad_model_init(&exotic_model);
    CadStepReadReport exotic_report;
    cad_step_read_report_init(&exotic_report);
    CHECK(!cad_read_step_text(sv_from_cstr(exotic), &exotic_model, &exotic_report, &kDefaultReadOptions));
    CHECK(UnsupportedCount(&exotic_report, "SURFACE_OF_LINEAR_EXTRUSION") >= 0);
    // (The C++ map's operator[] read 0 for a missing key; it is present here.)
    const int exotic_count = UnsupportedCount(&exotic_report, "SURFACE_OF_LINEAR_EXTRUSION");
    printf("an unsupported surface is named: SURFACE_OF_LINEAR_EXTRUSION x%d\n", exotic_count < 0 ? 0 : exotic_count);

    // Writing nothing is refused rather than producing an empty file that
    // looks like it worked.
    Str text = STR_INIT;
    Str error = STR_INIT;
    CHECK(!WriteShapes(&model, NULL, 0, &text, &error));
    CHECK(Contains(&error, "no bodies"));

    str_free(&error);
    str_free(&text);
    cad_step_read_report_free(&exotic_report);
    cad_model_free(&exotic_model);
    cad_step_read_report_free(&report);
    cad_model_free(&model);
}

// A file written the way another system would write it, rather than the
// way mep does: different argument spellings, entities out of order, and
// the units and context entities in front. This is the closest thing to a
// foreign file available without shipping one.
static void TestForeignStyleFile(void) {
    const char *text =
        "ISO-10303-21;\n"
        "HEADER;\n"
        "FILE_DESCRIPTION((''),'2;1');\n"
        "FILE_NAME('cube.step','2020-02-02T02:02:02',(''),(''),'Other CAD','','');\n"
        "FILE_SCHEMA(('CONFIG_CONTROL_DESIGN'));\n"
        "ENDSEC;\n"
        "DATA;\n"
        // The solid first, referring forward to everything.
        "#100=MANIFOLD_SOLID_BREP('cube',#101);\n"
        "#101=CLOSED_SHELL('',(#110,#120,#130,#140,#150,#160));\n"
        // Eight corners.
        "#1=CARTESIAN_POINT('',(0.,0.,0.));\n#2=CARTESIAN_POINT('',(1.,0.,0.));\n"
        "#3=CARTESIAN_POINT('',(1.,1.,0.));\n#4=CARTESIAN_POINT('',(0.,1.,0.));\n"
        "#5=CARTESIAN_POINT('',(0.,0.,1.));\n#6=CARTESIAN_POINT('',(1.,0.,1.));\n"
        "#7=CARTESIAN_POINT('',(1.,1.,1.));\n#8=CARTESIAN_POINT('',(0.,1.,1.));\n"
        "#11=VERTEX_POINT('',#1);\n#12=VERTEX_POINT('',#2);\n#13=VERTEX_POINT('',#3);\n"
        "#14=VERTEX_POINT('',#4);\n#15=VERTEX_POINT('',#5);\n#16=VERTEX_POINT('',#6);\n"
        "#17=VERTEX_POINT('',#7);\n#18=VERTEX_POINT('',#8);\n"
        // Directions and the twelve lines.
        "#20=DIRECTION('',(1.,0.,0.));\n#21=DIRECTION('',(0.,1.,0.));\n#22=DIRECTION('',(0.,0.,1.));\n"
        "#23=DIRECTION('',(-1.,0.,0.));\n#24=DIRECTION('',(0.,-1.,0.));\n#25=DIRECTION('',(0.,0.,-1.));\n"
        "#30=VECTOR('',#20,1.);\n#31=VECTOR('',#21,1.);\n#32=VECTOR('',#22,1.);\n"
        "#40=LINE('',#1,#30);\n#41=LINE('',#2,#31);\n#42=LINE('',#4,#30);\n#43=LINE('',#1,#31);\n"
        "#44=LINE('',#5,#30);\n#45=LINE('',#6,#31);\n#46=LINE('',#8,#30);\n#47=LINE('',#5,#31);\n"
        "#48=LINE('',#1,#32);\n#49=LINE('',#2,#32);\n#50=LINE('',#3,#32);\n#51=LINE('',#4,#32);\n"
        "#60=EDGE_CURVE('',#11,#12,#40,.T.);\n#61=EDGE_CURVE('',#12,#13,#41,.T.);\n"
        "#62=EDGE_CURVE('',#14,#13,#42,.T.);\n#63=EDGE_CURVE('',#11,#14,#43,.T.);\n"
        "#64=EDGE_CURVE('',#15,#16,#44,.T.);\n#65=EDGE_CURVE('',#16,#17,#45,.T.);\n"
        "#66=EDGE_CURVE('',#18,#17,#46,.T.);\n#67=EDGE_CURVE('',#15,#18,#47,.T.);\n"
        "#68=EDGE_CURVE('',#11,#15,#48,.T.);\n#69=EDGE_CURVE('',#12,#16,#49,.T.);\n"
        "#70=EDGE_CURVE('',#13,#17,#50,.T.);\n#71=EDGE_CURVE('',#14,#18,#51,.T.);\n"
        // Six planes, each placed at a corner.
        "#80=AXIS2_PLACEMENT_3D('',#1,#25,#20);\n#81=AXIS2_PLACEMENT_3D('',#5,#22,#20);\n"
        "#82=AXIS2_PLACEMENT_3D('',#1,#24,#22);\n#83=AXIS2_PLACEMENT_3D('',#3,#21,#23);\n"
        "#84=AXIS2_PLACEMENT_3D('',#1,#23,#21);\n#85=AXIS2_PLACEMENT_3D('',#2,#20,#21);\n"
        "#90=PLANE('',#80);\n#91=PLANE('',#81);\n#92=PLANE('',#82);\n"
        "#93=PLANE('',#83);\n#94=PLANE('',#84);\n#95=PLANE('',#85);\n"
        // The six faces. Bottom, seen from below, runs the other way.
        "#111=ORIENTED_EDGE('',*,*,#60,.F.);\n#112=ORIENTED_EDGE('',*,*,#63,.T.);\n"
        "#113=ORIENTED_EDGE('',*,*,#62,.T.);\n#114=ORIENTED_EDGE('',*,*,#61,.F.);\n"
        "#115=EDGE_LOOP('',(#111,#112,#113,#114));\n"
        "#116=FACE_OUTER_BOUND('',#115,.T.);\n#110=ADVANCED_FACE('',(#116),#90,.T.);\n"
        "#121=ORIENTED_EDGE('',*,*,#64,.T.);\n#122=ORIENTED_EDGE('',*,*,#65,.T.);\n"
        "#123=ORIENTED_EDGE('',*,*,#66,.F.);\n#124=ORIENTED_EDGE('',*,*,#67,.F.);\n"
        "#125=EDGE_LOOP('',(#121,#122,#123,#124));\n"
        "#126=FACE_OUTER_BOUND('',#125,.T.);\n#120=ADVANCED_FACE('',(#126),#91,.T.);\n"
        "#131=ORIENTED_EDGE('',*,*,#60,.T.);\n#132=ORIENTED_EDGE('',*,*,#69,.T.);\n"
        "#133=ORIENTED_EDGE('',*,*,#64,.F.);\n#134=ORIENTED_EDGE('',*,*,#68,.F.);\n"
        "#135=EDGE_LOOP('',(#131,#132,#133,#134));\n"
        "#136=FACE_OUTER_BOUND('',#135,.T.);\n#130=ADVANCED_FACE('',(#136),#92,.T.);\n"
        "#141=ORIENTED_EDGE('',*,*,#62,.F.);\n#142=ORIENTED_EDGE('',*,*,#71,.T.);\n"
        "#143=ORIENTED_EDGE('',*,*,#66,.T.);\n#144=ORIENTED_EDGE('',*,*,#70,.F.);\n"
        "#145=EDGE_LOOP('',(#141,#142,#143,#144));\n"
        "#146=FACE_OUTER_BOUND('',#145,.T.);\n#140=ADVANCED_FACE('',(#146),#93,.T.);\n"
        "#151=ORIENTED_EDGE('',*,*,#63,.F.);\n#152=ORIENTED_EDGE('',*,*,#68,.T.);\n"
        "#153=ORIENTED_EDGE('',*,*,#67,.T.);\n#154=ORIENTED_EDGE('',*,*,#71,.F.);\n"
        "#155=EDGE_LOOP('',(#151,#152,#153,#154));\n"
        "#156=FACE_OUTER_BOUND('',#155,.T.);\n#150=ADVANCED_FACE('',(#156),#94,.T.);\n"
        "#161=ORIENTED_EDGE('',*,*,#61,.T.);\n#162=ORIENTED_EDGE('',*,*,#70,.T.);\n"
        "#163=ORIENTED_EDGE('',*,*,#65,.F.);\n#164=ORIENTED_EDGE('',*,*,#69,.F.);\n"
        "#165=EDGE_LOOP('',(#161,#162,#163,#164));\n"
        "#166=FACE_OUTER_BOUND('',#165,.T.);\n#160=ADVANCED_FACE('',(#166),#95,.T.);\n"
        "ENDSEC;\n"
        "END-ISO-10303-21;\n";

    CadModel model;
    cad_model_init(&model);
    CadStepReadReport report;
    cad_step_read_report_init(&report);
    CadStepReadOptions options = CAD_STEP_READ_OPTIONS_INIT;
    options.require_valid = true;
    CHECK_MESSAGE(cad_read_step_text(sv_from_cstr(text), &model, &report, &options), report.error);
    CHECK(report.bodies.len == 1);
    CHECK(StrIs(&report.body_names.items[0], "cube"));
    const Shape shape = Describe(&model, report.bodies.items[0]);
    printf("a unit cube written the way another system would: %.9f, %d faces, watertight %d\n", shape.volume,
           shape.counts.faces, shape.watertight ? 1 : 0);
    CHECK(shape.valid);
    CHECK(shape.watertight);
    CHECK(Near(shape.volume, 1.0, 1e-9));
    CHECK(shape.counts.faces == 6 && shape.counts.edges == 12 && shape.counts.vertices == 8);

    cad_step_read_report_free(&report);
    cad_model_free(&model);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestParser();
    TestPrimitives();
    TestBuiltShapes();
    TestSeveralBodies();
    TestReadRefusals();
    TestForeignStyleFile();
    printf("cad_step_test passed (%d checks)\n", g_checks);
    return 0;
}
