// Part J.3's second half: results as a playable film, verified.
//
// HOW YOU TEST A PICTURE, taking fem_render_test.c's answer and
// pushing it one stage further. That file could check geometry, because
// geometry has measurable properties. An image has fewer, but it has
// some, and every one of them below is a property that a specific,
// plausible bug destroys:
//
//   * a silhouette that is symmetric when the camera is on a symmetry
//     plane -- the projection is not skewed, and the aspect handling is
//     not transposed;
//   * a nearer solid that hides a farther one exactly -- the depth test
//     works, and works in the right direction;
//   * a colour bar whose ends are the colour map's ends -- the legend is
//     measuring the field rather than decorating the frame;
//   * a frame at the middle of a mode's cycle that matches the
//     undeformed shape, and a frame at its extreme that does not -- the
//     amplitude is NOT renormalised per frame, which is the single
//     easiest way to produce an animation in which nothing appears to
//     move;
//   * and a file that reads back through the demuxer and decodes to
//     something close to the pixels that went in -- the whole chain,
//     end to end.

#include "fem_movie.h"

#include "fem_animate.h"
#include "fem_elem.h"
#include "fem_modal.h"
#include "jpeg_codec.h"
#include "mov_container.h"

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
    fflush(stdout);
    printf("CHECK FAILED: %s at %s:%d\n", what, __FILE__, line);
    ++failures;
}

#define CHECK(x) check((x), #x, __LINE__)

static size_t idx(int i) { return (size_t)i; }
// std::max / std::min on ints.
static int max_int(int a, int b) { return a < b ? b : a; }
static int min_int(int a, int b) { return b < a ? b : a; }

// A block of hexes, `nx` by `ny` by `nz` elements over the given size.
// The caller frees it (fem_analysis_model_free).
static void block(double lx, double ly, double lz, int nx, int ny, int nz, FemAnalysisModel *model) {
    fem_analysis_model_init(model);
    FemStudyMaterial material;
    fem_study_material_init(&material);
    fem_material_curve_constant(210e9, &material.youngs_modulus);
    fem_material_curve_constant(0.3, &material.poissons_ratio);
    material.density = 7850.0;
    array_push(&model->materials, material);
#define AT(i, j, k) (((k) * (ny + 1) + (j)) * (nx + 1) + (i))
    for (int k = 0; k <= nz; ++k) {
        for (int j = 0; j <= ny; ++j) {
            for (int i = 0; i <= nx; ++i) {
                array_push(&model->nodes, cad_v3(lx * i / nx, ly * j / ny, lz * k / nz));
            }
        }
    }
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                const int h[8] = {AT(i, j, k),         AT(i + 1, j, k),
                                  AT(i + 1, j + 1, k), AT(i, j + 1, k),
                                  AT(i, j, k + 1),     AT(i + 1, j, k + 1),
                                  AT(i + 1, j + 1, k + 1), AT(i, j + 1, k + 1)};
                FemBoundElement element = {FEM_SHAPE_HEX8, {NULL, 0, 0}, 0};
                for (int n = 0; n < 8; ++n) array_push(&element.nodes, h[n]);
                array_push(&model->elements, element);
            }
        }
    }
#undef AT
}

static bool is_background(const FemBytes *pixels, size_t pixel, const FemMovieOptions *options) {
    for (int c = 0; c < 3; ++c) {
        const int had = (int)pixels->items[pixel * 4 + idx(c)];
        const int want = (int)options->background[idx(c)];
        if (abs(had - want) > 6) return false;
    }
    return true;
}

static int count_drawn(const FemBytes *pixels, const FemMovieOptions *options) {
    int drawn = 0;
    for (int i = 0; i < options->width * options->height; ++i) {
        if (!is_background(pixels, idx(i), options)) ++drawn;
    }
    return drawn;
}

static int differing(const FemBytes *a, const FemBytes *b) {
    int count = 0;
    for (size_t i = 0; i + 3 < a->len && i + 3 < b->len; i += 4) {
        for (int c = 0; c < 3; ++c) {
            if (abs((int)a->items[i + idx(c)] - (int)b->items[i + idx(c)]) > 8) {
                ++count;
                break;
            }
        }
    }
    return count;
}

// The caller frees it (str_free).
static Str temp_path(const char *name) {
    const char *dir = getenv("TMPDIR");
    return str_printf("%s/mep-fem-movie-%s", dir != NULL ? dir : "/tmp", name);
}

