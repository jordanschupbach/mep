// Windowless coverage for fem_mesh.h (plans/CAD_FEM_PLAN.md Part G).
//
// A MESH IS CHECKED BY WHAT IT IS, NOT BY WHAT IT LOOKS LIKE. Four
// things are true of every good mesh and none of them needs a picture:
// its boundary is closed, its elements all have positive volume, it
// encloses the volume the body does, and its worst element is above the
// threshold that was asked for. Everything below measures those.
//
// The sizing field is checked against what it is *for*: a field that
// ignored curvature would give a fillet the same size as a flat face, and
// one that ignored the growth limit would jump from fine to coarse in one
// cell. Both are asked directly rather than inferred from the mesh.

#include "fem_mesh.h"

#include "cad_boolean.h"
#include "cad_feature.h"
#include "cad_modify.h"
#include "cad_pcurve.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"
#include "base/str.h"

static int g_checks = 0;

static void check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static void check_message(bool condition, const char *expression, int line, const Str *message) {
    if (!condition && message->len != 0) fprintf(stderr, "  reported: %s\n", str_cstr(message));
    check(condition, expression, line);
}
#define CHECK_MESSAGE(condition, message) check_message((condition), #condition, __LINE__, &(message))

static bool near(double a, double b, double tol) { return fabs(a - b) <= tol; }
// std::min / std::max's rules: the first unless the second is smaller
// (larger).
static double min_of(double a, double b) { return b < a ? b : a; }
static double max_of(double a, double b) { return a < b ? b : a; }
static size_t idx(int i) { return (size_t)i; }

static bool contains(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

static bool build_all_pcurves(CadModel *model, Str *error) {
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    return cad_build_all_pcurves(model, &options, error);
}

// The caller frees `*model` (cad_model_free).
static void box(CadVec3 corner, CadVec3 size, CadModel *model, CadEntityId *body) {
    cad_model_init(model);
    Str error = STR_INIT;
    check(cad_make_box(corner, size, model, body), "MakeBox", __LINE__);
    check(build_all_pcurves(model, &error), "BuildAllPCurves", __LINE__);
    str_free(&error);
}

static void cylinder(double radius, double height, CadModel *model, CadEntityId *body) {
    cad_model_init(model);
    Str error = STR_INIT;
    check(cad_make_cylinder(cad_v3(0, 0, 0), cad_v3(0, 0, 1), radius, height, model, body), "MakeCylinder",
          __LINE__);
    check(build_all_pcurves(model, &error), "BuildAllPCurves", __LINE__);
    str_free(&error);
}

static bool difference(const CadModel *a, CadEntityId a_body, const CadModel *b, CadEntityId b_body, CadModel *out,
                       CadBooleanReport *report) {
    const CadBooleanOptions options = CAD_BOOLEAN_OPTIONS_INIT;
    return cad_boolean_operation(a, a_body, b, b_body, CAD_BOOLEAN_DIFFERENCE, out, report, &options);
}

static void print_warnings(const FemMeshReport *report) {
    for (size_t i = 0; i < report->warnings.len; ++i) {
        printf("      warning: %s\n", str_cstr(&report->warnings.items[i]));
    }
}

static double straight_volume(const FemVolumeMesh *mesh) {
    double total = 0.0;
    for (size_t i = 0; i < mesh->tets.len; ++i) {
        const FemTetrahedron *t = &mesh->tets.items[i];
        const CadVec3 a = mesh->nodes.items[idx(t->a)];
        const CadVec3 b = mesh->nodes.items[idx(t->b)];
        const CadVec3 c = mesh->nodes.items[idx(t->c)];
        const CadVec3 d = mesh->nodes.items[idx(t->d)];
        total += cad_v3_dot(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)), cad_v3_sub(d, a)) / 6.0;
    }
    return total;
}

static int node_count(const FemVolumeMesh *mesh) { return (int)mesh->nodes.len; }
static int tet_count(const FemVolumeMesh *mesh) { return (int)mesh->tets.len; }

static void empty_mesh(FemVolumeMesh *mesh) { memset(mesh, 0, sizeof *mesh); }

// --- G.1: the sizing field ------------------------------------------------

