// Image editor pane drawing and mouse. See ui_imgedit.h.

#include "ui_imgedit.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/str.h"
#include "editor_bridge.h"
#include "editor_image.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "image_procgen.h"
#include "ui_click.h"
#include "ui_globals.h"
#include "ui_parse.h"
#include "ui_text.h"
#include "ui_textures.h"

ImageEditorPanDrag g_imgedit_pan_drag;

#define IMGEDIT_PI 3.14159265358979323846f

static GfxColor imgedit_hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }

// std::max / std::min with their operand order (the first argument wins a tie).
static float imgedit_maxf(float a, float b) { return (a < b) ? b : a; }
static float imgedit_minf(float a, float b) { return (b < a) ? b : a; }
// std::clamp(v, lo, hi).
static float imgedit_clampf(float v, float lo, float hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }

static const GfxColor kImgEditWhite = GFX_WHITE_INIT;

const char *ui_imgedit_tool_name(ImageEditorTool tool) {
    switch (tool) {
        case IMAGE_TOOL_PENCIL: return "Pencil";
        case IMAGE_TOOL_ERASER: return "Eraser";
        case IMAGE_TOOL_LINE: return "Line";
        case IMAGE_TOOL_RECTANGLE: return "Rectangle";
        case IMAGE_TOOL_ELLIPSE: return "Ellipse";
        case IMAGE_TOOL_BUCKET: return "Fill";
        case IMAGE_TOOL_EYEDROPPER: return "Eyedropper";
        case IMAGE_TOOL_PAN: return "Pan";
        case IMAGE_TOOL_SELECT_RECT: return "Rectangle Select";
        case IMAGE_TOOL_SELECT_ELLIPSE: return "Ellipse Select";
        case IMAGE_TOOL_LASSO: return "Lasso";
        case IMAGE_TOOL_MOVE: return "Move";
    }
    return "";
}

// A dashed line between two screen points -- the "marching ants" look for a
// selection outline, without an actual marching-ants animation (no
// time-based dash phase).
static void imgedit_dashed_segment(GfxVector2 a, GfxVector2 b, GfxColor color) {
    const float kDash = 6.0f, kGap = 4.0f;
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.001f) return;
    const float ux = dx / len, uy = dy / len;
    float pos = 0.0f;
    bool draw = true;
    while (pos < len) {
        const float seg = imgedit_minf(draw ? kDash : kGap, len - pos);
        if (draw) {
            gfx_draw_line_ex((GfxVector2){a.x + ux * pos, a.y + uy * pos}, (GfxVector2){a.x + ux * (pos + seg), a.y + uy * (pos + seg)}, 1.5f,
                             color);
        }
        pos += seg;
        draw = !draw;
    }
}

// A dashed outline through `n` screen points, optionally closing back to the first.
static void imgedit_dashed_path(const GfxVector2 *points, size_t n, bool closed, GfxColor color) {
    if (n < 2) return;
    for (size_t i = 0; i + 1 < n; i++) imgedit_dashed_segment(points[i], points[i + 1], color);
    if (closed) imgedit_dashed_segment(points[n - 1], points[0], color);
}

static void imgedit_dashed_box(GfxVector2 p0, GfxVector2 p1, GfxColor color) {
    const GfxVector2 pts[4] = {p0, {p1.x, p0.y}, p1, {p0.x, p1.y}};
    imgedit_dashed_path(pts, 4, true, color);
}

static void imgedit_dashed_ellipse(GfxVector2 p0, GfxVector2 p1, GfxColor color) {
    const GfxVector2 center = {(p0.x + p1.x) / 2.0f, (p0.y + p1.y) / 2.0f};
    const float rx = fabsf(p1.x - p0.x) / 2.0f, ry = fabsf(p1.y - p0.y) / 2.0f;
    enum { kEllipseSegs = 40 };
    GfxVector2 pts[kEllipseSegs];
    for (int i = 0; i < kEllipseSegs; i++) {
        const float t = (float)i / (float)kEllipseSegs * (2.0f * IMGEDIT_PI);
        pts[i] = (GfxVector2){center.x + rx * cosf(t), center.y + ry * sinf(t)};
    }
    imgedit_dashed_path(pts, kEllipseSegs, true, color);
}

static GfxColor imgedit_color(RgbaColor c) {
    GfxColor g;
    g.r = c.r;
    g.g = c.g;
    g.b = c.b;
    g.a = c.a;
    return g;
}

// ---- Prompts (each lookup happens in the callback: they fire on a later frame) ----

// The prompt's text as a NUL-terminated copy (the checked parses want one).
static Str imgedit_text(StrView text) { return str_from(text); }

static bool imgedit_parse_float(StrView text, float *out) {
    Str s = imgedit_text(text);
    const bool ok = ui_parse_float(str_cstr(&s), out);
    str_free(&s);
    return ok;
}

static bool imgedit_parse_int(StrView text, int *out) {
    Str s = imgedit_text(text);
    const bool ok = ui_parse_int(str_cstr(&s), out);
    str_free(&s);
    return ok;
}

static bool imgedit_parse_long(StrView text, long *out) {
    Str s = imgedit_text(text);
    const bool ok = ui_parse_long(str_cstr(&s), out);
    str_free(&s);
    return ok;
}

static void imgedit_prompt(const char *title, const char *default_text, void (*fn)(void *ctx, StrView text), const void *ctx, size_t size) {
    void *copy = malloc(size ? size : 1);
    if (!copy) abort();
    if (size) memcpy(copy, ctx, size);
    const EditorPromptCallback cb = {fn, copy, free};
    editor_prompt_begin_native(g_ui_editor, title, default_text, cb);
}

typedef enum ImgEditFill {
    IMGEDIT_FILL_LINEAR,
    IMGEDIT_FILL_RADIAL,
    IMGEDIT_FILL_NOISE,
    IMGEDIT_FILL_WOOD,
    IMGEDIT_FILL_WOOD_TURNED,
    IMGEDIT_FILL_CHECKER,
    IMGEDIT_FILL_MARBLE,
} ImgEditFill;

// Fills the session's full canvas with a procedural texture between its
// primary and secondary colours and applies it to the active layer.
static void imgedit_apply_fill(int buffer_id, ImgEditFill fill, float p1, float p2, uint32_t seed, int squares) {
    ImageEditorSession *s = editor_imgedit_find(g_ui_editor, buffer_id);
    if (!s) return;
    const ProcgenRgba8 ca = {s->primary_color.r, s->primary_color.g, s->primary_color.b, s->primary_color.a};
    const ProcgenRgba8 cb = {s->secondary_color.r, s->secondary_color.g, s->secondary_color.b, s->secondary_color.a};
    unsigned char *pixels = NULL;
    size_t len = 0;
    const int w = s->width, h = s->height;
    if (w > 0 && h > 0) {
        len = (size_t)w * (size_t)h * 4;
        pixels = calloc(len, 1);
        if (!pixels) abort();
        switch (fill) {
            case IMGEDIT_FILL_LINEAR: procgen_fill_linear_gradient(pixels, w, h, ca, cb, p1); break;
            case IMGEDIT_FILL_RADIAL: procgen_fill_radial_gradient(pixels, w, h, ca, cb); break;
            case IMGEDIT_FILL_NOISE: procgen_fill_noise(pixels, w, h, ca, cb, p1, 4, seed); break;
            case IMGEDIT_FILL_WOOD: procgen_fill_wood(pixels, w, h, ca, cb, p1, p2, 0); break;
            case IMGEDIT_FILL_WOOD_TURNED: procgen_fill_wood_turned(pixels, w, h, ca, cb, p1, p2, 0); break;
            case IMGEDIT_FILL_CHECKER: procgen_fill_checkerboard(pixels, w, h, ca, cb, squares, squares); break;
            case IMGEDIT_FILL_MARBLE: procgen_fill_marble(pixels, w, h, ca, cb, p1, p2, 0); break;
        }
    }
    editor_imgedit_apply_pixels_by_id(g_ui_editor, buffer_id, -1, pixels, len);
    free(pixels);
}

