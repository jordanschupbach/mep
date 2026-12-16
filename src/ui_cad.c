// CAD part pane, sketcher and viewer drawing. See ui_cad.h.

#include "ui_cad.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/sort.h"
#include "base/str.h"
#include "editor_state.h"
#include "fem_movie.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "ui_globals.h"
#include "ui_text.h"

// std::min / std::max / std::clamp exactly (NaN and tie behaviour included).
static float cadui_minf(float a, float b) { return b < a ? b : a; }
static float cadui_maxf(float a, float b) { return a < b ? b : a; }
static double cadui_maxd(double a, double b) { return a < b ? b : a; }
static double cadui_clampd(double v, double lo, double hi) { return v < lo ? lo : hi < v ? hi : v; }
static float cadui_clampf(float v, float lo, float hi) { return v < lo ? lo : hi < v ? hi : v; }
static int cadui_clampi(int v, int lo, int hi) { return v < lo ? lo : hi < v ? hi : v; }

static GfxColor cadui_hl(const char *name) { return ui_resolve_hl_group(sv_from_cstr(name)); }
static void cadui_text(const char *text, float x, float y, float font, GfxColor color) {
    gfx_draw_text_ex(g_font, text, (GfxVector2){x, y}, font, 0, color);
}
static bool cadui_shift_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT); }

