// Part H.2: the analysis model bound to named geometry.
//
// The test that matters here is not that a load can be applied. It is
// that the *same study* applies correctly to a model whose dimensions
// have changed and which has been meshed again from scratch -- because
// that is the one thing a mesh-file FEM tool cannot do, and the reason
// the CAD half of this plan exists.

#include "cad_feature.h"
#include "cad_naming.h"
#include "cad_pcurve.h"
#include "fem_study.h"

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

// The message is read after `ok` is evaluated, as the old macro (built
// with clang, arguments left to right) did.
static void check_message(bool ok, const char *what, const Str *message, int line) {
    Str text = str_printf("%s: %s", what, str_cstr(message));
    check(ok, text.ptr, line);
    str_free(&text);
}

#define CHECK(x) check((x), #x, __LINE__)
#define CHECK_MESSAGE(x, message) check_message((x), #x, (message), __LINE__)

static size_t idx(int i) { return (size_t)i; }
// std::max: the first unless the second is larger.
static double max_of(double a, double b) { return a < b ? b : a; }

static bool contains(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

// A box, and the persistent names of two of its faces: the one at the
// bottom and the one at the top. Captured the way a user's click would
// capture them -- from the model as built -- and then used against a
// model built differently.
typedef struct Block {
    CadModel model;
    CadEntityId body;
    FemTarget bottom;
    FemTarget top;
    CadEntityId bottom_id;
    CadEntityId top_id;
} Block;

static void block_free(Block *b) {
    fem_target_free(&b->top);
    fem_target_free(&b->bottom);
    cad_model_free(&b->model);
}

static void make_block(CadVec3 size, Block *out) {
    cad_model_init(&out->model);
    out->body = CAD_NO_ENTITY;
    fem_target_init(&out->bottom);
    fem_target_init(&out->top);
    out->bottom_id = CAD_NO_ENTITY;
    out->top_id = CAD_NO_ENTITY;
    Str error = STR_INIT;
    const CadPCurveOptions pcurves = CAD_PCURVE_OPTIONS_INIT;
    if (!cad_make_box(cad_v3(0, 0, 0), size, &out->model, &out->body) ||
        !cad_build_all_pcurves(&out->model, &pcurves, &error)) {
        str_free(&error);
        return;
    }
    str_free(&error);
    // Find the faces whose outward normal is -z and +z. This is the click:
    // a user picks a face in the viewport and what gets stored is its
    // name, not its id.
    for (size_t i = 0; i < out->model.faces.len; ++i) {
        const CadFace *face = &out->model.faces.items[i];
        const CadSurface *surface = cad_model_surface_at(&out->model, face->surface);
        if (surface == NULL) continue;
        double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
        cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
        const CadVec3 normal = cad_model_face_normal(&out->model, face->id, (u_lo + u_hi) * 0.5, (v_lo + v_hi) * 0.5);
        if (normal.z < -0.9) out->bottom_id = face->id;
        if (normal.z > 0.9) out->top_id = face->id;
    }
    // Captured the way a click would capture it, through the helper that
    // gets the role right.
    if (out->bottom_id != CAD_NO_ENTITY) {
        fem_target_free(&out->bottom);
        fem_face_target(&out->model, out->bottom_id, 1, &out->bottom);
    }
    if (out->top_id != CAD_NO_ENTITY) {
        fem_target_free(&out->top);
        fem_face_target(&out->model, out->top_id, 1, &out->top);
    }
}

static bool mesh_block(const CadModel *model, CadEntityId body, double target, FemVolumeMesh *out) {
    FemVolumeMeshOptions options = FEM_VOLUME_MESH_OPTIONS_INIT;
    options.surface.sizing.target = target;
    FemMeshReport report;
    fem_mesh_report_init(&report);
    const bool ok = fem_mesh_body(model, &body, 1, &options, out, &report);
    if (!ok) printf("    meshing failed: %s\n", str_cstr(&report.error));
    fem_mesh_report_free(&report);
    fem_volume_mesh_options_free(&options);
    return ok;
}

static void clear_loads(FemStudy *study) {
    for (size_t i = 0; i < study->loads.len; ++i) fem_load_free(&study->loads.items[i]);
    array_clear(&study->loads);
}

static void clear_supports(FemStudy *study) {
    for (size_t i = 0; i < study->supports.len; ++i) fem_support_free(&study->supports.items[i]);
    array_clear(&study->supports);
}

// The caller frees it (fem_study_free).
static void pressure_study(const Block *block, double pressure, FemStudy *study) {
    fem_study_init(study);
    FemStudyMaterial steel;
    fem_study_material_init(&steel);
    str_set(&steel.name, SV_LIT("steel"));
    array_push(&study->materials, steel);

    FemSupport held;
    fem_support_init(&held);
    str_set(&held.label, SV_LIT("bottom held"));
    fem_target_free(&held.where);
    fem_target_copy(&held.where, &block->bottom);
    array_push(&study->supports, held);

    FemLoad push;
    fem_load_init(&push);
    str_set(&push.label, SV_LIT("pressure on top"));
    push.kind = FEM_LOAD_PRESSURE;
    fem_target_free(&push.where);
    fem_target_copy(&push.where, &block->top);
    push.magnitude = pressure;
    array_push(&study->loads, push);
}

static bool bind_study(const Block *block, const FemVolumeMesh *mesh, const FemStudy *study,
                       const FemBindOptions *options, FemAnalysisModel *out, FemBindReport *report) {
    return fem_bind_study(&block->model, mesh, study, options, out, report);
}

static void set_curve(FemMaterialCurve *curve, const FemCurvePoint *points, size_t count) {
    fem_material_curve_free(curve);
    for (size_t i = 0; i < count; ++i) array_push(curve, points[i]);
}

// --- Materials ------------------------------------------------------------

static void test_materials(void) {
    printf("materials:\n");
    // A curve with one point is a constant, and held flat outside its
    // range rather than extrapolated.
    FemMaterialCurve constant = {NULL, 0, 0};
    fem_material_curve_constant(7.0, &constant);
    CHECK(fem_material_curve_at(&constant, -1000.0) == 7.0);
    CHECK(fem_material_curve_at(&constant, 1000.0) == 7.0);
    FemMaterialCurve falling = {NULL, 0, 0};
    const FemCurvePoint falling_points[] = {{20.0, 210e9}, {200.0, 190e9}, {400.0, 150e9}};
    set_curve(&falling, falling_points, 3);
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_material_curve_is_valid(&falling, &error), &error);
    CHECK(fabs(fem_material_curve_at(&falling, 20.0) - 210e9) < 1.0);
    CHECK(fabs(fem_material_curve_at(&falling, 110.0) - 200e9) < 1e6);
    CHECK(fabs(fem_material_curve_at(&falling, 300.0) - 170e9) < 1e6);
    // FLAT, NOT EXTRAPOLATED. A modulus extrapolated past 400 goes
    // negative before long, and a negative modulus is not a warning, it
    // is a confident answer of the wrong sign.
    CHECK(fem_material_curve_at(&falling, 10000.0) == 150e9);
    CHECK(fem_material_curve_at(&falling, -10000.0) == 210e9);
    FemMaterialCurve backwards = {NULL, 0, 0};
    const FemCurvePoint backwards_points[] = {{400.0, 1.0}, {20.0, 2.0}};
    set_curve(&backwards, backwards_points, 2);
    CHECK(!fem_material_curve_is_valid(&backwards, &error));

    // Temperature dependence reaches the constitutive matrix.
    FemStudyMaterial hot;
    fem_study_material_init(&hot);
    set_curve(&hot.youngs_modulus, falling.items, falling.len);
    double cold_matrix[6][6];
    double hot_matrix[6][6];
    CHECK_MESSAGE(fem_study_material_constitutive_matrix(&hot, 20.0, cold_matrix, &error), &error);
    CHECK_MESSAGE(fem_study_material_constitutive_matrix(&hot, 400.0, hot_matrix, &error), &error);
    CHECK(hot_matrix[0][0] < cold_matrix[0][0] * 0.8);

    // AN ORTHOTROPIC MATERIAL WITH EQUAL CONSTANTS IS THE ISOTROPIC ONE.
    // The two matrices are built by completely different routes -- one
    // written out as a stiffness, the other filled in as a compliance and
    // inverted -- so agreeing to round-off is a real statement about both.
    FemStudyMaterial isotropic;
    fem_study_material_init(&isotropic);
    fem_material_curve_constant(210e9, &isotropic.youngs_modulus);
    fem_material_curve_constant(0.3, &isotropic.poissons_ratio);
    FemStudyMaterial orthotropic;
    fem_study_material_init(&orthotropic);
    fem_study_material_copy(&orthotropic, &isotropic);
    orthotropic.kind = FEM_MATERIAL_ORTHOTROPIC;
    for (int i = 0; i < 3; ++i) {
        orthotropic.e[i] = 210e9;
        orthotropic.nu[i] = 0.3;
        orthotropic.g[i] = 210e9 / (2.0 * 1.3);
    }
    double a[6][6];
    double b[6][6];
    CHECK_MESSAGE(fem_study_material_constitutive_matrix(&isotropic, 20.0, a, &error), &error);
    CHECK_MESSAGE(fem_study_material_constitutive_matrix(&orthotropic, 20.0, b, &error), &error);
    double worst = 0.0;
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) worst = max_of(worst, fabs(a[i][j] - b[i][j]));
    }
    printf("  orthotropic with equal constants matches isotropic to %.2e of %.3g\n", worst, a[0][0]);
    CHECK(worst < a[0][0] * 1e-12);

    // A stiffer direction is stiffer, which is the whole reason the type
    // exists.
    FemStudyMaterial wood;
    fem_study_material_init(&wood);
    fem_study_material_copy(&wood, &orthotropic);
    wood.e[0] = 12e9;
    wood.e[1] = 0.9e9;
    wood.e[2] = 0.6e9;
    wood.nu[0] = 0.4;
    wood.nu[1] = 0.3;
    wood.nu[2] = 0.02;
    wood.g[0] = 0.7e9;
    wood.g[1] = 0.04e9;
    wood.g[2] = 0.6e9;
    double timber[6][6];
    CHECK_MESSAGE(fem_study_material_constitutive_matrix(&wood, 20.0, timber, &error), &error);
    CHECK(timber[0][0] > timber[1][1] * 5.0);
    // Symmetric, as a compliance-derived stiffness must be.
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) {
            CHECK(fabs(timber[i][j] - timber[j][i]) <= fabs(timber[i][i]) * 1e-12);
        }
    }
    // AND AN IMPOSSIBLE SET IS REFUSED. A Poisson's ratio far too large
    // for the ratio of moduli it sits between describes a material that
    // stores negative energy, which is not a material.
    FemStudyMaterial impossible;
    fem_study_material_init(&impossible);
    fem_study_material_copy(&impossible, &orthotropic);
    impossible.e[0] = 1e9;
    impossible.e[1] = 100e9;
    impossible.nu[0] = 0.9;
    impossible.nu[1] = 0.9;
    impossible.nu[2] = 0.9;
    double nonsense[6][6];
    CHECK(!fem_study_material_constitutive_matrix(&impossible, 20.0, nonsense, &error));
    printf("  an unstable set is refused: %s\n", str_cstr(&error));

    // The isotropic view refuses an orthotropic material rather than
    // averaging it.
    FemMaterial reduced;
    fem_material_init(&reduced);
    CHECK(!fem_study_material_as_isotropic(&wood, 20.0, &reduced, &error));
    CHECK(fem_study_material_as_isotropic(&isotropic, 20.0, &reduced, &error));
    CHECK(fabs(reduced.youngs_modulus - 210e9) < 1.0);
    fem_material_free(&reduced);
    fem_study_material_free(&impossible);
    fem_study_material_free(&wood);
    fem_study_material_free(&orthotropic);
    fem_study_material_free(&isotropic);
    fem_study_material_free(&hot);
    fem_material_curve_free(&backwards);
    str_free(&error);
    fem_material_curve_free(&falling);
    fem_material_curve_free(&constant);
}

