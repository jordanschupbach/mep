// Stage B integration smoke test: exercises the *actual* gfx facade
// (not raw GL like native_smoke_main.cpp) against the native backend --
// window creation, 2D primitives, texture upload/draw, and text, all
// through the same gfx_draw_*/text calls main.cpp itself uses.
// Confirms end to end, not just "it compiles": reads back the rendered
// frame and checks it isn't blank, so a silent no-op renderer would fail
// this test instead of passing it.
//
// Takes one optional argument: a path to a TTF file to test text
// rendering with. Skips the text portion (but still checks 2D primitives
// rendered) if omitted or the load fails, so this stays runnable without
// a font file lying around.


#include <stdio.h>
#include <stdlib.h>

#include "base/fs.h"
#include "base/str.h"
#include "gfx/backend_native.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/renderer3d.h"
#include "gfx/text.h"
#include "gfx/vecmath.h"

// True if the RGBA8 buffer has more than one distinct color -- a cheap
// "did anything actually get drawn" check, not a pixel-perfect one.
static bool has_visual_content(const unsigned char *pixels, int width, int height) {
    if (width <= 0 || height <= 0) return false;
    unsigned char r0 = pixels[0], g0 = pixels[1], b0 = pixels[2];
    for (int i = 0; i < width * height; i++) {
        size_t p = (size_t)i * 4;
        if (pixels[p] != r0 || pixels[p + 1] != g0 || pixels[p + 2] != b0) return true;
    }
    return false;
}