// cad::Vec3d's operators, in the same evaluation order.
static CadVec3 cadui_sub(CadVec3 a, CadVec3 b) { return (CadVec3){a.x - b.x, a.y - b.y, a.z - b.z}; }
static CadVec3 cadui_scale(CadVec3 a, double s) { return (CadVec3){a.x * s, a.y * s, a.z * s}; }
static double cadui_dot(CadVec3 a, CadVec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static CadVec3 cadui_cross(CadVec3 a, CadVec3 b) {
    return (CadVec3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static CadVec3 cadui_normalized(CadVec3 a) {
    const double len = sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
    return len > 0.0 ? (CadVec3){a.x / len, a.y / len, a.z / len} : (CadVec3){0.0, 0.0, 0.0};
}

static bool cadui_ints_contain(const CadInts *list, int value) {
    for (size_t i = 0; i < list->len; ++i) {
        if (list->items[i] == value) return true;
    }
    return false;
}

// --- The viewer pane (plans/CAD_FEM_PLAN.md Part L) ----------------------

typedef struct CadUiViewerTexture {
    GfxTexture2D texture;
    int width;
    int height;
} CadUiViewerTexture;

// buffer id -> CadUiViewerTexture (inline; zeroed on insert). Never pruned,
// as HEAD's std::map was not.
static IntMap g_cadui_viewer_textures;
static bool g_cadui_viewer_textures_ready = false;

static CadUiViewerTexture *cadui_viewer_texture(int buffer_id) {
    if (!g_cadui_viewer_textures_ready) {
        intmap_init(&g_cadui_viewer_textures, sizeof(CadUiViewerTexture));
        g_cadui_viewer_textures_ready = true;
    }
    return (CadUiViewerTexture *)intmap_put(&g_cadui_viewer_textures, (uint64_t)(int64_t)buffer_id, NULL);
}

static double cadui_time_at(const ViewerSession *sess, float px, float track_x, float track_w) {
    const double fraction = cadui_clampd((double)(px - track_x) / (double)track_w, 0.0, 1.0);
    return sess->time_from + (sess->time_to - sess->time_from) * fraction;
}

// Renders the scene into the buffer's cached texture (fem_render_scene, the
// films' rasteriser) and records what was drawn.
static void cadui_viewer_render(ViewerSession *sess, CadUiViewerTexture *cached, int want_w, int want_h) {
    const ViewScene *scene = &sess->scene;
    const FemRenderMesh **meshes = NULL;
    FemAnnotation *labels = NULL;
    if (scene->items.len > 0) meshes = malloc(scene->items.len * sizeof *meshes);
    for (size_t i = 0; i < scene->items.len; ++i) meshes[i] = &scene->items.items[i].mesh;
    if (scene->labels.len > 0) labels = malloc(scene->labels.len * sizeof *labels);
    for (size_t i = 0; i < scene->labels.len; ++i) {
        const ViewLabel *label = &scene->labels.items[i];
        labels[i].at = label->at;
        labels[i].text = str_view(&label->text);
        labels[i].color[0] = label->color[0];
        labels[i].color[1] = label->color[1];
        labels[i].color[2] = label->color[2];
    }
    CadVec3 low = {0.0, 0.0, 0.0};
    CadVec3 high = {0.0, 0.0, 0.0};
    view_scene_bounds(scene, &low, &high);
    FemMovieView look = FEM_MOVIE_VIEW_INIT;
    look.low = low;
    look.high = high;
    look.centre = (CadVec3){(double)sess->camera_target.x, (double)sess->camera_target.y, (double)sess->camera_target.z};
    const CadVec3 span = cadui_sub(high, low);
    look.radius = 0.5 * sqrt(cadui_dot(span, span));
    if (!(look.radius > 0.0)) look.radius = 1.0;

    FemMovieOptions options = FEM_MOVIE_OPTIONS_INIT;
    options.width = want_w;
    options.height = want_h;
    // NEVER SUPERSAMPLED HERE. The films can afford it; a pane redrawn on
    // every mouse move cannot, and at this size the edge crawl it fixes is
    // not what anyone is looking at.
    options.supersample = 1;
    options.legend = sess->show_legend && scene->has_field;
    options.mesh_lines = sess->show_mesh_lines;
    options.ghost_undeformed = false;
    options.units = str_view(&scene->units);
    options.caption = str_view(&scene->caption);
    options.camera.yaw = (double)sess->camera_yaw * 3.14159265358979 / 180.0;
    options.camera.pitch = (double)sess->camera_pitch * 3.14159265358979 / 180.0;
    options.camera.distance = (double)sess->camera_distance;
    options.render.auto_range = false;
    options.render.range_min = scene->field_min;
    options.render.range_max = scene->field_max;

    FemBytes pixels = {NULL, 0, 0};
    if (fem_render_scene((const FemRenderMesh *const *)meshes, scene->items.len, labels, scene->labels.len, &look, &options, 0.0, scene->field_min,
                         scene->field_max, &pixels, NULL)) {
        GfxImage image = {0};
        image.data = pixels.items;
        image.width = want_w;
        image.height = want_h;
        image.mipmaps = 1;
        image.format = GFX_PIXEL_FORMAT_R8G8B8A8;
        if (cached->texture.id != 0 && (cached->width != want_w || cached->height != want_h)) {
            gfx_unload_texture(cached->texture);
            cached->texture = (GfxTexture2D){0, 0, 0, 1, 0};
        }
        if (cached->texture.id == 0) {
            cached->texture = gfx_load_texture_from_image(image);
            cached->width = want_w;
            cached->height = want_h;
        } else {
            gfx_update_texture(cached->texture, pixels.items);
        }
        sess->drawn_generation = sess->generation;
        sess->drawn_time = sess->time;
        sess->drawn_yaw = sess->camera_yaw;
        sess->drawn_pitch = sess->camera_pitch;
        sess->drawn_distance = sess->camera_distance;
        sess->drawn_target = sess->camera_target;
        sess->drawn_w = want_w;
        sess->drawn_h = want_h;
    }
    free(pixels.items);
    free(labels);
    free((void *)meshes);
}

static void cadui_viewer_timeline(const ViewerSession *sess, float x, float y, float w, float view_h, float timeline_h,
                                  GfxRectangle timeline, GfxRectangle play_button, float track_x, float track_w,
                                  float font) {
    const GfxColor accent = cadui_hl("Accent");
    const GfxColor border = cadui_hl("Border");
    // CONTRAST DERIVED FROM THE STRIP ITSELF, not taken from a paired
    // highlight group: StatusLineBg and StatusLineFg are near enough the
    // same lightness in some themes that the play button came out
    // invisible, so the ink is black or white by how light the strip is.
    const GfxColor strip_bg = cadui_hl("StatusLineBg");
    const double lightness =
        (0.299 * (double)strip_bg.r + 0.587 * (double)strip_bg.g + 0.114 * (double)strip_bg.b) / 255.0;
    const GfxColor strip_fg = lightness > 0.5 ? (GfxColor){40, 44, 52, 255} : (GfxColor){225, 228, 234, 255};
    gfx_draw_rectangle_rec(timeline, strip_bg);
    gfx_draw_line_ex((GfxVector2){x, y + view_h}, (GfxVector2){x + w, y + view_h}, 1.0f, border);
    // The play button: a triangle, or two bars when it is running.
    const GfxColor button_colour = strip_fg;
    if (sess->playing) {
        const float bar = play_button.width * 0.28f;
        gfx_draw_rectangle_rec(
            (GfxRectangle){play_button.x + bar * 0.6f, play_button.y + 3.0f, bar, play_button.height - 6.0f}, button_colour);
        gfx_draw_rectangle_rec((GfxRectangle){play_button.x + play_button.width - bar * 1.6f, play_button.y + 3.0f, bar,
                                              play_button.height - 6.0f},
                               button_colour);
    } else {
        gfx_draw_triangle((GfxVector2){play_button.x + 4.0f, play_button.y + 3.0f},
                          (GfxVector2){play_button.x + 4.0f, play_button.y + play_button.height - 3.0f},
                          (GfxVector2){play_button.x + play_button.width - 3.0f, play_button.y + play_button.height * 0.5f},
                          button_colour);
    }
    const float track_y = y + view_h + timeline_h * 0.5f;
    gfx_draw_line_ex((GfxVector2){track_x, track_y}, (GfxVector2){track_x + track_w, track_y}, 2.0f, strip_fg);
    const double span = sess->time_to - sess->time_from;
    const float fraction = span > 0.0 ? (float)((sess->time - sess->time_from) / span) : 0.0f;
    const float handle_x = track_x + track_w * cadui_clampf(fraction, 0.0f, 1.0f);
    gfx_draw_line_ex((GfxVector2){track_x, track_y}, (GfxVector2){handle_x, track_y}, 2.0f, accent);
    gfx_draw_circle((int)handle_x, (int)track_y, 5.0f, accent);
    char stamp[64];
    snprintf(stamp, sizeof(stamp), "%.4g", sess->time);
    cadui_text(stamp, track_x + track_w + 12.0f, track_y - font * 0.5f, font, strip_fg);
}

void ui_cad_draw_viewer_pane(int buffer_id, ViewerSession *sess, float x, float y, float w, float h, bool is_active) {
    EditorState *ed = g_ui_editor;
    const GfxColor bg = cadui_hl("NormalBg");
    const GfxColor normal = cadui_hl("Normal");
    const GfxColor comment = cadui_hl("Comment");
    const float font = ui_menu_font_size();
    const float line_height = font + 4.0f;
    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, bg);

    const bool has_time = sess->on_frame_ref >= 0;
    const float timeline_h = has_time ? UI_VIEWER_TIMELINE_H : 0.0f;
    const float view_w = w;
    // The footer gets a row of its own under the timeline, with a gap on
    // each side, so the summary does not sit on the slider's track.
    const float view_h = h - timeline_h - line_height - 10.0f;
    if (view_w < 8.0f || view_h < 8.0f) return;
    editor_cad_viewer_resize_viewport(ed, buffer_id, (int)view_w, (int)view_h);
    if (!sess->view_fitted) editor_cad_viewer_frame_all(ed, buffer_id);

    // --- Input --------------------------------------------------------------
    const GfxVector2 mouse = gfx_get_mouse_position();
    const GfxRectangle viewport = {x, y, view_w, view_h};
    const GfxRectangle timeline = {x, y + view_h, w, timeline_h};
    const bool over_view = is_active && gfx_check_collision_point_rec(mouse, viewport);
    const bool over_timeline = is_active && has_time && gfx_check_collision_point_rec(mouse, timeline);
    const bool shift = cadui_shift_down();

    // The play button, at the left of the timeline.
    const float button = timeline_h - 10.0f;
    const GfxRectangle play_button = {x + 8.0f, y + view_h + 5.0f, button, button};
    // Well clear of the button: at t = 0 the handle sits on the track's own
    // start, which must not be on top of the button.
    const float track_x = play_button.x + play_button.width + 18.0f;
    const float track_w = cadui_maxf(10.0f, w - (track_x - x) - 110.0f);

    if (over_timeline && gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
        if (gfx_check_collision_point_rec(mouse, play_button)) {
            editor_cad_viewer_play(ed, buffer_id, !sess->playing);
        } else {
            // GRABBING THE TRACK ANYWHERE JUMPS THERE, rather than only the
            // handle being draggable: a handle a few pixels wide is a poor
            // target for the whole point of the strip.
            editor_cad_viewer_play(ed, buffer_id, false);
            g_viewer_drag = (ViewerDragState){true, false, true, buffer_id, mouse.x, mouse.y};
            editor_cad_viewer_set_time(ed, buffer_id, cadui_time_at(sess, mouse.x, track_x, track_w));
        }
    } else if (over_view && (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT) ||
                             gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE))) {
        g_viewer_drag = (ViewerDragState){true, gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE) || shift, false,
                                          buffer_id, mouse.x, mouse.y};
    }
    bool dragging_now = false;
    if (g_viewer_drag.active && g_viewer_drag.buffer_id == buffer_id) {
        const bool still_down =
            gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT) || gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_MIDDLE);
        if (still_down) {
            dragging_now = true;
            if (g_viewer_drag.scrubbing) {
                editor_cad_viewer_set_time(ed, buffer_id, cadui_time_at(sess, mouse.x, track_x, track_w));
            } else {
                const float dx = mouse.x - g_viewer_drag.last_x;
                const float dy = mouse.y - g_viewer_drag.last_y;
                if (g_viewer_drag.panning) {
                    editor_cad_viewer_pan(ed, buffer_id, dx / cadui_maxf(1.0f, view_w), dy / cadui_maxf(1.0f, view_h));
                } else {
                    editor_cad_viewer_orbit(ed, buffer_id, -dx * 0.3f, -dy * 0.3f);
                }
            }
        } else {
            g_viewer_drag.active = false;
        }
        g_viewer_drag.last_x = mouse.x;
        g_viewer_drag.last_y = mouse.y;
    }
    if (over_view) {
        const float wheel = gfx_get_mouse_wheel_move_v().y;
        if (wheel != 0.0f && ed->mode_ != EDITOR_MODE_VIEWER) {
            // Only when the pane is not the focused one: a focused viewer's
            // wheel already goes through ed_handle_mouse_wheel, and two
            // handlers would zoom twice per notch.
            editor_cad_viewer_zoom(ed, buffer_id, powf(1.15f, wheel));
        }
    }
    // A playing viewer advances whether or not it is focused, so two viewers
    // can run side by side.
    editor_cad_viewer_tick(ed, buffer_id, (double)gfx_get_frame_time());

    // --- The picture ---------------------------------------------------------
    const int reduce = dragging_now ? 2 : 1;
    const int want_w = 16 < (int)view_w / reduce ? (int)view_w / reduce : 16;
    const int want_h = 16 < (int)view_h / reduce ? (int)view_h / reduce : 16;
    const bool stale = sess->drawn_generation != sess->generation || sess->drawn_time != sess->time ||
                       sess->drawn_yaw != sess->camera_yaw || sess->drawn_pitch != sess->camera_pitch ||
                       sess->drawn_distance != sess->camera_distance || sess->drawn_target.x != sess->camera_target.x ||
                       sess->drawn_target.y != sess->camera_target.y || sess->drawn_target.z != sess->camera_target.z ||
                       sess->drawn_w != want_w || sess->drawn_h != want_h;
    CadUiViewerTexture *cached = cadui_viewer_texture(buffer_id);
    if (stale && !view_scene_empty(&sess->scene)) cadui_viewer_render(sess, cached, want_w, want_h);
    if (cached->texture.id != 0 && !view_scene_empty(&sess->scene)) {
        gfx_draw_texture_pro(cached->texture, (GfxRectangle){0, 0, (float)cached->width, (float)cached->height},
                             (GfxRectangle){x, y, view_w, view_h}, (GfxVector2){0, 0}, 0.0f, (GfxColor)GFX_WHITE_INIT);
    } else {
        const char *empty = sess->script_path.len == 0 ? "nothing here yet -- bind a script with :ViewerBind <file.lua>"
                                                        : "the script built an empty scene";
        cadui_text(empty, x + 12.0f, y + view_h * 0.5f, font, comment);
    }

    // --- The timeline ---------------------------------------------------------
    if (has_time) cadui_viewer_timeline(sess, x, y, w, view_h, timeline_h, timeline, play_button, track_x, track_w, font);

    // --- The footer -----------------------------------------------------------
    Str summary = STR_INIT;
    editor_cad_viewer_summary(ed, buffer_id, &summary);
    cadui_text(str_cstr(&summary), x + 8.0f, y + h - line_height - 2.0f, font, is_active ? normal : comment);
    str_free(&summary);
}