static void test_sizing_field(void) {
    // A box has no curvature anywhere, so a field over it should be the
    // target everywhere except where a thin wall says otherwise -- and a
    // 10 x 10 x 10 box has no thin wall either.
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box_model;
    box(cad_v3(0, 0, 0), cad_v3(10, 10, 10), &box_model, &body);
    FemSizingField field;
    fem_sizing_field_init(&field);
    FemSizingOptions options = FEM_SIZING_OPTIONS_INIT;
    options.target = 2.0;
    options.thin_wall = false;
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_sizing_field_build(&field, &box_model, &body, 1, &options, &error), error);
    CHECK(near(fem_sizing_field_at(&field, cad_v3(5, 5, 5)), 2.0, 1e-9));
    CHECK(near(fem_sizing_field_at(&field, cad_v3(0.1, 0.1, 0.1)), 2.0, 1e-9));
    printf("sizing: a box is %.3f everywhere, in %d cells\n", fem_sizing_field_at(&field, cad_v3(5, 5, 5)),
           (int)field.cells.len);

    // A cylinder of radius 1 turning 0.35 radians per element wants 0.35
    // on its curved face, and the target away from it. That is the whole
    // reason the field exists, so it is checked as a number rather than
    // as "smaller than the target".
    CadEntityId tube_body = CAD_NO_ENTITY;
    CadModel tube;
    cylinder(1.0, 20.0, &tube, &tube_body);
    FemSizingField curved;
    fem_sizing_field_init(&curved);
    FemSizingOptions curved_options = FEM_SIZING_OPTIONS_INIT;
    curved_options.target = 5.0;
    curved_options.curvature_angle = 0.35;
    curved_options.thin_wall = false;
    curved_options.growth = 1000.0;  // off, so the curvature seed is read neat
    CHECK_MESSAGE(fem_sizing_field_build(&curved, &tube, &tube_body, 1, &curved_options, &error), error);
    const double on_surface = fem_sizing_field_at(&curved, cad_v3(1.0, 0.0, 10.0));
    printf("sizing: on a cylinder of radius 1, %.4f (0.35 = radius x angle)\n", on_surface);
    CHECK(near(on_surface, 0.35, 0.02));
    // And a bigger radius is sized proportionally, which a field that had
    // merely noticed "this is curved" would not do.
    CadEntityId big_body = CAD_NO_ENTITY;
    CadModel big;
    cylinder(4.0, 20.0, &big, &big_body);
    FemSizingField bigger;
    fem_sizing_field_init(&bigger);
    CHECK_MESSAGE(fem_sizing_field_build(&bigger, &big, &big_body, 1, &curved_options, &error), error);
    const double on_big = fem_sizing_field_at(&bigger, cad_v3(4.0, 0.0, 10.0));
    printf("sizing: on a cylinder of radius 4, %.4f\n", on_big);
    CHECK(near(on_big, 4.0 * 0.35, 0.1));

    // A thin plate gets sized through its thickness, which curvature
    // cannot see: both faces of a plate are perfectly flat.
    CadEntityId plate_body = CAD_NO_ENTITY;
    CadModel plate;
    box(cad_v3(0, 0, 0), cad_v3(40, 40, 1.0), &plate, &plate_body);
    FemSizingField thin;
    fem_sizing_field_init(&thin);
    FemSizingOptions thin_options = FEM_SIZING_OPTIONS_INIT;
    thin_options.target = 8.0;
    thin_options.thin_wall = true;
    thin_options.thin_wall_elements = 2;
    thin_options.growth = 1000.0;
    CHECK_MESSAGE(fem_sizing_field_build(&thin, &plate, &plate_body, 1, &thin_options, &error), error);
    const double through = fem_sizing_field_at(&thin, cad_v3(20, 20, 0.5));
    printf("sizing: through a plate 1 thick, %.4f (2 elements wants 0.5)\n", through);
    CHECK(through < 1.0);
    CHECK(through <= 0.6);

    // The growth limit. A field seeded from a small feature and left
    // alone jumps straight back to the target one cell away, which puts
    // a badly graded element exactly where the interesting geometry is.
    // Two things are checked: that no step out multiplies the size by
    // more than the ratio asked for, and that it does climb back to the
    // target given room -- a field that graded by never growing at all
    // would pass the first on its own.
    CadEntityId room_body = CAD_NO_ENTITY;
    CadModel room;
    box(cad_v3(0, 0, 0), cad_v3(40, 40, 40), &room, &room_body);
    FemSizingField graded;
    fem_sizing_field_init(&graded);
    FemSizingOptions graded_options = FEM_SIZING_OPTIONS_INIT;
    graded_options.target = 4.0;
    graded_options.thin_wall = false;
    graded_options.growth = 1.5;
    graded_options.min_size = 0.05;
    CHECK_MESSAGE(fem_sizing_field_build(&graded, &room, &room_body, 1, &graded_options, &error), error);
    fem_sizing_field_refine(&graded, cad_v3(20, 20, 20), 0.6, 0.15);
    fem_sizing_field_smooth(&graded);
    CHECK(fem_sizing_field_at(&graded, cad_v3(20, 20, 20)) <= 0.2);
    double previous = fem_sizing_field_at(&graded, cad_v3(20, 20, 20));
    bool graded_well = true;
    double furthest = previous;
    for (double d = 0.25; d < 19.0; d += 0.25) {
        const double here = fem_sizing_field_at(&graded, cad_v3(20.0 + d, 20, 20));
        // The Lipschitz bound: the size may grow by at most
        // (growth - 1) per unit travelled, which is the condition the
        // field is built to and does not depend on how finely the octree
        // happens to be divided here. A little slack for the fact that a
        // sample lands wherever the cell boundaries are.
        if (here > previous + (graded_options.growth - 1.0) * 0.25 * 1.5 + 1e-9) graded_well = false;
        previous = here;
        furthest = here;
    }
    printf("sizing: 0.15 at the centre grades out to %.3f of a %.1f target%s\n", furthest, graded_options.target,
           graded_well ? "" : "  [NOT GRADED]");
    CHECK(graded_well);
    CHECK(furthest > graded_options.target * 0.8);

    FemSizingField nothing;
    fem_sizing_field_init(&nothing);
    CHECK(!fem_sizing_field_build(&nothing, &box_model, NULL, 0, &options, &error));
    CHECK(contains(&error, "no bodies"));

    fem_sizing_field_free(&nothing);
    fem_sizing_field_free(&graded);
    fem_sizing_options_free(&graded_options);
    cad_model_free(&room);
    fem_sizing_field_free(&thin);
    fem_sizing_options_free(&thin_options);
    cad_model_free(&plate);
    fem_sizing_field_free(&bigger);
    cad_model_free(&big);
    fem_sizing_field_free(&curved);
    fem_sizing_options_free(&curved_options);
    cad_model_free(&tube);
    str_free(&error);
    fem_sizing_options_free(&options);
    fem_sizing_field_free(&field);
    cad_model_free(&box_model);
}

// --- G.2: the surface mesh -------------------------------------------------

static void check_surface(const char *what, const CadModel *model, CadEntityId body, double expected_volume,
                          double target) {
    FemSizingField field;
    fem_sizing_field_init(&field);
    FemSizingOptions sizing = FEM_SIZING_OPTIONS_INIT;
    sizing.target = target;
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_sizing_field_build(&field, model, &body, 1, &sizing, &error), error);

    FemSurfaceMeshOptions options = FEM_SURFACE_MESH_OPTIONS_INIT;
    options.sizing.target = target;
    FemSurfaceMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    FemMeshReport report;
    fem_mesh_report_init(&report);
    const bool meshed = fem_mesh_surface(model, &body, 1, &options, &field, &mesh, &report);
    print_warnings(&report);
    CHECK_MESSAGE(meshed, report.error);
    const bool closed = fem_surface_mesh_is_closed(&mesh);
    const double volume = fem_surface_mesh_signed_volume(&mesh);
    printf("  %-12s %5d nodes %5d triangles  closed=%d  volume %.4f (exactly %.4f)\n", what, (int)mesh.nodes.len,
           (int)mesh.triangles.len, closed ? 1 : 0, volume, expected_volume);
    // A surface mesh that is not closed is not a surface mesh: it cannot
    // bound a volume, and the tetrahedraliser has nothing to work with.
    CHECK(closed);
    CHECK(volume > 0.0);
    // Inscribed in the body, so never larger; within the chording of the
    // element size, so never much smaller.
    CHECK(volume <= expected_volume * (1.0 + 1e-9));
    CHECK(volume > expected_volume * 0.85);

    fem_mesh_report_free(&report);
    fem_surface_mesh_free(&mesh);
    fem_surface_mesh_options_free(&options);
    str_free(&error);
    fem_sizing_options_free(&sizing);
    fem_sizing_field_free(&field);
}

static void test_surface_mesh(void) {
    printf("surface meshing:\n");
    {
        CadEntityId body = CAD_NO_ENTITY;
        CadModel model;
        box(cad_v3(0, 0, 0), cad_v3(10, 6, 4), &model, &body);
        check_surface("box", &model, body, 240.0, 2.0);
        check_surface("box, fine", &model, body, 240.0, 0.8);
        cad_model_free(&model);
    }
    {
        CadEntityId body = CAD_NO_ENTITY;
        CadModel model;
        cylinder(2.0, 6.0, &model, &body);
        check_surface("cylinder", &model, body, CAD_PI * 4.0 * 6.0, 1.0);
        cad_model_free(&model);
    }
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        Str error = STR_INIT;
        CHECK(cad_make_sphere(cad_v3(0, 0, 0), 3.0, &model, &body));
        CHECK(build_all_pcurves(&model, &error));
        check_surface("sphere", &model, body, 4.0 / 3.0 * CAD_PI * 27.0, 1.2);
        str_free(&error);
        cad_model_free(&model);
    }
}

// --- The tetrahedraliser on its own -----------------------------------------
//
// Worth testing without a body wrapped round it, because a failure here
// and a failure in the meshing that uses it look identical from outside
// and have nothing to do with each other. Three point sets: random (the
// easy case), a regular lattice (every four points cospherical) and
// points on a plane plus one off it (every boundary face's worst case).

typedef struct Face3 {
    int v[3];
} Face3;

typedef ARRAY(Face3) Face3s;