typedef struct ImgEditPromptCtx {
    int pane_id, buffer_id;
    ImgEditFill fill;
    float first;  // the first answer of a two-prompt fill
} ImgEditPromptCtx;

static void imgedit_save_as_done(void *ctx, StrView path) {
    (void)ctx;
    if (path.len == 0) return;
    Str p = imgedit_text(path);
    editor_save_file(g_ui_editor, str_cstr(&p));
    str_free(&p);
}

static void imgedit_linear_done(void *ctx, StrView text) {
    const ImgEditPromptCtx *c = ctx;
    float angle = 0.0f;
    if (!imgedit_parse_float(text, &angle)) return;
    imgedit_apply_fill(c->buffer_id, IMGEDIT_FILL_LINEAR, angle, 0.0f, 0, 0);
}

static void imgedit_checker_done(void *ctx, StrView text) {
    const ImgEditPromptCtx *c = ctx;
    int squares = 8;
    if (!imgedit_parse_int(text, &squares)) return;
    imgedit_apply_fill(c->buffer_id, IMGEDIT_FILL_CHECKER, 0.0f, 0.0f, 0, squares);
}

static void imgedit_blur_done(void *ctx, StrView text) {
    const ImgEditPromptCtx *c = ctx;
    int radius = 2;
    if (!imgedit_parse_int(text, &radius)) return;
    editor_imgedit_blur_layer_by_id(g_ui_editor, c->buffer_id, -1, radius);
}

// The second answer of a two-prompt fill (noise's seed, or a float).
static void imgedit_second_done(void *ctx, StrView text) {
    const ImgEditPromptCtx *c = ctx;
    if (c->fill == IMGEDIT_FILL_NOISE) {
        long seed_value = 0;
        if (!imgedit_parse_long(text, &seed_value)) return;
        imgedit_apply_fill(c->buffer_id, IMGEDIT_FILL_NOISE, c->first, 0.0f, (uint32_t)seed_value, 0);
        return;
    }
    float second = 0.0f;
    if (!imgedit_parse_float(text, &second)) return;
    imgedit_apply_fill(c->buffer_id, c->fill, c->first, second, 0, 0);
}

static void imgedit_first_done(void *ctx, StrView text) {
    ImgEditPromptCtx next = *(const ImgEditPromptCtx *)ctx;
    if (!imgedit_parse_float(text, &next.first)) return;
    editor_pane_focus(g_ui_editor, next.pane_id);
    switch (next.fill) {
        case IMGEDIT_FILL_NOISE: imgedit_prompt("Seed (any integer)", "0", imgedit_second_done, &next, sizeof next); break;
        case IMGEDIT_FILL_WOOD: imgedit_prompt("Warp (grain waviness)", "6.0", imgedit_second_done, &next, sizeof next); break;
        case IMGEDIT_FILL_WOOD_TURNED: imgedit_prompt("Warp (streak waviness)", "3.0", imgedit_second_done, &next, sizeof next); break;
        case IMGEDIT_FILL_MARBLE: imgedit_prompt("Turbulence", "6.0", imgedit_second_done, &next, sizeof next); break;
        default: break;
    }
}

typedef struct ImgEditRenameCtx {
    int buffer_id, layer;
} ImgEditRenameCtx;

static void imgedit_rename_done(void *ctx, StrView text) {
    const ImgEditRenameCtx *c = ctx;
    if (text.len == 0) return;
    ImageEditorSession *s2 = editor_imgedit_find(g_ui_editor, c->buffer_id);
    if (s2 && c->layer >= 0 && c->layer < (int)s2->layers.len) str_set(&s2->layers.items[c->layer].name, text);
}

// ---- Menu and button actions --------------------------------------------

typedef enum ImgEditAct {
    IMGEDIT_ACT_SAVE,
    IMGEDIT_ACT_SAVE_AS,
    IMGEDIT_ACT_CLOSE,
    IMGEDIT_ACT_UNDO,
    IMGEDIT_ACT_REDO,
    IMGEDIT_ACT_DESELECT,
    IMGEDIT_ACT_NEW_LAYER,
    IMGEDIT_ACT_DUPLICATE_LAYER,
    IMGEDIT_ACT_DELETE_LAYER,
    IMGEDIT_ACT_LAYER_UP,
    IMGEDIT_ACT_LAYER_DOWN,
    IMGEDIT_ACT_ZOOM_IN,
    IMGEDIT_ACT_ZOOM_OUT,
    IMGEDIT_ACT_ZOOM_FIT,
    IMGEDIT_ACT_GRID,
    IMGEDIT_ACT_GRADIENT_LINEAR,
    IMGEDIT_ACT_GRADIENT_RADIAL,
    IMGEDIT_ACT_NOISE,
    IMGEDIT_ACT_WOOD,
    IMGEDIT_ACT_WOOD_TURNED,
    IMGEDIT_ACT_CHECKER,
    IMGEDIT_ACT_MARBLE,
    IMGEDIT_ACT_BLUR,
    IMGEDIT_ACT_BRUSH_SMALLER,
    IMGEDIT_ACT_BRUSH_LARGER,
} ImgEditAct;

typedef struct ImgEditActCtx {
    int pane_id, buffer_id;
    ImgEditAct act;
    bool from_dropdown;  // a dropdown item also closes the dropdown
} ImgEditActCtx;

static void imgedit_two_prompt(int pane_id, int buffer_id, ImgEditFill fill, const char *title, const char *def) {
    editor_pane_focus(g_ui_editor, pane_id);
    const ImgEditPromptCtx c = {pane_id, buffer_id, fill, 0.0f};
    imgedit_prompt(title, def, imgedit_first_done, &c, sizeof c);
}

