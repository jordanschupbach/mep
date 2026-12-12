// Stage B8 model-import smoke test: loads a real model file via
// gfx_load_model, uploads+draws every mesh it contains, and exports a
// screenshot for visual verification -- the same "read back and check it
// isn't blank" pattern the other gfx smoke tests use, plus a saved PNG
// for a human (or Claude) to actually look at.
//
// Usage: mep-gfx-native-model-smoke <model-file> <screenshot-out.png>


#include <stdio.h>
#include <stdlib.h>

#include "gfx/backend_native.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/renderer3d.h"
#include "gfx/vecmath.h"

static float minf(float a, float b) { return b < a ? b : a; }
static float maxf(float a, float b) { return a < b ? b : a; }

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <model-file> <screenshot-out.png>\n", argv[0]);
        return 1;
    }

    GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
    gfx_set_backends(&backends);
    gfx_set_window_resizable();
    gfx_init_window(800, 600, "mep gfx native model-import smoke test");
    gfx_set_target_fps(60);

    GfxModel model = gfx_load_model(argv[1]);
    if (model.meshCount == 0) {
        fprintf(stderr, "smoke: FAILED -- LoadModel('%s') returned 0 meshes\n", argv[1]);
        gfx_close_window();
        return 1;
    }
    printf("smoke: loaded '%s': %d mesh(es), %d material(s)\n", argv[1], model.meshCount, model.materialCount);
    for (int i = 0; i < model.materialCount; i++) {
        GfxColor c = model.materials[i].maps[GFX_MATERIAL_MAP_ALBEDO].color;
        GfxTexture2D t = model.materials[i].maps[GFX_MATERIAL_MAP_ALBEDO].texture;
        printf("smoke: material[%d]: color=(%d,%d,%d,%d) texture=%s (%dx%d)\n", i, c.r, c.g, c.b, c.a,
               t.id != 0 ? "yes" : "no", t.width, t.height);
    }

    // Compute a bounding sphere from every mesh's raw vertex data so the
    // camera frames the model regardless of its actual size/units --
    // models this test might be pointed at range from unit cubes to
    // building-scale assets, and (glTF) may come back as many meshes of
    // very different sizes rather than mesh 0 alone representing the
    // whole model.
    GfxVector3 mn = {1e30f, 1e30f, 1e30f}, mx = {-1e30f, -1e30f, -1e30f};
    for (int m = 0; m < model.meshCount; m++) {
        for (int i = 0; i < model.meshes[m].vertexCount; i++) {
            float x = model.meshes[m].vertices[i * 3 + 0];
            float y = model.meshes[m].vertices[i * 3 + 1];
            float z = model.meshes[m].vertices[i * 3 + 2];
            mn.x = minf(mn.x, x); mn.y = minf(mn.y, y); mn.z = minf(mn.z, z);
            mx.x = maxf(mx.x, x); mx.y = maxf(mx.y, y); mx.z = maxf(mx.z, z);
        }
    }
    GfxVector3 center = gfx_vector3_scale(gfx_vector3_add(mn, mx), 0.5f);
    float radius = gfx_vector3_distance(mn, mx) * 0.5f;
    if (radius < 1e-4f) radius = 1.0f;

    for (int i = 0; i < model.meshCount; i++) gfx_upload_mesh(&model.meshes[i], false);
    GfxMaterial material = gfx_load_material_default();

    GfxCamera3D camera = {0};
    camera.position = gfx_vector3_add(center, (GfxVector3){radius * 1.8f, radius * 1.3f, radius * 1.8f});
    camera.target = center;
    camera.up = (GfxVector3){0, 1, 0};
    camera.fovy = 45.0f;
    camera.projection = GFX_CAMERA_PROJECTION_PERSPECTIVE;

    for (int frame = 0; frame < 5 && !gfx_window_should_close(); frame++) {
        gfx_begin_drawing();
        gfx_clear_background((GfxColor){25, 25, 35, 255});
        gfx_begin_mode_3d(camera, 0, 0);
        gfx_draw_grid(10, radius * 0.3f > 0 ? radius * 0.3f : 1.0f);
        for (int i = 0; i < model.meshCount; i++) gfx_draw_mesh(model.meshes[i], material, gfx_matrix_identity());
        gfx_end_mode_3d();
        gfx_end_drawing();
    }

    int width = gfx_get_screen_width();
    int height = gfx_get_screen_height();
    unsigned char *pixels = gfx_read_screen_pixels(width, height);  // already top-down, see its own comment
    GfxImage shot = {pixels, width, height, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    gfx_export_image(shot, argv[2]);
    free(pixels);

    // Not bothering with per-mesh GPU cleanup (gfx_unload_mesh) here -- this
    // process exits immediately after, taking the GL context (and
    // everything allocated against it) with it. gfx_unload_model still
    // covers the CPU-side arrays/mesh array gfx_load_model allocated.
    gfx_unload_model(model);
    gfx_close_window();
    printf("smoke: OK -- wrote %s\n", argv[2]);
    return 0;
}
