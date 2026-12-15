// Part G.7: the mesher measured against somebody else's.
//
// Every other test in this part checks the mesh against itself or against
// a number that can be written down: the elements add up to the body, no
// face belongs to three of them, a regular tetrahedron's dihedral angle
// is 70.5288 degrees. Those catch a great deal and they cannot catch one
// thing -- a mesh that is valid, watertight, correctly sized and simply
// much worse than it should be. Nothing internal says what "should" is.
// So this compares against Gmsh, on the same geometry at the same
// requested size, with the quality of both measured by the *same* code:
// this library's own metrics, applied to the other mesher's elements.
//
// Comparing Gmsh's quality report with ours would compare two
// definitions, which is how one gets a comfortable answer and no
// information.
//
// THE GEOMETRY GOES ACROSS AS STEP, WHICH MAKES THIS TWO TESTS AT ONCE.
// Gmsh reads the file through OpenCASCADE, so if it meshes a body of the
// right volume then the STEP this library wrote described the right body
// to a completely independent kernel -- a far stronger statement about
// Part F than reading our own file back can ever be.

#include "cad_boolean.h"
#include "cad_pcurve.h"
#include "cad_step.h"
#include "cad_topology.h"
#include "fem_mesh.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what, int line) {
    ++checks;
    if (ok) return;
    printf("CHECK FAILED: %s at %s:%d\n", what, __FILE__, line);
    ++failures;
}

static void check_message(bool ok, const char *what, const char *message, int line) {
    Str text = str_printf("%s: %s", what, message);
    check(ok, text.ptr, line);
    str_free(&text);
}

#define CHECK(x) check((x), #x, __LINE__)
#define CHECK_MESSAGE(x, message) check_message((x), #x, (message), __LINE__)

static const char *directory = ".";
static const char *gmsh = "";

// Reads one line of any length into `*line` (without its newline); false at
// the end of the file.
static bool read_line(FILE *in, Str *line) {
    str_clear(line);
    int c = 0;
    bool any = false;
    while ((c = fgetc(in)) != EOF) {
        any = true;
        if (c == '\n') return true;
        str_push(line, (char)c);
    }
    return any;
}

// --- Reading what Gmsh wrote ---------------------------------------------
//
// Format 2.2 ASCII, which is asked for explicitly because it is a dozen
// lines to parse and 4.1 is not. Node numbers are one-based and need not
// be contiguous, so they are mapped rather than assumed.

typedef struct NodeId {
    long long id;
    int index;
    size_t order;
} NodeId;

typedef ARRAY(NodeId) NodeIds;

static int compare_node_id(const void *a, const void *b) {
    const NodeId *x = a;
    const NodeId *y = b;
    if (x->id != y->id) return x->id < y->id ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order ? 1 : 0;
}

// Sorted by id with the last definition of each id kept, as assigning into
// a std::map did.
static void settle_ids(NodeIds *ids) {
    if (ids->len == 0) return;
    qsort(ids->items, ids->len, sizeof *ids->items, compare_node_id);
    size_t kept = 0;
    for (size_t i = 0; i < ids->len; ++i) {
        if (i + 1 < ids->len && ids->items[i + 1].id == ids->items[i].id) continue;
        ids->items[kept++] = ids->items[i];
    }
    ids->len = kept;
}

static const NodeId *find_id(const NodeIds *ids, long long id) {
    size_t lo = 0;
    size_t hi = ids->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (ids->items[mid].id < id) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo < ids->len && ids->items[lo].id == id ? &ids->items[lo] : NULL;
}

static long long read_ll(FILE *in) {
    long long value = 0;
    if (fscanf(in, "%lld", &value) != 1) return 0;
    return value;
}

static double read_double(FILE *in) {
    double value = 0.0;
    if (fscanf(in, "%lf", &value) != 1) return 0.0;
    return value;
}