static CadVec3s zeros(size_t count) {
    CadVec3s out = {NULL, 0, 0};
    for (size_t i = 0; i < count; ++i) array_push(&out, cad_v3(0, 0, 0));
    return out;
}

static CadDoubles filled(size_t count, double value) {
    CadDoubles out = {NULL, 0, 0};
    for (size_t i = 0; i < count; ++i) array_push(&out, value);
    return out;
}

static bool render_surface(const FemAnalysisModel *model, const CadVec3s *displacement, const CadDoubles *values,
                           const FemRenderOptions *options, FemRenderMesh *out, Str *error) {
    return fem_render_surface(model, displacement->items, displacement->len, values->items, values->len, options,
                              out, error);
}

// The pixels, as the old std::vector out-parameter: replaced on success,
// left alone on failure.
static bool render_frame(const FemRenderMesh *mesh, const FemRenderMesh *ghost, const FemMovieView *view,
                         const FemMovieOptions *options, double turn, double frame_min, double frame_max,
                         FemBytes *out, Str *error) {
    FemBytes c = {NULL, 0, 0};
    const bool ok = fem_render_frame(mesh, ghost, view, options, turn, frame_min, frame_max, &c, error);
    if (ok) {
        array_free(out);
        *out = c;
    } else {
        array_free(&c);
    }
    return ok;
}

// --- The projection is not skewed -----------------------------------------
//
// A cube seen from straight along +x, with +z up, is a square: its
// silhouette is symmetric left-to-right about the frame's centre. Getting
// the aspect ratio onto the wrong axis, or the screen y flip wrong, or
// the right and up vectors the wrong way round all break that, and none
// of them is visible in a geometry test because none of them touches the
// geometry.
static void projection_is_square(void) {
    FemAnalysisModel model;
    block(1.0, 1.0, 1.0, 2, 2, 2, &model);
    CadVec3s still = zeros(model.nodes.len);
    CadDoubles flat = filled(model.nodes.len, 1.0);
    FemMovieOptions options = FEM_MOVIE_OPTIONS_INIT;
    options.width = 240;
    options.height = 180;
    options.supersample = 1;
    options.legend = false;
    options.mesh_lines = false;
    options.ghost_undeformed = false;
    options.camera.yaw = 0.0;
    options.camera.pitch = 0.0;
    options.camera.orbit = false;

    FemRenderMesh mesh;
    fem_render_mesh_init(&mesh);
    Str error = STR_INIT;
    FemRenderOptions render = options.render;
    render.auto_scale = false;
    render.displacement_scale = 0.0;
    CHECK(render_surface(&model, &still, &flat, &render, &mesh, &error));
    FemBytes pixels = {NULL, 0, 0};
    const FemMovieView view = fem_fit_view(&model);
    CHECK(render_frame(&mesh, NULL, &view, &options, 0.0, 0.0, 1.0, &pixels, &error));
    CHECK(pixels.len == idx(options.width * options.height * 4));

    int left = options.width;
    int right = -1;
    int top = options.height;
    int bottom = -1;
    for (int y = 0; y < options.height; ++y) {
        for (int x = 0; x < options.width; ++x) {
            if (is_background(&pixels, idx(y * options.width + x), &options)) continue;
            left = min_int(left, x);
            right = max_int(right, x);
            top = min_int(top, y);
            bottom = max_int(bottom, y);
        }
    }
    CHECK(right > left && bottom > top);
    // Centred, and square: a cube seen face-on is as wide as it is tall,
    // whatever the frame's own aspect ratio is.
    const double centre_x = 0.5 * (left + right);
    const double centre_y = 0.5 * (top + bottom);
    CHECK(fabs(centre_x - options.width * 0.5) < 2.0);
    CHECK(fabs(centre_y - options.height * 0.5) < 2.0);
    const double width = right - left;
    const double height = bottom - top;
    CHECK(fabs(width - height) < 3.0);
    printf("  a unit cube, seen face on, %g by %g pixels, centred at (%.1f, %.1f)\n", width, height, centre_x,
           centre_y);
    array_free(&pixels);
    str_free(&error);
    fem_render_mesh_free(&mesh);
    array_free(&flat);
    array_free(&still);
    fem_analysis_model_free(&model);
}

// --- The depth test hides what is behind ----------------------------------

