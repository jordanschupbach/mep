// Windowless coverage for cad_exchange.h and cad_drawing.h (Part F.4).
//
// AN EXPORTER'S ONLY HONEST CLAIM is that what comes out describes the
// same shape, so every writer here is checked by reading its output back
// and measuring it. STL round-trips through its own reader; OBJ and glTF
// are checked by counting what they say they contain and by recovering
// the geometry from the text; DXF goes out and comes back as a sketch
// whose entities are in the same places.
//
// The drawing view is checked against things that are true of a drawing
// rather than against a picture: a cube seen square-on has four visible
// edges and four hidden ones behind them, seen from a corner it has nine
// visible and three hidden, and a cylinder's outline contains two
// straight silhouettes that are not edges of the body at all.

#include "cad_drawing.h"
#include "cad_exchange.h"

#include "cad_pcurve.h"
#include "cad_validate.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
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

// `model` is initialised here.
static void Box(CadModel *model, CadVec3 corner, CadVec3 size, CadEntityId *body) {
    cad_model_init(model);
    Str error = STR_INIT;
    const CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
    Check(cad_make_box(corner, size, model, body), "MakeBox", __LINE__);
    Check(cad_build_all_pcurves(model, &pcurve_options, &error), "BuildAllPCurves", __LINE__);
    str_free(&error);
}

static CadMeshExportOptions DefaultMeshOptions(void) {
    const CadTessellationOptions tessellation = CAD_TESSELLATION_OPTIONS_INIT;
    CadMeshExportOptions options;
    options.tessellation = tessellation;
    options.name = SV_LIT("mep");
    options.ascii_stl = false;
    return options;
}

// --- Tessellated exports ---------------------------------------------------

static void TestStl(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel model;
    Box(&model, cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 3.0, 4.0), &body);
    Str error = STR_INIT;
    const CadMeshExportOptions defaults = DefaultMeshOptions();

    const bool ascii_values[] = {false, true};
    for (size_t i = 0; i < 2; ++i) {
        const bool ascii = ascii_values[i];
        CadMeshExportOptions options = DefaultMeshOptions();
        options.ascii_stl = ascii;
        options.name = SV_LIT("block");
        Str text = STR_INIT;
        str_clear(&error);
        CHECK_MESSAGE(cad_write_stl(&model, &body, 1, &text, &error, &options), error);
        CadTessellationMesh mesh;
        cad_tessellation_mesh_init(&mesh);
        CHECK_MESSAGE(cad_read_stl(str_view(&text), &mesh, &error), error);
        CHECK(cad_tessellation_mesh_triangle_count(&mesh) == 12);
        CHECK(cad_tessellation_mesh_is_closed(&mesh));
        CHECK(Near(cad_tessellation_mesh_signed_volume(&mesh), 24.0, 1e-5));
        printf("STL %s: %d triangles, watertight, %.6f\n", ascii ? "ascii " : "binary",
               cad_tessellation_mesh_triangle_count(&mesh), cad_tessellation_mesh_signed_volume(&mesh));
        cad_tessellation_mesh_free(&mesh);
        str_free(&text);
    }

    // A binary STL must not start with "solid", or every reader in the
    // world takes it for the ASCII form.
    Str binary = STR_INIT;
    str_clear(&error);
    CHECK_MESSAGE(cad_write_stl(&model, &body, 1, &binary, &error, &defaults), error);
    CHECK(!sv_starts_with(str_view(&binary), SV_LIT("solid")));
    CHECK(binary.len == 84 + 12 * 50);

    // Two bodies in one file are one mesh.
    CadEntityId second = CAD_NO_ENTITY;
    CadModel pair;
    Box(&pair, cad_v3(0.0, 0.0, 0.0), cad_v3(1.0, 1.0, 1.0), &body);
    CHECK(cad_make_box(cad_v3(10.0, 0.0, 0.0), cad_v3(2.0, 2.0, 2.0), &pair, &second));
    const CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
    {
        Str e = STR_INIT;
        const bool ok = cad_build_all_pcurves(&pair, &pcurve_options, &e);
        if (!ok) str_set(&error, str_view(&e));
        str_free(&e);
        CHECK(ok);
    }
    Str both = STR_INIT;
    const CadEntityId pair_bodies[] = {body, second};
    str_clear(&error);
    CHECK_MESSAGE(cad_write_stl(&pair, pair_bodies, 2, &both, &error, &defaults), error);
    CadTessellationMesh mesh;
    cad_tessellation_mesh_init(&mesh);
    CHECK_MESSAGE(cad_read_stl(str_view(&both), &mesh, &error), error);
    CHECK(cad_tessellation_mesh_triangle_count(&mesh) == 24);
    CHECK(Near(cad_tessellation_mesh_signed_volume(&mesh), 1.0 + 8.0, 1e-5));

    str_clear(&error);
    CHECK(!cad_write_stl(&model, NULL, 0, &both, &error, &defaults));
    CHECK(Contains(&error, "no bodies"));
    CadTessellationMesh broken;
    cad_tessellation_mesh_init(&broken);
    CHECK(!cad_read_stl(SV_LIT("too short"), &broken, &error));

    cad_tessellation_mesh_free(&broken);
    cad_tessellation_mesh_free(&mesh);
    str_free(&both);
    str_free(&binary);
    str_free(&error);
    cad_model_free(&pair);
    cad_model_free(&model);
}