static int compare_ints(const int *a, const int *b, int n) {
    for (int i = 0; i < n; ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

static int compare_face3(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return compare_ints(((const Face3 *)a)->v, ((const Face3 *)b)->v, 3);
}

static void sort3(int v[3]) {
    for (int i = 1; i < 3; ++i) {
        for (int j = i; j > 0 && v[j] < v[j - 1]; --j) {
            const int t = v[j];
            v[j] = v[j - 1];
            v[j - 1] = t;
        }
    }
}

static void check_tetrahedralisation(const char *what, const CadVec3s *points) {
    FemTetrahedra tets = {NULL, 0, 0};
    fem_tetrahedralise_points(points->items, points->len, &tets);
    int negative = 0;
    double flat = 0;
    // A sorted list of every face, standing in for a map from face to use
    // count: only the counts are read.
    Face3s faces = {NULL, 0, 0};
    for (size_t i = 0; i < tets.len; ++i) {
        const FemTetrahedron *t = &tets.items[i];
        const CadVec3 a = points->items[idx(t->a)];
        const CadVec3 b = points->items[idx(t->b)];
        const CadVec3 c = points->items[idx(t->c)];
        const CadVec3 d = points->items[idx(t->d)];
        const double volume = cad_v3_dot(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)), cad_v3_sub(d, a)) / 6.0;
        if (volume < 0.0) ++negative;
        if (fabs(volume) < 1e-12) flat += 1;
        const Face3 four[4] = {{{t->b, t->c, t->d}}, {{t->a, t->d, t->c}}, {{t->a, t->b, t->d}}, {{t->a, t->c, t->b}}};
        for (int f = 0; f < 4; ++f) {
            Face3 face = four[f];
            sort3(face.v);
            array_push(&faces, face);
        }
    }
    sort_stable(faces.items, faces.len, sizeof *faces.items, compare_face3, NULL);
    int overused = 0;
    int boundary = 0;
    for (size_t i = 0; i < faces.len;) {
        size_t j = i + 1;
        while (j < faces.len && compare_ints(faces.items[j].v, faces.items[i].v, 3) == 0) ++j;
        const size_t uses = j - i;
        if (uses > 2) ++overused;
        if (uses == 1) ++boundary;
        i = j;
    }
    printf("  %-18s %4d points -> %5d tets, %d negative, %.0f flat, %d faces used >2, "
           "%d boundary\n",
           what, (int)points->len, (int)tets.len, negative, flat, overused, boundary);
    // A tetrahedralisation is a partition: no face may belong to more
    // than two elements. That one number is what says whether the
    // algorithm produced a mesh or a pile of overlapping tetrahedra.
    CHECK(overused == 0);
    CHECK(negative == 0);
    CHECK(tets.len != 0);
    array_free(&faces);
    array_free(&tets);
}

// Deterministic pseudo-random, so a failure can be reproduced.
static double next_random(uint64_t *state) {
    *state = *state * 6364136223846793005ull + 1442695040888963407ull;
    return (double)((*state >> 33) & 0xFFFFFF) / 16777215.0;
}

static void test_tetrahedralisation(void) {
    printf("tetrahedralising a point set:\n");
    {
        // Deterministic pseudo-random, so a failure can be reproduced.
        CadVec3s points = {NULL, 0, 0};
        uint64_t state = 12345;
        for (int i = 0; i < 200; ++i) {
            const double x = next_random(&state);
            const double y = next_random(&state);
            const double z = next_random(&state);
            array_push(&points, cad_v3(x, y, z));
        }
        check_tetrahedralisation("random", &points);
        array_free(&points);
    }
    {
        // A regular lattice: every eight neighbouring points are
        // cospherical, which is the case exact predicates have to break
        // ties on consistently.
        CadVec3s points = {NULL, 0, 0};
        for (int i = 0; i <= 4; ++i) {
            for (int j = 0; j <= 4; ++j) {
                for (int k = 0; k <= 4; ++k) array_push(&points, cad_v3((double)i, (double)j, (double)k));
            }
        }
        check_tetrahedralisation("regular lattice", &points);
        array_free(&points);
    }
    {
        // A plane of points with a few above it -- exactly what the nodes
        // of one flat face of a body look like to the tetrahedraliser.
        CadVec3s points = {NULL, 0, 0};
        for (int i = 0; i <= 5; ++i) {
            for (int j = 0; j <= 5; ++j) array_push(&points, cad_v3((double)i, (double)j, 0.0));
        }
        array_push(&points, cad_v3(2.0, 2.0, 3.0));
        array_push(&points, cad_v3(3.5, 1.5, 2.0));
        check_tetrahedralisation("a plane plus two", &points);
        array_free(&points);
    }
}

// --- G.3, G.4 and G.7: the volume mesh -------------------------------------

// --- G.3, G.4 and G.7: the volume mesh -------------------------------------

static void check_volume(const char *what, const CadModel *model, CadEntityId body, double expected_volume,
                         double target) {
    FemVolumeMeshOptions options = FEM_VOLUME_MESH_OPTIONS_INIT;
    options.surface.sizing.target = target;
    // Left at its default, so the mesher's own gate is exercised too: a
    // mesh below it is meant to come back as a failure with the number
    // in the message, not as a mesh.
    FemVolumeMesh mesh;
    empty_mesh(&mesh);
    FemMeshReport report;
    fem_mesh_report_init(&report);
    const bool ok = fem_mesh_body(model, &body, 1, &options, &mesh, &report);
    print_warnings(&report);
    CHECK_MESSAGE(ok, report.error);

    // THE ELEMENTS HAVE TO ADD UP TO THE BODY. This is the check that
    // catches a boundary the mesh did not follow, a region left unfilled
    // and an element kept from outside -- none of which shows in an
    // element count, and all of which a mesh that merely validates can
    // have.
    const double total = straight_volume(&mesh);
    const FemMeshQuality quality = fem_measure_quality(&mesh);
    printf("  %-12s %5d nodes %6d tets %5d flips  volume %.4f (exactly %.4f)  "
           "dihedral %.1f..%.1f  %d slivers\n",
           what, node_count(&mesh), tet_count(&mesh), report.flips, total, expected_volume, quality.min_dihedral,
           quality.max_dihedral, quality.slivers);

    Str error = STR_INIT;
    CHECK_MESSAGE(fem_check_mesh(&mesh, &error), error);
    CHECK(quality.inverted == 0);
    CHECK(quality.min_volume > 0.0);
    CHECK(total > 0.0);
    CHECK(total <= expected_volume * (1.0 + 1e-9));
    CHECK(total > expected_volume * 0.85);
    int binned = 0;
    for (int i = 0; i < 18; ++i) binned += quality.dihedral_histogram[i];
    CHECK(binned == tet_count(&mesh));

    // AND IT IS SOLVABLE. A mesh can be watertight, add up to the body
    // exactly and still be useless: a sliver's shape-function
    // derivatives are divided by a volume that is very nearly zero, so
    // one of them poisons a whole solution. These are gated rather than
    // printed because they are what Part G.4 is for -- before flipping
    // was written the cylinder had five and the L three hundred and
    // sixty-three, and both now have none.
    CHECK(quality.slivers == 0);
    CHECK(quality.min_dihedral > 10.0);
    CHECK(quality.max_dihedral < 160.0);
    CHECK(quality.min_scaled_jacobian > 0.0);

    // The boundary covers the body's surface and nothing else: every
    // boundary node came from the surface mesh, none of the interior
    // points leaked out onto it.
    CHECK(mesh.boundary.len != 0);
    for (size_t i = 0; i < mesh.boundary.len; ++i) {
        const FemSurfaceTriangle *t = &mesh.boundary.items[i];
        CHECK(t->a != t->b && t->b != t->c && t->a != t->c);
    }
    str_free(&error);
    fem_mesh_report_free(&report);
    fem_volume_mesh_free(&mesh);
    fem_volume_mesh_options_free(&options);
}