static void imgedit_do(int pane_id, int buffer_id, ImgEditAct act) {
    EditorState *ed = g_ui_editor;
    ImageEditorSession *s;
    switch (act) {
        case IMGEDIT_ACT_SAVE: {
            editor_pane_focus(ed, pane_id);
            Str name = STR_INIT;
            editor_buffer_filename(ed, buffer_id, &name);
            editor_save_file(ed, str_cstr(&name));
            str_free(&name);
            break;
        }
        case IMGEDIT_ACT_SAVE_AS: {
            editor_pane_focus(ed, pane_id);
            Str current = STR_INIT;
            editor_buffer_filename(ed, buffer_id, &current);
            imgedit_prompt("Save image as", str_cstr(&current), imgedit_save_as_done, NULL, 0);
            str_free(&current);
            break;
        }
        case IMGEDIT_ACT_CLOSE:
            editor_pane_focus(ed, pane_id);
            editor_imgedit_exit(ed);
            break;
        case IMGEDIT_ACT_UNDO: editor_imgedit_undo_by_id(ed, buffer_id); break;
        case IMGEDIT_ACT_REDO: editor_imgedit_redo_by_id(ed, buffer_id); break;
        case IMGEDIT_ACT_DESELECT:
            if ((s = editor_imgedit_find(ed, buffer_id)) != NULL) s->selection.kind = IMAGE_SELECTION_NONE;
            break;
        case IMGEDIT_ACT_NEW_LAYER: editor_imgedit_add_layer_by_id(ed, buffer_id); break;
        case IMGEDIT_ACT_DUPLICATE_LAYER: editor_imgedit_duplicate_layer_by_id(ed, buffer_id); break;
        case IMGEDIT_ACT_DELETE_LAYER: editor_imgedit_delete_layer_by_id(ed, buffer_id); break;
        case IMGEDIT_ACT_LAYER_UP: editor_imgedit_move_layer_by_id(ed, buffer_id, 1); break;
        case IMGEDIT_ACT_LAYER_DOWN: editor_imgedit_move_layer_by_id(ed, buffer_id, -1); break;
        case IMGEDIT_ACT_ZOOM_IN:
            if ((s = editor_imgedit_find(ed, buffer_id)) != NULL) editor_imgedit_zoom(s, s->zoom * 1.25f);
            break;
        case IMGEDIT_ACT_ZOOM_OUT:
            if ((s = editor_imgedit_find(ed, buffer_id)) != NULL) editor_imgedit_zoom(s, s->zoom / 1.25f);
            break;
        case IMGEDIT_ACT_ZOOM_FIT:
            s = editor_imgedit_find(ed, buffer_id);
            if (!s || s->width <= 0 || s->height <= 0 || s->viewport_w <= 0 || s->viewport_h <= 0) break;
            s->zoom = imgedit_minf((float)s->viewport_w / (float)s->width, (float)s->viewport_h / (float)s->height);
            s->pan_x = 0;
            s->pan_y = 0;
            break;
        case IMGEDIT_ACT_GRID:
            if ((s = editor_imgedit_find(ed, buffer_id)) != NULL) s->show_grid = !s->show_grid;
            break;
        case IMGEDIT_ACT_GRADIENT_LINEAR: {
            editor_pane_focus(ed, pane_id);
            const ImgEditPromptCtx c = {pane_id, buffer_id, IMGEDIT_FILL_LINEAR, 0.0f};
            imgedit_prompt("Angle in degrees (0 = left-to-right)", "0", imgedit_linear_done, &c, sizeof c);
            break;
        }
        case IMGEDIT_ACT_GRADIENT_RADIAL: imgedit_apply_fill(buffer_id, IMGEDIT_FILL_RADIAL, 0.0f, 0.0f, 0, 0); break;
        case IMGEDIT_ACT_NOISE:
            imgedit_two_prompt(pane_id, buffer_id, IMGEDIT_FILL_NOISE, "Noise scale (higher = finer grain)", "0.05");
            break;
        case IMGEDIT_ACT_WOOD:
            imgedit_two_prompt(pane_id, buffer_id, IMGEDIT_FILL_WOOD, "Ring scale (higher = tighter rings)", "0.3");
            break;
        case IMGEDIT_ACT_WOOD_TURNED:
            imgedit_two_prompt(pane_id, buffer_id, IMGEDIT_FILL_WOOD_TURNED, "Ring scale (higher = more streaks)", "4.0");
            break;
        case IMGEDIT_ACT_CHECKER: {
            editor_pane_focus(ed, pane_id);
            const ImgEditPromptCtx c = {pane_id, buffer_id, IMGEDIT_FILL_CHECKER, 0.0f};
            imgedit_prompt("Squares per side", "8", imgedit_checker_done, &c, sizeof c);
            break;
        }
        case IMGEDIT_ACT_MARBLE: imgedit_two_prompt(pane_id, buffer_id, IMGEDIT_FILL_MARBLE, "Vein scale", "0.03"); break;
        case IMGEDIT_ACT_BLUR: {
            editor_pane_focus(ed, pane_id);
            const ImgEditPromptCtx c = {pane_id, buffer_id, IMGEDIT_FILL_LINEAR, 0.0f};
            imgedit_prompt("Blur radius (pixels)", "2", imgedit_blur_done, &c, sizeof c);
            break;
        }
        case IMGEDIT_ACT_BRUSH_SMALLER:
            if ((s = editor_imgedit_find(ed, buffer_id)) != NULL) s->brush_size = (1 < s->brush_size - 1) ? s->brush_size - 1 : 1;
            break;
        case IMGEDIT_ACT_BRUSH_LARGER:
            if ((s = editor_imgedit_find(ed, buffer_id)) != NULL) s->brush_size = (s->brush_size + 1 < 64) ? s->brush_size + 1 : 64;
            break;
    }
}

static void imgedit_run_act(void *ctx) {
    const ImgEditActCtx *c = ctx;
    imgedit_do(c->pane_id, c->buffer_id, c->act);
    if (c->from_dropdown) g_imgedit_dropdown_open = -1;
}

static void imgedit_register_act(GfxRectangle r, int pane_id, int buffer_id, ImgEditAct act, bool from_dropdown) {
    const ImgEditActCtx c = {pane_id, buffer_id, act, from_dropdown};
    ui_click_register(r, ui_action_with_data(imgedit_run_act, &c, sizeof c));
}

typedef struct ImgEditMenuItem {
    const char *label;
    ImgEditAct act;
} ImgEditMenuItem;

typedef struct ImgEditMenu {
    const char *label;
    const ImgEditMenuItem *items;
    size_t count;
} ImgEditMenu;

static const ImgEditMenuItem kFileItems[] = {
    {"Save", IMGEDIT_ACT_SAVE}, {"Save As...", IMGEDIT_ACT_SAVE_AS}, {"Close editor", IMGEDIT_ACT_CLOSE}};
static const ImgEditMenuItem kEditItems[] = {{"Undo", IMGEDIT_ACT_UNDO}, {"Redo", IMGEDIT_ACT_REDO}, {"Deselect", IMGEDIT_ACT_DESELECT}};
static const ImgEditMenuItem kLayerItems[] = {{"New Layer", IMGEDIT_ACT_NEW_LAYER},
                                              {"Duplicate Layer", IMGEDIT_ACT_DUPLICATE_LAYER},
                                              {"Delete Layer", IMGEDIT_ACT_DELETE_LAYER},
                                              {"Move Up", IMGEDIT_ACT_LAYER_UP},
                                              {"Move Down", IMGEDIT_ACT_LAYER_DOWN}};
static const ImgEditMenuItem kViewItems[] = {
    {"Zoom In", IMGEDIT_ACT_ZOOM_IN}, {"Zoom Out", IMGEDIT_ACT_ZOOM_OUT}, {"Zoom to Fit", IMGEDIT_ACT_ZOOM_FIT}, {"Toggle Grid", IMGEDIT_ACT_GRID}};
// CHESS_SET_BENCHMARK_PLAN.md Phase 4's by-hand UI: procedural fills built
// on image_procgen.h, applied through the same image-editor methods the
// image.* RPC surface uses (one implementation, two entry points). Colors
// come from the primary/secondary swatches; numeric params are gathered
// via chained native prompts with the checked parses of ui_parse.h.
static const ImgEditMenuItem kTextureItems[] = {
    {"Fill Gradient (Linear)...", IMGEDIT_ACT_GRADIENT_LINEAR},
    {"Fill Gradient (Radial)", IMGEDIT_ACT_GRADIENT_RADIAL},
    {"Fill Noise...", IMGEDIT_ACT_NOISE},
    {"Fill Wood...", IMGEDIT_ACT_WOOD},
    {"Fill Wood (Turned)...", IMGEDIT_ACT_WOOD_TURNED},
    {"Fill Checkerboard...", IMGEDIT_ACT_CHECKER},
    {"Fill Marble...", IMGEDIT_ACT_MARBLE},
    {"Blur...", IMGEDIT_ACT_BLUR},
};

static void imgedit_toggle_dropdown(void *ctx) {
    const int idx = (int)(intptr_t)ctx;
    g_imgedit_dropdown_open = g_imgedit_dropdown_open == idx ? -1 : idx;
}

typedef struct ImgEditColorCtx {
    int buffer_id;
    RgbaColor color;
} ImgEditColorCtx;

static void imgedit_set_primary(void *ctx) {
    const ImgEditColorCtx *c = ctx;
    ImageEditorSession *s = editor_imgedit_find(g_ui_editor, c->buffer_id);
    if (s) s->primary_color = c->color;
}

typedef struct ImgEditLayerCtx {
    int buffer_id, layer;
    float name_x, name_w;  // the opacity track
} ImgEditLayerCtx;

static void imgedit_toggle_visible(void *ctx) {
    const ImgEditLayerCtx *c = ctx;
    ImageEditorSession *s = editor_imgedit_find(g_ui_editor, c->buffer_id);
    if (s && c->layer >= 0 && c->layer < (int)s->layers.len) {
        editor_imgedit_push_undo_by_id(g_ui_editor, c->buffer_id);
        s->layers.items[c->layer].visible = !s->layers.items[c->layer].visible;
        editor_imgedit_mark_modified(g_ui_editor, s);
    }
}

