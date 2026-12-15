// Part L.2: the scene, verified.
//
// A scene is a value, so it can be checked the way a value is: by what
// it contains and what that implies. Each property below is one a
// specific, plausible mistake destroys.
//
//   * a box tessellated into a scene encloses the box's volume -- the
//     triangles are there, wound the right way, and indexed correctly;
//   * a scene's bounds are the geometry's bounds, not the unit box a
//     forgotten early-return would leave;
//   * adding a second result widens the shared colour range rather than
//     replacing it, which is what makes one colour bar honest for two
//     items;
//   * a mode drawn at the top of its cycle and at the bottom are mirror
//     images about the undeformed shape, and one drawn at the quarter
//     point coincides with it -- the amplitude is not renormalised per
//     phase, which is the same trap fem_movie.h warns about;
//   * raw geometry is validated rather than trusted: a triangle naming a
//     vertex that is not there is refused, not written past;
//   * and normals invented for a raw mesh point out of the shape they
//     came from.

#include "view_scene.h"

#include "base/array.h"
#include "cad_pcurve.h"
#include "cad_topology.h"
#include "fem_elem.h"
#include "fem_movie.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what, int line) {
    ++checks;
    if (ok) return;
    fflush(stdout);
    printf("CHECK FAILED: %s at %s:%d\n", what, __FILE__, line);
    ++failures;
}

#define CHECK(x) check((x), #x, __LINE__)

static size_t idx(int i) { return (size_t)i; }

// The volume a closed triangle mesh encloses, by the divergence theorem.
// Positive when it is wound outward, which is half of what this checks.
static double enclosed_volume(const FemRenderMesh *mesh) {
    double total = 0.0;
    for (size_t t = 0; t + 2 < mesh->indices.len; t += 3) {
        CadVec3 p[3];
        for (int k = 0; k < 3; ++k) {
            const size_t at = idx((int)mesh->indices.items[t + idx(k)]);
            p[k] = cad_v3((double)mesh->positions.items[at * 3], (double)mesh->positions.items[at * 3 + 1],
                          (double)mesh->positions.items[at * 3 + 2]);
        }
        total += cad_v3_dot(p[0], cad_v3_cross(p[1], p[2])) / 6.0;
    }
    return total;
}

static int bar_at(int nx, int ny, int i, int j, int k) { return (k * (ny + 1) + j) * (nx + 1) + i; }

static FemAnalysisModel bar(double lx, double ly, double lz, int nx, int ny, int nz) {
    FemAnalysisModel model;
    fem_analysis_model_init(&model);
    FemStudyMaterial material;
    fem_study_material_init(&material);
    fem_material_curve_constant(210e9, &material.youngs_modulus);
    fem_material_curve_constant(0.3, &material.poissons_ratio);
    material.density = 7850.0;
    array_push(&model.materials, material);
    for (int k = 0; k <= nz; ++k) {
        for (int j = 0; j <= ny; ++j) {
            for (int i = 0; i <= nx; ++i) {
                array_push(&model.nodes, cad_v3(lx * i / nx, ly * j / ny, lz * k / nz));
            }
        }
    }
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                FemBoundElement element = {FEM_SHAPE_HEX8, {NULL, 0, 0}, 0};
                const int nodes[8] = {bar_at(nx, ny, i, j, k),         bar_at(nx, ny, i + 1, j, k),
                                      bar_at(nx, ny, i + 1, j + 1, k), bar_at(nx, ny, i, j + 1, k),
                                      bar_at(nx, ny, i, j, k + 1),     bar_at(nx, ny, i + 1, j, k + 1),
                                      bar_at(nx, ny, i + 1, j + 1, k + 1), bar_at(nx, ny, i, j + 1, k + 1)};
                for (int n = 0; n < 8; n++) array_push(&element.nodes, nodes[n]);
                array_push(&model.elements, element);
            }
        }
    }
    return model;
}

// A stress field with only the averaged nodal values filled in, which
// is what fem_sample_field reads for a component.
static FemStressField zero_stress(const FemAnalysisModel *model) {
    FemStressField stress;
    memset(&stress, 0, sizeof stress);
    const size_t n = idx(fem_analysis_model_node_count(model));
    array_resize(&stress.nodal, n);
    for (size_t i = 0; i < n; i++) array_push(&stress.contributions, 1);
    array_resize(&stress.discontinuity, n);
    return stress;
}