// --- Consistent loads -----------------------------------------------------

static void test_consistent_loads(void) {
    printf("consistent loads:\n");
    Block block;
    make_block(cad_v3(10, 6, 4), &block);
    CHECK(block.top_id != CAD_NO_ENTITY);
    FemVolumeMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    if (!mesh_block(&block.model, block.body, 2.0, &mesh)) {
        ++failures;
        fem_volume_mesh_free(&mesh);
        block_free(&block);
        return;
    }

    // A UNIFORM PRESSURE'S NODAL FORCES SUM TO PRESSURE TIMES AREA, along
    // the inward normal, and that is not a tautology: they come from
    // integrating the shape functions over each triangle, so the sum
    // being right says the area element and the shape functions are both
    // right. It also checks the winding -- a boundary wound inwards would
    // give the correct magnitude and the wrong sign.
    const double pressure = 1e6;
    FemNodalLoads applied = {NULL, 0, 0};
    double area = 0.0;
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_face_traction(&mesh, block.top_id, cad_v3(0, 0, 0), pressure, &applied, &area, &error),
                  &error);
    CadVec3 total = {0, 0, 0};
    for (size_t i = 0; i < applied.len; ++i) total = cad_v3_add(total, applied.items[i].force);
    printf("  top face area %.4f (exactly %.4f), pressure %.3g gives (%.4g, %.4g, %.4g)\n", area, 10.0 * 6.0,
           pressure, total.x, total.y, total.z);
    CHECK(fabs(area - 60.0) < 1e-9);
    CHECK(fabs(total.x) < pressure * area * 1e-12);
    CHECK(fabs(total.y) < pressure * area * 1e-12);
    CHECK(fabs(total.z + pressure * 60.0) < pressure * 60.0 * 1e-12);

    // THE MOMENT IS RIGHT TOO, which the total cannot tell us. A uniform
    // pressure over a rectangle acts through its centre; nodal forces
    // that summed correctly but were distributed wrongly would fail this
    // and pass the check above.
    CadVec3 moment = {0, 0, 0};
    for (size_t i = 0; i < applied.len; ++i) {
        const FemNodalLoad *load = &applied.items[i];
        moment = cad_v3_add(moment, cad_v3_cross(mesh.nodes.items[idx(load->node)], load->force));
    }
    const CadVec3 centre = {5.0, 3.0, 4.0};
    const CadVec3 wanted = cad_v3_cross(centre, cad_v3(0, 0, -pressure * 60.0));
    printf("  moment about the origin (%.4g, %.4g, %.4g), should be (%.4g, %.4g, %.4g)\n", moment.x, moment.y,
           moment.z, wanted.x, wanted.y, wanted.z);
    CHECK(cad_v3_length(cad_v3_sub(moment, wanted)) < cad_v3_length(wanted) * 1e-9);

    // A traction is the same integral with a vector instead of a normal.
    CHECK_MESSAGE(fem_face_traction(&mesh, block.top_id, cad_v3(1e5, 0, 0), 0.0, &applied, &area, &error), &error);
    total = cad_v3(0, 0, 0);
    for (size_t i = 0; i < applied.len; ++i) total = cad_v3_add(total, applied.items[i].force);
    CHECK(fabs(total.x - 1e5 * 60.0) < 1e5 * 60.0 * 1e-12);
    CHECK(fabs(total.z) < 1e5 * 60.0 * 1e-12);
    str_free(&error);
    array_free(&applied);
    fem_volume_mesh_free(&mesh);
    block_free(&block);
}

