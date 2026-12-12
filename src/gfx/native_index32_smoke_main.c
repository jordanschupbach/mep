// Smoke test for 32-bit mesh indices (plans/CAD_FEM_PLAN.md Part 0.4).
//
// GfxMesh::indices was `unsigned short`, capping an indexed mesh at
// 65,536 vertices. Every importer in this tree worked around that by
// giving up on indexing entirely and uploading flat triangle lists, so
// nothing in the codebase ever exercised a large *indexed* mesh -- which
// means widening the type could have broken the GL path with no existing
// test noticing. This is that test.
//
// It builds one indexed grid mesh with well over 65,536 vertices, colors
// each vertex by whether its index is below or above that boundary, draws
// it face-on filling the viewport, and reads the framebuffer back. Under
// the old 16-bit type the high half's indices would have wrapped around
// to low values: the top half of the grid would have referenced vertices
// from the bottom half, producing scrambled geometry and, decisively, the
// wrong color in the wrong half of the screen. So the pixel check below
// is not a "did anything draw" check -- it is specifically sensitive to
// the failure widening the type was meant to fix.
//
// Usage: mep-gfx-native-index32-smoke <screenshot-out.png>


#include <stdio.h>
#include <stdlib.h>

#include "gfx/backend_native.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/renderer3d.h"
#include "gfx/vecmath.h"