// --- A CAD body goes in whole ---------------------------------------------
static void a_part_is_its_geometry(void) {
    printf("a part\n");
    CadModel model;
    cad_model_init(&model);
    CadEntityId body = CAD_NO_ENTITY;
    Str error = STR_INIT;
    CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(3, 2, 1), &model, &body));
    const CadPCurveOptions pcurve = CAD_PCURVE_OPTIONS_INIT;
    CHECK(cad_build_all_pcurves(&model, &pcurve, &error));

    ViewScene scene;
    view_scene_init(&scene);
    ViewPartOptions options = VIEW_PART_OPTIONS_INIT;
    options.name = SV_LIT("block");
    const bool added = view_scene_add_part(&scene, &model, body, &options, &error);
    if (!added) printf("  AddPart: %s\n", str_cstr(&error));
    CHECK(added);
    CHECK(scene.items.len == 1);
    CHECK(sv_eq_cstr(str_view(&scene.items.items[0].name), "block"));
    // NOT a field: plain geometry is not measuring anything, and a
    // colour bar on it would be decoration.
    CHECK(!scene.has_field);

    const double volume = enclosed_volume(&scene.items.items[0].mesh);
    printf("  a 3 x 2 x 1 block tessellates to %d triangles enclosing %.6f\n", view_scene_triangle_count(&scene),
           volume);
    CHECK(fabs(volume - 6.0) < 1e-6);

    CadVec3 low, high;
    CHECK(view_scene_bounds(&scene, &low, &high));
    CHECK(fabs(low.x) < 1e-9 && fabs(low.y) < 1e-9 && fabs(low.z) < 1e-9);
    CHECK(fabs(high.x - 3.0) < 1e-5 && fabs(high.y - 2.0) < 1e-5 && fabs(high.z - 1.0) < 1e-5);
    printf("  its bounds are (%.1f %.1f %.1f) to (%.1f %.1f %.1f)\n", low.x, low.y, low.z, high.x, high.y, high.z);
    view_scene_free(&scene);
    cad_model_free(&model);
    str_free(&error);
}

// --- One colour bar for two results ---------------------------------------
static void two_results_share_a_range(void) {
    printf("two results\n");
    FemAnalysisModel model = bar(2.0, 0.4, 0.4, 4, 1, 1);
    const int node_count = fem_analysis_model_node_count(&model);
    CadVec3 *still = calloc(idx(node_count), sizeof *still);
    FemStressField stress = zero_stress(&model);
    // A von Mises that runs 0 to 100 on the first item.
    for (int n = 0; n < node_count; ++n) {
        stress.nodal.items[idx(n)].s[0] = model.nodes.items[idx(n)].x * 50.0;
    }
    ViewScene scene;
    view_scene_init(&scene);
    ViewResultOptions options = VIEW_RESULT_OPTIONS_INIT;
    options.field = FEM_SCALAR_STRESS_XX;
    options.render.auto_scale = false;
    options.render.displacement_scale = 0.0;
    Str error = STR_INIT;
    CHECK(view_scene_add_result(&scene, &model, still, idx(node_count), &stress, &options, &error));
    CHECK(scene.has_field);
    const double first_low = scene.field_min;
    const double first_high = scene.field_max;
    printf("  the first runs %.1f to %.1f\n", first_low, first_high);

    // The second is the same field, three times as large.
    for (int n = 0; n < node_count; ++n) {
        stress.nodal.items[idx(n)].s[0] = model.nodes.items[idx(n)].x * 150.0;
    }
    CHECK(view_scene_add_result(&scene, &model, still, idx(node_count), &stress, &options, &error));
    printf("  with the second it runs %.1f to %.1f\n", scene.field_min, scene.field_max);
    CHECK(scene.items.len == 2);
    CHECK(scene.field_min <= first_low + 1e-9);
    CHECK(scene.field_max > first_high * 2.5);
    // Same field, so the bar can still be labelled.
    CHECK(!sv_eq_cstr(str_view(&scene.units), "mixed"));
    view_scene_free(&scene);
    fem_stress_field_free(&stress);
    free(still);
    fem_analysis_model_free(&model);
    str_free(&error);
}