static void test_volume_mesh(void) {
    printf("volume meshing:\n");
    {
        CadEntityId body = CAD_NO_ENTITY;
        CadModel model;
        box(cad_v3(0, 0, 0), cad_v3(10, 6, 4), &model, &body);
        check_volume("box", &model, body, 240.0, 2.5);
        cad_model_free(&model);
    }
    {
        CadEntityId body = CAD_NO_ENTITY;
        CadModel model;
        box(cad_v3(0, 0, 0), cad_v3(6, 6, 6), &model, &body);
        check_volume("cube, fine", &model, body, 216.0, 1.5);
        cad_model_free(&model);
    }
    {
        CadEntityId body = CAD_NO_ENTITY;
        CadModel model;
        cylinder(2.0, 6.0, &model, &body);
        check_volume("cylinder", &model, body, CAD_PI * 4.0 * 6.0, 1.2);
        cad_model_free(&model);
    }
    {
        // THE CASE THE CLASSIFICATION IS FOR. A convex body can be
        // filled by any method at all -- every tetrahedron between its
        // surface nodes is inside it, so a mesher that never decided
        // anything would still be right. An L takes a bite out of one
        // corner, and the tetrahedralisation spans that bite with
        // elements whose nodes are all on the surface and which are
        // nonetheless outside the body. They have to be thrown away, and
        // the volume is what says whether they were: keeping one shows up
        // as a mesh that measures more than the body does.
        CadEntityId outer = CAD_NO_ENTITY;
        CadModel whole;
        box(cad_v3(0, 0, 0), cad_v3(8, 8, 4), &whole, &outer);
        CadEntityId bite = CAD_NO_ENTITY;
        CadModel cut;
        box(cad_v3(4, 4, -1), cad_v3(5, 5, 6), &cut, &bite);
        CadModel model;
        cad_model_init(&model);
        CadBooleanReport boolean;
        cad_boolean_report_init(&boolean);
        check(difference(&whole, outer, &cut, bite, &model, &boolean), "BooleanOperation", __LINE__);
        Str error = STR_INIT;
        check(build_all_pcurves(&model, &error), "BuildAllPCurves", __LINE__);
        check_volume("L-shaped", &model, boolean.body, 8.0 * 8.0 * 4.0 - 4.0 * 4.0 * 4.0, 1.6);
        str_free(&error);
        cad_boolean_report_free(&boolean);
        cad_model_free(&model);
        cad_model_free(&cut);
        cad_model_free(&whole);
    }
}

// --- G.5: curved second-order elements ------------------------------------

static void check_second_order(const char *what, const CadModel *model, CadEntityId body, double expected_volume,
                               double target, bool curved_is_possible) {
    FemVolumeMeshOptions options = FEM_VOLUME_MESH_OPTIONS_INIT;
    options.surface.sizing.target = target;
    FemVolumeMesh mesh;
    empty_mesh(&mesh);
    FemMeshReport report;
    fem_mesh_report_init(&report);
    CHECK_MESSAGE(fem_mesh_body(model, &body, 1, &options, &mesh, &report), report.error);

    const double straight = straight_volume(&mesh);
    const int first_order_nodes = node_count(&mesh);

    CHECK_MESSAGE(fem_make_second_order(model, &mesh, &report), report.error);
    const double curved = fem_curved_volume(&mesh);
    printf("  %-12s %5d nodes -> %5d  %4d mid on the geometry, %3d backed off  "
           "volume %.4f -> %.4f (exactly %.4f)\n",
           what, first_order_nodes, node_count(&mesh), report.mid_nodes_curved, report.mid_nodes_backed_off,
           straight, curved, expected_volume);

    // The bookkeeping: one element and one boundary triangle each, one
    // mid-node per distinct edge, and every node index in range.
    CHECK(mesh.tets10.len == mesh.tets.len);
    CHECK(mesh.boundary6.len == mesh.boundary.len);
    CHECK(node_count(&mesh) == first_order_nodes + report.mid_nodes);
    CHECK(mesh.provenance.len == mesh.nodes.len);
    for (size_t e = 0; e < mesh.tets10.len; ++e) {
        const FemTet10 *element = &mesh.tets10.items[e];
        for (int k = 0; k < 10; ++k) {
            const int node = element->n[k];
            CHECK(node >= 0 && node < node_count(&mesh));
        }
        // The corners are still the first-order element's, in order.
        CHECK(element->n[0] >= 0);
    }
    for (size_t i = 0; i < mesh.tets10.len; ++i) {
        CHECK(mesh.tets10.items[i].n[0] == mesh.tets.items[i].a);
        CHECK(mesh.tets10.items[i].n[1] == mesh.tets.items[i].b);
        CHECK(mesh.tets10.items[i].n[2] == mesh.tets.items[i].c);
        CHECK(mesh.tets10.items[i].n[3] == mesh.tets.items[i].d);
    }
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_check_mesh(&mesh, &error), error);

    // THE POINT OF THE WHOLE EXERCISE. A straight mesh of a curved body
    // measures less than the body, by the sum of all the little caps
    // between its chords and the surface. A curved one gives most of
    // that back -- and on a body with no curved faces at all it must
    // change nothing, because there is nothing for the geometry to say.
    if (curved_is_possible) {
        CHECK(report.mid_nodes_curved > 0);
        CHECK(curved > straight);
        const double was = fabs(expected_volume - straight);
        const double now = fabs(expected_volume - curved);
        CHECK(now < was * 0.5);
    } else {
        CHECK(report.mid_nodes_curved == 0);
        CHECK(report.mid_nodes_backed_off == 0);
        CHECK(fabs(curved - straight) < fabs(expected_volume) * 1e-9);
    }
    // Never more than the body: a curved element that overshoots has
    // found the wrong part of the surface.
    CHECK(curved <= expected_volume * (1.0 + 1e-6));
    str_free(&error);
    fem_mesh_report_free(&report);
    fem_volume_mesh_free(&mesh);
    fem_volume_mesh_options_free(&options);
}