// --- The part pane (plans/CAD_FEM_PLAN.md Part F.5) ----------------------

typedef struct CadUiFacet {
    GfxVector2 a, b, c;
    double depth;
    float shade;
} CadUiFacet;

// Back to front: std::sort's `a.depth > b.depth`, ties as std::sort left them.
static int cadui_facet_cmp(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const CadUiFacet *a = (const CadUiFacet *)pa;
    const CadUiFacet *b = (const CadUiFacet *)pb;
    if (a->depth > b->depth) return -1;
    if (b->depth > a->depth) return 1;
    return 0;
}

typedef struct CadUiCamera {
    CadVec3 forward, up, right, eye;
    double focal;
    float centre_x, centre_y;
} CadUiCamera;

static bool cadui_project(const CadUiCamera *cam, CadVec3 p, GfxVector2 *out, double *depth) {
    const CadVec3 relative = cadui_sub(p, cam->eye);
    const double z = cadui_dot(relative, cam->forward);
    if (z <= 1e-6) return false;
    *depth = z;
    out->x = cam->centre_x + (float)(cadui_dot(relative, cam->right) / z * cam->focal);
    out->y = cam->centre_y - (float)(cadui_dot(relative, cam->up) / z * cam->focal);
    return true;
}

// The outliner: the feature tree is the document, so it gets the sidebar.
static void cadui_outliner(const CadSession *sess, float x, float y, float h, float sidebar_w, float font,
                           float line_height) {
    const GfxColor normal = cadui_hl("Normal");
    const GfxColor comment = cadui_hl("Comment");
    const GfxColor accent = cadui_hl("Accent");
    const GfxColor warn = cadui_hl("Warn");
    float row = y + 4.0f;
    cadui_text(sess->from_import ? "imported geometry" : "feature tree", x + 6.0f, row, font, comment);
    row += line_height * 1.4f;

    if (sess->from_import) {
        // An imported part has no tree, and saying so is the point.
        char note[160];
        snprintf(note, sizeof(note), "%d bod%s from", (int)sess->imported_bodies.len,
                 sess->imported_bodies.len == 1 ? "y" : "ies");
        cadui_text(note, x + 6.0f, row, font, normal);
        row += line_height;
        // The file name: past the last '/' anywhere in the string (as
        // std::string::find_last_of searched), drawn up to its first NUL.
        const char *path = str_cstr(&sess->source_path);
        size_t start = 0;
        for (size_t i = sess->source_path.len; i > 0; --i) {
            if (sess->source_path.ptr[i - 1] == '/') {
                start = i;
                break;
            }
        }
        cadui_text(path + start, x + 6.0f, row, font, accent);
        row += line_height * 1.4f;
        cadui_text("no feature tree:", x + 6.0f, row, font, comment);
        row += line_height;
        cadui_text("this format carries", x + 6.0f, row, font, comment);
        row += line_height;
        cadui_text("faces, not operations", x + 6.0f, row, font, comment);
        row += line_height;
    } else {
        const CadFeatures *features = &sess->document.tree.features;
        for (size_t i = 0; i < features->len; ++i) {
            const CadFeature *feature = &features->items[i];
            if (row > y + h - line_height * 2.0f) break;
            const bool failed = cadui_ints_contain(&sess->failed_features, feature->id);
            const bool selected = feature->id == sess->selected_feature;
            if (selected) {
                gfx_draw_rectangle((int)(x + 2.0f), (int)(row - 1.0f), (int)(sidebar_w - 4.0f), (int)line_height,
                                   cadui_hl("VisualBg"));
            }
            const char *kind = "?";
            switch (feature->kind) {
                case CAD_FEATURE_SKETCH: kind = "sketch"; break;
                case CAD_FEATURE_EXTRUDE: kind = "extrude"; break;
                case CAD_FEATURE_REVOLVE: kind = "revolve"; break;
                case CAD_FEATURE_LOFT: kind = "loft"; break;
                case CAD_FEATURE_SWEEP: kind = "sweep"; break;
            }
            char label[192];
            snprintf(label, sizeof(label), "%s%-8s %s", feature->suppressed ? "- " : "  ", kind,
                     str_cstr(&feature->name));
            // A selected row is drawn on VisualBg, so its text is Visual.
            const GfxColor text = failed               ? warn
                                  : selected           ? cadui_hl("Visual")
                                  : feature->suppressed ? comment
                                                        : normal;
            cadui_text(label, x + 6.0f, row, font, text);
            row += line_height;
        }
    }
    if (sess->message.len != 0 && row < y + h - line_height * 2.0f) {
        row += line_height * 0.5f;
        char message[41];
        const size_t n = sess->message.len < 40 ? sess->message.len : 40;
        memcpy(message, sess->message.ptr, n);
        message[n] = '\0';
        cadui_text(message, x + 6.0f, row, font, warn);
    }
}