static ViewScene mode_at_phase(const FemAnalysisModel *model, const FemModalResult *modes, double phase) {
    ViewScene scene;
    view_scene_init(&scene);
    Str error = STR_INIT;
    const FemRenderOptions render = FEM_RENDER_OPTIONS_INIT;
    CHECK(view_scene_add_mode(&scene, model, modes, 0, phase, 0.10, &render, SV_LIT("mode"), &error));
    str_free(&error);
    return scene;
}

// The tip is the last node; its drawn height is what moves.
static double tip_z(const ViewScene *scene) {
    double highest = -1e30;
    double lowest = 1e30;
    const FemRenderMesh *mesh = &scene->items.items[0].mesh;
    for (size_t v = 0; v + 2 < mesh->positions.len; v += 3) {
        if ((double)mesh->positions.items[v] < 3.9) continue;  // the tip end
        const double z = (double)mesh->positions.items[v + 2];
        if (z > highest) highest = z;
        if (z < lowest) lowest = z;
    }
    return 0.5 * (highest + lowest);
}

// --- A mode's amplitude is not renormalised per phase ----------------------
static void a_modes_phase_is_its_time(void) {
    printf("a mode\n");
    FemAnalysisModel model = bar(4.0, 0.4, 0.3, 8, 1, 1);
    FemModalResult modes;
    fem_modal_result_init(&modes);
    array_push(&modes.frequency, 20.0);
    array_push(&modes.eigenvalue, 20.0 * 20.0 * 39.47841760435743);
    const CadVec3s empty = {NULL, 0, 0};
    array_push(&modes.shape, empty);
    CadVec3s *shape = &array_last(&modes.shape);
    const int node_count = fem_analysis_model_node_count(&model);
    array_resize(shape, idx(node_count));
    for (int n = 0; n < node_count; ++n) {
        const double x = model.nodes.items[idx(n)].x / 4.0;
        shape->items[idx(n)].z = x * x;
    }

    ViewScene top = mode_at_phase(&model, &modes, 0.0);
    ViewScene quarter = mode_at_phase(&model, &modes, 3.14159265358979 * 0.5);
    ViewScene bottom = mode_at_phase(&model, &modes, 3.14159265358979);

    const double a = tip_z(&top);
    const double b = tip_z(&quarter);
    const double c = tip_z(&bottom);
    printf("  the tip sits at %+.4f at the top of the cycle, %+.4f a quarter through,"
           " %+.4f at the bottom\n",
           a, b, c);
    // A quarter of the way round, cos is zero and the mode is at rest:
    // the drawn shape is the undeformed one, whose tip is at 0.15.
    CHECK(fabs(b - 0.15) < 1e-6);
    // And the two extremes are equal and opposite about it.
    CHECK(fabs((a - b) + (c - b)) < 1e-6);
    CHECK(fabs(a - b) > 0.2);
    view_scene_free(&top);
    view_scene_free(&quarter);
    view_scene_free(&bottom);
    fem_modal_result_free(&modes);
    fem_analysis_model_free(&model);
}