static void test_second_order(void) {
    printf("second order:\n");
    {
        CadEntityId body = CAD_NO_ENTITY;
        CadModel model;
        box(cad_v3(0, 0, 0), cad_v3(10, 6, 4), &model, &body);
        check_second_order("box", &model, body, 240.0, 2.5, false);
        cad_model_free(&model);
    }
    {
        CadEntityId body = CAD_NO_ENTITY;
        CadModel model;
        cylinder(2.0, 6.0, &model, &body);
        check_second_order("cylinder", &model, body, CAD_PI * 4.0 * 6.0, 1.2, true);
        cad_model_free(&model);
    }
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        Str error = STR_INIT;
        check(cad_make_sphere(cad_v3(0, 0, 0), 3.0, &model, &body), "MakeSphere", __LINE__);
        check(build_all_pcurves(&model, &error), "BuildAllPCurves", __LINE__);
        check_second_order("sphere", &model, body, 4.0 / 3.0 * CAD_PI * 27.0, 1.2, true);
        str_free(&error);
        cad_model_free(&model);
    }
    {
        // THE SAFETY NET, DELIBERATELY TRIPPED. Pulling a mid-side node
        // onto the exact surface can turn its element inside out, and
        // the whole reason that is survivable is that the node is walked
        // back towards the straight position until it is not. In normal
        // use it never happens: the sizing field's curvature rule caps
        // how far round a curve one element may go, which caps the
        // sagitta, which is the distance the node moves. So the rule is
        // relaxed here on purpose -- a sphere meshed at more than half a
        // radian per element -- because a safety net that is never
        // tested is a safety net that does not work.
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        Str error = STR_INIT;
        check(cad_make_sphere(cad_v3(0, 0, 0), 3.0, &model, &body), "MakeSphere", __LINE__);
        check(build_all_pcurves(&model, &error), "BuildAllPCurves", __LINE__);
        FemVolumeMeshOptions options = FEM_VOLUME_MESH_OPTIONS_INIT;
        options.surface.sizing.target = 6.0;
        options.surface.sizing.curvature_angle = 1.0;
        options.min_acceptable_dihedral = 0.0;
        FemVolumeMesh mesh;
        empty_mesh(&mesh);
        FemMeshReport report;
        fem_mesh_report_init(&report);
        CHECK_MESSAGE(fem_mesh_body(&model, &body, 1, &options, &mesh, &report), report.error);
        const double straight = straight_volume(&mesh);
        CHECK_MESSAGE(fem_make_second_order(&model, &mesh, &report), report.error);
        const double curved = fem_curved_volume(&mesh);
        const double exact = 4.0 / 3.0 * CAD_PI * 27.0;
        printf("  %-12s %5d tets  %4d mid on the geometry, %3d backed off  "
               "volume %.4f -> %.4f (exactly %.4f)\n",
               "sphere, coarse", tet_count(&mesh), report.mid_nodes_curved, report.mid_nodes_backed_off, straight,
               curved, exact);
        CHECK(report.mid_nodes_backed_off > 0);
        // Backed off and still valid, still better than straight, still
        // not bigger than the body.
        CHECK_MESSAGE(fem_check_mesh(&mesh, &error), error);
        CHECK_MESSAGE(fem_check_curvature(&mesh, &error), error);
        CHECK(curved > straight);
        CHECK(curved <= exact * (1.0 + 1e-6));

        // And the detector earns its keep: shove one mid-side node well
        // off and the check has to say so. Reported against the map,
        // because the corner nodes are untouched and look perfect.
        const int moved = mesh.tets10.items[0].n[4];
        const CadVec3 was = mesh.nodes.items[idx(moved)];
        mesh.nodes.items[idx(moved)] =
            cad_v3_add(was, cad_v3_scale(cad_v3_sub(mesh.nodes.items[idx(mesh.tets10.items[0].n[0])], was), 3.0));
        CHECK(!fem_check_curvature(&mesh, &error));
        CHECK(contains(&error, "inside out"));
        CHECK(!fem_check_mesh(&mesh, &error));
        mesh.nodes.items[idx(moved)] = was;
        CHECK(fem_check_curvature(&mesh, &error));
        fem_mesh_report_free(&report);
        fem_volume_mesh_free(&mesh);
        fem_volume_mesh_options_free(&options);
        str_free(&error);
        cad_model_free(&model);
    }
}

// --- G.6: structured hexahedral meshing -----------------------------------

typedef struct Edge2 {
    int v[2];
} Edge2;

typedef ARRAY(Edge2) Edge2s;

static int compare_edge2(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return compare_ints(((const Edge2 *)a)->v, ((const Edge2 *)b)->v, 2);
}

static double hex_total(const FemVolumeMesh *mesh) {
    double total = 0.0;
    for (size_t i = 0; i < mesh->hexes.len; ++i) total += fem_hex_volume(mesh->nodes.items, &mesh->hexes.items[i]);
    return total;
}

static void check_sweep(const char *what, const CadModel *model, CadEntityId body, double expected_volume,
                        double target) {
    FemSweepMeshOptions options = FEM_SWEEP_MESH_OPTIONS_INIT;
    options.surface.sizing.target = target;
    options.sizing.target = target;
    FemVolumeMesh mesh;
    empty_mesh(&mesh);
    FemMeshReport report;
    fem_mesh_report_init(&report);
    CHECK_MESSAGE(fem_mesh_sweep(model, body, &options, &mesh, &report), report.error);

    double total = 0.0;
    double worst = 1.0;
    for (size_t i = 0; i < mesh.hexes.len; ++i) {
        total += fem_hex_volume(mesh.nodes.items, &mesh.hexes.items[i]);
        worst = min_of(worst, fem_hex_scaled_jacobian(mesh.nodes.items, &mesh.hexes.items[i]));
    }
    printf("  %-14s %5d nodes %5d hexes %4d quad faces  volume %.4f (exactly %.4f)  "
           "scaled Jacobian %.3f\n",
           what, node_count(&mesh), (int)mesh.hexes.len, (int)mesh.boundary_quads.len, total, expected_volume,
           worst);

    Str error = STR_INIT;
    CHECK_MESSAGE(fem_check_mesh(&mesh, &error), error);
    CHECK(mesh.hexes.len != 0);
    CHECK(mesh.tets.len == 0);

    // THE ELEMENTS ADD UP TO THE BODY. A structured mesh has no
    // classification step to get wrong, so this is not the same test it
    // is for the tetrahedral mesher -- here it catches a profile that was
    // quadrangulated with a gap or an overlap, and a sweep that went the
    // wrong distance.
    CHECK(total > 0.0);
    CHECK(fabs(total - expected_volume) < expected_volume * 1e-9);

    // Every element the right way out, and shaped well enough to solve
    // with. A cube-shaped element scores 1; the subdivision of a triangle
    // into three quadrilaterals cannot reach that, and 0.3 is the bar a
    // solver wants.
    CHECK(worst > 0.3);
    const FemMeshQuality quality = fem_measure_quality(&mesh);
    CHECK(quality.inverted == 0);
    CHECK(quality.min_volume > 0.0);
    CHECK(fabs(quality.min_scaled_jacobian - worst) < 1e-12);

    // The boundary closes: every edge of it used by exactly two
    // quadrilaterals, which is the same test the triangular boundary has
    // to pass and fails in the same way when a face is missing. (A sorted
    // list of edges stands in for a map from edge to use count.)
    Edge2s edges = {NULL, 0, 0};
    for (size_t i = 0; i < mesh.boundary_quads.len; ++i) {
        const FemSurfaceQuad *q = &mesh.boundary_quads.items[i];
        const int corner[4] = {q->a, q->b, q->c, q->d};
        for (int k = 0; k < 4; ++k) {
            const int u = corner[k];
            const int v = corner[(k + 1) % 4];
            const Edge2 edge = {{u < v ? u : v, u < v ? v : u}};
            array_push(&edges, edge);
        }
    }
    sort_stable(edges.items, edges.len, sizeof *edges.items, compare_edge2, NULL);
    for (size_t i = 0; i < edges.len;) {
        size_t j = i + 1;
        while (j < edges.len && compare_ints(edges.items[j].v, edges.items[i].v, 2) == 0) ++j;
        CHECK(j - i == 2);
        i = j;
    }
    array_free(&edges);

    // And it is named: every boundary quadrilateral knows which CAD face
    // it is on, which is what Part H.2 will hang loads from.
    int unnamed = 0;
    for (size_t i = 0; i < mesh.boundary_quads.len; ++i) {
        if (mesh.boundary_quads.items[i].face == CAD_NO_ENTITY) ++unnamed;
    }
    CHECK(unnamed == 0);
    str_free(&error);
    fem_mesh_report_free(&report);
    fem_volume_mesh_free(&mesh);
    fem_sweep_mesh_options_free(&options);
}