void ui_cad_draw_part_pane(int buffer_id, CadSession *sess, float x, float y, float w, float h, bool is_active) {
    EditorState *ed = g_ui_editor;
    editor_cad_resize_viewport(ed, buffer_id, (int)w, (int)h);
    const GfxColor bg = cadui_hl("NormalBg");
    const GfxColor normal = cadui_hl("Normal");
    const GfxColor comment = cadui_hl("Comment");
    const GfxColor accent = cadui_hl("Accent");
    const GfxColor border = cadui_hl("Border");
    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, bg);

    if (!sess->tessellation_valid && sess->triangle_count == 0) editor_cad_rebuild(ed, buffer_id);
    if (!sess->view_fitted && w > 0.0f && h > 0.0f) editor_cad_frame_all(ed, buffer_id);

    const float font = ui_menu_font_size();
    const float line_height = font + 4.0f;
    const float sidebar_w = cadui_minf(w * 0.36f, cadui_maxf(180.0f, w * 0.22f));
    // The pane's own background, not the status line's: the text drawn on
    // it is Normal and Comment, chosen to be legible against exactly this.
    gfx_draw_rectangle((int)x, (int)y, (int)sidebar_w, (int)h, bg);
    gfx_draw_line_ex((GfxVector2){x + sidebar_w, y}, (GfxVector2){x + sidebar_w, y + h}, 1.0f, border);
    cadui_outliner(sess, x, y, h, sidebar_w, font, line_height);

    // --- The part ----------------------------------------------------------
    const float view_x = x + sidebar_w;
    const float view_w = w - sidebar_w;
    const float view_h = h - line_height - 4.0f;
    if (view_w < 8.0f || view_h < 8.0f) return;

    // --- Navigation (plans/CAD_FEM_PLAN.md Part L.1) ------------------------
    //
    // Left-drag orbits, middle-drag or shift-left-drag pans; every branch is
    // an editor_cad_* call. The delta is taken against the previous frame's
    // pointer, so the gesture is a sum of incremental Orbit/Pan moves. The
    // wheel is NOT handled here: ed_handle_mouse_wheel already zooms a
    // focused CAD pane, and a second handler would zoom twice per notch.
    {
        const GfxVector2 mouse = gfx_get_mouse_position();
        const GfxRectangle viewport = {view_x, y, view_w, view_h};
        const bool inside = is_active && gfx_check_collision_point_rec(mouse, viewport);
        const bool shift = cadui_shift_down();
        if (inside && (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT) ||
                       gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE))) {
            g_cad_camera_drag = (CadCameraDragState){true, gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE) || shift,
                                                     buffer_id, mouse.x, mouse.y};
        }
        if (g_cad_camera_drag.active && g_cad_camera_drag.buffer_id == buffer_id) {
            const bool still_down = g_cad_camera_drag.panning ? (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_MIDDLE) ||
                                                                 gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT))
                                                              : gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT);
            if (still_down) {
                const float dx = mouse.x - g_cad_camera_drag.last_x;
                const float dy = mouse.y - g_cad_camera_drag.last_y;
                if (g_cad_camera_drag.panning) {
                    editor_cad_pan(ed, buffer_id, dx / cadui_maxf(1.0f, view_w), dy / cadui_maxf(1.0f, view_h));
                } else {
                    editor_cad_orbit(ed, buffer_id, -dx * 0.3f, -dy * 0.3f);
                }
            } else {
                g_cad_camera_drag.active = false;
            }
            g_cad_camera_drag.last_x = mouse.x;
            g_cad_camera_drag.last_y = mouse.y;
        }
    }

    const float yaw = sess->camera_yaw * 3.14159265358979f / 180.0f;
    const float pitch = sess->camera_pitch * 3.14159265358979f / 180.0f;
    // The camera's own frame: forward from the eye towards the part, and a
    // right and up square to it.
    CadUiCamera cam;
    cam.forward = (CadVec3){-(double)(cosf(pitch) * sinf(yaw)), -(double)(cosf(pitch) * cosf(yaw)), -(double)sinf(pitch)};
    const CadVec3 up0 = {0.0, 0.0, 1.0};
    cam.up = cadui_normalized(cadui_sub(up0, cadui_scale(cam.forward, cadui_dot(cam.forward, up0))));
    cam.right = cadui_normalized(cadui_cross(cam.up, cam.forward));
    const CadVec3 target = {(double)sess->camera_target.x, (double)sess->camera_target.y, (double)sess->camera_target.z};
    cam.eye = cadui_sub(target, cadui_scale(cam.forward, (double)sess->camera_distance));
    cam.focal = (double)view_h * 1.2;
    cam.centre_x = view_x + view_w * 0.5f;
    cam.centre_y = y + view_h * 0.5f;

    const CadTessellationMesh *mesh = &sess->tessellation;
    ARRAY(CadUiFacet) facets = ARRAY_INIT;
    array_reserve(&facets, mesh->indices.len / 3);
    for (size_t t = 0; t + 2 < mesh->indices.len; t += 3) {
        const CadVec3 p0 = mesh->positions.items[(size_t)mesh->indices.items[t]];
        const CadVec3 p1 = mesh->positions.items[(size_t)mesh->indices.items[t + 1]];
        const CadVec3 p2 = mesh->positions.items[(size_t)mesh->indices.items[t + 2]];
        const CadVec3 face_normal = cadui_cross(cadui_sub(p1, p0), cadui_sub(p2, p0));
        if (cadui_dot(face_normal, face_normal) <= 0.0) continue;
        // Back-face culling before anything else: half the triangles of a
        // closed solid face away, and sorting them costs as much as drawing.
        if (cadui_dot(face_normal, cam.forward) >= 0.0) continue;
        CadUiFacet facet;
        double d0 = 0.0;
        double d1 = 0.0;
        double d2 = 0.0;
        if (!cadui_project(&cam, p0, &facet.a, &d0) || !cadui_project(&cam, p1, &facet.b, &d1) ||
            !cadui_project(&cam, p2, &facet.c, &d2)) {
            continue;
        }
        facet.depth = (d0 + d1 + d2) / 3.0;
        // A headlight, so nothing is ever unlit however the part is turned.
        const double lambert = -cadui_dot(cadui_normalized(face_normal), cam.forward);
        facet.shade = (float)(0.35 + 0.65 * cadui_maxd(0.0, lambert));
        array_push(&facets, facet);
    }
    sort_like_std(facets.items, facets.len, sizeof *facets.items, cadui_facet_cmp, NULL);

    const bool wireframe = sess->view == EDITOR_CAD_VIEW_WIREFRAME;
    for (size_t i = 0; i < facets.len; ++i) {
        const CadUiFacet *facet = &facets.items[i];
        if (!wireframe) {
            const GfxColor shade = {(unsigned char)(90.0f * facet->shade + 40.0f),
                                    (unsigned char)(120.0f * facet->shade + 50.0f),
                                    (unsigned char)(160.0f * facet->shade + 60.0f), 255};
            gfx_draw_triangle(facet->a, facet->b, facet->c, shade);
        } else {
            gfx_draw_line_ex(facet->a, facet->b, 1.0f, accent);
            gfx_draw_line_ex(facet->b, facet->c, 1.0f, accent);
            gfx_draw_line_ex(facet->c, facet->a, 1.0f, accent);
        }
    }
    if (facets.len == 0) {
        cadui_text(sess->message.len == 0 ? "nothing to show yet" : str_cstr(&sess->message), view_x + 12.0f,
                   y + view_h * 0.5f, font, comment);
    }
    array_free(&facets);

    // --- The view triad -------------------------------------------------------
    //
    // A labelled triad rather than a cube: it says which way the part is
    // turned, which is the only thing a cube in the corner is for.
    const float triad = 26.0f;
    const GfxVector2 origin = {view_x + view_w - triad - 14.0f, y + triad + 14.0f};
    static const CadVec3 axes[3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    static const char *const names[3] = {"x", "y", "z"};
    static const GfxColor colours[3] = {{220, 90, 90, 255}, {110, 200, 110, 255}, {110, 150, 230, 255}};
    for (int i = 0; i < 3; ++i) {
        const GfxVector2 tip = {origin.x + (float)cadui_dot(axes[i], cam.right) * triad,
                                origin.y - (float)cadui_dot(axes[i], cam.up) * triad};
        gfx_draw_line_ex(origin, tip, 1.5f, colours[i]);
        cadui_text(names[i], tip.x - 3.0f, tip.y - font * 0.5f, font, colours[i]);
    }

    // --- The footer ---------------------------------------------------------
    Str summary = STR_INIT;
    editor_cad_summary(ed, buffer_id, &summary);
    cadui_text(str_cstr(&summary), view_x + 6.0f, y + h - line_height, font, is_active ? normal : comment);
    str_free(&summary);
}