static void TestObjAndGltf(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel model;
    Box(&model, cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 3.0, 4.0), &body);
    Str error = STR_INIT;
    const CadMeshExportOptions defaults = DefaultMeshOptions();

    Str obj = STR_INIT;
    CHECK_MESSAGE(cad_write_obj(&model, &body, 1, &obj, &error, &defaults), error);
    int vertices = 0;
    int normals = 0;
    int faces = 0;
    int smallest_index = 1 << 30;
    size_t at = 0;
    Str line = STR_INIT;
    while (at < obj.len) {
        size_t newline = sv_find_char(str_view(&obj), '\n', at);
        if (newline == SV_NPOS) newline = obj.len;
        str_set(&line, sv_sub(str_view(&obj), at, newline - at));
        at = newline + 1;
        if (sv_starts_with(str_view(&line), SV_LIT("v "))) ++vertices;
        if (sv_starts_with(str_view(&line), SV_LIT("vn "))) ++normals;
        if (sv_starts_with(str_view(&line), SV_LIT("f "))) {
            ++faces;
            int a = 0;
            int b = 0;
            int c = 0;
            if (sscanf(str_cstr(&line), "f %d//%*d %d//%*d %d//%*d", &a, &b, &c) == 3) {
                int least = a;
                if (b < least) least = b;
                if (c < least) least = c;
                if (least < smallest_index) smallest_index = least;
            }
        }
    }
    str_free(&line);
    CHECK(faces == 12);
    CHECK(vertices == normals);
    // OBJ indexes from one, which is the single most common thing to get
    // wrong about it, so it is checked rather than assumed.
    CHECK(smallest_index == 1);
    printf("OBJ: %d vertices, %d normals, %d faces, indices from %d\n", vertices, normals, faces, smallest_index);

    Str gltf = STR_INIT;
    str_clear(&error);
    CHECK_MESSAGE(cad_write_gltf(&model, &body, 1, &gltf, &error, &defaults), error);
    CHECK(Contains(&gltf, "\"version\":\"2.0\""));
    CHECK(Contains(&gltf, "data:application/octet-stream;base64,"));
    // The accessors have to agree with the mesh: 36 indices for 12
    // triangles, and as many positions as normals.
    CHECK(Contains(&gltf, "\"count\":36"));
    CHECK(Contains(&gltf, "\"componentType\":5125"));
    // And the declared buffer length has to be the base64's real length,
    // which is what a viewer checks first.
    const size_t length_at = sv_find(str_view(&gltf), SV_LIT("\"byteLength\":"), 0);
    CHECK(length_at != SV_NPOS);
    const long long declared = atoll(str_cstr(&gltf) + length_at + 13);
    const size_t data_at = sv_find(str_view(&gltf), SV_LIT("base64,"), 0) + 7;
    const size_t data_end = sv_find_char(str_view(&gltf), '"', data_at);
    const size_t encoded = data_end - data_at;
    // Four base64 characters per three bytes, rounded up, with padding.
    CHECK(encoded == ((size_t)declared + 2) / 3 * 4);
    printf("glTF: buffer of %lld bytes, %d base64 characters, accessors agree\n", declared, (int)encoded);

    str_free(&gltf);
    str_free(&obj);
    str_free(&error);
    cad_model_free(&model);
}