// --- Gravity --------------------------------------------------------------

static void test_gravity(void) {
    printf("gravity:\n");
    Block block;
    make_block(cad_v3(10, 6, 4), &block);
    FemVolumeMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    if (!mesh_block(&block.model, block.body, 2.0, &mesh)) {
        ++failures;
        fem_volume_mesh_free(&mesh);
        block_free(&block);
        return;
    }
    FemStudy study;
    pressure_study(&block, 0.0, &study);
    clear_loads(&study);
    FemLoad weight;
    fem_load_init(&weight);
    str_set(&weight.label, SV_LIT("gravity"));
    weight.kind = FEM_LOAD_GRAVITY;
    weight.vector = cad_v3(0, 0, -9.81);
    array_push(&study.loads, weight);

    FemAnalysisModel bound;
    fem_analysis_model_init(&bound);
    FemBindReport report;
    fem_bind_report_init(&report);
    const FemBindOptions options = FEM_BIND_OPTIONS_INIT;
    CHECK_MESSAGE(bind_study(&block, &mesh, &study, &options, &bound, &report), &report.error);
    const double mass = 7850.0 * 10.0 * 6.0 * 4.0;
    const CadVec3 total = fem_analysis_model_total_load(&bound);
    printf("  weight %.6g N, should be %.6g N\n", -total.z, mass * 9.81);
    // INTEGRATED OVER THE ELEMENTS, not the total split between nodes,
    // which for a graded mesh is a different distribution. The sum coming
    // out right says the element volumes add up, which is the mesher's
    // claim checked again from a different direction.
    CHECK(fabs(total.z + mass * 9.81) < mass * 9.81 * 1e-9);
    CHECK(fabs(total.x) < mass * 9.81 * 1e-12);
    fem_bind_report_free(&report);
    fem_analysis_model_free(&bound);
    fem_study_free(&study);
    fem_volume_mesh_free(&mesh);
    block_free(&block);
}

