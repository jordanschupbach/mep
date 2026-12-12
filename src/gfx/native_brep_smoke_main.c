// Part B.5 on screen: build B-rep solids, tessellate them, and draw the
// result (plans/CAD_FEM_PLAN.md Part B.5).
//
// The numeric checks live in mep-cad-topology-test; what this adds is the
// thing numbers cannot show. A tessellation can have the right volume,
// pass the watertightness test, and still look wrong -- a seam placed on
// the wrong side of a cylinder produces a visible scar, a pole handled
// badly produces a pinched cap, and a face whose normals are inverted
// renders black. Those are all visible at a glance and invisible to a
// volume check.
//
// Usage: mep-gfx-native-brep-smoke <screenshot-out.png>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/str.h"
#include "cad_pcurve.h"
#include "cad_tessellate.h"
#include "cad_topology.h"
#include "gfx/backend_native.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/renderer3d.h"
#include "gfx/vecmath.h"

// One tessellated body, uploaded and placed.
typedef struct Piece {
    GfxMesh mesh;
    GfxVector3 offset;
    GfxColor color;
} Piece;

static bool build_piece(CadModel *model, CadEntityId body, CadVec3 offset, GfxColor color, double *out_volume,
                        Piece *out) {
    Str error = STR_INIT;
    const CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
    if (!cad_build_all_pcurves(model, &pcurve_options, &error)) {
        fprintf(stderr, "smoke: p-curves failed: %s\n", str_cstr(&error));
        str_free(&error);
        return false;
    }
    CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
    options.chord_tolerance = 1e-3;
    CadTessellationMesh tessellation = {0};
    if (!cad_tessellate_body(model, body, &options, &tessellation, &error)) {
        fprintf(stderr, "smoke: tessellation failed: %s\n", str_cstr(&error));
        str_free(&error);
        cad_tessellation_mesh_free(&tessellation);
        return false;
    }
    str_free(&error);
    if (!cad_tessellation_mesh_is_closed(&tessellation)) {
        fprintf(stderr, "smoke: FAILED -- tessellation is not watertight\n");
        cad_tessellation_mesh_free(&tessellation);
        return false;
    }
    *out_volume = cad_tessellation_mesh_signed_volume(&tessellation);

    out->mesh.vertexCount = cad_tessellation_mesh_vertex_count(&tessellation);
    out->mesh.triangleCount = cad_tessellation_mesh_triangle_count(&tessellation);
    const size_t positions = tessellation.positions.len;
    const size_t normals = tessellation.normals.len;
    out->mesh.vertices = (float *)malloc((positions ? positions * 3 : 1) * sizeof(float));
    out->mesh.normals = (float *)malloc((normals ? normals * 3 : 1) * sizeof(float));
    for (size_t i = 0; i < positions; ++i) {
        out->mesh.vertices[i * 3 + 0] = (float)tessellation.positions.items[i].x;
        out->mesh.vertices[i * 3 + 1] = (float)tessellation.positions.items[i].y;
        out->mesh.vertices[i * 3 + 2] = (float)tessellation.positions.items[i].z;
        out->mesh.normals[i * 3 + 0] = (float)tessellation.normals.items[i].x;
        out->mesh.normals[i * 3 + 1] = (float)tessellation.normals.items[i].y;
        out->mesh.normals[i * 3 + 2] = (float)tessellation.normals.items[i].z;
    }
    const size_t indices = tessellation.indices.len;
    out->mesh.indices = (unsigned int *)malloc((indices ? indices : 1) * sizeof(unsigned int));
    for (size_t i = 0; i < indices; ++i) out->mesh.indices[i] = (unsigned int)tessellation.indices.items[i];
    out->offset = (GfxVector3){(float)offset.x, (float)offset.y, (float)offset.z};
    out->color = color;
    cad_tessellation_mesh_free(&tessellation);
    gfx_upload_mesh(&out->mesh, false);
    return true;
}