// --- The 2D sketcher (plans/CAD_FEM_PLAN.md Part D.5) ------------------
//
// It draws only what the solver already decided: curves come from
// cad_sketch_curve -- the same call profile extraction uses -- so the
// picture and the geometry cannot disagree about where an arc goes.

// Where a sketch coordinate lands on screen, given the pane's viewport.
static GfxVector2 cadui_sketch_to_screen(const CadSketchSession *sess, CadVec2 p, float cx, float cy) {
    return (GfxVector2){cx + (float)((p.x - sess->view_centre.x) * sess->pixels_per_unit),
                        cy - (float)((p.y - sess->view_centre.y) * sess->pixels_per_unit)};
}

// And the inverse, for hit testing a click. The y axis flips: sketches
// count y upwards and screens count it down.
static CadVec2 cadui_sketch_from_screen(const CadSketchSession *sess, float sx, float sy, float cx, float cy) {
    return (CadVec2){sess->view_centre.x + (double)(sx - cx) / sess->pixels_per_unit,
                     sess->view_centre.y - (double)(sy - cy) / sess->pixels_per_unit};
}

static double cadui_sketch_snap(const CadSketchSession *sess, double v) {
    if (!sess->snap || sess->grid <= 0.0) return v;
    return round(v / sess->grid) * sess->grid;
}