static bool read_gmsh_mesh(const char *path, FemVolumeMesh *out, Str *error) {
    FILE *in = fopen(path, "r");
    if (in == NULL) {
        str_clear(error);
        str_appendf(error, "cannot open %s", path);
        return false;
    }
    fem_volume_mesh_free(out);
    memset(out, 0, sizeof *out);
    NodeIds renumbered = ARRAY_INIT;
    Str line = STR_INIT;
    bool ok = true;
    while (ok && read_line(in, &line)) {
        if (sv_starts_with(str_view(&line), SV_LIT("$Nodes"))) {
            const long long count = read_ll(in);
            for (long long i = 0; i < count; ++i) {
                const long long id = read_ll(in);
                const double x = read_double(in);
                const double y = read_double(in);
                const double z = read_double(in);
                const NodeId record = {id, (int)out->nodes.len, renumbered.len};
                array_push(&renumbered, record);
                array_push(&out->nodes, cad_v3(x, y, z));
                const FemProvenance none = FEM_PROVENANCE_INIT;
                array_push(&out->provenance, none);
            }
            settle_ids(&renumbered);
            continue;
        }
        if (!sv_starts_with(str_view(&line), SV_LIT("$Elements"))) continue;
        const long long count = read_ll(in);
        for (long long i = 0; ok && i < count; ++i) {
            (void)read_ll(in);
            const int type = (int)read_ll(in);
            const int tags = (int)read_ll(in);
            for (int t = 0; t < tags; ++t) (void)read_ll(in);
            // 15 a point, 1 a line, 2 a triangle, 4 a tetrahedron. Only
            // the last is an element of a volume mesh.
            int nodes = 0;
            switch (type) {
                case 15: nodes = 1; break;
                case 1: nodes = 2; break;
                case 2: nodes = 3; break;
                case 4: nodes = 4; break;
                default:
                    str_clear(error);
                    str_appendf(error, "element type %d is not one this reads", type);
                    ok = false;
                    continue;
            }
            int corner[4] = {0, 0, 0, 0};
            for (int k = 0; ok && k < nodes; ++k) {
                const long long node = read_ll(in);
                const NodeId *at = find_id(&renumbered, node);
                if (at == NULL) {
                    str_clear(error);
                    str_appendf(error, "an element refers to node %lld, which the file did not define", node);
                    ok = false;
                    continue;
                }
                corner[k] = at->index;
            }
            if (ok && type == 4) {
                const FemTetrahedron tet = {corner[0], corner[1], corner[2], corner[3]};
                array_push(&out->tets, tet);
            }
        }
    }
    str_free(&line);
    array_free(&renumbered);
    fclose(in);
    if (!ok) return false;
    if (out->tets.len == 0) {
        str_clear(error);
        str_append_cstr(error, "the file has no tetrahedra");
        return false;
    }
    return true;
}

static double triple(const FemVolumeMesh *mesh, const FemTetrahedron *t) {
    const CadVec3 a = mesh->nodes.items[(size_t)t->a];
    const CadVec3 b = mesh->nodes.items[(size_t)t->b];
    const CadVec3 c = mesh->nodes.items[(size_t)t->c];
    const CadVec3 d = mesh->nodes.items[(size_t)t->d];
    return cad_v3_dot(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)), cad_v3_sub(d, a));
}

static double volume_of(const FemVolumeMesh *mesh) {
    double total = 0.0;
    for (size_t i = 0; i < mesh->tets.len; ++i) total += triple(mesh, &mesh->tets.items[i]) / 6.0;
    return total;
}

typedef struct Outcome {
    int nodes;
    int tets;
    double volume;
    double min_dihedral;
    double max_dihedral;
    int slivers;
    int reversed;
    bool valid;
    Str error;
} Outcome;