static void render_fixed(const FemAnalysisModel *model, const FemMovieOptions *options, FemBytes *pixels) {
    CadVec3s still = zeros(model->nodes.len);
    CadDoubles flat = filled(model->nodes.len, 1.0);
    FemRenderOptions render_options = options->render;
    render_options.auto_scale = false;
    render_options.displacement_scale = 0.0;
    FemRenderMesh mesh;
    fem_render_mesh_init(&mesh);
    Str error = STR_INIT;
    FemMovieView view = FEM_MOVIE_VIEW_INIT;
    view.centre = cad_v3(0.5, 0.5, 0.5);
    view.radius = 1.0;
    CHECK(render_surface(model, &still, &flat, &render_options, &mesh, &error));
    CHECK(render_frame(&mesh, NULL, &view, options, 0.0, 0.0, 1.0, pixels, &error));
    str_free(&error);
    fem_render_mesh_free(&mesh);
    array_free(&flat);
    array_free(&still);
}

static void nearer_hides_farther(void) {
    // Two blocks, one directly behind the other along the view direction.
    FemAnalysisModel one;
    block(1.0, 1.0, 1.0, 1, 1, 1, &one);
    FemAnalysisModel two;
    block(1.0, 1.0, 1.0, 1, 1, 1, &two);
    const int base = fem_analysis_model_node_count(&two);
    for (int n = 0; n < base; ++n) {
        CadVec3 p = two.nodes.items[idx(n)];
        // The camera below sits at +x and looks back along -x, so a
        // block at negative x is the one behind. Getting this backwards
        // puts the "hidden" block in front and the test passes for the
        // wrong reason -- which it did, the first time.
        p.x -= 4.0;
        array_push(&two.nodes, p);
    }
    FemBoundElement behind = {two.elements.items[0].shape, {NULL, 0, 0}, two.elements.items[0].material};
    for (size_t i = 0; i < two.elements.items[0].nodes.len; ++i) {
        array_push(&behind.nodes, two.elements.items[0].nodes.items[i] + base);
    }
    array_push(&two.elements, behind);

    FemMovieOptions options = FEM_MOVIE_OPTIONS_INIT;
    options.width = 200;
    options.height = 200;
    options.supersample = 1;
    options.legend = false;
    options.mesh_lines = false;
    options.ghost_undeformed = false;
    options.camera.yaw = 0.0;
    options.camera.pitch = 0.0;
    // A fixed distance and no auto-fit, so the second block does not
    // change the framing and the comparison is of the same picture.
    options.camera.distance = 12.0;

    FemBytes front = {NULL, 0, 0};
    FemBytes both = {NULL, 0, 0};
    render_fixed(&one, &options, &front);
    render_fixed(&two, &options, &both);
    // The far block is entirely behind the near one and the same size, so
    // it must contribute nothing at all. Anything it does contribute is a
    // depth test that is backwards or missing.
    const int changed = differing(&front, &both);
    printf("  a second block, 4 units behind the first, changes %d pixels\n", changed);
    CHECK(changed == 0);
    array_free(&both);
    array_free(&front);
    fem_analysis_model_free(&two);
    fem_analysis_model_free(&one);
}