enum {
    kIndexBoundary = 65536,  // what the old unsigned short could hold
    // 300x300 = 90,000 vertices: comfortably past the boundary, while still
    // building and uploading in a few milliseconds.
    kGridSize = 300,
};

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <screenshot-out.png>\n", argv[0]);
        return 1;
    }

    GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
    gfx_set_backends(&backends);
    gfx_init_window(800, 600, "mep gfx 32-bit index smoke test");
    gfx_set_target_fps(60);

    // A flat grid in the XY plane spanning [-1,1]. Row-major, so vertex
    // index = row * kGridSize + col, and the index boundary falls at a
    // known row -- which is what makes the color split a horizontal line
    // at a predictable height.
    const int vertex_count = kGridSize * kGridSize;
    const int boundary_row = kIndexBoundary / kGridSize;
    const size_t index_count = (size_t)(kGridSize - 1) * (size_t)(kGridSize - 1) * 6;
    GfxMesh mesh = {0};
    mesh.vertexCount = vertex_count;
    mesh.triangleCount = (int)(index_count / 3);
    mesh.vertices = (float *)calloc((size_t)vertex_count * 3, sizeof(float));
    mesh.colors = (unsigned char *)malloc((size_t)vertex_count * 4);
    mesh.indices = (unsigned int *)malloc(index_count * sizeof(unsigned int));
    for (int row = 0; row < kGridSize; row++) {
        for (int col = 0; col < kGridSize; col++) {
            const int v = row * kGridSize + col;
            const float u = (float)col / (float)(kGridSize - 1);
            const float w = (float)row / (float)(kGridSize - 1);
            mesh.vertices[(size_t)v * 3 + 0] = u * 2.0f - 1.0f;
            mesh.vertices[(size_t)v * 3 + 1] = w * 2.0f - 1.0f;
            mesh.vertices[(size_t)v * 3 + 2] = 0.0f;
            // Red below the old 16-bit ceiling, green above it.
            const bool high = v >= kIndexBoundary;
            mesh.colors[(size_t)v * 4 + 0] = high ? 0 : 255;
            mesh.colors[(size_t)v * 4 + 1] = high ? 255 : 0;
            mesh.colors[(size_t)v * 4 + 2] = 0;
            mesh.colors[(size_t)v * 4 + 3] = 255;
        }
    }
    size_t k = 0;
    for (int row = 0; row + 1 < kGridSize; row++) {
        for (int col = 0; col + 1 < kGridSize; col++) {
            const unsigned int v00 = (unsigned int)(row * kGridSize + col);
            const unsigned int v10 = v00 + 1;
            const unsigned int v01 = v00 + (unsigned int)kGridSize;
            const unsigned int v11 = v01 + 1;
            mesh.indices[k++] = v00;
            mesh.indices[k++] = v10;
            mesh.indices[k++] = v11;
            mesh.indices[k++] = v00;
            mesh.indices[k++] = v11;
            mesh.indices[k++] = v01;
        }
    }

    printf("smoke: %d vertices (%d past the old 16-bit ceiling), %d triangles\n", mesh.vertexCount,
           mesh.vertexCount - kIndexBoundary, mesh.triangleCount);
    if (mesh.vertexCount <= kIndexBoundary) {
        fprintf(stderr, "smoke: FAILED -- the grid must exceed %d vertices to test anything\n", kIndexBoundary);
        return 1;
    }

    gfx_upload_mesh(&mesh, false);
    GfxMaterial material = gfx_load_material_default();
    // Unlit: the check below is about which vertex color reached which
    // pixel, and shading would modulate both away from their exact values.
    gfx_set_unlit_mode(true);

    GfxCamera3D camera = {0};
    camera.position = (GfxVector3){0.0f, 0.0f, 2.6f};
    camera.target = (GfxVector3){0.0f, 0.0f, 0.0f};
    camera.up = (GfxVector3){0, 1, 0};
    camera.fovy = 45.0f;
    camera.projection = GFX_CAMERA_PROJECTION_PERSPECTIVE;

    for (int frame = 0; frame < 5 && !gfx_window_should_close(); frame++) {
        gfx_begin_drawing();
        gfx_clear_background((GfxColor){0, 0, 40, 255});
        gfx_begin_mode_3d(camera, 0, 0);
        gfx_draw_mesh(mesh, material, gfx_matrix_identity());
        gfx_end_mode_3d();
        gfx_end_drawing();
    }

    const int width = gfx_get_screen_width();
    const int height = gfx_get_screen_height();
    unsigned char *pixels = gfx_read_screen_pixels(width, height);  // top-down
    GfxImage shot = {pixels, width, height, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    gfx_export_image(shot, argv[1]);

    // The grid's +Y is up in world space and gfx_read_screen_pixels hands
    // back rows top-down, so the high-index (green) rows land in the
    // *upper* part of the image and the low-index (red) rows in the lower.
    long red_above = 0, green_above = 0, red_below = 0, green_below = 0;
    const float boundary_fraction = (float)boundary_row / (float)(kGridSize - 1);
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            const size_t p = ((size_t)y * (size_t)width + (size_t)x) * 4;
            const unsigned char r = pixels[p + 0];
            const unsigned char g = pixels[p + 1];
            const bool is_red = r > 150 && g < 100;
            const bool is_green = g > 150 && r < 100;
            // Only count pixels well clear of the colour-transition band,
            // so interpolation across the boundary row is not miscounted.
            const float row_fraction = 1.0f - (float)y / (float)(height - 1);
            if (row_fraction > boundary_fraction + 0.12f) {
                if (is_red) red_above++;
                if (is_green) green_above++;
            } else if (row_fraction < boundary_fraction - 0.12f) {
                if (is_red) red_below++;
                if (is_green) green_below++;
            }
        }
    }
    free(pixels);

    printf("smoke: above the boundary: %ld green, %ld red; below: %ld red, %ld green\n", green_above, red_above,
           red_below, green_below);

    int failures = 0;
    if (green_above < 10000) {
        fprintf(stderr, "smoke: FAILED -- too few green pixels above the boundary (%ld)\n", green_above);
        failures++;
    }
    if (red_below < 10000) {
        fprintf(stderr, "smoke: FAILED -- too few red pixels below the boundary (%ld)\n", red_below);
        failures++;
    }
    // The decisive assertions: a 16-bit wraparound puts low-index (red)
    // geometry where the high-index (green) half belongs, and vice versa.
    if (red_above > green_above / 20) {
        fprintf(stderr, "smoke: FAILED -- red bleeding into the high-index half (%ld red vs %ld green)\n", red_above,
                green_above);
        failures++;
    }
    if (green_below > red_below / 20) {
        fprintf(stderr, "smoke: FAILED -- green bleeding into the low-index half (%ld green vs %ld red)\n", green_below,
                red_below);
        failures++;
    }

    free(mesh.vertices);
    free(mesh.colors);
    free(mesh.indices);
    gfx_close_window();
    if (failures > 0) {
        fprintf(stderr, "smoke: FAILED (%d checks)\n", failures);
        return 1;
    }
    printf("smoke: OK -- wrote %s\n", argv[1]);
    return 0;
}