// --- Raw geometry is checked, not trusted ---------------------------------
static void raw_geometry_is_validated(void) {
    printf("raw geometry\n");
    ViewScene scene;
    view_scene_init(&scene);
    Str error = STR_INIT;
    static const double triangle[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};

    ViewRawMesh ragged = VIEW_RAW_MESH_INIT;
    static const double ragged_positions[5] = {0, 0, 0, 1, 0};
    ragged.positions = ragged_positions;
    ragged.position_count = 5;
    CHECK(!view_scene_add_mesh(&scene, &ragged, &error));
    printf("  a ragged position array: %s\n", str_cstr(&error));

    ViewRawMesh dangling = VIEW_RAW_MESH_INIT;
    static const int dangling_indices[3] = {0, 1, 7};
    dangling.positions = triangle;
    dangling.position_count = 9;
    dangling.indices = dangling_indices;
    dangling.index_count = 3;
    CHECK(!view_scene_add_mesh(&scene, &dangling, &error));
    printf("  a triangle naming vertex 7 of 3: %s\n", str_cstr(&error));

    static const int tri_indices[3] = {0, 1, 2};
    ViewRawMesh wrong_colors = VIEW_RAW_MESH_INIT;
    static const unsigned char three_colors[3] = {255, 0, 0};
    wrong_colors.positions = triangle;
    wrong_colors.position_count = 9;
    wrong_colors.indices = tri_indices;
    wrong_colors.index_count = 3;
    wrong_colors.colors = three_colors;
    wrong_colors.color_count = 3;
    CHECK(!view_scene_add_mesh(&scene, &wrong_colors, &error));
    printf("  three colour bytes for three vertices: %s\n", str_cstr(&error));

    // Nothing was added by any of the three.
    CHECK(scene.items.len == 0);

    // A good one, with normals invented for it.
    ViewRawMesh fine = VIEW_RAW_MESH_INIT;
    fine.positions = triangle;
    fine.position_count = 9;
    fine.indices = tri_indices;
    fine.index_count = 3;
    fine.name = SV_LIT("triangle");
    CHECK(view_scene_add_mesh(&scene, &fine, &error));
    CHECK(scene.items.len == 1);
    const FemRenderMesh *mesh = &scene.items.items[0].mesh;
    CHECK(mesh->normals.len == 9);
    // A triangle in the z = 0 plane wound anticlockwise has its normal
    // along +z, at every one of its vertices.
    for (int v = 0; v < 3; ++v) {
        CHECK(fabs((double)mesh->normals.items[idx(v * 3 + 2)] - 1.0) < 1e-5);
    }
    printf("  a good triangle gets a unit normal along +z at all three corners\n");
    view_scene_free(&scene);
    str_free(&error);
}

// --- Annotation ------------------------------------------------------------
static void annotation_is_geometry_too(void) {
    printf("annotation\n");
    ViewScene scene;
    view_scene_init(&scene);
    static const unsigned char red[4] = {255, 60, 60, 255};
    static const unsigned char yellow[4] = {255, 255, 0, 255};
    static const unsigned char pale[4] = {235, 235, 240, 255};
    view_scene_add_line(&scene, cad_v3(0, 0, 0), cad_v3(1, 0, 0), red, SV_LIT("x axis"));
    view_scene_add_point(&scene, cad_v3(1, 0, 0), 0.2, yellow, SV_LIT("probe"));
    view_scene_add_label(&scene, cad_v3(1, 0, 0), SV_LIT("PROBE A"), pale);
    CHECK(scene.items.len == 2);
    CHECK(scene.labels.len == 1);
    // A line and a cross are lines and no triangles, so they never get a
    // face drawn or a normal used.
    CHECK(view_scene_triangle_count(&scene) == 0);
    CHECK(scene.items.items[0].mesh.line_indices.len == 2);
    CHECK(scene.items.items[1].mesh.line_indices.len == 6);
    CadVec3 low, high;
    CHECK(view_scene_bounds(&scene, &low, &high));
    printf("  a line, a cross and a label span (%.1f %.1f %.1f) to (%.1f %.1f %.1f)\n", low.x, low.y, low.z, high.x,
           high.y, high.z);
    // A SCENE'S POSITIONS ARE FLOATS, because that is what the renderer
    // takes, so its bounds come back at float precision and not at
    // double. Worth asserting at the right tolerance rather than at a
    // tighter one that would fail for a reason that is not a fault.
    CHECK(fabs(high.x - 1.1) < 1e-6);

    // And an empty scene says it is empty rather than claiming a box.
    ViewScene nothing;
    view_scene_init(&nothing);
    CHECK(view_scene_empty(&nothing));
    CHECK(!view_scene_bounds(&nothing, &low, &high));
    view_scene_free(&nothing);

    // THE CAPTION SURVIVES A CLEAR and everything derived from the items
    // does not. A caption is what the viewer is called -- set once, at
    // the top of a script -- and a frame callback gets a cleared scene
    // every time it runs, so clearing the title with the contents made
    // it vanish the first time anybody touched the slider.
    str_set(&scene.caption, SV_LIT("A TITLE"));
    view_scene_note_field(&scene, 0.0, 100.0, SV_LIT("von Mises"));
    view_scene_clear(&scene);
    CHECK(sv_eq_cstr(str_view(&scene.caption), "A TITLE"));
    CHECK(scene.items.len == 0);
    CHECK(scene.labels.len == 0);
    CHECK(!scene.has_field);
    CHECK(scene.units.len == 0);
    printf("  a clear keeps the caption and drops everything the items decided\n");
    view_scene_free(&scene);
}