// --- The colour bar measures the field ------------------------------------
static void legend_ends_match_the_map(void) {
    FemAnalysisModel model;
    block(1.0, 1.0, 1.0, 1, 1, 1, &model);
    CadVec3s still = zeros(model.nodes.len);
    CadDoubles field = filled(model.nodes.len, 0.0);
    for (int n = 0; n < fem_analysis_model_node_count(&model); ++n) field.items[idx(n)] = model.nodes.items[idx(n)].z;

    FemMovieOptions options = FEM_MOVIE_OPTIONS_INIT;
    options.width = 320;
    options.height = 240;
    options.supersample = 1;
    options.legend = true;
    options.units = SV_LIT("Z");
    options.caption = SV_LIT("COLOUR BAR");
    options.render.color_map = FEM_COLOR_MAP_VIRIDIS;

    FemRenderOptions render = options.render;
    render.auto_scale = false;
    render.displacement_scale = 0.0;
    FemRenderMesh mesh;
    fem_render_mesh_init(&mesh);
    Str error = STR_INIT;
    CHECK(render_surface(&model, &still, &field, &render, &mesh, &error));
    FemBytes pixels = {NULL, 0, 0};
    const FemMovieView view = fem_fit_view(&model);
    CHECK(render_frame(&mesh, NULL, &view, &options, 0.0, 0.0, 1.0, &pixels, &error));

    // The bar's geometry is DrawLegend's, restated here rather than
    // exported: a test that asks the code under test where to look can
    // only ever agree with it.
    const int scale = max_int(1, options.height / 260);
    const int margin = 8 * scale;
    const int bar_w = 10 * scale;
    const int bar_h = options.height / 3;
    const int bar_x = options.width - margin - bar_w;
    const int bar_y = (options.height - bar_h) / 2;
    const int middle = bar_x + bar_w / 2;
    unsigned char top_want[4];
    unsigned char bottom_want[4];
    fem_map_color(options.render.color_map, 1.0, top_want);
    fem_map_color(options.render.color_map, 0.0, bottom_want);
    const size_t top_at = idx(bar_y * options.width + middle);
    const size_t bottom_at = idx((bar_y + bar_h - 1) * options.width + middle);
    for (int c = 0; c < 3; ++c) {
        CHECK(abs((int)pixels.items[top_at * 4 + idx(c)] - (int)top_want[idx(c)]) <= 2);
        CHECK(abs((int)pixels.items[bottom_at * 4 + idx(c)] - (int)bottom_want[idx(c)]) <= 2);
    }
    // And the caption is actually drawn: some pixel in the top-left
    // corner is neither the background nor the part.
    int lit = 0;
    for (int y = margin; y < margin + 8 * scale; ++y) {
        for (int x = margin; x < margin + 200; ++x) {
            if (x >= options.width) continue;
            if (!is_background(&pixels, idx(y * options.width + x), &options)) ++lit;
        }
    }
    printf("  the caption lights %d pixels; the bar's ends are the map's ends\n", lit);
    CHECK(lit > 40);
    array_free(&pixels);
    str_free(&error);
    fem_render_mesh_free(&mesh);
    array_free(&field);
    array_free(&still);
    fem_analysis_model_free(&model);
}

// --- A mode animation really moves ----------------------------------------
//
// THE BUG THIS EXISTS FOR. fem_render_surface's auto-scale makes the largest
// displacement a fixed fraction of the model, per call. Applied once per
// frame it normalises every frame to the same size, and a mode shape
// swinging from one extreme through zero to the other is then drawn at
// full amplitude in all of them -- an animation of a thing that never
// moves. The film fixes one scale over the whole sequence instead, and
// the test of that is that the frame at the middle of the cycle, where
// the displacement really is zero, looks like the undeformed part, while
// the frame at the extreme does not.

typedef struct FrameContext {
    const FemAnalysisModel *model;
    const FemMovieOptions *options;
    const FemMovieView *view;
    const CadDoubles *flat;
    double scale;
    Str *error;
} FrameContext;

// The caller frees the pixels (array_free).
static FemBytes frame_pixels(const FrameContext *ctx, const CadVec3s *displacement) {
    FemRenderOptions render = ctx->options->render;
    render.auto_scale = false;
    render.displacement_scale = ctx->scale;
    render.auto_range = false;
    render.range_min = 0.0;
    render.range_max = 1.0;
    FemRenderMesh mesh;
    fem_render_mesh_init(&mesh);
    FemBytes pixels = {NULL, 0, 0};
    CHECK(render_surface(ctx->model, displacement, ctx->flat, &render, &mesh, ctx->error));
    CHECK(render_frame(&mesh, NULL, ctx->view, ctx->options, 0.0, 0.0, 1.0, &pixels, ctx->error));
    fem_render_mesh_free(&mesh);
    return pixels;
}