static void test_sweep(void) {
    printf("sweeping:\n");
    {
        CadEntityId body = CAD_NO_ENTITY;
        CadModel model;
        box(cad_v3(0, 0, 0), cad_v3(10, 6, 4), &model, &body);
        check_sweep("box", &model, body, 240.0, 2.5);
        cad_model_free(&model);
    }
    {
        CadEntityId body = CAD_NO_ENTITY;
        CadModel model;
        cylinder(2.0, 6.0, &model, &body);
        // A cylinder's volume is the profile mesh's area times the
        // height, and the profile is a polygon inscribed in the circle,
        // so the exact answer here is the faceted one -- which is what
        // the check is given, because a sweeper that produced the true
        // volume would have moved the boundary off the profile it swept.
        FemSweepMeshOptions options = FEM_SWEEP_MESH_OPTIONS_INIT;
        options.surface.sizing.target = 1.2;
        options.sizing.target = 1.2;
        FemVolumeMesh mesh;
        empty_mesh(&mesh);
        FemMeshReport report;
        fem_mesh_report_init(&report);
        CHECK_MESSAGE(fem_mesh_sweep(&model, body, &options, &mesh, &report), report.error);
        const double area = hex_total(&mesh);
        check_sweep("cylinder", &model, body, area, 1.2);
        printf("                 (a circle of radius 2 is %.4f; the swept polygon is %.4f)\n", CAD_PI * 4.0 * 6.0,
               area);
        CHECK(area < CAD_PI * 4.0 * 6.0);
        CHECK(area > CAD_PI * 4.0 * 6.0 * 0.95);
        fem_mesh_report_free(&report);
        fem_volume_mesh_free(&mesh);
        fem_sweep_mesh_options_free(&options);
        cad_model_free(&model);
    }
    {
        // A PROFILE WITH A HOLE IN IT. Subdividing each triangle into
        // three quadrilaterals does not care how many loops the profile
        // has, which is the reason it was chosen over gluing triangles
        // together in pairs: a pairing has to be found and can fail, and
        // a hole is where it fails.
        CadEntityId outer = CAD_NO_ENTITY;
        CadModel block;
        box(cad_v3(0, 0, 0), cad_v3(8, 8, 4), &block, &outer);
        CadEntityId drill = CAD_NO_ENTITY;
        CadModel bit;
        cad_model_init(&bit);
        Str error = STR_INIT;
        check(cad_make_cylinder(cad_v3(4, 4, -1), cad_v3(0, 0, 1), 1.5, 6.0, &bit, &drill), "MakeCylinder",
              __LINE__);
        check(build_all_pcurves(&bit, &error), "BuildAllPCurves", __LINE__);
        CadModel model;
        cad_model_init(&model);
        CadBooleanReport boolean;
        cad_boolean_report_init(&boolean);
        check(difference(&block, outer, &bit, drill, &model, &boolean), "BooleanOperation", __LINE__);
        check(build_all_pcurves(&model, &error), "BuildAllPCurves", __LINE__);
        FemSweepMeshOptions options = FEM_SWEEP_MESH_OPTIONS_INIT;
        options.surface.sizing.target = 1.5;
        options.sizing.target = 1.5;
        FemVolumeMesh mesh;
        empty_mesh(&mesh);
        FemMeshReport report;
        fem_mesh_report_init(&report);
        CHECK_MESSAGE(fem_mesh_sweep(&model, boolean.body, &options, &mesh, &report), report.error);
        const double area = hex_total(&mesh);
        check_sweep("block, drilled", &model, boolean.body, area, 1.5);
        // The hole is really there: the faceted profile is the square
        // less a polygon inscribed in the circle, so it measures a little
        // more than the true drilled block and much less than the solid.
        const double solid = 8.0 * 8.0 * 4.0;
        const double drilled = solid - CAD_PI * 1.5 * 1.5 * 4.0;
        CHECK(area > drilled);
        CHECK(area < drilled * 1.02);
        printf("                 (solid %.2f, truly drilled %.2f, faceted %.2f)\n", solid, drilled, area);
        fem_mesh_report_free(&report);
        fem_volume_mesh_free(&mesh);
        fem_sweep_mesh_options_free(&options);
        cad_boolean_report_free(&boolean);
        cad_model_free(&model);
        str_free(&error);
        cad_model_free(&bit);
        cad_model_free(&block);
    }
    {
        // A NON-CONVEX PROFILE, which is where a structured mesher
        // usually gives up: the classic sweepable body is a rectangle
        // times a length, and an L is not one.
        CadEntityId outer = CAD_NO_ENTITY;
        CadModel whole;
        box(cad_v3(0, 0, 0), cad_v3(8, 8, 4), &whole, &outer);
        CadEntityId bite = CAD_NO_ENTITY;
        CadModel cut;
        box(cad_v3(4, 4, -1), cad_v3(5, 5, 6), &cut, &bite);
        CadModel model;
        cad_model_init(&model);
        CadBooleanReport boolean;
        cad_boolean_report_init(&boolean);
        check(difference(&whole, outer, &cut, bite, &model, &boolean), "BooleanOperation", __LINE__);
        Str error = STR_INIT;
        check(build_all_pcurves(&model, &error), "BuildAllPCurves", __LINE__);
        check_sweep("L-shaped", &model, boolean.body, 192.0, 1.6);
        str_free(&error);
        cad_boolean_report_free(&boolean);
        cad_model_free(&model);
        cad_model_free(&cut);
        cad_model_free(&whole);
    }
    {
        // NOT EVERY BODY SWEEPS, AND SAYING SO IS THE POINT. A blind
        // hole is the case that looks sweepable and is not: the top face
        // has a hole in it, the bottom does not, and the flat floor of
        // the hole faces along the only direction that could have worked.
        // A mesher that swept it anyway would fill the hole in silently.
        CadEntityId outer = CAD_NO_ENTITY;
        CadModel block;
        box(cad_v3(0, 0, 0), cad_v3(8, 8, 4), &block, &outer);
        CadEntityId drill = CAD_NO_ENTITY;
        CadModel bit;
        cad_model_init(&bit);
        Str error = STR_INIT;
        check(cad_make_cylinder(cad_v3(4, 4, 2), cad_v3(0, 0, 1), 1.5, 3.0, &bit, &drill), "MakeCylinder",
              __LINE__);
        check(build_all_pcurves(&bit, &error), "BuildAllPCurves", __LINE__);
        CadModel model;
        cad_model_init(&model);
        CadBooleanReport boolean;
        cad_boolean_report_init(&boolean);
        check(difference(&block, outer, &bit, drill, &model, &boolean), "BooleanOperation", __LINE__);
        check(build_all_pcurves(&model, &error), "BuildAllPCurves", __LINE__);
        FemSweepMeshOptions options = FEM_SWEEP_MESH_OPTIONS_INIT;
        options.surface.sizing.target = 1.5;
        FemVolumeMesh mesh;
        empty_mesh(&mesh);
        FemMeshReport report;
        fem_mesh_report_init(&report);
        CHECK(!fem_mesh_sweep(&model, boolean.body, &options, &mesh, &report));
        CHECK(contains(&report.error, "not parallel to the sweep direction"));
        CHECK(mesh.hexes.len == 0);
        printf("  %-14s refused: %s\n", "blind hole", str_cstr(&report.error));
        fem_mesh_report_free(&report);
        fem_volume_mesh_free(&mesh);
        fem_sweep_mesh_options_free(&options);
        cad_boolean_report_free(&boolean);
        cad_model_free(&model);
        str_free(&error);
        cad_model_free(&bit);
        cad_model_free(&block);
    }
    {
        // And a body with too few faces to be a sweep of anything.
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        Str error = STR_INIT;
        check(cad_make_sphere(cad_v3(0, 0, 0), 3.0, &model, &body), "MakeSphere", __LINE__);
        check(build_all_pcurves(&model, &error), "BuildAllPCurves", __LINE__);
        FemSweepMeshOptions options = FEM_SWEEP_MESH_OPTIONS_INIT;
        options.surface.sizing.target = 1.5;
        FemVolumeMesh mesh;
        empty_mesh(&mesh);
        FemMeshReport report;
        fem_mesh_report_init(&report);
        CHECK(!fem_mesh_sweep(&model, body, &options, &mesh, &report));
        CHECK(contains(&report.error, "fewer than three faces"));
        CHECK(mesh.hexes.len == 0);
        printf("  %-14s refused: %s\n", "sphere", str_cstr(&report.error));
        fem_mesh_report_free(&report);
        fem_volume_mesh_free(&mesh);
        fem_sweep_mesh_options_free(&options);
        str_free(&error);
        cad_model_free(&model);
    }
}