// --- The point of the whole exercise --------------------------------------

typedef struct Outcome {
    bool ok;
    int nodes;
    int elements;
    int held;
    double area;
    CadVec3 force;
    CadEntityId top;
} Outcome;

static Outcome bind_to(const FemStudy *study, CadVec3 size, double target) {
    Outcome outcome = {false, 0, 0, 0, 0.0, {0, 0, 0}, CAD_NO_ENTITY};
    Block block;
    make_block(size, &block);
    FemVolumeMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    FemAnalysisModel bound;
    fem_analysis_model_init(&bound);
    FemBindReport report;
    fem_bind_report_init(&report);
    const FemBindOptions options = FEM_BIND_OPTIONS_INIT;
    if (!mesh_block(&block.model, block.body, target, &mesh)) goto done;
    if (!bind_study(&block, &mesh, study, &options, &bound, &report)) {
        printf("    binding failed: %s\n", str_cstr(&report.error));
        goto done;
    }
    outcome.ok = true;
    outcome.nodes = fem_analysis_model_node_count(&bound);
    outcome.elements = fem_analysis_model_element_count(&bound);
    outcome.held = (int)bound.constraints.len;
    outcome.force = fem_analysis_model_total_load(&bound);
    outcome.top = block.top_id;
    for (size_t i = 0; i < report.conditions.len; ++i) {
        const FemBoundCondition *condition = &report.conditions.items[i];
        if (condition->area > 0.0) outcome.area = condition->area;
        CHECK(condition->status == CAD_RESOLVED);
        // The study named the top face; binding must have found the
        // top face of *this* model, not merely some face.
        if (sv_eq_cstr(str_view(&condition->label), "pressure on top")) CHECK(condition->entity == block.top_id);
    }
done:
    fem_bind_report_free(&report);
    fem_analysis_model_free(&bound);
    fem_volume_mesh_free(&mesh);
    block_free(&block);
    return outcome;
}