static unsigned char cadui_mix(unsigned char a, unsigned char b, float amount) {
    return (unsigned char)((float)b + ((float)a - (float)b) * amount);
}

static GfxColor cadui_toward_background(GfxColor c, float amount) {
    const GfxColor bg = cadui_hl("NormalBg");
    return (GfxColor){cadui_mix(c.r, bg.r, amount), cadui_mix(c.g, bg.g, amount), cadui_mix(c.b, bg.b, amount), 255};
}

typedef struct CadUiSketchFrame {
    const CadSketchSession *sess;
    float x, y, w, h, cx, cy;
    CadVec2 lo, hi;
} CadUiSketchFrame;

static void cadui_rule(const CadUiSketchFrame *f, double step, GfxColor color, float thick) {
    // Bounded, so a mis-set zoom cannot turn one frame into millions of
    // draw calls.
    if ((f->hi.x - f->lo.x) / step > 4000.0) return;
    for (double gx = ceil(f->lo.x / step) * step; gx <= f->hi.x; gx += step) {
        if (fabs(gx) < step * 0.5) continue;  // the axis draws itself
        const float sx = cadui_sketch_to_screen(f->sess, (CadVec2){gx, 0.0}, f->cx, f->cy).x;
        gfx_draw_line_ex((GfxVector2){sx, f->y}, (GfxVector2){sx, f->y + f->h}, thick, color);
    }
    for (double gy = ceil(f->lo.y / step) * step; gy <= f->hi.y; gy += step) {
        if (fabs(gy) < step * 0.5) continue;
        const float sy = cadui_sketch_to_screen(f->sess, (CadVec2){0.0, gy}, f->cx, f->cy).y;
        gfx_draw_line_ex((GfxVector2){f->x, sy}, (GfxVector2){f->x + f->w, sy}, thick, color);
    }
}

// Two densities and an axis, each a different weight; the minor lines
// only once they are far enough apart to read, blended most of the way
// back to the background so real geometry is unmistakably darker.
static void cadui_sketch_grid(const CadSketchSession *sess, float x, float y, float w, float h, float cx, float cy) {
    const GfxColor grid_color = cadui_hl("NonText");
    const GfxColor axis_color = cadui_hl("Comment");
    const GfxColor minor_color = cadui_toward_background(grid_color, 0.30f);
    const GfxColor major_color = cadui_toward_background(grid_color, 0.70f);
    CadUiSketchFrame f;
    f.sess = sess;
    f.x = x;
    f.y = y;
    f.w = w;
    f.h = h;
    f.cx = cx;
    f.cy = cy;
    f.lo = cadui_sketch_from_screen(sess, x, y + h, cx, cy);
    f.hi = cadui_sketch_from_screen(sess, x + w, y, cx, cy);
    double minor = cadui_maxd(1e-9, sess->grid);
    while (minor * sess->pixels_per_unit < 14.0) minor *= 10.0;
    const double major = minor * 10.0;
    cadui_rule(&f, minor, minor_color, 1.0f);
    cadui_rule(&f, major, major_color, 1.0f);
    const GfxVector2 origin = cadui_sketch_to_screen(sess, (CadVec2){0.0, 0.0}, cx, cy);
    gfx_draw_line_ex((GfxVector2){origin.x, y}, (GfxVector2){origin.x, y + h}, 1.0f, axis_color);
    gfx_draw_line_ex((GfxVector2){x, origin.y}, (GfxVector2){x + w, origin.y}, 1.0f, axis_color);
}