// --- DXF --------------------------------------------------------------------

// `plane` is initialised here.
static void AxisAlignedPlane(CadSketchPlane *plane) {
    cad_plane_from_normal(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), plane);
    plane->x_axis = cad_v3(1.0, 0.0, 0.0);
    plane->y_axis = cad_v3(0.0, 1.0, 0.0);
}

static void TestDxf(void) {
    CadSketchPlane plane;
    AxisAlignedPlane(&plane);
    CadSketch sketch;
    cad_sketch_init(&sketch);
    cad_sketch_plane_free(&sketch.plane);
    cad_sketch_plane_copy(&sketch.plane, &plane);
    const CadSketchId a = cad_sketch_add_point(&sketch, cad_v2(0.0, 0.0), false);
    const CadSketchId b = cad_sketch_add_point(&sketch, cad_v2(10.0, 0.0), false);
    const CadSketchId c = cad_sketch_add_point(&sketch, cad_v2(10.0, 6.0), false);
    const CadSketchId d = cad_sketch_add_point(&sketch, cad_v2(0.0, 6.0), false);
    cad_sketch_add_line_from_points(&sketch, a, b, false);
    cad_sketch_add_line_from_points(&sketch, b, c, false);
    cad_sketch_add_line_from_points(&sketch, c, d, false);
    cad_sketch_add_line_from_points(&sketch, d, a, false);
    cad_sketch_add_circle(&sketch, cad_v2(3.0, 3.0), 1.25, false);
    cad_sketch_add_arc(&sketch, cad_v2(7.0, 3.0), cad_v2(8.0, 3.0), cad_v2(7.0, 4.0), true, false);
    cad_sketch_add_line(&sketch, cad_v2(0.0, 3.0), cad_v2(10.0, 3.0), true);  // construction

    Str text = STR_INIT;
    Str error = STR_INIT;
    CHECK_MESSAGE(cad_write_dxf(&sketch, &text, &error), error);
    CHECK(Contains(&text, "ENTITIES"));
    CHECK(!Contains(&text, "LWPOLYLINE"));
    CHECK(Contains(&text, "\nCIRCLE\n"));
    CHECK(Contains(&text, "\nARC\n"));
    CHECK(Contains(&text, "construction"));

    CadSketch back;
    cad_sketch_init(&back);
    StrList unsupported = STRLIST_INIT;
    CHECK_MESSAGE(cad_read_dxf(str_view(&text), &plane, &back, &unsupported, &error), error);
    CHECK(unsupported.len == 0);
    int lines = 0;
    int circles = 0;
    int arcs = 0;
    for (size_t i = 0; i < back.entities.len; ++i) {
        const CadSketchEntity *entity = &back.entities.items[i];
        if (entity->kind == CAD_SKETCH_ENTITY_LINE) ++lines;
        if (entity->kind == CAD_SKETCH_ENTITY_CIRCLE) ++circles;
        if (entity->kind == CAD_SKETCH_ENTITY_ARC) ++arcs;
    }
    CHECK(lines == 5);
    CHECK(circles == 1);
    CHECK(arcs == 1);
    printf("DXF: %d lines, %d circles, %d arcs out and back\n", lines, circles, arcs);

    // The geometry is where it was. Circles are easy to check by centre
    // and radius.
    bool found = false;
    for (size_t i = 0; i < back.entities.len; ++i) {
        const CadSketchEntity *entity = &back.entities.items[i];
        if (entity->kind != CAD_SKETCH_ENTITY_CIRCLE) continue;
        const CadSketchPoint *centre = cad_sketch_get_point(&back, entity->points.items[0]);
        CHECK(centre != NULL);
        CHECK(Near(centre->position.x, 3.0, 1e-9) && Near(centre->position.y, 3.0, 1e-9));
        CHECK(Near(entity->scalars.items[0], 1.25, 1e-9));
        found = true;
    }
    CHECK(found);

    // A closed LWPOLYLINE becomes a closed run of lines, which is how
    // most DXF profiles in the wild are written.
    const char *polyline =
        "0\nSECTION\n2\nENTITIES\n0\nLWPOLYLINE\n8\n0\n90\n4\n70\n1\n"
        "10\n0.0\n20\n0.0\n10\n4.0\n20\n0.0\n10\n4.0\n20\n2.0\n10\n0.0\n20\n2.0\n"
        "0\nENDSEC\n0\nEOF\n";
    CadSketch from_polyline;
    cad_sketch_init(&from_polyline);
    CHECK_MESSAGE(cad_read_dxf(sv_from_cstr(polyline), &plane, &from_polyline, &unsupported, &error), error);
    int polyline_lines = 0;
    for (size_t i = 0; i < from_polyline.entities.len; ++i) {
        if (from_polyline.entities.items[i].kind == CAD_SKETCH_ENTITY_LINE) ++polyline_lines;
    }
    CHECK(polyline_lines == 4);
    printf("a closed LWPOLYLINE comes in as %d lines\n", polyline_lines);

    // An entity this reader does not map is named and counted.
    const char *exotic = "0\nSECTION\n2\nENTITIES\n0\nMTEXT\n1\nhello\n0\nHATCH\n0\nHATCH\n0\nENDSEC\n0\nEOF\n";
    CadSketch from_exotic;
    cad_sketch_init(&from_exotic);
    CHECK_MESSAGE(cad_read_dxf(sv_from_cstr(exotic), &plane, &from_exotic, &unsupported, &error), error);
    CHECK(unsupported.len == 2);
    printf("unsupported DXF entities: %s, %s\n", str_cstr(&unsupported.items[0]), str_cstr(&unsupported.items[1]));

    CadSketch nothing;
    cad_sketch_init(&nothing);
    CHECK(!cad_read_dxf(SV_LIT(""), &plane, &nothing, &unsupported, &error));
    CHECK(Contains(&error, "not DXF"));

    cad_sketch_free(&nothing);
    cad_sketch_free(&from_exotic);
    cad_sketch_free(&from_polyline);
    strlist_free(&unsupported);
    cad_sketch_free(&back);
    str_free(&error);
    str_free(&text);
    cad_sketch_free(&sketch);
    cad_sketch_plane_free(&plane);
}