// Gmsh's own winding is its business; what matters is that the elements
// tile the body. They are turned over here so that this library's
// metrics, which are signed, describe their shape rather than their
// bookkeeping -- and how many needed it is reported, because "all of
// them" and "some of them" mean very different things.
static void judge(FemVolumeMesh *mesh, Outcome *out) {
    for (size_t i = 0; i < mesh->tets.len; ++i) {
        FemTetrahedron *t = &mesh->tets.items[i];
        if (triple(mesh, t) < 0.0) {
            const int swap = t->c;
            t->c = t->d;
            t->d = swap;
            ++out->reversed;
        }
    }
    const FemMeshQuality quality = fem_measure_quality(mesh);
    out->nodes = (int)mesh->nodes.len;
    out->tets = (int)mesh->tets.len;
    out->volume = volume_of(mesh);
    out->min_dihedral = quality.min_dihedral;
    out->max_dihedral = quality.max_dihedral;
    out->slivers = quality.slivers;
    out->valid = fem_check_mesh(mesh, &out->error);
}

static void run_gmsh(const char *name, const char *step, double target, int algorithm, Outcome *out) {
    Str mesh_path = str_printf("%s/%s_%d.msh", directory, name, algorithm);
    // The same size request as this library was given, as nearly as the
    // two can be made to agree: a maximum element size, and elements per
    // full turn matched to our own radians-per-element.
    Str command = str_printf("'%s' -3 -format msh22 -v 0 -clmax %g -setnumber Mesh.MeshSizeFromCurvature %d"
                             " -setnumber Mesh.Algorithm3D %d '%s' -o '%s'",
                             gmsh, target, (int)lround(2.0 * CAD_PI / 0.35), algorithm, step, mesh_path.ptr);
    if (system(command.ptr) != 0) {
        str_clear(&out->error);
        str_appendf(&out->error, "gmsh would not run: %s", command.ptr);
    } else {
        FemVolumeMesh mesh;
        memset(&mesh, 0, sizeof mesh);
        if (read_gmsh_mesh(mesh_path.ptr, &mesh, &out->error)) judge(&mesh, out);
        fem_volume_mesh_free(&mesh);
    }
    str_free(&command);
    str_free(&mesh_path);
}

#define COPY_ARRAY(dst, src)                                                                  \
    do {                                                                                      \
        array_resize(&(dst), (src).len);                                                      \
        if ((src).len != 0) memcpy((dst).items, (src).items, (src).len * sizeof *(src).items); \
    } while (0)

static void copy_volume_mesh(FemVolumeMesh *dst, const FemVolumeMesh *src) {
    memset(dst, 0, sizeof *dst);
    COPY_ARRAY(dst->nodes, src->nodes);
    COPY_ARRAY(dst->provenance, src->provenance);
    COPY_ARRAY(dst->tets, src->tets);
    COPY_ARRAY(dst->tets10, src->tets10);
    COPY_ARRAY(dst->boundary, src->boundary);
    COPY_ARRAY(dst->hexes, src->hexes);
    COPY_ARRAY(dst->boundary_quads, src->boundary_quads);
    COPY_ARRAY(dst->boundary6, src->boundary6);
}