// Profiles are marked at an interior point with their area rather than
// filled in: "this region is closed, and it measures this much".
static void cadui_sketch_profiles(const CadSketchSession *sess, float x, float y, float w, float h, float cx, float cy) {
    const GfxColor profile_color = cadui_hl("Green");
    for (size_t i = 0; i < sess->profiles.len; ++i) {
        const CadSketchProfile *profile = &sess->profiles.items[i];
        const GfxVector2 at = cadui_sketch_to_screen(sess, profile->interior, cx, cy);
        if (at.x < x || at.x > x + w || at.y < y || at.y > y + h) continue;
        gfx_draw_circle_v(at, 4.0f, profile_color);
        char label[64];
        if (profile->holes.len == 0) {
            snprintf(label, sizeof(label), "%.4g", profile->area);
        } else {
            snprintf(label, sizeof(label), "%.4g (%zu hole%s)", profile->area, profile->holes.len,
                     profile->holes.len == 1 ? "" : "s");
        }
        cadui_text(label, at.x + 7.0f, at.y - ui_menu_font_size() * 0.5f, ui_menu_font_size(), profile_color);
    }
}

static void cadui_sketch_geometry(const CadSketchSession *sess, float cx, float cy) {
    const GfxColor normal_color = cadui_hl("Normal");
    // Construction geometry and closed profiles each get a hue of their own
    // rather than a shade of the normal one.
    const GfxColor construction_color = cadui_hl("Purple");
    const GfxColor selected_color = cadui_hl("Accent");
    const GfxColor fixed_color = cadui_hl("Red");
    const CadSketchEntities *entities = &sess->sketch.entities;
    for (size_t e = 0; e < entities->len; ++e) {
        const CadSketchEntity *entity = &entities->items[e];
        CadCurve3 curve;
        if (!cad_sketch_curve(&sess->sketch, entity->id, &curve)) continue;
        GfxColor color = entity->construction ? construction_color : normal_color;
        float thickness = entity->construction ? 1.0f : 2.0f;
        if (cadui_ints_contain(&sess->selected_entities, entity->id)) {
            color = selected_color;
            thickness = 3.0f;
        }
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(&curve, &lo, &hi);
        // Enough segments that a circle looks like one at this zoom, and no
        // more: the curve is exact, this is only how finely it is sampled.
        const double span = cad_curve3_length(&curve, 1e-10) * sess->pixels_per_unit;
        const int steps = cadui_clampi((int)(span / 4.0), 8, 512);
        const CadVec3 first = cad_curve3_point(&curve, lo);
        GfxVector2 previous = cadui_sketch_to_screen(sess, (CadVec2){first.x, first.y}, cx, cy);
        for (int i = 1; i <= steps; ++i) {
            const double t = lo + (hi - lo) * (double)i / (double)steps;
            const CadVec3 p = cad_curve3_point(&curve, t);
            const GfxVector2 at = cadui_sketch_to_screen(sess, (CadVec2){p.x, p.y}, cx, cy);
            // Construction geometry is dashed, the drawing convention.
            if (!entity->construction || ((i / 4) % 2) == 0) gfx_draw_line_ex(previous, at, thickness, color);
            previous = at;
        }
        cad_curve3_free(&curve);
    }

    // --- Points: a fixed point is a square and a free one a disc ----------
    const CadSketchPoints *points = &sess->sketch.points;
    for (size_t i = 0; i < points->len; ++i) {
        const CadSketchPoint *point = &points->items[i];
        const GfxVector2 at = cadui_sketch_to_screen(sess, point->position, cx, cy);
        const bool selected = cadui_ints_contain(&sess->selected_points, point->id);
        if (point->fixed) {
            gfx_draw_rectangle((int)at.x - 3, (int)at.y - 3, 7, 7, selected ? selected_color : fixed_color);
        } else {
            gfx_draw_circle_v(at, selected ? 5.0f : 3.0f, selected ? selected_color : normal_color);
        }
    }

    // --- The shape being placed --------------------------------------------
    for (size_t i = 0; i < sess->pending.len; ++i) {
        const GfxVector2 at = cadui_sketch_to_screen(sess, sess->pending.items[i], cx, cy);
        gfx_draw_circle_lines((int)at.x, (int)at.y, 6.0f, selected_color);
    }
}

// Middle-drag pan state, kept here rather than read from the backend
// (which reports a position and not a movement).
static GfxVector2 g_cadui_last_pan = {0.0f, 0.0f};
static bool g_cadui_panning = false;

// A left click with the current tool: every branch ends in an
// editor_cad_sketch_* call. Nothing here knows what a constraint is.
static void cadui_sketch_click(EditorState *ed, int buffer_id, CadSketchSession *sess, CadVec2 world, CadVec2 snapped,
                               double pick_radius) {
    switch (sess->tool) {
        case EDITOR_CAD_SKETCH_TOOL_SELECT: {
            bool is_point = false;
            const int hit = editor_cad_sketch_pick(ed, buffer_id, world.x, world.y, pick_radius, &is_point);
            const bool add = cadui_shift_down();
            if (!add) {
                array_clear(&sess->selected_points);
                array_clear(&sess->selected_entities);
            }
            if (hit >= 0) {
                CadInts *list = is_point ? &sess->selected_points : &sess->selected_entities;
                size_t found = list->len;
                for (size_t i = 0; i < list->len; ++i) {
                    if (list->items[i] == hit) {
                        found = i;
                        break;
                    }
                }
                if (found == list->len) {
                    array_push(list, hit);
                } else {
                    array_remove(list, found);
                }
                // Selecting a point also arms a drag of it, so a
                // click-and-move is one gesture rather than two.
                if (is_point) sess->dragging = hit;
            }
            break;
        }
        case EDITOR_CAD_SKETCH_TOOL_POINT:
            editor_cad_sketch_add_point(ed, buffer_id, snapped.x, snapped.y, false);
            break;
        case EDITOR_CAD_SKETCH_TOOL_LINE:
            array_push(&sess->pending, snapped);
            if (sess->pending.len == 2) {
                editor_cad_sketch_add_line(ed, buffer_id, sess->pending.items[0].x, sess->pending.items[0].y,
                                           sess->pending.items[1].x, sess->pending.items[1].y, sess->construction);
                // Chained: the next line starts where this one ended.
                const CadVec2 last = sess->pending.items[1];
                array_clear(&sess->pending);
                array_push(&sess->pending, last);
            }
            break;
        case EDITOR_CAD_SKETCH_TOOL_RECTANGLE:
            array_push(&sess->pending, snapped);
            if (sess->pending.len == 2) {
                int ids[4];
                editor_cad_sketch_add_rectangle(ed, buffer_id, sess->pending.items[0].x, sess->pending.items[0].y,
                                                sess->pending.items[1].x, sess->pending.items[1].y, sess->construction,
                                                ids);
                array_clear(&sess->pending);
            }
            break;
        case EDITOR_CAD_SKETCH_TOOL_CIRCLE:
            array_push(&sess->pending, snapped);
            if (sess->pending.len == 2) {
                const double dx = sess->pending.items[1].x - sess->pending.items[0].x;
                const double dy = sess->pending.items[1].y - sess->pending.items[0].y;
                const double radius = sqrt(dx * dx + dy * dy);
                editor_cad_sketch_add_circle(ed, buffer_id, sess->pending.items[0].x, sess->pending.items[0].y, radius,
                                             sess->construction);
                array_clear(&sess->pending);
            }
            break;
        case EDITOR_CAD_SKETCH_TOOL_ARC:
            array_push(&sess->pending, snapped);
            if (sess->pending.len == 3) {
                editor_cad_sketch_add_arc(ed, buffer_id, sess->pending.items[0].x, sess->pending.items[0].y,
                                          sess->pending.items[1].x, sess->pending.items[1].y, sess->pending.items[2].x,
                                          sess->pending.items[2].y, true, sess->construction);
                array_clear(&sess->pending);
            }
            break;
    }
}