static void imgedit_layer_name_click(void *ctx) {
    const ImgEditLayerCtx *c = ctx;
    ImageEditorSession *s = editor_imgedit_find(g_ui_editor, c->buffer_id);
    if (!s) return;
    if (s->active_layer == c->layer) {
        Str current = STR_INIT;
        if (c->layer >= 0 && c->layer < (int)s->layers.len) str_set(&current, str_view(&s->layers.items[c->layer].name));
        const ImgEditRenameCtx r = {c->buffer_id, c->layer};
        imgedit_prompt("Rename layer", str_cstr(&current), imgedit_rename_done, &r, sizeof r);
        str_free(&current);
    } else {
        s->active_layer = c->layer;
    }
}

static void imgedit_layer_opacity(void *ctx) {
    const ImgEditLayerCtx *c = ctx;
    const float mx2 = gfx_get_mouse_position().x;
    const float frac = c->name_w > 0.0f ? imgedit_clampf((mx2 - c->name_x) / c->name_w, 0.0f, 1.0f) : 1.0f;
    ImageEditorSession *s = editor_imgedit_find(g_ui_editor, c->buffer_id);
    if (s && c->layer >= 0 && c->layer < (int)s->layers.len) {
        ImageEditorLayer *layer = &s->layers.items[c->layer];
        if (layer->opacity == frac) return;
        editor_imgedit_push_undo_by_id(g_ui_editor, c->buffer_id);
        layer->opacity = frac;
        editor_imgedit_mark_modified(g_ui_editor, s);
    }
}

static void imgedit_layer_activate(void *ctx) {
    const ImgEditLayerCtx *c = ctx;
    ImageEditorSession *s = editor_imgedit_find(g_ui_editor, c->buffer_id);
    if (s) s->active_layer = c->layer;
}

typedef struct ImgEditToolCtx {
    int buffer_id;
    ImageEditorTool tool;
} ImgEditToolCtx;

static void imgedit_set_tool(void *ctx) {
    const ImgEditToolCtx *c = ctx;
    ImageEditorSession *s = editor_imgedit_find(g_ui_editor, c->buffer_id);
    if (s) s->tool = c->tool;
}

// Opens (or, when it is already open on that swatch, closes) the colour
// picker for the swatch in ctx (0 = primary, 1 = secondary).
static void imgedit_toggle_picker(void *ctx) {
    const int target = (int)(intptr_t)ctx;
    if (g_imgedit_picker_open && g_imgedit_picker_target == target) {
        g_imgedit_picker_open = false;
    } else {
        g_imgedit_picker_open = true;
        g_imgedit_picker_target = target;
    }
}

static void imgedit_close_picker(void *ctx) {
    (void)ctx;
    g_imgedit_picker_open = false;
}

typedef struct ImgEditPickCtx {
    int buffer_id, target;
    GfxRectangle rect;
    GfxVector3 hsv;
} ImgEditPickCtx;

static void imgedit_store_pick(int buffer_id, int target, GfxColor c) {
    ImageEditorSession *sptr = editor_imgedit_find(g_ui_editor, buffer_id);
    if (!sptr) return;
    RgbaColor rc;
    rc.r = c.r;
    rc.g = c.g;
    rc.b = c.b;
    rc.a = 255;
    if (target == 0) sptr->primary_color = rc;
    else sptr->secondary_color = rc;
    editor_imgedit_remember_color(sptr, rc);
}

static void imgedit_pick_sv(void *ctx) {
    const ImgEditPickCtx *c = ctx;
    const GfxVector2 m = gfx_get_mouse_position();
    const float s = imgedit_clampf((m.x - c->rect.x) / c->rect.width, 0.0f, 1.0f);
    const float v = imgedit_clampf(1.0f - (m.y - c->rect.y) / c->rect.height, 0.0f, 1.0f);
    imgedit_store_pick(c->buffer_id, c->target, gfx_color_from_hsv(c->hsv.x, s, v));
}

static void imgedit_pick_hue(void *ctx) {
    const ImgEditPickCtx *c = ctx;
    const float mx2 = gfx_get_mouse_position().x;
    const float hh = imgedit_clampf((mx2 - c->rect.x) / c->rect.width, 0.0f, 1.0f) * 360.0f;
    imgedit_store_pick(c->buffer_id, c->target, gfx_color_from_hsv(hh, c->hsv.y, c->hsv.z));
}

// ---- The pane ------------------------------------------------------------

static void imgedit_set_tooltip(const char *text, GfxRectangle anchor) {
    str_set(&g_pane_control_tooltip_text, sv_from_cstr(text));
    g_pane_control_tooltip_anchor = anchor;
}

static void imgedit_draw_layers(int buffer_id, ImageEditorSession *sess, GfxRectangle sidebar, float font_size) {
    gfx_draw_rectangle_rec(sidebar, imgedit_hl("MenuBar"));
    gfx_draw_line_ex((GfxVector2){sidebar.x, sidebar.y}, (GfxVector2){sidebar.x, sidebar.y + sidebar.height}, 1.0f, imgedit_hl("Border"));
    float ly = sidebar.y + 8.0f;
    gfx_draw_text_ex(g_font, "Layers", (GfxVector2){sidebar.x + 10.0f, ly}, font_size, 0, imgedit_hl("Normal"));
    ly += font_size + 8.0f;
    {
        float lbx = sidebar.x + 10.0f;
        const float lbw = (sidebar.width - 20.0f - 4.0f * 4.0f) / 5.0f;
        static const struct {
            const char *label;
            const char *name;
            ImgEditAct act;
        } kOps[] = {
            {"+", "New layer", IMGEDIT_ACT_NEW_LAYER},     {"++", "Duplicate layer", IMGEDIT_ACT_DUPLICATE_LAYER},
            {"-", "Delete layer", IMGEDIT_ACT_DELETE_LAYER}, {"^", "Move layer up", IMGEDIT_ACT_LAYER_UP},
            {"v", "Move layer down", IMGEDIT_ACT_LAYER_DOWN},
        };
        const GfxVector2 mouse = gfx_get_mouse_position();
        for (size_t k = 0; k < sizeof kOps / sizeof kOps[0]; k++) {
            const GfxRectangle rect = {lbx, ly, lbw, 22.0f};
            const bool hovered = gfx_check_collision_point_rec(mouse, rect);
            gfx_draw_rectangle_rounded(rect, 0.25f, 6, hovered ? imgedit_hl("CursorLine") : imgedit_hl("Picker"));
            const GfxVector2 ts = gfx_measure_text_ex(g_font, kOps[k].label, font_size * 0.85f, 0);
            gfx_draw_text_ex(g_font, kOps[k].label,
                             (GfxVector2){rect.x + (rect.width - ts.x) / 2.0f, rect.y + (rect.height - font_size * 0.85f) / 2.0f},
                             font_size * 0.85f, 0, imgedit_hl("Normal"));
            if (hovered) imgedit_set_tooltip(kOps[k].name, rect);
            imgedit_register_act(rect, -1, buffer_id, kOps[k].act, false);
            lbx += lbw + 4.0f;
        }
        ly += 22.0f + 10.0f;
    }
    const float row_h = 34.0f;
    const GfxRectangle list_rect = {sidebar.x, ly, sidebar.width, imgedit_maxf(0.0f, sidebar.y + sidebar.height - ly)};
    gfx_begin_scissor_mode((int)list_rect.x, (int)list_rect.y, (int)list_rect.width, (int)list_rect.height);
    float ry = ly;
    Str name = STR_INIT;
    for (int li = (int)sess->layers.len - 1; li >= 0; li--) {
        const ImageEditorLayer *layer = &sess->layers.items[li];
        const GfxRectangle row = {sidebar.x, ry, sidebar.width, row_h};
        const bool active_layer = li == sess->active_layer;
        if (active_layer) gfx_draw_rectangle_rec(row, imgedit_hl("AccentTint"));
        const GfxRectangle vis_rect = {row.x + 6.0f, row.y + (row_h - 18.0f) / 2.0f, 18.0f, 18.0f};
        gfx_draw_rectangle_lines_ex(vis_rect, 1.2f, imgedit_hl("MutedFg"));
        if (layer->visible) {
            gfx_draw_line_ex((GfxVector2){vis_rect.x + 2.0f, vis_rect.y + 9.0f}, (GfxVector2){vis_rect.x + 16.0f, vis_rect.y + 9.0f}, 1.5f,
                             imgedit_hl("Green"));
        }
        const float name_x = vis_rect.x + vis_rect.width + 8.0f;
        const float name_w = imgedit_maxf(0.0f, sidebar.width - (name_x - sidebar.x) - 8.0f);
        const ImgEditLayerCtx lc = {buffer_id, li, name_x, name_w};
        ui_click_register(vis_rect, ui_action_with_data(imgedit_toggle_visible, &lc, sizeof lc));
        str_set(&name, str_view(&layer->name));
        while (name.len > 0 && gfx_measure_text_ex(g_font, str_cstr(&name), font_size * 0.9f, 0).x > name_w) str_truncate(&name, name.len - 1);
        gfx_draw_text_ex(g_font, str_cstr(&name), (GfxVector2){name_x, row.y + 4.0f}, font_size * 0.9f, 0,
                         active_layer ? imgedit_hl("Accent") : imgedit_hl("Normal"));
        const GfxRectangle name_rect = {name_x, row.y, name_w, row_h * 0.6f};
        ui_click_register(name_rect, ui_action_with_data(imgedit_layer_name_click, &lc, sizeof lc));
        const float op_y = row.y + row_h * 0.6f;
        const GfxRectangle op_track = {name_x, op_y, name_w, 6.0f};
        gfx_draw_rectangle_rec(op_track, imgedit_hl("CursorLine"));
        const GfxRectangle op_fill = {name_x, op_y, name_w * layer->opacity, 6.0f};
        gfx_draw_rectangle_rec(op_fill, imgedit_hl("Accent"));
        ui_click_register(op_track, ui_action_with_data(imgedit_layer_opacity, &lc, sizeof lc));
        ui_click_register(row, ui_action_with_data(imgedit_layer_activate, &lc, sizeof lc));
        gfx_draw_line_ex((GfxVector2){row.x, row.y + row_h}, (GfxVector2){row.x + row.width, row.y + row_h}, 1.0f, imgedit_hl("Border"));
        ry += row_h;
    }
    str_free(&name);
    gfx_end_scissor_mode();
}