static void test_survives_a_rebuild(void) {
    printf("the same study on a changed model:\n");
    const double pressure = 2e6;

    // The study is captured once, from the first block, and never
    // touched again.
    Block first;
    make_block(cad_v3(10, 6, 4), &first);
    CHECK(first.top_id != CAD_NO_ENTITY);
    CHECK(first.bottom_id != CAD_NO_ENTITY);
    FemStudy study;
    pressure_study(&first, pressure, &study);

    // The same study, three different blocks, three different meshes.
    const Outcome same = bind_to(&study, cad_v3(10, 6, 4), 2.0);
    const Outcome taller = bind_to(&study, cad_v3(10, 6, 12), 2.0);
    const Outcome wider = bind_to(&study, cad_v3(25, 6, 4), 2.0);
    const Outcome finer = bind_to(&study, cad_v3(10, 6, 4), 1.1);

    const char *names[4] = {"10 x 6 x 4", "10 x 6 x 12, taller", "25 x 6 x 4, wider", "10 x 6 x 4, finer mesh"};
    const Outcome *outcomes[4] = {&same, &taller, &wider, &finer};
    for (int entry = 0; entry < 4; ++entry) {
        const Outcome *o = outcomes[entry];
        CHECK(o->ok);
        if (!o->ok) continue;
        printf("  %-24s %5d nodes %5d elements, %3d held, top area %7.3f, load %.6g N\n", names[entry], o->nodes,
               o->elements, o->held, o->area, -o->force.z);
    }
    if (!(same.ok && taller.ok && wider.ok && finer.ok)) goto done;

    // THE STUDY STILL MEANS WHAT IT MEANT. Every block's top face got the
    // pressure and every block's bottom face was held, with no id from
    // the first model surviving anywhere: the meshes have different node
    // counts, the faces have different ids, and the loaded area follows
    // the geometry.
    CHECK(fabs(same.area - 60.0) < 1e-9);
    CHECK(fabs(taller.area - 60.0) < 1e-9);
    CHECK(fabs(wider.area - 150.0) < 1e-9);
    CHECK(fabs(same.force.z + pressure * 60.0) < pressure * 60.0 * 1e-9);
    CHECK(fabs(wider.force.z + pressure * 150.0) < pressure * 150.0 * 1e-9);

    // A taller block has the same top, so the same load, on a different
    // mesh -- which is the case a node-number study gets silently wrong,
    // because node 37 of the taller mesh is somewhere else entirely.
    CHECK(fabs(taller.force.z - same.force.z) < fabs(same.force.z) * 1e-9);
    CHECK(taller.nodes != same.nodes);

    // And refining the mesh changes the node count and nothing else.
    CHECK(finer.nodes > same.nodes * 2);
    CHECK(fabs(finer.area - same.area) < 1e-9);
    CHECK(fabs(finer.force.z - same.force.z) < fabs(same.force.z) * 1e-9);
    CHECK(finer.held > same.held);
done:
    fem_study_free(&study);
    block_free(&first);
}