// The solver's verdict, always visible.
static void cadui_sketch_status(const CadSketchSession *sess, float x, float y, float w, float h) {
    const float font_size = ui_menu_font_size();
    const CadSketchDiagnosis *d = &sess->diagnosis;
    const char *tool_name = "select";
    switch (sess->tool) {
        case EDITOR_CAD_SKETCH_TOOL_SELECT: tool_name = "select"; break;
        case EDITOR_CAD_SKETCH_TOOL_POINT: tool_name = "point"; break;
        case EDITOR_CAD_SKETCH_TOOL_LINE: tool_name = "line"; break;
        case EDITOR_CAD_SKETCH_TOOL_RECTANGLE: tool_name = "rect"; break;
        case EDITOR_CAD_SKETCH_TOOL_CIRCLE: tool_name = "circle"; break;
        case EDITOR_CAD_SKETCH_TOOL_ARC: tool_name = "arc"; break;
    }
    char text[256];
    snprintf(text, sizeof(text), "%s  |  %s, %d dof  |  %zu profile(s)%s%s", tool_name,
             cad_sketch_status_name((int)d->status), d->degrees_of_freedom, sess->profiles.len,
             sess->construction ? "  |  construction" : "", sess->message.len == 0 ? "" : "  |  ");
    Str line = str_from_cstr(text);
    if (sess->message.len != 0) str_append(&line, str_view(&sess->message));
    const float band = font_size + 8.0f;
    gfx_draw_rectangle((int)x, (int)(y + h - band), (int)w, (int)band, cadui_hl("StatusLine"));
    GfxColor text_color = cadui_hl("Normal");
    if (d->status == CAD_SKETCH_CONFLICTING || d->status == CAD_SKETCH_NOT_CONVERGED) text_color = cadui_hl("Red");
    cadui_text(str_cstr(&line), x + 6.0f, y + h - band + 4.0f, font_size, text_color);
    str_free(&line);
}

void ui_cad_draw_sketch_pane(int buffer_id, CadSketchSession *sess, float x, float y, float w, float h, bool is_active) {
    EditorState *ed = g_ui_editor;
    editor_cad_sketch_resize_viewport(ed, buffer_id, (int)w, (int)h);
    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, cadui_hl("NormalBg"));

    // The first frame centres the view on whatever is already there -- only
    // the first, and only if there is something; the flag is set even when
    // there is nothing, so a first line does not yank the view.
    if (!sess->view_fitted && w > 0.0f && h > 0.0f) {
        if (sess->sketch.entities.len != 0) editor_cad_sketch_fit_view(ed, buffer_id);
        sess->view_fitted = true;
    }

    const float cx = x + w * 0.5f;
    const float cy = y + h * 0.5f;
    cadui_sketch_grid(sess, x, y, w, h, cx, cy);
    cadui_sketch_profiles(sess, x, y, w, h, cx, cy);
    cadui_sketch_geometry(sess, cx, cy);

    // --- Mouse -------------------------------------------------------------
    const GfxVector2 mouse = gfx_get_mouse_position();
    const bool over = is_active && mouse.x >= x && mouse.x < x + w && mouse.y >= y && mouse.y < y + h;
    if (over) {
        const CadVec2 world = cadui_sketch_from_screen(sess, mouse.x, mouse.y, cx, cy);
        const CadVec2 snapped = {cadui_sketch_snap(sess, world.x), cadui_sketch_snap(sess, world.y)};
        // A pick radius in sketch units that is a constant number of pixels.
        const double pick_radius = 8.0 / sess->pixels_per_unit;
        if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
            cadui_sketch_click(ed, buffer_id, sess, world, snapped, pick_radius);
        }
        if (sess->dragging >= 0 && gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
            editor_cad_sketch_drag_point(ed, buffer_id, sess->dragging, snapped.x, snapped.y);
        }
        // Middle-drag pans.
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_MIDDLE)) {
            if (g_cadui_panning) {
                sess->view_centre.x -= (double)(mouse.x - g_cadui_last_pan.x) / sess->pixels_per_unit;
                sess->view_centre.y += (double)(mouse.y - g_cadui_last_pan.y) / sess->pixels_per_unit;
            }
            g_cadui_last_pan = mouse;
            g_cadui_panning = true;
        } else {
            g_cadui_panning = false;
        }
    }
    if (!gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) sess->dragging = CAD_NO_SKETCH_ID;

    cadui_sketch_status(sess, x, y, w, h);
}