// The left tool palette (a vertical icon grid, Photoshop/GIMP-style: icons
// over letters so the tool is recognizable without reading) with the
// primary/secondary swatches anchored to its bottom edge. Icons come from
// the icon font through ui_draw_text -- g_font has no glyph at these
// codepoints.
static void imgedit_draw_tools(int buffer_id, const ImageEditorSession *sess, GfxRectangle tool_sidebar, float font_size) {
    gfx_draw_rectangle_rec(tool_sidebar, imgedit_hl("MenuBar"));
    gfx_draw_line_ex((GfxVector2){tool_sidebar.x + tool_sidebar.width, tool_sidebar.y},
                     (GfxVector2){tool_sidebar.x + tool_sidebar.width, tool_sidebar.y + tool_sidebar.height}, 1.0f, imgedit_hl("Border"));
    // Two columns, in reading order -- row 0 is Pencil/Eraser, row 1
    // Line/Rectangle, etc. -- so 12 tools fit in half the vertical space.
    static const struct {
        ImageEditorTool tool;
        int icon_codepoint;
    } kTools[] = {
        {IMAGE_TOOL_PENCIL, 0xf040},          // nf-fa-pencil
        {IMAGE_TOOL_ERASER, 0xf12d},          // nf-fa-eraser
        {IMAGE_TOOL_LINE, '/'},               // plain ASCII slash -- no FA4 glyph reads as "diagonal line" better
        {IMAGE_TOOL_RECTANGLE, 0xf096},       // nf-fa-square_o
        {IMAGE_TOOL_ELLIPSE, 0xf10c},         // nf-fa-circle_o
        {IMAGE_TOOL_BUCKET, 0xf043},          // nf-fa-tint
        {IMAGE_TOOL_EYEDROPPER, 0xf1fb},      // nf-fa-eyedropper
        {IMAGE_TOOL_PAN, 0xf256},             // nf-fa-hand_paper_o
        {IMAGE_TOOL_SELECT_RECT, 0xf125},     // nf-fa-crop
        {IMAGE_TOOL_SELECT_ELLIPSE, 0xf192},  // nf-fa-dot_circle_o
        {IMAGE_TOOL_LASSO, 0xf0d0},           // nf-fa-magic
        {IMAGE_TOOL_MOVE, 0xf047},            // nf-fa-arrows
    };
    enum { kCols = 2 };
    const float kGap = 4.0f;
    const float bs = (tool_sidebar.width - kGap * (kCols + 1)) / (float)kCols;
    const float grid_x = tool_sidebar.x + kGap;
    const float grid_y = tool_sidebar.y + 6.0f;
    const float icon_size = font_size * 1.15f;
    const GfxVector2 mouse = gfx_get_mouse_position();
    gfx_begin_scissor_mode((int)tool_sidebar.x, (int)tool_sidebar.y, (int)tool_sidebar.width, (int)tool_sidebar.height);
    for (int idx = 0; idx < (int)(sizeof kTools / sizeof kTools[0]); idx++) {
        const int col = idx % kCols, row = idx / kCols;
        const GfxRectangle rect = {grid_x + (float)col * (bs + kGap), grid_y + (float)row * (bs + kGap), bs, bs};
        const bool active = sess->tool == kTools[idx].tool;
        const bool hovered = gfx_check_collision_point_rec(mouse, rect);
        if (active) gfx_draw_rectangle_rounded(rect, 0.25f, 6, imgedit_hl("AccentTint"));
        else if (hovered) gfx_draw_rectangle_rounded(rect, 0.25f, 6, imgedit_hl("Picker"));
        char glyph[5];
        const size_t n = utf8_encode((uint32_t)kTools[idx].icon_codepoint, glyph);
        const StrView gv = sv_make(glyph, n);
        const float gw = ui_measure_text(gv, icon_size);
        ui_draw_text(gv, (GfxVector2){rect.x + (rect.width - gw) / 2.0f, rect.y + (rect.height - icon_size) / 2.0f}, icon_size,
                     active ? imgedit_hl("Accent") : imgedit_hl("Normal"), false);
        if (hovered) imgedit_set_tooltip(ui_imgedit_tool_name(kTools[idx].tool), rect);
        const ImgEditToolCtx tc = {buffer_id, kTools[idx].tool};
        ui_click_register(rect, ui_action_with_data(imgedit_set_tool, &tc, sizeof tc));
    }

    // Primary/secondary swatches, anchored to the sidebar's bottom edge
    // (not right after the tool grid) so they stay put regardless of how
    // many tool rows there are above them.
    const float swatch_y = tool_sidebar.y + tool_sidebar.height - bs - 10.0f;
    const GfxRectangle pri_rect = {grid_x, swatch_y, bs, bs};
    g_imgedit_swatch_x = pri_rect.x;
    g_imgedit_swatch_y = pri_rect.y;
    gfx_draw_rectangle_rec(pri_rect, imgedit_color(sess->primary_color));
    gfx_draw_rectangle_lines_ex(pri_rect, 1.5f, imgedit_hl("Border"));
    if (gfx_check_collision_point_rec(mouse, pri_rect)) imgedit_set_tooltip("Foreground color", pri_rect);
    ui_click_register(pri_rect, (UiAction){imgedit_toggle_picker, (void *)(intptr_t)0, NULL, NULL});
    const GfxRectangle sec_rect = {grid_x + bs + kGap, swatch_y, bs, bs};
    gfx_draw_rectangle_rec(sec_rect, imgedit_color(sess->secondary_color));
    gfx_draw_rectangle_lines_ex(sec_rect, 1.5f, imgedit_hl("Border"));
    if (gfx_check_collision_point_rec(mouse, sec_rect)) imgedit_set_tooltip("Background color", sec_rect);
    ui_click_register(sec_rect, (UiAction){imgedit_toggle_picker, (void *)(intptr_t)1, NULL, NULL});
    gfx_end_scissor_mode();
}