static void compare(const char *what, const CadModel *model, CadEntityId body, double analytic, double target,
                    double faceting) {
    Str step = STR_INIT;
    Str error = STR_INIT;
    const CadStepWriteOptions write_options = cad_step_write_options_default();
    if (!cad_write_step_shapes(model, &body, 1, &step, &error, &write_options)) {
        printf("  %-14s STEP export failed: %s\n", what, str_cstr(&error));
        ++failures;
        str_free(&step);
        str_free(&error);
        return;
    }
    Str step_path = str_printf("%s/%s.step", directory, what);
    FILE *file = fopen(step_path.ptr, "w");
    if (file != NULL) {
        fwrite(step.ptr, 1, step.len, file);
        fclose(file);
    }

    FemVolumeMeshOptions options = FEM_VOLUME_MESH_OPTIONS_INIT;
    options.surface.sizing.target = target;
    FemVolumeMesh mine;
    memset(&mine, 0, sizeof mine);
    FemMeshReport report;
    fem_mesh_report_init(&report);
    CHECK_MESSAGE(fem_mesh_body(model, &body, 1, &options, &mine, &report), str_cstr(&report.error));
    Outcome ours = {0, 0, 0.0, 0.0, 0.0, 0, 0, false, STR_INIT};
    judge(&mine, &ours);
    // The same mesh with its mid-side nodes put on the exact geometry.
    // Reported alongside the first-order ones because it is the one
    // number here where this library is not trying to match Gmsh but to
    // beat it, and on a curved body it does: a second-order mesh measures
    // the sphere to a hundredth of a percent where every first-order mesh
    // of any mesher is several percent short.
    double curved = 0.0;
    {
        FemVolumeMesh raised;
        copy_volume_mesh(&raised, &mine);
        FemMeshReport order;
        fem_mesh_report_init(&order);
        if (fem_make_second_order(model, &raised, &order)) curved = fem_curved_volume(&raised);
        fem_mesh_report_free(&order);
        fem_volume_mesh_free(&raised);
    }
    Outcome theirs = {0, 0, 0.0, 0.0, 0.0, 0, 0, false, STR_INIT};
    Outcome netgen = {0, 0, 0.0, 0.0, 0.0, 0, 0, false, STR_INIT};
    run_gmsh(what, step_path.ptr, target, 1, &theirs);
    run_gmsh(what, step_path.ptr, target, 4, &netgen);

    printf("  %s, target %.2f, exactly %.4f\n", what, target, analytic);
    const char *names[3] = {"mep", "gmsh, delaunay", "gmsh, netgen frontal"};
    const Outcome *outcomes[3] = {&ours, &theirs, &netgen};
    for (int i = 0; i < 3; ++i) {
        const Outcome *o = outcomes[i];
        if (o->error.len != 0 && o->tets == 0) {
            printf("    %-22s failed: %s\n", names[i], str_cstr(&o->error));
            continue;
        }
        printf("    %-22s %5d nodes %6d tets  volume %9.4f (%+6.2f%%)  dihedral %5.1f..%5.1f"
               "  %3d slivers  %s\n",
               names[i], o->nodes, o->tets, o->volume, (o->volume - analytic) / analytic * 100.0, o->min_dihedral,
               o->max_dihedral, o->slivers, o->valid ? "valid" : str_cstr(&o->error));
    }
    if (curved != 0.0) {
        printf("    %-22s %5s %6s %11s volume %9.4f (%+6.2f%%)\n", "mep, second order", "", "", "", curved,
               (curved - analytic) / analytic * 100.0);
    }

    // GMSH'S MESH HAS TO PASS OUR CHECKER. It is a known-good mesh from a
    // mesher twenty years older than this one, so if our checker rejects
    // it the fault is the checker's. This is the only test in the suite
    // that can catch a checker which is wrong in the strict direction --
    // every other one would simply pass.
    CHECK_MESSAGE(theirs.valid, str_cstr(&theirs.error));
    CHECK_MESSAGE(netgen.valid, str_cstr(&netgen.error));

    // THE GEOMETRY CROSSED OVER. Gmsh read the body through OpenCASCADE
    // from the STEP this library wrote, so a mesh of the right volume says
    // the file described the right solid to an independent kernel. The
    // allowance is the faceting of *that body* at *this* size and nothing
    // looser: for a polyhedron it is rounding and nothing else, because a
    // flat-faced body meshed with flat elements has no excuse. Not
    // literally zero -- a volume is a sum of a thousand floating-point
    // triple products and the last digit is not free -- but near enough
    // that a single misplaced element would show.
    CHECK(fabs(theirs.volume - analytic) <= fabs(analytic) * faceting);
    CHECK(fabs(netgen.volume - analytic) <= fabs(analytic) * faceting);
    CHECK(fabs(ours.volume - analytic) <= fabs(analytic) * faceting);
    // A convex body meshed with straight elements is always smaller than
    // the body, never larger. This is the check that would catch a mesher
    // of either sort putting an element outside the geometry.
    if (faceting > 1e-6) {
        CHECK(ours.volume < analytic);
        CHECK(theirs.volume < analytic);
    }
    // And the two faceted answers are close to each other, which is a
    // tighter statement than either being close to the body: they face
    // the same faceting, so a gap between them is a difference in where
    // the nodes went rather than in how many there are.
    CHECK(fabs(ours.volume - theirs.volume) <= fabs(analytic) * 0.025);

    // THE SECOND-ORDER MESH BEATS BOTH FIRST-ORDER ONES, and by a lot
    // where there is curvature to follow. Part G.5's claim, checked
    // against somebody else's mesh rather than only against the analytic
    // number.
    if (curved != 0.0 && faceting > 1e-6) {
        CHECK(fabs(curved - analytic) < fabs(theirs.volume - analytic) * 0.25);
    }

    // AND OURS IS IN THE SAME LEAGUE. Not identical -- two meshers given
    // the same size never agree element for element -- but a node count
    // off by more than four times either way means the sizing field is
    // not doing what was asked, and a worst angle less than half theirs
    // means the quality work is not.
    CHECK(ours.nodes > theirs.nodes / 4);
    CHECK(ours.nodes < theirs.nodes * 4);
    CHECK(ours.min_dihedral > theirs.min_dihedral * 0.5);
    CHECK(ours.valid);
    // Ours carries no slivers at all, which is a stronger claim than
    // theirs makes and is checked rather than hoped for.
    CHECK(ours.slivers == 0);

    str_free(&ours.error);
    str_free(&theirs.error);
    str_free(&netgen.error);
    fem_mesh_report_free(&report);
    fem_volume_mesh_free(&mine);
    fem_volume_mesh_options_free(&options);
    str_free(&step_path);
    str_free(&step);
    str_free(&error);
}