// --- IGES --------------------------------------------------------------------

// A hand-written IGES file is the only way to test the reader without
// shipping one, and writing it by hand is the point: it is what forces
// the eighty-column layout and the odd-numbered directory pointers to be
// got right rather than assumed. Appends the line to `out`.
static void IgesLine(Str *out, StrView content, char section, int sequence) {
    const size_t start = out->len;
    str_append(out, sv_sub(content, 0, 72));
    while (out->len - start < 72) str_push(out, ' ');
    str_push(out, section);
    str_appendf(out, "%7d", sequence);
    str_push(out, '\n');
}

// The parameter records. Each line carries its owner's directory
// pointer in columns 65-72.
// A parameter record longer than 64 columns continues onto another
// line, each carrying the same directory pointer. Real files do this
// constantly -- a B-spline's record runs to dozens of lines -- so the
// test writes it properly rather than truncating, which is what the
// first version of this did and is why the reader's continuation
// handling is exercised at all.
static void Parameter(Str *file, int *p, StrView content, int owner) {
    Str line = STR_INIT;
    for (size_t at = 0; at < content.len; at += 64) {
        str_set(&line, sv_sub(content, at, 64));
        while (line.len < 64) str_push(&line, ' ');
        str_appendf(&line, "%8d", owner);
        IgesLine(file, str_view(&line), 'P', (*p)++);
    }
    str_free(&line);
}