static void imgedit_draw_canvas(int buffer_id, ImageEditorSession *sess, GfxRectangle canvas, float font_size, bool is_active) {
    EditorState *ed = g_ui_editor;
    ImageEditorSession *resized = editor_imgedit_find(ed, buffer_id);
    if (resized) editor_imgedit_resize(resized, (int)canvas.width, (int)canvas.height);
    const GfxTexture2D tex = ui_textures_image_editor(buffer_id, sess);
    gfx_begin_scissor_mode((int)canvas.x, (int)canvas.y, (int)canvas.width, (int)canvas.height);
    gfx_draw_rectangle_rec(canvas, imgedit_hl("NormalBg"));
    const int canvas_px_w = (int)((float)sess->width * sess->zoom);
    const int canvas_px_h = (int)((float)sess->height * sess->zoom);
    const float img_x = canvas.x - (float)sess->pan_x;
    const float img_y = canvas.y - (float)sess->pan_y;
    enum { kCheck = 8 };
    const GfxColor check1 = imgedit_hl("CursorLine"), check2 = imgedit_hl("NormalBg");
    for (int cy2 = 0; cy2 * kCheck < canvas_px_h; cy2++) {
        for (int cx2 = 0; cx2 * kCheck < canvas_px_w; cx2++) {
            const bool odd = (cx2 + cy2) % 2 != 0;
            gfx_draw_rectangle((int)img_x + cx2 * kCheck, (int)img_y + cy2 * kCheck, kCheck, kCheck, odd ? check1 : check2);
        }
    }
    gfx_draw_texture_ex(tex, (GfxVector2){img_x, img_y}, 0.0f, sess->zoom, kImgEditWhite);
    if (sess->show_grid && sess->zoom >= 4.0f) {
        for (int gx = 0; gx <= sess->width; gx++) {
            const float sx = img_x + (float)gx * sess->zoom;
            gfx_draw_line_ex((GfxVector2){sx, imgedit_maxf(canvas.y, img_y)},
                             (GfxVector2){sx, imgedit_minf(canvas.y + canvas.height, img_y + (float)canvas_px_h)}, 1.0f, imgedit_hl("Border"));
        }
        for (int gy = 0; gy <= sess->height; gy++) {
            const float sy = img_y + (float)gy * sess->zoom;
            gfx_draw_line_ex((GfxVector2){imgedit_maxf(canvas.x, img_x), sy},
                             (GfxVector2){imgedit_minf(canvas.x + canvas.width, img_x + (float)canvas_px_w), sy}, 1.0f, imgedit_hl("Border"));
        }
    }

    const GfxVector2 mouse = gfx_get_mouse_position();
    const bool mouse_in_canvas = gfx_check_collision_point_rec(mouse, canvas);
    const int mcx = (int)floorf((mouse.x - img_x) / sess->zoom);
    const int mcy = (int)floorf((mouse.y - img_y) / sess->zoom);

    editor_imgedit_pan_drag(sess, &g_imgedit_pan_drag, mouse.x, mouse.y, is_active, mouse_in_canvas);

    const bool shape_tool = sess->tool == IMAGE_TOOL_LINE || sess->tool == IMAGE_TOOL_RECTANGLE || sess->tool == IMAGE_TOOL_ELLIPSE;
    const bool select_tool = sess->tool == IMAGE_TOOL_SELECT_RECT || sess->tool == IMAGE_TOOL_SELECT_ELLIPSE;
    const bool is_lasso = sess->tool == IMAGE_TOOL_LASSO;
    const bool is_move_tool = sess->tool == IMAGE_TOOL_MOVE;
#define IMGEDIT_TO_SCREEN(px, py) ((GfxVector2){img_x + (float)(px) * sess->zoom, img_y + (float)(py) * sess->zoom})
    ImageEditorPointer ptr;
    ptr.x = mcx;
    ptr.y = mcy;
    ptr.active = is_active;
    ptr.in_canvas = mouse_in_canvas;
    ptr.left_pressed = gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT);
    ptr.left_down = gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT);
    ptr.left_released = gfx_is_mouse_button_released(GFX_MOUSE_BUTTON_LEFT);
    ptr.shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    editor_imgedit_handle_pointer(ed, sess, ptr);

    const GfxColor selection_color = imgedit_hl("Accent");
    if (sess->stroking && shape_tool) {
        const float p0x = img_x + (float)sess->stroke_start_x * sess->zoom;
        const float p0y = img_y + (float)sess->stroke_start_y * sess->zoom;
        const float p1x = img_x + (float)mcx * sess->zoom;
        const float p1y = img_y + (float)mcy * sess->zoom;
        const GfxColor preview_color = imgedit_hl("Accent");
        if (sess->tool == IMAGE_TOOL_LINE) {
            gfx_draw_line_ex((GfxVector2){p0x, p0y}, (GfxVector2){p1x, p1y}, imgedit_maxf(1.0f, sess->zoom), preview_color);
        } else if (sess->tool == IMAGE_TOOL_RECTANGLE) {
            const GfxRectangle pr = {imgedit_minf(p0x, p1x), imgedit_minf(p0y, p1y), fabsf(p1x - p0x), fabsf(p1y - p0y)};
            gfx_draw_rectangle_lines_ex(pr, 1.5f, preview_color);
        } else if (sess->tool == IMAGE_TOOL_ELLIPSE) {
            const GfxVector2 center = {(p0x + p1x) / 2.0f, (p0y + p1y) / 2.0f};
            gfx_draw_ellipse_lines((int)center.x, (int)center.y, fabsf(p1x - p0x) / 2.0f, fabsf(p1y - p0y) / 2.0f, preview_color);
        }
    } else if (sess->stroking && select_tool) {
        const GfxVector2 p0 = IMGEDIT_TO_SCREEN(sess->stroke_start_x, sess->stroke_start_y);
        const GfxVector2 p1 = IMGEDIT_TO_SCREEN(mcx, mcy);
        if (sess->tool == IMAGE_TOOL_SELECT_RECT) imgedit_dashed_box(p0, p1, selection_color);
        else imgedit_dashed_ellipse(p0, p1, selection_color);
    } else if (sess->stroking && is_lasso) {
        const ImageEditorPoints *lp = &sess->selection.lasso_points;
        GfxVector2 *pts = malloc((lp->len + 1) * sizeof *pts);
        if (!pts) abort();
        for (size_t i = 0; i < lp->len; i++) pts[i] = IMGEDIT_TO_SCREEN(lp->items[i].first, lp->items[i].second);
        pts[lp->len] = IMGEDIT_TO_SCREEN(mcx, mcy);
        imgedit_dashed_path(pts, lp->len + 1, false, selection_color);
        free(pts);
    } else if (sess->stroking && is_move_tool) {
        const int dx = mcx - sess->stroke_start_x, dy = mcy - sess->stroke_start_y;
        int bx0, by0, bx1, by1;
        if (sess->selection.kind == IMAGE_SELECTION_NONE) {
            bx0 = 0;
            by0 = 0;
            bx1 = sess->width - 1;
            by1 = sess->height - 1;
        } else {
            editor_imgedit_selection_bounds(&sess->selection, sess->width, sess->height, &bx0, &by0, &bx1, &by1);
        }
        imgedit_dashed_box(IMGEDIT_TO_SCREEN(bx0 + dx, by0 + dy), IMGEDIT_TO_SCREEN(bx1 + 1 + dx, by1 + 1 + dy), selection_color);
    } else if (sess->selection.kind != IMAGE_SELECTION_NONE) {
        // Not mid-gesture -- draw the persisted selection at its own
        // stored coordinates, so it stays visible while e.g. painting
        // with a different tool or just looking at the canvas.
        if (sess->selection.kind == IMAGE_SELECTION_RECT) {
            imgedit_dashed_box(IMGEDIT_TO_SCREEN(sess->selection.x0, sess->selection.y0), IMGEDIT_TO_SCREEN(sess->selection.x1, sess->selection.y1),
                               selection_color);
        } else if (sess->selection.kind == IMAGE_SELECTION_ELLIPSE) {
            imgedit_dashed_ellipse(IMGEDIT_TO_SCREEN(sess->selection.x0, sess->selection.y0),
                                   IMGEDIT_TO_SCREEN(sess->selection.x1, sess->selection.y1), selection_color);
        } else if (sess->selection.kind == IMAGE_SELECTION_LASSO) {
            const ImageEditorPoints *lp = &sess->selection.lasso_points;
            GfxVector2 *pts = malloc((lp->len + 1) * sizeof *pts);
            if (!pts) abort();
            for (size_t i = 0; i < lp->len; i++) pts[i] = IMGEDIT_TO_SCREEN(lp->items[i].first, lp->items[i].second);
            imgedit_dashed_path(pts, lp->len, true, selection_color);
            free(pts);
        }
    }