static void the_amplitude_is_not_renormalised(void) {
    FemAnalysisModel model;
    block(4.0, 0.4, 0.3, 8, 1, 1, &model);
    // A hand-made "mode": a cantilever's first bending shape, which needs
    // no solver and has a known sign.
    FemModalResult modes;
    fem_modal_result_init(&modes);
    array_push(&modes.frequency, 20.0);
    array_push(&modes.eigenvalue, 20.0 * 20.0 * 39.47841760435743);
    array_push(&modes.shape, zeros(model.nodes.len));
    CadVec3s *shape = &array_last(&modes.shape);
    for (int n = 0; n < fem_analysis_model_node_count(&model); ++n) {
        const double x = model.nodes.items[idx(n)].x / 4.0;
        shape->items[idx(n)].z = x * x;
    }

    FemAnimationOptions animation_options = FEM_ANIMATION_OPTIONS_INIT;
    animation_options.frames = 8;
    animation_options.amplitude_fraction = 0.10;
    FemAnimation animation;
    fem_animation_init(&animation);
    Str error = STR_INIT;
    CHECK(fem_animate_mode(&model, &modes, 0, &animation_options, &animation, &error));
    CHECK(animation.frames == 8);

    FemMovieOptions options = FEM_MOVIE_OPTIONS_INIT;
    options.width = 280;
    options.height = 160;
    options.supersample = 1;
    options.legend = false;
    options.mesh_lines = false;
    options.ghost_undeformed = false;
    options.camera.yaw = 1.5707963267948966;  // along -y, so bending in z is edge on
    options.camera.pitch = 0.0;

    CadDoubles flat = filled(model.nodes.len, 1.0);
    const FemMovieView view = fem_fit_view(&model);
    // The scale fem_write_movie computes, restated: the peak over the whole
    // sequence, not this frame's.
    double peak = 0.0;
    for (size_t f = 0; f < animation.displacement.len; ++f) {
        const CadVec3s *frame = &animation.displacement.items[f];
        for (size_t i = 0; i < frame->len; ++i) {
            const CadVec3 u = frame->items[i];
            const double length = sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
            if (peak < length) peak = length;
        }
    }
    const double scale = options.render.auto_scale_fraction * view.radius * 2.0 / peak;

    const FrameContext ctx = {&model, &options, &view, &flat, scale, &error};
    CadVec3s rest = zeros(model.nodes.len);
    FemBytes undeformed = frame_pixels(&ctx, &rest);
    // A full cycle over eight frames: frame 0 is the peak, frame 2 is
    // the zero crossing, frame 4 is the opposite peak.
    FemBytes at_peak = frame_pixels(&ctx, &animation.displacement.items[0]);
    FemBytes at_zero = frame_pixels(&ctx, &animation.displacement.items[2]);
    FemBytes at_other = frame_pixels(&ctx, &animation.displacement.items[4]);

    const int zero_moved = differing(&undeformed, &at_zero);
    const int peak_moved = differing(&undeformed, &at_peak);
    const int other_moved = differing(&undeformed, &at_other);
    printf("  against the undeformed frame: the zero crossing differs in %d pixels,"
           " the peak in %d, the opposite peak in %d\n",
           zero_moved, peak_moved, other_moved);
    CHECK(zero_moved < 40);
    CHECK(peak_moved > 500);
    // The two extremes are opposite displacements of the same shape, so
    // they must move by about the same amount and in opposite directions.
    CHECK(other_moved > 500);
    CHECK(fabs((double)(peak_moved - other_moved)) < 0.25 * (double)peak_moved);
    CHECK(differing(&at_peak, &at_other) > 900);
    array_free(&at_other);
    array_free(&at_zero);
    array_free(&at_peak);
    array_free(&undeformed);
    array_free(&rest);
    array_free(&flat);
    str_free(&error);
    fem_animation_free(&animation);
    fem_modal_result_free(&modes);
    fem_analysis_model_free(&model);
}