// --- It renders -----------------------------------------------------------
static void a_scene_renders(void) {
    printf("rendering a scene\n");
    CadModel model;
    cad_model_init(&model);
    CadEntityId body = CAD_NO_ENTITY;
    Str error = STR_INIT;
    CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(2, 2, 2), &model, &body));
    const CadPCurveOptions pcurve = CAD_PCURVE_OPTIONS_INIT;
    CHECK(cad_build_all_pcurves(&model, &pcurve, &error));
    ViewScene scene;
    view_scene_init(&scene);
    const ViewPartOptions part = VIEW_PART_OPTIONS_INIT;
    CHECK(view_scene_add_part(&scene, &model, body, &part, &error));
    static const unsigned char gold[4] = {255, 240, 120, 255};
    view_scene_add_label(&scene, cad_v3(1, 1, 2), SV_LIT("TOP"), gold);

    const FemRenderMesh **meshes = malloc((scene.items.len + 1) * sizeof *meshes);
    for (size_t i = 0; i < scene.items.len; i++) meshes[i] = &scene.items.items[i].mesh;
    FemAnnotation *labels = malloc((scene.labels.len + 1) * sizeof *labels);
    for (size_t i = 0; i < scene.labels.len; i++) {
        const ViewLabel *label = &scene.labels.items[i];
        FemAnnotation a = {label->at, str_view(&label->text), {label->color[0], label->color[1], label->color[2]}};
        labels[i] = a;
    }

    CadVec3 low, high;
    CHECK(view_scene_bounds(&scene, &low, &high));
    FemMovieView view = FEM_MOVIE_VIEW_INIT;
    view.low = low;
    view.high = high;
    view.centre = cad_v3_scale(cad_v3_add(low, high), 0.5);
    view.radius = 0.5 * sqrt(cad_v3_dot(cad_v3_sub(high, low), cad_v3_sub(high, low)));

    FemMovieOptions options = FEM_MOVIE_OPTIONS_INIT;
    options.width = 320;
    options.height = 240;
    options.supersample = 1;
    options.legend = false;
    FemBytes pixels = {NULL, 0, 0};
    CHECK(fem_render_scene(meshes, scene.items.len, labels, scene.labels.len, &view, &options, 0.0, 0.0, 1.0, &pixels,
                           &error));
    CHECK(pixels.len == idx(options.width * options.height * 4));

    int drawn = 0;
    int label_lit = 0;
    for (int i = 0; i < options.width * options.height; ++i) {
        const int r = pixels.items[idx(i * 4)];
        const int g = pixels.items[idx(i * 4 + 1)];
        const int b = pixels.items[idx(i * 4 + 2)];
        if (abs(r - 18) > 6 || abs(g - 20) > 6 || abs(b - 24) > 6) ++drawn;
        // The label's own yellow, which nothing else in this picture is.
        if (r > 200 && g > 190 && b < 160) ++label_lit;
    }
    printf("  %d of %d pixels are drawn, %d of them the label's yellow\n", drawn, options.width * options.height,
           label_lit);
    CHECK(drawn > 2000);
    CHECK(label_lit > 20);
    free(pixels.items);
    free(labels);
    free(meshes);
    view_scene_free(&scene);
    cad_model_free(&model);
    str_free(&error);
}

int main(void) {
    a_part_is_its_geometry();
    two_results_share_a_range();
    a_modes_phase_is_its_time();
    raw_geometry_is_validated();
    annotation_is_geometry_too();
    a_scene_renders();

    if (failures != 0) {
        printf("view_scene_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("view_scene_test passed (%d checks)\n", checks);
    return 0;
}