#undef IMGEDIT_TO_SCREEN

    Str status = str_printf("%s  brush %dpx  %d%%  %dx%d", ui_imgedit_tool_name(sess->tool), sess->brush_size, (int)lroundf(sess->zoom * 100.0f),
                            sess->width, sess->height);
    if (mouse_in_canvas) str_appendf(&status, "  (%d,%d)", mcx, mcy);
    if (sess->active_layer >= 0 && sess->active_layer < (int)sess->layers.len) {
        str_append_cstr(&status, "  Layer: ");
        str_append(&status, str_view(&sess->layers.items[sess->active_layer].name));
    }
    if (sess->selection.kind != IMAGE_SELECTION_NONE) str_append_cstr(&status, "  [selection]");
    const float status_font = font_size * 0.85f;
    const GfxVector2 st = gfx_measure_text_ex(g_font, str_cstr(&status), status_font, 0);
    const GfxRectangle status_bg = {canvas.x + 4.0f, canvas.y + canvas.height - st.y - 10.0f, st.x + 12.0f, st.y + 6.0f};
    const GfxColor shade = {0, 0, 0, 140};
    gfx_draw_rectangle_rounded(status_bg, 0.3f, 4, shade);
    gfx_draw_text_ex(g_font, str_cstr(&status), (GfxVector2){status_bg.x + 6.0f, status_bg.y + 3.0f}, status_font, 0, kImgEditWhite);
    str_free(&status);

    gfx_end_scissor_mode();
}

// The colour-picker popup (drawn over everything else): an S/V square and
// a hue strip for the swatch it was opened from.
static void imgedit_draw_picker(int buffer_id, const ImageEditorSession *sess, float font_size) {
    const float pw = 200.0f, ph = 170.0f;
    // The swatches sit at the sidebar's bottom, so the popup opens upward
    // from them rather than downward off the pane's edge.
    const float px = g_imgedit_swatch_x;
    const float py = g_imgedit_swatch_y - ph - 6.0f;
    const GfxRectangle popup = {px, py, pw, ph};
    gfx_draw_rectangle_rec(popup, imgedit_hl("Picker"));
    gfx_draw_rectangle_lines_ex(popup, 1.0f, imgedit_hl("Border"));
    const RgbaColor cur = g_imgedit_picker_target == 0 ? sess->primary_color : sess->secondary_color;
    const GfxVector3 hsv = gfx_color_to_hsv(imgedit_color(cur));
    const GfxRectangle sv_rect = {popup.x + 10.0f, popup.y + 10.0f, pw - 20.0f, 110.0f};
    for (int yy = 0; yy < (int)sv_rect.height; yy += 2) {
        for (int xx = 0; xx < (int)sv_rect.width; xx += 2) {
            const float s = (float)xx / sv_rect.width;
            const float v = 1.0f - (float)yy / sv_rect.height;
            gfx_draw_rectangle((int)sv_rect.x + xx, (int)sv_rect.y + yy, 2, 2, gfx_color_from_hsv(hsv.x, s, v));
        }
    }
    gfx_draw_rectangle_lines_ex(sv_rect, 1.0f, imgedit_hl("Border"));
    const float mkx = sv_rect.x + hsv.y * sv_rect.width;
    const float mky = sv_rect.y + (1.0f - hsv.z) * sv_rect.height;
    gfx_draw_circle_lines((int)mkx, (int)mky, 4.0f, kImgEditWhite);
    const int target = g_imgedit_picker_target;
    const ImgEditPickCtx sv_ctx = {buffer_id, target, sv_rect, hsv};
    ui_click_register(sv_rect, ui_action_with_data(imgedit_pick_sv, &sv_ctx, sizeof sv_ctx));
    const GfxRectangle hue_rect = {popup.x + 10.0f, sv_rect.y + sv_rect.height + 10.0f, pw - 20.0f, 20.0f};
    for (int xx = 0; xx < (int)hue_rect.width; xx++) {
        const float hh = (float)xx / hue_rect.width * 360.0f;
        gfx_draw_rectangle((int)hue_rect.x + xx, (int)hue_rect.y, 1, (int)hue_rect.height, gfx_color_from_hsv(hh, 1.0f, 1.0f));
    }
    gfx_draw_rectangle_lines_ex(hue_rect, 1.0f, imgedit_hl("Border"));
    const float hue_mk = hue_rect.x + (hsv.x / 360.0f) * hue_rect.width;
    gfx_draw_line_ex((GfxVector2){hue_mk, hue_rect.y}, (GfxVector2){hue_mk, hue_rect.y + hue_rect.height}, 2.0f, kImgEditWhite);
    const ImgEditPickCtx hue_ctx = {buffer_id, target, hue_rect, hsv};
    ui_click_register(hue_rect, ui_action_with_data(imgedit_pick_hue, &hue_ctx, sizeof hue_ctx));
    const GfxRectangle close_rect = {popup.x + popup.width - 22.0f, popup.y + 2.0f, 18.0f, 18.0f};
    gfx_draw_text_ex(g_font, "x", (GfxVector2){close_rect.x + 4.0f, close_rect.y + 1.0f}, font_size, 0, imgedit_hl("MutedFg"));
    ui_click_register(close_rect, (UiAction){imgedit_close_picker, NULL, NULL, NULL});
}

