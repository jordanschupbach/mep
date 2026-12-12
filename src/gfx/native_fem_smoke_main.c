// The Part 0.6 vertical slice, end to end and on screen: generate a box
// mesh, solve a cantilever under a tip load, colour the deformed surface
// by von Mises stress, draw it, and read the framebuffer back to confirm
// the picture is actually a stress plot rather than a blank pane.
//
// This is the whole point of Part 0.6. Every layer underneath it --
// cad_math's quadrature, num_sparse's factorization, the widened index
// type, the element formulation, the surface extraction and the colour
// map -- is exercised by one command, so a regression anywhere in the
// stack shows up here with a picture attached.
//
// Usage: mep-gfx-native-fem-smoke <screenshot-out.png>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "fem_model.h"
#include "fem_solve.h"
#include "fem_viz.h"
#include "gfx/backend_native.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/renderer3d.h"
#include "gfx/vecmath.h"

static int distance_to(const unsigned char *p, const unsigned char *c) {
    const int dr = (int)p[0] - (int)c[0];
    const int dg = (int)p[1] - (int)c[1];
    const int db = (int)p[2] - (int)c[2];
    return dr * dr + dg * dg + db * db;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <screenshot-out.png>\n", argv[0]);
        return 1;
    }

    // --- The problem: a steel cantilever, 2 m x 0.2 m x 0.2 m, with a
    // 5 kN downward load spread over its free end.
    FemMaterial steel;
    fem_material_init(&steel);
    str_set(&steel.name, sv_from_cstr("steel"));
    steel.youngs_modulus = 210e9;
    steel.poissons_ratio = 0.3;
    const int divisions[3] = {40, 4, 4};
    FemModel model;
    fem_model_init(&model);
    fem_make_box_mesh(cad_v3(0, 0, 0), cad_v3(2.0, 0.2, 0.2), divisions, &steel, &model);
    fem_material_free(&steel);
    FemInts root = {NULL, 0, 0};
    fem_box_mesh_face_nodes(divisions, 0, false, &root);
    for (size_t i = 0; i < root.len; i++) {
        FemConstraint c;
        memset(&c, 0, sizeof c);
        c.node = root.items[i];
        c.fixed[0] = c.fixed[1] = c.fixed[2] = true;
        array_push(&model.constraints, c);
    }
    free(root.items);
    FemInts tip = {NULL, 0, 0};
    fem_box_mesh_face_nodes(divisions, 0, true, &tip);
    for (size_t i = 0; i < tip.len; i++) {
        FemNodalLoad l;
        l.node = tip.items[i];
        l.force = cad_v3(0.0, 0.0, -5000.0 / (double)tip.len);
        array_push(&model.loads, l);
    }
    free(tip.items);
    printf("smoke: %d nodes, %d elements, %d dofs\n", fem_model_node_count(&model), fem_model_element_count(&model),
           fem_model_dof_count(&model));

    const FemSolveOptions solve_options = FEM_SOLVE_OPTIONS_INIT;
    FemResult result;
    fem_result_init(&result);
    fem_solve(&model, &solve_options, &result);
    if (!result.ok) {
        fprintf(stderr, "smoke: FAILED -- solve: %s\n", str_cstr(&result.error));
        return 1;
    }
    printf("smoke: max displacement %.4e m, max von Mises %.4e Pa, equilibrium residual %.2e\n",
           result.max_displacement_magnitude, result.max_von_mises, result.equilibrium_residual);
    if (result.equilibrium_residual > 1e-9) {
        fprintf(stderr, "smoke: FAILED -- reactions do not balance the applied load\n");
        return 1;
    }

    FemResultMeshOptions view = FEM_RESULT_MESH_OPTIONS_INIT;
    view.field = FEM_FIELD_VON_MISES;
    view.color_map = FEM_COLOR_MAP_VIRIDIS;
    FemResultMesh contour;
    fem_result_mesh_init(&contour);
    fem_build_result_mesh(&model, &result, &view, &contour);
    printf("smoke: surface %d vertices, %d triangles; field %.3e..%.3e Pa; displacement x%.1f\n",
           contour.surface_vertex_count, contour.surface_triangle_count, contour.field_min, contour.field_max,
           contour.displacement_scale_used);
    if (contour.surface_triangle_count == 0) {
        fprintf(stderr, "smoke: FAILED -- surface extraction produced nothing\n");
        return 1;
    }
    // The surface of a solid mesh must be much smaller than the solid: if
    // interior faces were not culled this would be several times larger.
    const int all_faces = fem_model_element_count(&model) * 6;
    if (contour.surface_triangle_count / 2 >= all_faces) {
        fprintf(stderr, "smoke: FAILED -- interior faces were not culled\n");
        return 1;
    }

    GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
    gfx_set_backends(&backends);
    gfx_init_window(1000, 500, "mep FEM result smoke test");
    gfx_set_target_fps(60);

    GfxMesh mesh = {0};
    mesh.vertexCount = contour.surface_vertex_count;
    mesh.triangleCount = contour.surface_triangle_count;
    mesh.vertices = (float *)malloc((contour.positions.len ? contour.positions.len : 1) * sizeof(float));
    if (contour.positions.len) memcpy(mesh.vertices, contour.positions.items, contour.positions.len * sizeof(float));
    mesh.normals = (float *)malloc((contour.normals.len ? contour.normals.len : 1) * sizeof(float));
    if (contour.normals.len) memcpy(mesh.normals, contour.normals.items, contour.normals.len * sizeof(float));
    mesh.colors = (unsigned char *)malloc(contour.colors.len ? contour.colors.len : 1);
    if (contour.colors.len) memcpy(mesh.colors, contour.colors.items, contour.colors.len);
    mesh.indices = (unsigned int *)malloc((contour.indices.len ? contour.indices.len : 1) * sizeof(unsigned int));
    if (contour.indices.len) {
        memcpy(mesh.indices, contour.indices.items, contour.indices.len * sizeof(unsigned int));
    }
    gfx_upload_mesh(&mesh, false);

    GfxMaterial material = gfx_load_material_default();
    // Unlit so the colours read as the field values they encode; shading
    // would modulate them by geometry, which is exactly the confusion a
    // contour plot exists to avoid.
    gfx_set_unlit_mode(true);

    GfxCamera3D camera = {0};
    camera.position = (GfxVector3){1.0f, -3.2f, 1.1f};
    camera.target = (GfxVector3){1.0f, 0.1f, -0.05f};
    camera.up = (GfxVector3){0, 0, 1};
    camera.fovy = 35.0f;
    camera.projection = GFX_CAMERA_PROJECTION_PERSPECTIVE;

    for (int frame = 0; frame < 5 && !gfx_window_should_close(); frame++) {
        gfx_begin_drawing();
        gfx_clear_background((GfxColor){18, 18, 24, 255});
        gfx_begin_mode_3d(camera, 0, 0);
        gfx_draw_mesh(mesh, material, gfx_matrix_identity());
        gfx_end_mode_3d();
        gfx_end_drawing();
    }

    const int width = gfx_get_screen_width();
    const int height = gfx_get_screen_height();
    unsigned char *pixels = gfx_read_screen_pixels(width, height);
    GfxImage shot = {pixels, width, height, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    gfx_export_image(shot, argv[1]);

    // Verify the picture is a *contour* plot: a stress field that ranges
    // from near zero at the tip to its maximum at the root must produce
    // pixels from both ends of the colour map. A blank pane, a
    // single-colour pane (the field collapsed), or a failure to upload
    // the vertex colours all fail this.
    unsigned char low_rgba[4];
    unsigned char high_rgba[4];
    fem_map_color(view.color_map, 0.0, low_rgba);
    fem_map_color(view.color_map, 1.0, high_rgba);
    long near_low = 0, near_high = 0, background = 0;
    for (int i = 0; i < width * height; i++) {
        const unsigned char *p = pixels + (size_t)i * 4;
        if (p[0] < 30 && p[1] < 30 && p[2] < 40) {
            background++;
            continue;
        }
        if (distance_to(p, low_rgba) < 3000) near_low++;
        if (distance_to(p, high_rgba) < 3000) near_high++;
    }
    free(pixels);
    const long drawn = (long)width * height - background;
    printf("smoke: %ld pixels drawn, %ld near the low end of the map, %ld near the high end\n", drawn, near_low,
           near_high);

    int failures = 0;
    if (drawn < 20000) {
        fprintf(stderr, "smoke: FAILED -- almost nothing was drawn (%ld pixels)\n", drawn);
        failures++;
    }
    if (near_low < 200) {
        fprintf(stderr, "smoke: FAILED -- no low-stress region in the image (%ld pixels)\n", near_low);
        failures++;
    }
    if (near_high < 50) {
        fprintf(stderr, "smoke: FAILED -- no high-stress region in the image (%ld pixels)\n", near_high);
        failures++;
    }

    free(mesh.vertices);
    free(mesh.normals);
    free(mesh.colors);
    free(mesh.indices);
    fem_result_mesh_free(&contour);
    fem_result_free(&result);
    fem_model_free(&model);
    gfx_close_window();
    if (failures > 0) {
        fprintf(stderr, "smoke: FAILED (%d checks)\n", failures);
        return 1;
    }
    printf("smoke: OK -- wrote %s\n", argv[1]);
    return 0;
}