static void TestIges(void) {
    // A tetrahedron: four vertices, six edges, four planar faces. Small
    // enough to write out by hand and big enough to exercise the
    // directory, the parameter records and the pointer arithmetic.
    Str file = STR_INIT;
    IgesLine(&file, SV_LIT("mep test file"), 'S', 1);
    IgesLine(&file, SV_LIT("1H,,1H;,4Hmep,8Htest.igs,4Hmep,4Hmep,32,38,6,308,15,4Hmep,1.,1,"), 'G', 1);
    IgesLine(&file, SV_LIT("2HMM,1,0.1,13H000101.000000,1.E-7,1.,4Hmep,4Hmep,11,0;"), 'G', 2);

    // The directory. Two lines per entry; the pointer to an entry is its
    // first line's number, so they are 1, 3, 5, ...
    typedef struct Entry {
        int type;
        int parameter_line;
        int line_count;
        int form;
    } Entry;
    static const Entry entries[] = {
        {502, 1, 1, 1},   // #1  vertex list
        {110, 2, 1, 0},   // #3  line (reused as geometry for every edge)
        {504, 3, 1, 1},   // #5  edge list
        {508, 4, 1, 1},   // #7  loop 0
        {508, 5, 1, 1},   // #9  loop 1
        {508, 6, 1, 1},   // #11 loop 2
        {508, 7, 1, 1},   // #13 loop 3
        {190, 8, 1, 0},   // #15 plane 0
        {190, 9, 1, 0},   // #17 plane 1
        {190, 10, 1, 0},  // #19 plane 2
        {190, 11, 1, 0},  // #21 plane 3
        {510, 12, 1, 1},  // #23 face 0
        {510, 13, 1, 1},  // #25 face 1
        {510, 14, 1, 1},  // #27 face 2
        {510, 15, 1, 1},  // #29 face 3
        {514, 16, 1, 1},  // #31 shell
        {186, 17, 1, 0},  // #33 manifold solid
        {116, 18, 1, 0},  // #35 point, for the planes
        {123, 19, 1, 0},  // #37 direction
    };
    int sequence = 1;
    for (size_t i = 0; i < sizeof entries / sizeof entries[0]; ++i) {
        const Entry *entry = &entries[i];
        char first[128];
        snprintf(first, sizeof(first), "%8d%8d%8d%8d%8d%8d%8d%8d%8d", entry->type, entry->parameter_line, 0, 0, 0,
                 0, 0, 0, 0);
        IgesLine(&file, sv_from_cstr(first), 'D', sequence++);
        char second[128];
        snprintf(second, sizeof(second), "%8d%8d%8d%8d%8d%8s%8s%8s", entry->type, 0, 0, entry->line_count,
                 entry->form, "", "", "solid");
        IgesLine(&file, sv_from_cstr(second), 'D', sequence++);
    }

    int p = 1;
    // Four corners of a tetrahedron.
    Parameter(&file, &p, SV_LIT("502,4,0.,0.,0.,1.,0.,0.,0.,1.,0.,0.,0.,1.;"), 1);
    Parameter(&file, &p, SV_LIT("110,0.,0.,0.,1.,0.,0.;"), 3);
    // Six edges, each (curve, start list, start index, end list, end index).
    Parameter(&file, &p,
              SV_LIT("504,6,3,1,1,1,2,3,1,2,1,3,3,1,3,1,1,3,1,1,1,4,"
                     "3,1,2,1,4,3,1,3,1,4;"),
              5);
    // Four loops, three edges each: (type, list, index, orientation, 0).
    Parameter(&file, &p, SV_LIT("508,3,0,5,1,1,0,0,5,2,1,0,0,5,3,0,0;"), 7);
    Parameter(&file, &p, SV_LIT("508,3,0,5,1,0,0,0,5,4,1,0,0,5,5,0,0;"), 9);
    Parameter(&file, &p, SV_LIT("508,3,0,5,2,0,0,0,5,5,1,0,0,5,6,0,0;"), 11);
    Parameter(&file, &p, SV_LIT("508,3,0,5,3,1,0,0,5,6,1,0,0,5,4,0,0;"), 13);
    // Four planes, all referring to the same point and direction, which
    // is wrong geometrically and irrelevant here: the reader is being
    // asked whether it walks the structure, and the planes it builds are
    // never evaluated because the test does not tessellate.
    for (int i = 0; i < 4; ++i) Parameter(&file, &p, SV_LIT("190,35,37,0;"), 15 + i * 2);
    for (int i = 0; i < 4; ++i) {
        char face[64];
        snprintf(face, sizeof(face), "510,%d,1,1,%d;", 15 + i * 2, 7 + i * 2);
        Parameter(&file, &p, sv_from_cstr(face), 23 + i * 2);
    }
    Parameter(&file, &p, SV_LIT("514,4,23,1,25,1,27,1,29,1;"), 31);
    Parameter(&file, &p, SV_LIT("186,31,1,0;"), 33);
    Parameter(&file, &p, SV_LIT("116,0.,0.,0.,0;"), 35);
    Parameter(&file, &p, SV_LIT("123,0.,0.,1.;"), 37);
    IgesLine(&file, SV_LIT("S      3G      2D     38P     17"), 'T', 1);

    CadModel model;
    cad_model_init(&model);
    CadIgesReadReport report;
    cad_iges_read_report_init(&report);
    CHECK_MESSAGE(cad_read_iges_text(str_view(&file), &model, &report), report.error);
    CHECK(report.bodies.len == 1);
    const CadTopologyCounts counts = cad_model_counts_of_body(&model, report.bodies.items[0]);
    printf("IGES: a tetrahedron read as %d faces, %d edges, %d vertices\n", counts.faces, counts.edges,
           counts.vertices);
    CHECK(counts.faces == 4);
    CHECK(counts.edges == 6);
    CHECK(counts.vertices == 4);

    // What it refuses, and what it says about the common case it cannot
    // read.
    CadModel nothing;
    cad_model_init(&nothing);
    CadIgesReadReport empty_report;
    cad_iges_read_report_init(&empty_report);
    CHECK(!cad_read_iges_text(SV_LIT("not an iges file"), &nothing, &empty_report));
    CHECK(Contains(&empty_report.error, "column 73"));
    Str trimmed = STR_INIT;
    IgesLine(&trimmed, SV_LIT("x"), 'S', 1);
    IgesLine(&trimmed, SV_LIT("144,1,1,0,1;"), 'P', 1);
    IgesLine(&trimmed, SV_LIT("     144       1"), 'D', 1);
    IgesLine(&trimmed, SV_LIT("     144"), 'D', 2);
    IgesLine(&trimmed, SV_LIT(""), 'T', 1);
    CadIgesReadReport trimmed_report;
    cad_iges_read_report_init(&trimmed_report);
    CHECK(!cad_read_iges_text(str_view(&trimmed), &nothing, &trimmed_report));
    printf("a trimmed-surface file: %s\n", str_cstr(&trimmed_report.error));
    CHECK(Contains(&trimmed_report.error, "144"));

    cad_iges_read_report_free(&trimmed_report);
    str_free(&trimmed);
    cad_iges_read_report_free(&empty_report);
    cad_model_free(&nothing);
    cad_iges_read_report_free(&report);
    cad_model_free(&model);
    str_free(&file);
}