void ui_imgedit_draw_pane(int pane_id, int buffer_id, ImageEditorSession *sess, float x, float y, float w, float h, bool is_active) {
    const float font_size = ui_menu_font_size();
    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, imgedit_hl("NormalBg"));

    // --- Menubar ---
    const GfxRectangle menubar = {x, y, w, UI_IMGEDIT_MENUBAR_H};
    gfx_draw_rectangle_rec(menubar, imgedit_hl("MenuBar"));
    // "Close editor" is offered only for an image buffer.
    const bool image_buffer = editor_image_find(g_ui_editor, buffer_id) != NULL;
    const ImgEditMenu menus[] = {
        {"File", kFileItems, image_buffer ? 3u : 2u},
        {"Edit", kEditItems, sizeof kEditItems / sizeof kEditItems[0]},
        {"Layer", kLayerItems, sizeof kLayerItems / sizeof kLayerItems[0]},
        {"View", kViewItems, sizeof kViewItems / sizeof kViewItems[0]},
        {"Texture", kTextureItems, sizeof kTextureItems / sizeof kTextureItems[0]},
    };
    enum { kMenuCount = 5 };
    float menu_x = x;
    float menu_starts[kMenuCount];
    for (int i = 0; i < kMenuCount; i++) {
        const float mw = gfx_measure_text_ex(g_font, menus[i].label, font_size, 0).x + 16.0f;
        menu_starts[i] = menu_x;
        const GfxRectangle item_rect = {menu_x, y, mw, UI_IMGEDIT_MENUBAR_H};
        const bool open = g_imgedit_dropdown_open == i;
        if (open) gfx_draw_rectangle_rec(item_rect, imgedit_hl("MenuHighlight"));
        gfx_draw_text_ex(g_font, menus[i].label, (GfxVector2){menu_x + 8.0f, y + (UI_IMGEDIT_MENUBAR_H - font_size) / 2.0f}, font_size, 0,
                         imgedit_hl("MenuBarFg"));
        ui_click_register(item_rect, (UiAction){imgedit_toggle_dropdown, (void *)(intptr_t)i, NULL, NULL});
        menu_x += mw;
    }
    // Split into a registration half (here, before the toolbar/canvas/
    // sidebar below) and a drawing half (at the very end of this function).
    // The click regions are first-match-wins by registration order, so the
    // dropdown's item regions have to be registered *before* whatever is
    // visually underneath them -- but drawing the dropdown here would let
    // the later opaque draws paint right over it (the same latent bug the
    // 3D modeller's menubar dropdown hit and fixed).
    const bool dropdown_open = g_imgedit_dropdown_open >= 0 && g_imgedit_dropdown_open < kMenuCount;
    float dd_x = 0.0f, dd_y = 0.0f, dd_w = 0.0f, dd_h = 0.0f, dd_item_h = 0.0f;
    if (dropdown_open) {
        const ImgEditMenu *menu = &menus[g_imgedit_dropdown_open];
        dd_x = menu_starts[g_imgedit_dropdown_open];
        dd_y = y + UI_IMGEDIT_MENUBAR_H;
        for (size_t i = 0; i < menu->count; i++) dd_w = imgedit_maxf(dd_w, gfx_measure_text_ex(g_font, menu->items[i].label, font_size, 0).x);
        dd_w += 24.0f;
        dd_item_h = font_size + 12.0f;
        dd_h = dd_item_h * (float)menu->count;
        for (size_t i = 0; i < menu->count; i++) {
            const GfxRectangle item_rect = {dd_x, dd_y + (float)i * dd_item_h, dd_w, dd_item_h};
            imgedit_register_act(item_rect, pane_id, buffer_id, menu->items[i].act, true);
        }
    }

    // --- Toolbar: brush size and recent colors ---
    // (tool selection itself lives in the left tool sidebar, drawn after
    // the layers sidebar below -- still before this frame's click dispatch)
    const GfxRectangle toolbar = {x, y + UI_IMGEDIT_MENUBAR_H, w, UI_IMGEDIT_TOOLBAR_H};
    gfx_draw_rectangle_rec(toolbar, imgedit_hl("CursorLine"));
    {
        float bx = x + 6.0f;
        const float by = toolbar.y + 3.0f;
        const float bs = UI_IMGEDIT_TOOLBAR_H - 6.0f;

        const GfxRectangle minus_rect = {bx, by, bs, bs};
        gfx_draw_rectangle_rounded(minus_rect, 0.25f, 6, imgedit_hl("Picker"));
        gfx_draw_text_ex(g_font, "-", (GfxVector2){minus_rect.x + minus_rect.width / 2.0f - 3.0f, minus_rect.y + 2.0f}, font_size, 0,
                         imgedit_hl("Normal"));
        imgedit_register_act(minus_rect, pane_id, buffer_id, IMGEDIT_ACT_BRUSH_SMALLER, false);
        bx = minus_rect.x + bs + 4.0f;
        char size_label[32];
        snprintf(size_label, sizeof size_label, "%dpx", sess->brush_size);
        const GfxVector2 sl = gfx_measure_text_ex(g_font, size_label, font_size, 0);
        gfx_draw_text_ex(g_font, size_label, (GfxVector2){bx, by + (bs - font_size) / 2.0f}, font_size, 0, imgedit_hl("Normal"));
        bx += sl.x + 6.0f;
        const GfxRectangle plus_rect = {bx, by, bs, bs};
        gfx_draw_rectangle_rounded(plus_rect, 0.25f, 6, imgedit_hl("Picker"));
        gfx_draw_text_ex(g_font, "+", (GfxVector2){plus_rect.x + plus_rect.width / 2.0f - 4.0f, plus_rect.y + 2.0f}, font_size, 0,
                         imgedit_hl("Normal"));
        imgedit_register_act(plus_rect, pane_id, buffer_id, IMGEDIT_ACT_BRUSH_LARGER, false);
        bx = plus_rect.x + bs + 14.0f;

        for (size_t i = 0; i < sess->recent_colors.len && bx + bs < toolbar.x + toolbar.width - 4.0f; i++) {
            const RgbaColor c = sess->recent_colors.items[i];
            const GfxRectangle rc = {bx, by + bs * 0.15f, bs * 0.7f, bs * 0.7f};
            gfx_draw_rectangle_rec(rc, imgedit_color(c));
            gfx_draw_rectangle_lines_ex(rc, 1.0f, imgedit_hl("Border"));
            const ImgEditColorCtx cc = {buffer_id, c};
            ui_click_register(rc, ui_action_with_data(imgedit_set_primary, &cc, sizeof cc));
            bx += bs * 0.7f + 3.0f;
        }
    }

    // --- Layers sidebar (right) ---
    const float sidebar_w = (w - UI_IMGEDIT_SIDEBAR_W > 250.0f) ? UI_IMGEDIT_SIDEBAR_W : 0.0f;
    const GfxRectangle sidebar = {x + w - sidebar_w, y + UI_IMGEDIT_MENUBAR_H + UI_IMGEDIT_TOOLBAR_H, sidebar_w,
                                  h - UI_IMGEDIT_MENUBAR_H - UI_IMGEDIT_TOOLBAR_H};
    if (sidebar_w > 0.0f) imgedit_draw_layers(buffer_id, sess, sidebar, font_size);

    // --- Tool sidebar (left) ---
    const GfxRectangle tool_sidebar = {x, y + UI_IMGEDIT_MENUBAR_H + UI_IMGEDIT_TOOLBAR_H, UI_IMGEDIT_TOOL_SIDEBAR_W,
                                       h - UI_IMGEDIT_MENUBAR_H - UI_IMGEDIT_TOOLBAR_H};
    imgedit_draw_tools(buffer_id, sess, tool_sidebar, font_size);

    // --- Canvas ---
    const GfxRectangle canvas = {x + UI_IMGEDIT_TOOL_SIDEBAR_W, y + UI_IMGEDIT_MENUBAR_H + UI_IMGEDIT_TOOLBAR_H,
                                 w - UI_IMGEDIT_TOOL_SIDEBAR_W - sidebar_w, h - UI_IMGEDIT_MENUBAR_H - UI_IMGEDIT_TOOLBAR_H};
    if (canvas.width > 0.0f && canvas.height > 0.0f) imgedit_draw_canvas(buffer_id, sess, canvas, font_size, is_active);

    // --- Color-picker popup (drawn last, over everything else) ---
    if (g_imgedit_picker_open) imgedit_draw_picker(buffer_id, sess, font_size);

    // Draws the open menubar dropdown (if any) on top of everything else in
    // this pane -- its click regions were registered much earlier, see that
    // block's own comment for why the two halves are split this way.
    if (dropdown_open) {
        const ImgEditMenu *menu = &menus[g_imgedit_dropdown_open];
        gfx_draw_rectangle((int)dd_x, (int)dd_y, (int)dd_w, (int)dd_h, imgedit_hl("Picker"));
        gfx_draw_rectangle_lines_ex((GfxRectangle){dd_x, dd_y, dd_w, dd_h}, 1.0f, imgedit_hl("Border"));
        const GfxVector2 dd_mouse = gfx_get_mouse_position();
        for (size_t i = 0; i < menu->count; i++) {
            const GfxRectangle item_rect = {dd_x, dd_y + (float)i * dd_item_h, dd_w, dd_item_h};
            const bool hovered = gfx_check_collision_point_rec(dd_mouse, item_rect);
            if (hovered) gfx_draw_rectangle_rec(item_rect, imgedit_hl("MenuHighlight"));
            gfx_draw_text_ex(g_font, menu->items[i].label, (GfxVector2){dd_x + 10.0f, item_rect.y + 6.0f}, font_size, 0,
                             imgedit_hl("MenuBarFg"));
        }
    }
}