// Part G.4, after the sweep: the two properties the quality repair is
// actually for, both of which were broken and neither of which any test
// was asserting.
static void test_quality_is_scale_invariant_and_survives_thin_parts(void) {
    printf("mesh quality against scale and against thinness:\n");

    // SCALE INVARIANCE, ASSERTED RATHER THAN ASSUMED. This plan claimed
    // for a long time that the mesher was scale dependent -- that a part
    // a few hundredths across failed where the same shape at ten units
    // worked -- and it is not true. It is asserted here so that it
    // cannot quietly become true, and so that the next person to see a
    // mesh refused does not go looking in the sizing field.
    double worst_spread_low = 180.0;
    double worst_spread_high = 0.0;
    static const double scales[] = {100.0, 10.0, 1.0, 0.1, 0.01, 0.001};
    for (size_t s = 0; s < sizeof scales / sizeof scales[0]; ++s) {
        const double scale = scales[s];
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(scale, scale * 0.6, scale * 0.4), &model, &body));
        Str error = STR_INIT;
        CHECK(build_all_pcurves(&model, &error));
        FemVolumeMeshOptions options = FEM_VOLUME_MESH_OPTIONS_INIT;
        options.surface.sizing.target = scale * 0.2;
        FemVolumeMesh mesh;
        empty_mesh(&mesh);
        FemMeshReport report;
        fem_mesh_report_init(&report);
        CHECK_MESSAGE(fem_mesh_body(&model, &body, 1, &options, &mesh, &report), report.error);
        worst_spread_low = min_of(worst_spread_low, report.min_dihedral);
        worst_spread_high = max_of(worst_spread_high, report.min_dihedral);
        CHECK(tet_count(&mesh) > 100);
        fem_mesh_report_free(&report);
        fem_volume_mesh_free(&mesh);
        fem_volume_mesh_options_free(&options);
        str_free(&error);
        cad_model_free(&model);
    }
    printf("  the same block over six decades of size: worst dihedral %.2f to %.2f degrees\n", worst_spread_low,
           worst_spread_high);
    CHECK(worst_spread_low > 5.0);
    // The spread across six decades is the algorithm's own noise, not a
    // trend: if it were scale dependent this would be a cliff.
    CHECK(worst_spread_high - worst_spread_low < 10.0);

    // A THIN PART AT AWKWARD SIZE RATIOS. The failure was never about
    // absolute size, it was about a *fractional* number of elements
    // across a thin dimension: one and two are fine, one and a half is
    // not, because every node is then on the boundary and the repair had
    // nothing it was allowed to move.
    printf("  a 1.0 x 0.25 x 0.25 slab, swept across its thickness:\n");
    static const double acrosses[] = {1.0, 1.5, 2.0, 2.5, 3.0};
    for (size_t a = 0; a < sizeof acrosses / sizeof acrosses[0]; ++a) {
        const double across = acrosses[a];
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(1.0, 0.25, 0.25), &model, &body));
        Str error = STR_INIT;
        CHECK(build_all_pcurves(&model, &error));
        FemVolumeMeshOptions options = FEM_VOLUME_MESH_OPTIONS_INIT;
        options.surface.sizing.target = 0.25 / across;
        FemVolumeMesh mesh;
        empty_mesh(&mesh);
        FemMeshReport report;
        fem_mesh_report_init(&report);
        const bool ok = fem_mesh_body(&model, &body, 1, &options, &mesh, &report);
        printf("    %.1f elements across: %5d tets, worst dihedral %6.2f, surface %6.2f%s\n", across,
               tet_count(&mesh), report.min_dihedral, report.min_surface_angle, ok ? "" : "  REFUSED");
        CHECK_MESSAGE(ok, report.error);
        CHECK(report.min_dihedral >= options.min_acceptable_dihedral);
        // The surface angle is reported alongside, because when a volume
        // mesh is bad the first question is whether its boundary was bad
        // first, and having to ask that separately is what made the
        // original diagnosis take an afternoon.
        CHECK(report.min_surface_angle > 0.0);
        fem_mesh_report_free(&report);
        fem_volume_mesh_free(&mesh);
        fem_volume_mesh_options_free(&options);
        str_free(&error);
        cad_model_free(&model);
    }
}