int main(int argc, char **argv) {
    const GfxColor white = GFX_WHITE_INIT, blue = GFX_BLUE_INIT, red = GFX_RED_INIT, green = GFX_GREEN_INIT,
                   yellow = GFX_YELLOW_INIT;
    GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
    gfx_set_backends(&backends);

    gfx_set_window_resizable();
    gfx_init_window(800, 600, "mep gfx native integration smoke test");
    gfx_set_target_fps(60);

    GfxFont font = {0};
    bool have_font = false;
    if (argc > 1) {
        Str ttf = STR_INIT;
        if (fs_read_file(argv[1], &ttf) && ttf.len > 0) {
            font = gfx_load_font_from_memory(".ttf", (const unsigned char *)ttf.ptr, (int)ttf.len, 32, NULL, 0);
            have_font = font.texture.id != 0;
            if (!have_font) fprintf(stderr, "smoke: font load failed (texture id 0)\n");
        } else {
            fprintf(stderr, "smoke: couldn't read font file '%s'\n", argv[1]);
        }
        str_free(&ttf);
    }

    // A generated (not loaded from a file) image, to exercise
    // gfx_load_texture_from_image/draw/unload too.
    GfxImage swatch = gfx_gen_image_color(64, 64, (GfxColor){40, 180, 220, 255});
    GfxTexture2D swatch_tex = gfx_load_texture_from_image(swatch);
    gfx_unload_image(swatch);

    // A procedurally-generated mesh (gfx_gen_mesh_torus), to exercise the
    // real gen/upload/draw/default-material path end to end.
    GfxMesh torus_mesh = gfx_gen_mesh_torus(1.0f, 0.35f, 24, 16);
    gfx_upload_mesh(&torus_mesh, false);
    GfxMaterial torus_material = gfx_load_material_default();
    torus_material.maps[GFX_MATERIAL_MAP_ALBEDO].color = (GfxColor){200, 120, 255, 255};

    GfxCamera3D camera = {0};
    camera.position = (GfxVector3){4, 3, 6};
    camera.target = (GfxVector3){0, 0.5f, 0};
    camera.up = (GfxVector3){0, 1, 0};
    camera.fovy = 45.0f;
    camera.projection = GFX_CAMERA_PROJECTION_PERSPECTIVE;

    for (int frame = 0; frame < 10 && !gfx_window_should_close(); frame++) {
        gfx_begin_drawing();
        gfx_clear_background((GfxColor){20, 20, 30, 255});
        gfx_draw_rectangle(50, 50, 200, 100, (GfxColor){200, 60, 60, 255});
        gfx_draw_rectangle_rounded((GfxRectangle){300, 50, 200, 100}, 0.3f, 12, (GfxColor){60, 200, 90, 255});
        gfx_draw_circle(650, 100, 50, (GfxColor){240, 200, 40, 255});
        gfx_draw_line_ex((GfxVector2){50, 200}, (GfxVector2){750, 220}, 4.0f, white);
        gfx_draw_triangle((GfxVector2){100, 300}, (GfxVector2){200, 300}, (GfxVector2){150, 250}, blue);
        gfx_draw_texture_ex(swatch_tex, (GfxVector2){50, 350}, 0.0f, 1.5f, white);
        if (have_font) gfx_draw_text_ex(font, "mep gfx native backend", (GfxVector2){50, 450}, 32.0f, 2.0f, white);

        gfx_begin_mode_3d(camera, 0, 0);
        gfx_draw_grid(10, 1.0f);
        gfx_draw_cube((GfxVector3){-2, 0.5f, 0}, 1.0f, 1.0f, 1.0f, red);
        gfx_draw_sphere((GfxVector3){0, 0.5f, -2}, 0.6f, green);
        gfx_draw_cylinder_ex((GfxVector3){2, 0, 0}, (GfxVector3){2, 1.5f, 0}, 0.4f, 0.2f, 16, yellow);
        gfx_draw_line_3d((GfxVector3){-3, 0, -3}, (GfxVector3){3, 3, 3}, white);
        GfxMatrix torus_transform =
            gfx_matrix_multiply(gfx_matrix_rotate_xyz((GfxVector3){1.0f, 0.4f, 0}), gfx_matrix_translate(0, 1.0f, 2.0f));
        gfx_draw_mesh(torus_mesh, torus_material, torus_transform);
        gfx_end_mode_3d();

        gfx_end_drawing();
    }

    // Render-to-texture + load-image-from-texture round trip: exercises the
    // FBO-attach + glReadPixels texture-readback path (portable to
    // OpenGL ES/WebGL, unlike glGetTexImage, which this backend used to
    // rely on here -- see backend_native_renderer2d.c's own comment).
    GfxRenderTexture2D rt = gfx_load_render_texture(128, 128);
    gfx_begin_texture_mode(rt);
    gfx_clear_background((GfxColor){10, 10, 10, 255});
    gfx_draw_circle(64, 64, 40, (GfxColor){255, 120, 40, 255});
    gfx_end_texture_mode();
    GfxImage rt_image = gfx_load_image_from_texture(rt.texture);
    bool rt_ok = has_visual_content((const unsigned char *)rt_image.data, rt_image.width, rt_image.height);
    free(rt_image.data);
    gfx_unload_render_texture(rt);
    if (!rt_ok) fprintf(stderr, "smoke: FAILED -- LoadImageFromTexture readback is a single flat color\n");

    int width = gfx_get_screen_width();
    int height = gfx_get_screen_height();
    unsigned char *pixels = gfx_read_screen_pixels(width, height);  // already top-down, see its own comment
    bool ok = has_visual_content(pixels, width, height) && rt_ok;  // (and flip_ok, below)
    if (argc > 2) {
        GfxImage shot = {pixels, width, height, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
        gfx_export_image(shot, argv[2]);
    }
    free(pixels);

    // A render texture drawn the way main.cpp's 3D viewport draws one: a
    // negative source height to flip GL's bottom-up rows (which only works
    // because a render texture's sampling wraps). What was drawn at its top
    // left must land at the top left on screen.
    GfxRenderTexture2D flip_rt = gfx_load_render_texture(64, 64);
    gfx_begin_texture_mode(flip_rt);
    gfx_clear_background((GfxColor){0, 0, 0, 255});
    gfx_draw_rectangle(0, 0, 16, 16, (GfxColor){255, 0, 0, 255});
    gfx_end_texture_mode();
    gfx_begin_drawing();
    gfx_clear_background((GfxColor){0, 0, 255, 255});
    gfx_draw_texture_rec(flip_rt.texture, (GfxRectangle){0, 0, 64, -64}, (GfxVector2){0, 0}, white);
    unsigned char *flip_px = gfx_read_screen_pixels(gfx_get_screen_width(), gfx_get_screen_height());
    const size_t stride = (size_t)gfx_get_screen_width() * 4;
    const unsigned char *top = flip_px + 8 * stride + 8 * 4, *bottom = flip_px + 56 * stride + 8 * 4;
    const bool flip_ok = top[0] > 200 && top[2] < 50 && bottom[0] < 50 && bottom[2] < 50;
    free(flip_px);
    gfx_end_drawing();
    gfx_unload_render_texture(flip_rt);
    if (!flip_ok) fprintf(stderr, "smoke: FAILED -- a render texture drawn flipped (negative source height) came out wrong\n");
    ok = ok && flip_ok;

    gfx_unload_texture(swatch_tex);
    gfx_unload_mesh(torus_mesh);
    if (have_font) gfx_unload_font(font);
    gfx_close_window();

    if (!ok) {
        fprintf(stderr, "smoke: FAILED -- framebuffer is a single flat color, nothing drew\n");
        return 1;
    }
    printf("smoke: OK -- 2D primitives%s rendered real pixel content\n", have_font ? " + text" : "");
    return 0;
}