// --- The whole chain, out to a file and back ------------------------------
static void the_film_reads_back(void) {
    FemAnalysisModel model;
    block(2.0, 0.5, 0.4, 6, 2, 2, &model);
    const int frame_count = 6;
    CadVec3s frames[6];
    CadDoubles fields[6];
    for (int f = 0; f < frame_count; ++f) {
        const double t = (double)f / frame_count;
        CadVec3s displacement = zeros(model.nodes.len);
        CadDoubles field = filled(model.nodes.len, 0.0);
        for (int n = 0; n < fem_analysis_model_node_count(&model); ++n) {
            const double x = model.nodes.items[idx(n)].x / 2.0;
            displacement.items[idx(n)].z = 0.02 * x * x * sin(6.283185307179586 * t);
            field.items[idx(n)] = x;
        }
        frames[f] = displacement;
        fields[f] = field;
    }

    FemMovieOptions options = FEM_MOVIE_OPTIONS_INIT;
    options.width = 240;
    options.height = 180;
    options.fps = 12;
    options.supersample = 2;
    options.caption = SV_LIT("A TEST FILM");
    options.units = SV_LIT("X OVER L");

    Str path = temp_path("chain.mov");
    Str still = STR_INIT;
    FemMovieReport report = FEM_MOVIE_REPORT_INIT;
    Str error = STR_INIT;
    MovInfo file = {0, 0, 0.0, NULL, 0};
    Str open_error = STR_INIT;
    Str bytes = STR_INIT;
    Str decode_error = STR_INIT;
    unsigned char *decoded = NULL;
    FemRenderMesh mesh;
    fem_render_mesh_init(&mesh);
    FemRenderMesh ghost;
    fem_render_mesh_init(&ghost);
    FemBytes drawn = {NULL, 0, 0};

    const bool made = fem_write_movie(&model, frames, idx(frame_count), fields, idx(frame_count), &options, str_view(&path),
                                      &report, &error);
    if (!made) printf("  WriteMovie: %s\n", str_cstr(&error));
    CHECK(made);
    if (!made) goto done;
    CHECK(report.frames == frame_count);
    CHECK(report.width == options.width && report.height == options.height);
    CHECK(fabs(report.seconds - (double)frame_count / options.fps) < 1e-9);
    CHECK(report.bytes > 0);

    const bool opened = mov_open_file(str_cstr(&path), &file, &open_error);
    if (!opened) printf("  OpenMovFile: %s\n", str_cstr(&open_error));
    CHECK(opened);
    if (!opened) goto done;
    CHECK(file.width == options.width);
    CHECK(file.height == options.height);
    CHECK(fabs(file.fps - options.fps) < 1e-6);
    CHECK((int)file.nframes == frame_count);

    // And a frame really decodes to the picture that was drawn. JPEG is
    // lossy, so the claim is a mean difference of a few levels, not
    // equality -- but a frame that is blank, transposed, or a different
    // frame entirely fails it by a mile.
    mov_read_frame_jpeg(str_cstr(&path), &file, 1, &bytes);
    CHECK(bytes.len != 0);
    int width = 0;
    int height = 0;
    decoded = jpeg_decode((const unsigned char *)bytes.ptr, bytes.len, &width, &height, &decode_error);
    CHECK(decoded != NULL);
    if (decoded == NULL) goto done;
    CHECK(width == options.width && height == options.height);

    FemRenderOptions render = options.render;
    render.auto_scale = false;
    render.displacement_scale = report.displacement_scale;
    render.auto_range = false;
    render.range_min = report.field_min;
    render.range_max = report.field_max;
    CHECK(render_surface(&model, &frames[1], &fields[1], &render, &mesh, &error));
    FemRenderOptions rest = render;
    rest.undeformed = true;
    rest.displacement_scale = 0.0;
    CHECK(render_surface(&model, &frames[1], &fields[1], &rest, &ghost, &error));
    FemMovieOptions fixed = options;
    fixed.render = render;
    const FemMovieView view = fem_fit_view(&model);
    CHECK(render_frame(&mesh, &ghost, &view, &fixed, 0.0, report.field_min, report.field_max, &drawn, &error));

    double total = 0.0;
    for (int i = 0; i < width * height; ++i) {
        for (int c = 0; c < 3; ++c) {
            total += fabs((double)decoded[idx(i * 4 + c)] - (double)drawn.items[idx(i * 4 + c)]);
        }
    }
    const double mean = total / ((double)(width * height) * 3.0);
    printf("  frame 1 read back from the file differs from the drawing by %.2f levels"
           " on average (%d bytes for %d frames)\n",
           mean, (int)report.bytes, report.frames);
    CHECK(mean < 6.0);
    free(decoded);
    decoded = NULL;

    // And a still of the same frame is a PNG that is not empty.
    still = temp_path("still.png");
    FemMovieReport still_report = FEM_MOVIE_REPORT_INIT;
    CHECK(fem_write_still(&model, frames[1].items, frames[1].len, fields[1].items, fields[1].len, &options,
                          str_view(&still), &still_report, &error));
    CHECK(still_report.bytes > 1000);
    printf("  the still is %d bytes of PNG\n", (int)still_report.bytes);
    remove(str_cstr(&path));
    remove(str_cstr(&still));

done:
    free(decoded);
    array_free(&drawn);
    fem_render_mesh_free(&ghost);
    fem_render_mesh_free(&mesh);
    str_free(&decode_error);
    str_free(&bytes);
    str_free(&open_error);
    mov_info_free(&file);
    str_free(&error);
    str_free(&still);
    str_free(&path);
    for (int f = 0; f < frame_count; ++f) {
        array_free(&fields[f]);
        array_free(&frames[f]);
    }
    fem_analysis_model_free(&model);
}