typedef struct Spec {
    const char *name;
    double exact;
    CadVec3 offset;
    GfxColor color;
} Spec;

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <screenshot-out.png>\n", argv[0]);
        return 1;
    }
    GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
    gfx_set_backends(&backends);
    gfx_init_window(1100, 460, "mep B-rep tessellation smoke test");
    gfx_set_target_fps(60);

    Piece pieces[4];
    int piece_count = 0;
    int failures = 0;

    const Spec specs[4] = {
        {"box", 2.0 * 2.0 * 2.0, {-6.0, 0, 0}, {210, 90, 70, 255}},
        {"cylinder", CAD_PI * 1.0 * 1.0 * 2.4, {-2.0, 0, 0}, {80, 160, 200, 255}},
        {"sphere", 4.0 / 3.0 * CAD_PI * 1.3 * 1.3 * 1.3, {2.0, 0, 0}, {120, 190, 110, 255}},
        // 2*pi^2*R*r^2 -- the minor radius is squared. (Written without
        // the square the first time, which made a correct tessellation
        // look like a 60% error.)
        {"torus", 2.0 * CAD_PI * CAD_PI * 1.0 * 0.4 * 0.4, {6.0, 0, 0}, {200, 170, 80, 255}},
    };
    for (int which = 0; which < 4; ++which) {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        bool built = false;
        switch (which) {
            case 0: built = cad_make_box(cad_v3(-1, -1, -1), cad_v3(2, 2, 2), &model, &body); break;
            case 1: built = cad_make_cylinder(cad_v3(0, 0, -1.2), cad_v3(0, 0, 1), 1.0, 2.4, &model, &body); break;
            case 2: built = cad_make_sphere(cad_v3(0, 0, 0), 1.3, &model, &body); break;
            default: built = cad_make_torus(cad_v3(0, 0, 0), cad_v3(0, 0, 1), 1.0, 0.4, &model, &body); break;
        }
        if (!built) {
            fprintf(stderr, "smoke: FAILED -- could not build %s\n", specs[which].name);
            return 1;
        }
        Piece piece = {0};
        double volume = 0.0;
        const bool ok = build_piece(&model, body, specs[which].offset, specs[which].color, &volume, &piece);
        cad_model_free(&model);
        if (!ok) return 1;
        const double relative = fabs(volume - specs[which].exact) / specs[which].exact;
        printf("smoke: %-9s %6d tris, volume %.6f (exact %.6f, err %.2e)\n", specs[which].name,
               piece.mesh.triangleCount, volume, specs[which].exact, relative);
        // The bodies here are small (radii around 1), so a chord
        // tolerance of 1e-3 is a large fraction of the feature size; the
        // volume threshold is set accordingly rather than aspirationally.
        if (relative > 8e-3) {
            fprintf(stderr, "smoke: FAILED -- %s volume is off by %.2e\n", specs[which].name, relative);
            ++failures;
        }
        pieces[piece_count++] = piece;
    }

    GfxMaterial material = gfx_load_material_default();
    GfxCamera3D camera = {0};
    camera.position = (GfxVector3){0.5f, -11.0f, 5.5f};
    camera.target = (GfxVector3){0.0f, 0.0f, -0.2f};
    camera.up = (GfxVector3){0, 0, 1};
    camera.fovy = 42.0f;
    camera.projection = GFX_CAMERA_PROJECTION_PERSPECTIVE;

    for (int frame = 0; frame < 5 && !gfx_window_should_close(); frame++) {
        gfx_begin_drawing();
        gfx_clear_background((GfxColor){22, 24, 30, 255});
        gfx_begin_mode_3d(camera, 0, 0);
        for (int i = 0; i < piece_count; ++i) {
            const Piece *piece = &pieces[i];
            material.maps[GFX_MATERIAL_MAP_ALBEDO].color = piece->color;
            gfx_draw_mesh(piece->mesh, material, gfx_matrix_translate(piece->offset.x, piece->offset.y, piece->offset.z));
        }
        gfx_end_mode_3d();
        gfx_end_drawing();
    }

    const int width = gfx_get_screen_width();
    const int height = gfx_get_screen_height();
    unsigned char *pixels = gfx_read_screen_pixels(width, height);
    GfxImage shot = {pixels, width, height, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    gfx_export_image(shot, argv[1]);

    // Each body must actually be visible, and lit -- a face whose normals
    // came out inverted renders black against a dark background and would
    // pass every numeric check in the suite.
    long drawn = 0;
    long lit = 0;
    for (int i = 0; i < width * height; i++) {
        const unsigned char *p = pixels + (size_t)i * 4;
        if (p[0] < 30 && p[1] < 32 && p[2] < 38) continue;
        drawn++;
        if (p[0] > 60 || p[1] > 60 || p[2] > 60) lit++;
    }
    free(pixels);
    printf("smoke: %ld pixels drawn, %ld of them lit\n", drawn, lit);
    if (drawn < 40000) {
        fprintf(stderr, "smoke: FAILED -- too little was drawn (%ld pixels)\n", drawn);
        ++failures;
    }
    if (lit < drawn / 2) {
        fprintf(stderr, "smoke: FAILED -- most of what was drawn is unlit, which is what an inverted "
                        "normal looks like\n");
        ++failures;
    }

    for (int i = 0; i < piece_count; ++i) {
        free(pieces[i].mesh.vertices);
        free(pieces[i].mesh.normals);
        free(pieces[i].mesh.indices);
    }
    gfx_close_window();
    if (failures > 0) {
        fprintf(stderr, "smoke: FAILED (%d checks)\n", failures);
        return 1;
    }
    printf("smoke: OK -- wrote %s\n", argv[1]);
    return 0;
}