// The welding pass, and the property that makes it necessary rather than
// tidy: no two nodes of a finished surface mesh may be at the same place.
static void test_no_two_nodes_are_the_same_point(void) {
    printf("no two surface nodes are the same point:\n");
    CadModel a;
    cad_model_init(&a);
    CadModel b;
    cad_model_init(&b);
    CadEntityId big = CAD_NO_ENTITY;
    CadEntityId cut = CAD_NO_ENTITY;
    CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(10, 6, 4), &a, &big));
    CHECK(cad_make_box(cad_v3(4, -1, 2), cad_v3(7, 8, 3), &b, &cut));
    Str error = STR_INIT;
    CHECK(build_all_pcurves(&a, &error));
    CHECK(build_all_pcurves(&b, &error));
    CadModel ell;
    cad_model_init(&ell);
    CadBooleanReport boolean;
    cad_boolean_report_init(&boolean);
    // AN L-BRACKET, the commonest test part in the subject, and the one
    // that turned this up: its surface mesh had a pair of nodes 4.2e-08
    // apart on a part ten units across, and the tetrahedron between them
    // had a dihedral angle of zero.
    CHECK_MESSAGE(difference(&a, big, &b, cut, &ell, &boolean), boolean.error);
    CHECK(build_all_pcurves(&ell, &error));
    FemVolumeMeshOptions options = FEM_VOLUME_MESH_OPTIONS_INIT;
    options.surface.sizing.target = 2.0;
    FemVolumeMesh mesh;
    empty_mesh(&mesh);
    FemMeshReport report;
    fem_mesh_report_init(&report);
    CHECK_MESSAGE(fem_mesh_body(&ell, &boolean.body, 1, &options, &mesh, &report), report.error);
    double shortest = 1e30;
    for (size_t e = 0; e < mesh.tets.len; ++e) {
        const FemTetrahedron *t = &mesh.tets.items[e];
        const int corner[4] = {t->a, t->b, t->c, t->d};
        for (int i = 0; i < 4; ++i) {
            for (int j = i + 1; j < 4; ++j) {
                shortest = min_of(shortest, cad_v3_length(cad_v3_sub(mesh.nodes.items[idx(corner[j])],
                                                                      mesh.nodes.items[idx(corner[i])])));
            }
        }
    }
    printf("  %d tets, shortest edge %.3e of a 2.0 target, %d nodes welded\n", tet_count(&mesh), shortest,
           report.welded_nodes);
    // An edge orders of magnitude below the target size is not an edge,
    // it is two nodes that should have been one.
    CHECK(shortest > options.surface.sizing.target * 1e-3);
    CHECK(report.min_dihedral > 5.0);
    fem_mesh_report_free(&report);
    fem_volume_mesh_free(&mesh);
    fem_volume_mesh_options_free(&options);
    cad_boolean_report_free(&boolean);
    cad_model_free(&ell);
    str_free(&error);
    cad_model_free(&b);
    cad_model_free(&a);
}

static void set_tet(FemVolumeMesh *mesh, int a, int b, int c, int d) {
    const FemTetrahedron t = {a, b, c, d};
    mesh->tets.items[0] = t;
}

static void test_mesh_checks(void) {
    // A mesh with an inverted element is reported, not returned.
    FemVolumeMesh mesh;
    empty_mesh(&mesh);
    array_push(&mesh.nodes, cad_v3(0, 0, 0));
    array_push(&mesh.nodes, cad_v3(1, 0, 0));
    array_push(&mesh.nodes, cad_v3(0, 1, 0));
    array_push(&mesh.nodes, cad_v3(0, 0, 1));
    const FemTetrahedron first = {0, 1, 2, 3};
    array_push(&mesh.tets, first);
    Str error = STR_INIT;
    CHECK(fem_check_mesh(&mesh, &error));
    set_tet(&mesh, 0, 2, 1, 3);  // the other way round
    CHECK(!fem_check_mesh(&mesh, &error));
    CHECK(contains(&error, "negative volume"));
    set_tet(&mesh, 0, 1, 2, 99);
    CHECK(!fem_check_mesh(&mesh, &error));
    CHECK(contains(&error, "does not exist"));
    array_clear(&mesh.tets);
    CHECK(!fem_check_mesh(&mesh, &error));
    CHECK(contains(&error, "no elements"));

    // A single regular tetrahedron has all six dihedral angles equal to
    // arccos(1/3), which is 70.53 degrees -- the one quality number in
    // this whole part that can be written down from first principles, so
    // it is what the measure is calibrated against.
    FemVolumeMesh regular;
    empty_mesh(&regular);
    array_push(&regular.nodes, cad_v3(1, 1, 1));
    array_push(&regular.nodes, cad_v3(1, -1, -1));
    array_push(&regular.nodes, cad_v3(-1, 1, -1));
    array_push(&regular.nodes, cad_v3(-1, -1, 1));
    array_push(&regular.tets, first);
    const CadVec3 *rn = regular.nodes.items;
    if (cad_v3_dot(cad_v3_cross(cad_v3_sub(rn[1], rn[0]), cad_v3_sub(rn[2], rn[0])), cad_v3_sub(rn[3], rn[0])) <
        0.0) {
        set_tet(&regular, 0, 2, 1, 3);
    }
    const FemMeshQuality perfect = fem_measure_quality(&regular);
    printf("a regular tetrahedron: dihedral %.4f..%.4f, aspect %.4f, scaled Jacobian %.4f\n", perfect.min_dihedral,
           perfect.max_dihedral, perfect.worst_aspect, perfect.min_scaled_jacobian);
    CHECK(near(perfect.min_dihedral, 70.5288, 1e-3));
    CHECK(near(perfect.max_dihedral, 70.5288, 1e-3));
    CHECK(near(perfect.worst_aspect, 1.0, 1e-6));
    CHECK(near(perfect.min_scaled_jacobian, 1.0, 1e-6));
    CHECK(perfect.slivers == 0);

    // And a sliver is recognised as one: four nearly coplanar points.
    FemVolumeMesh sliver;
    empty_mesh(&sliver);
    array_push(&sliver.nodes, cad_v3(0, 0, 0));
    array_push(&sliver.nodes, cad_v3(1, 0, 0));
    array_push(&sliver.nodes, cad_v3(0, 1, 0));
    array_push(&sliver.nodes, cad_v3(0.4, 0.4, 0.001));
    array_push(&sliver.tets, first);
    const FemMeshQuality bad = fem_measure_quality(&sliver);
    printf("a sliver: dihedral %.4f..%.4f, %d sliver(s)\n", bad.min_dihedral, bad.max_dihedral, bad.slivers);
    CHECK(bad.min_dihedral < 5.0);
    CHECK(bad.slivers == 1);

    // Turning a tetrahedral mesh into the analysis model is refused by
    // name rather than writing tetrahedra into a field that means
    // hexahedra.
    FemModel analysis;
    fem_model_init(&analysis);
    FemMaterial material;
    fem_material_init(&material);
    CHECK(!fem_to_analysis_model(&regular, &material, &analysis, &error));
    CHECK(contains(&error, "Hex8"));
    fem_material_free(&material);
    fem_model_free(&analysis);
    fem_volume_mesh_free(&sliver);
    fem_volume_mesh_free(&regular);
    str_free(&error);
    fem_volume_mesh_free(&mesh);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_sizing_field();
    test_surface_mesh();
    test_tetrahedralisation();
    test_volume_mesh();
    test_second_order();
    test_sweep();
    test_quality_is_scale_invariant_and_survives_thin_parts();
    test_no_two_nodes_are_the_same_point();
    test_mesh_checks();
    printf("fem_mesh_test passed (%d checks)\n", g_checks);
    return 0;
}