// --- The camera can be told to turn ---------------------------------------
static void orbit_turns_the_camera(void) {
    FemAnalysisModel model;
    block(2.0, 0.3, 0.3, 4, 1, 1, &model);
    CadVec3s still = zeros(model.nodes.len);
    CadDoubles flat = filled(model.nodes.len, 1.0);
    FemMovieOptions options = FEM_MOVIE_OPTIONS_INIT;
    options.width = 200;
    options.height = 150;
    options.supersample = 1;
    options.legend = false;
    options.ghost_undeformed = false;
    options.mesh_lines = false;
    options.camera.pitch = 0.0;
    // A FIXED DISTANCE, because the point being tested is the bearing.
    // Left to fit itself the camera moves in until the part fills the
    // frame from whichever side it is seen, which is the right behaviour
    // and would make this comparison measure nothing.
    options.camera.distance = 6.0;

    FemRenderOptions render = options.render;
    render.auto_scale = false;
    render.displacement_scale = 0.0;
    FemRenderMesh mesh;
    fem_render_mesh_init(&mesh);
    Str error = STR_INIT;
    CHECK(render_surface(&model, &still, &flat, &render, &mesh, &error));
    const FemMovieView view = fem_fit_view(&model);
    FemBytes along = {NULL, 0, 0};
    FemBytes across = {NULL, 0, 0};
    // A long thin bar seen end-on covers far less of the frame than the
    // same bar seen broadside, which is the whole reason an orbit is
    // worth having.
    options.camera.yaw = 0.0;
    CHECK(render_frame(&mesh, NULL, &view, &options, 0.0, 0.0, 1.0, &along, &error));
    CHECK(render_frame(&mesh, NULL, &view, &options, 1.5707963267948966, 0.0, 1.0, &across, &error));
    const int end_on = count_drawn(&along, &options);
    const int broadside = count_drawn(&across, &options);
    printf("  a 2 x 0.3 x 0.3 bar covers %d pixels end on and %d broadside\n", end_on, broadside);
    CHECK(broadside > 2 * end_on);

    // AND AN ORBITING CAMERA DOES NOT BREATHE. Left to fit itself per
    // frame, the camera moves in as a long part turns edge on and out
    // again as it comes broadside, and the film shows a part pulsing
    // rather than turning. The fit is therefore the worst case over the
    // whole circle, done once -- so at every turn the part is inside the
    // frame, and at some turn it nearly fills it.
    options.camera.distance = 0.0;
    options.camera.orbit = true;
    int widest = 0;
    int touching_the_edge = 0;
    for (int step = 0; step < 12; ++step) {
        const double turn = 6.283185307179586 * step / 12.0;
        FemBytes pixels = {NULL, 0, 0};
        CHECK(render_frame(&mesh, NULL, &view, &options, turn, 0.0, 1.0, &pixels, &error));
        int left = options.width;
        int right = -1;
        for (int y = 0; y < options.height; ++y) {
            for (int x = 0; x < options.width; ++x) {
                if (is_background(&pixels, idx(y * options.width + x), &options)) continue;
                left = min_int(left, x);
                right = max_int(right, x);
                if (x <= 1 || y <= 1 || x >= options.width - 2 || y >= options.height - 2) {
                    ++touching_the_edge;
                }
            }
        }
        widest = max_int(widest, right - left);
        array_free(&pixels);
    }
    printf("  orbiting, the widest view spans %d of %d pixels and nothing reaches the"
           " frame's edge (%d)\n",
           widest, options.width, touching_the_edge);
    CHECK(touching_the_edge == 0);
    CHECK(widest > options.width / 2);
    array_free(&across);
    array_free(&along);
    str_free(&error);
    fem_render_mesh_free(&mesh);
    array_free(&flat);
    array_free(&still);
    fem_analysis_model_free(&model);
}

int main(void) {
    printf("the projection\n");
    projection_is_square();
    printf("the depth test\n");
    nearer_hides_farther();
    printf("the legend\n");
    legend_ends_match_the_map();
    printf("a mode animation\n");
    the_amplitude_is_not_renormalised();
    printf("the camera\n");
    orbit_turns_the_camera();
    printf("the whole chain\n");
    the_film_reads_back();

    if (failures != 0) {
        printf("fem_movie_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_movie_test passed (%d checks)\n", checks);
    return 0;
}