static void build_pcurves(CadModel *model) {
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    Str error = STR_INIT;
    cad_build_all_pcurves(model, &options, &error);
    str_free(&error);
}

static void box(CadVec3 corner, CadVec3 size, CadModel *model, CadEntityId *body) {
    cad_model_init(model);
    cad_make_box(corner, size, model, body);
    build_pcurves(model);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        printf("usage: mep-fem-mesh-compare-test /path/to/gmsh [scratch directory]\n");
        return 2;
    }
    gmsh = argv[1];
    directory = argc > 2 ? argv[2] : ".";
    printf("measured against gmsh, geometry carried across as STEP:\n");

    {
        CadEntityId body = CAD_NO_ENTITY;
        CadModel model;
        box(cad_v3(0, 0, 0), cad_v3(10, 6, 4), &model, &body);
        compare("box", &model, body, 240.0, 2.5, 1e-9);
        cad_model_free(&model);
    }
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        cad_make_cylinder(cad_v3(0, 0, 0), cad_v3(0, 0, 1), 2.0, 6.0, &model, &body);
        build_pcurves(&model);
        compare("cylinder", &model, body, CAD_PI * 4.0 * 6.0, 1.2, 0.02);
        cad_model_free(&model);
    }
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        cad_make_sphere(cad_v3(0, 0, 0), 3.0, &model, &body);
        build_pcurves(&model);
        compare("sphere", &model, body, 4.0 / 3.0 * CAD_PI * 27.0, 1.2, 0.06);
        cad_model_free(&model);
    }
    {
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
        const CadBooleanOptions options = CAD_BOOLEAN_OPTIONS_INIT;
        if (cad_boolean_operation(&whole, outer, &cut, bite, CAD_BOOLEAN_DIFFERENCE, &model, &boolean, &options)) {
            build_pcurves(&model);
            compare("ell", &model, boolean.body, 192.0, 1.6, 1e-9);
        } else {
            printf("  the L-shaped body could not be built\n");
            ++failures;
        }
        cad_boolean_report_free(&boolean);
        cad_model_free(&model);
        cad_model_free(&cut);
        cad_model_free(&whole);
    }

    if (failures != 0) {
        printf("fem_mesh_compare_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_mesh_compare_test passed (%d checks)\n", checks);
    return 0;
}