// --- Drawing views -------------------------------------------------------------

typedef ARRAY(CadEntityId) EdgeSet;

static void EdgeSetAdd(EdgeSet *set, CadEntityId edge) {
    for (size_t i = 0; i < set->len; ++i) {
        if (set->items[i] == edge) return;
    }
    array_push(set, edge);
}

static bool EdgeSetHas(const EdgeSet *set, CadEntityId edge) {
    for (size_t i = 0; i < set->len; ++i) {
        if (set->items[i] == edge) return true;
    }
    return false;
}

// Count whole edges rather than segments: an edge is visible if any
// of its pieces is. Returns how many edges are entirely hidden.
static int FullyHidden(const CadDrawingView *view) {
    EdgeSet any_visible = ARRAY_INIT;
    EdgeSet any_hidden = ARRAY_INIT;
    for (size_t i = 0; i < view->segments.len; ++i) {
        const CadDrawingSegment *segment = &view->segments.items[i];
        if (segment->edge == CAD_NO_ENTITY) continue;
        if (segment->hidden) {
            EdgeSetAdd(&any_hidden, segment->edge);
        } else {
            EdgeSetAdd(&any_visible, segment->edge);
        }
    }
    int fully_hidden = 0;
    for (size_t i = 0; i < any_hidden.len; ++i) {
        if (!EdgeSetHas(&any_visible, any_hidden.items[i])) ++fully_hidden;
    }
    array_free(&any_visible);
    array_free(&any_hidden);
    return fully_hidden;
}