// --- What happens when a name cannot be honoured --------------------------

static void test_unresolved(void) {
    printf("a name that cannot be honoured:\n");
    Block block;
    make_block(cad_v3(10, 6, 4), &block);
    FemVolumeMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    if (!mesh_block(&block.model, block.body, 2.0, &mesh)) {
        ++failures;
        fem_volume_mesh_free(&mesh);
        block_free(&block);
        return;
    }
    FemStudy study;
    pressure_study(&block, 1e6, &study);
    // A name for geometry that was never in this model: a cylindrical
    // face, where the block has none.
    CadEntityName *name = &study.loads.items[0].where.name;
    name->surface_kind = CAD_SURFACE_CYLINDER;
    str_set(&name->role, SV_LIT("a face that is not here"));
    array_clear(&name->neighbour_features);
    for (int i = 0; i < 4; ++i) array_push(&name->neighbour_features, 99);
    name->sample_point = cad_v3(1e4, -1e4, 1e4);
    name->sample_direction = cad_v3(0.577, 0.577, 0.577);
    name->loop_count = 7;
    name->edge_count = 33;

    FemAnalysisModel bound;
    fem_analysis_model_init(&bound);
    FemBindReport report;
    fem_bind_report_init(&report);
    const FemBindOptions strict = FEM_BIND_OPTIONS_INIT;
    // REFUSED, NOT GUESSED AT. A load moved quietly onto the wrong face
    // is worse than a study that will not run: the answer looks
    // plausible, and nothing about it says which face it was computed on.
    CHECK(!bind_study(&block, &mesh, &study, &strict, &bound, &report));
    CHECK(report.lost + report.ambiguous == 1);
    CHECK(contains(&report.error, "cannot be found"));
    printf("  %s\n", str_cstr(&report.error));

    // And a caller who would rather see the rest can say so -- an
    // interactive one, showing what is still attached while the user
    // fixes what is not.
    FemBindOptions lenient = FEM_BIND_OPTIONS_INIT;
    lenient.allow_unresolved = true;
    CHECK_MESSAGE(bind_study(&block, &mesh, &study, &lenient, &bound, &report), &report.error);
    CHECK(report.warnings.len != 0);
    CHECK(bound.loads.len == 0);
    CHECK(bound.constraints.len != 0);

    // A study with nothing holding it still is refused whatever the
    // loads say: it has no unique solution, and a solver handed one
    // returns whichever rigid motion the factorisation happened to pick.
    FemStudy loose;
    pressure_study(&block, 1e6, &loose);
    clear_supports(&loose);
    CHECK(!bind_study(&block, &mesh, &loose, &strict, &bound, &report));
    CHECK(contains(&report.error, "holds the model still"));
    fem_study_free(&loose);
    fem_bind_report_free(&report);
    fem_analysis_model_free(&bound);
    fem_study_free(&study);
    fem_volume_mesh_free(&mesh);
    block_free(&block);
}

int main(void) {
    test_materials();
    test_consistent_loads();
    test_gravity();
    test_survives_a_rebuild();
    test_unresolved();
    if (failures != 0) {
        printf("fem_study_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_study_test passed (%d checks)\n", checks);
    return 0;
}