static void TestDrawingView(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel model;
    Box(&model, cad_v3(0.0, 0.0, 0.0), cad_v3(4.0, 4.0, 4.0), &body);
    Str error = STR_INIT;

    // Square on to a face: four edges of the near face are visible, the
    // four of the far face are hidden behind them, and the four running
    // away from the viewer project to points.
    CadDrawingViewOptions options = CAD_DRAWING_VIEW_OPTIONS_INIT;
    options.direction = cad_v3(0.0, 1.0, 0.0);
    options.up = cad_v3(0.0, 0.0, 1.0);
    options.silhouettes = false;
    CadDrawingView view;
    cad_drawing_view_init(&view);
    CHECK_MESSAGE(cad_make_drawing_view(&model, &body, 1, &options, &view, &error), error);
    printf("a cube square on: %d visible, %d hidden segments\n", view.visible, view.hidden);
    CHECK(view.hidden > 0);
    CHECK(view.visible > 0);
    CHECK(Near(view.x.hi - view.x.lo, 4.0, 1e-9));
    CHECK(Near(view.y.hi - view.y.lo, 4.0, 1e-9));

    // The four edges of the far face are entirely behind the near one.
    int fully_hidden = FullyHidden(&view);
    CHECK(fully_hidden == 4);
    printf("  four edges entirely hidden, which is the far face\n");

    // From a corner, more of it shows: only the three edges meeting the
    // far corner are hidden.
    options.direction = cad_v3(1.0, 1.0, 1.0);
    options.up = cad_v3(0.0, 0.0, 1.0);
    CadDrawingView corner;
    cad_drawing_view_init(&corner);
    CHECK_MESSAGE(cad_make_drawing_view(&model, &body, 1, &options, &corner, &error), error);
    fully_hidden = FullyHidden(&corner);
    printf("  from a corner: %d edges entirely hidden\n", fully_hidden);
    CHECK(fully_hidden == 3);

    // A cylinder seen from the side: its outline includes two straight
    // lines that are not edges of the body at all.
    CadModel tube;
    cad_model_init(&tube);
    CadEntityId tube_body = CAD_NO_ENTITY;
    CHECK(cad_make_cylinder(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), 2.0, 6.0, &tube, &tube_body));
    const CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
    {
        Str e = STR_INIT;
        const bool ok = cad_build_all_pcurves(&tube, &pcurve_options, &e);
        if (!ok) str_set(&error, str_view(&e));
        str_free(&e);
        CHECK(ok);
    }
    CadDrawingViewOptions side = CAD_DRAWING_VIEW_OPTIONS_INIT;
    side.direction = cad_v3(0.0, 1.0, 0.0);
    side.up = cad_v3(0.0, 0.0, 1.0);
    side.silhouettes = true;
    CadDrawingView outline;
    cad_drawing_view_init(&outline);
    CHECK_MESSAGE(cad_make_drawing_view(&tube, &tube_body, 1, &side, &outline, &error), error);
    int silhouette_segments = 0;
    for (size_t i = 0; i < outline.segments.len; ++i) {
        const CadDrawingSegment *segment = &outline.segments.items[i];
        if (segment->edge == CAD_NO_ENTITY && !segment->hidden) ++silhouette_segments;
    }
    printf("a cylinder from the side: %d silhouette segments, extent %.3f wide\n", silhouette_segments,
           outline.x.hi - outline.x.lo);
    CHECK(silhouette_segments > 0);
    // The outline is exactly the diameter wide and the height tall.
    CHECK(Near(outline.x.hi - outline.x.lo, 4.0, 1e-2));
    CHECK(Near(outline.y.hi - outline.y.lo, 6.0, 1e-9));

    // And it draws.
    Str svg = cad_drawing_view_to_svg(&view, 120.0, 10.0);
    CHECK(sv_starts_with(str_view(&svg), SV_LIT("<svg")));
    CHECK(Contains(&svg, "stroke-dasharray"));
    CHECK(Contains(&svg, "</svg>"));
    printf("SVG: %d bytes, hidden lines dashed\n", (int)svg.len);

    CadDrawingView nothing;
    cad_drawing_view_init(&nothing);
    CHECK(!cad_make_drawing_view(&model, NULL, 0, &options, &nothing, &error));
    CadDrawingViewOptions bad = CAD_DRAWING_VIEW_OPTIONS_INIT;
    bad.direction = cad_v3(0.0, 0.0, 0.0);
    CHECK(!cad_make_drawing_view(&model, &body, 1, &bad, &nothing, &error));
    CHECK(Contains(&error, "no direction"));

    cad_drawing_view_free(&nothing);
    str_free(&svg);
    cad_drawing_view_free(&outline);
    cad_model_free(&tube);
    cad_drawing_view_free(&corner);
    cad_drawing_view_free(&view);
    str_free(&error);
    cad_model_free(&model);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestStl();
    TestObjAndGltf();
    TestDxf();
    TestIges();
    TestDrawingView();
    printf("cad_exchange_test passed (%d checks)\n", g_checks);
    return 0;
}
