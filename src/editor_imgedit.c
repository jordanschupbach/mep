#include "editor_imgedit.h"
#include "editor_state.h"
#include "image_procgen.h"
#include "gfx/input.h"
#include "gfx/renderer2d.h"
#include "base/mem.h"

#include <math.h>

void editor_imgedit_layer_init(ImageEditorLayer *layer) {
    *layer = (ImageEditorLayer){.visible = true, .opacity = 1.0f};
}

void editor_imgedit_layer_free(ImageEditorLayer *layer) {
    str_free(&layer->name);
    array_free(&layer->pixels);
}

void editor_imgedit_layer_copy(ImageEditorLayer *layer, const ImageEditorLayer *source) {
    if (layer == source) return;
    str_set(&layer->name, str_view(&source->name));
    if (source->pixels.len) {
        array_reserve(&layer->pixels, source->pixels.len);
        memcpy(layer->pixels.items, source->pixels.items, source->pixels.len);
    }
    layer->pixels.len = source->pixels.len;
    layer->visible = source->visible;
    layer->opacity = source->opacity;
}

void editor_imgedit_layer_move(ImageEditorLayer *layer, ImageEditorLayer *source) {
    if (layer == source) return;
    editor_imgedit_layer_free(layer);
    *layer = *source;
    editor_imgedit_layer_init(source);
}

static void free_layers(ImageEditorLayers *layers) {
    for (size_t i = 0; i < layers->len; ++i)
        editor_imgedit_layer_free(&layers->items[i]);
    array_free(layers);
}

static void clear_history(ImageEditorHistory *history) {
    for (size_t i = 0; i < history->len; ++i)
        free_layers(&history->items[i]);
    array_clear(history);
}

void editor_imgedit_init(ImageEditorSession *session) {
    *session = (ImageEditorSession){
        .brush_size = 2,
        .primary_color = {0, 0, 0, 255},
        .secondary_color = {255, 255, 255, 255},
        .zoom = 1.0f,
        .stroke_start_x = -1,
        .stroke_start_y = -1,
        .last_x = -1,
        .last_y = -1,
        .dirty = true,
    };
}

void editor_imgedit_free(ImageEditorSession *session) {
    free_layers(&session->layers);
    clear_history(&session->undo_stack);
    clear_history(&session->redo_stack);
    array_free(&session->undo_stack);
    array_free(&session->redo_stack);
    array_free(&session->recent_colors);
    array_free(&session->selection.lasso_points);
    array_free(&session->composite);
}

ImageEditorSession *editor_imgedit_find(const EditorState *editor, int buffer_id) {
    ImageEditorSession **slot = intmap_get(&editor->image_editors_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

ImageEditorSession *editor_imgedit_at(const EditorState *editor, size_t index) {
    ImageEditorSession **slot = intmap_value_at(&editor->image_editors_, index);
    return *slot;
}

size_t editor_imgedit_count(const EditorState *editor) {
    return intmap_len(&editor->image_editors_);
}

void editor_imgedit_store(EditorState *editor, ImageEditorSession *session) {
    IntMap *map = &editor->image_editors_;
    if (!map->core.value_size) intmap_init(map, sizeof(ImageEditorSession *));
    bool added;
    ImageEditorSession **slot = intmap_put(map, (uint64_t)session->buffer_id, &added);
    if (*slot == session) return;
    if (added) *slot = xmalloc(sizeof **slot);
    else editor_imgedit_free(*slot);
    **slot = *session;
    editor_imgedit_init(session);
}

void editor_imgedit_remove(EditorState *editor, int buffer_id) {
    ImageEditorSession *session;
    if (!intmap_remove(&editor->image_editors_, (uint64_t)buffer_id, &session)) return;
    editor_imgedit_free(session);
    free(session);
}

void editor_imgedit_free_all(EditorState *editor) {
    for (size_t i = 0; i < editor_imgedit_count(editor); ++i) {
        ImageEditorSession *session = editor_imgedit_at(editor, i);
        editor_imgedit_free(session);
        free(session);
    }
    intmap_free(&editor->image_editors_);
}

void editor_imgedit_checkpoint(ImageEditorSession *session, size_t limit) {
    ImageEditorLayers snapshot = ARRAY_INIT;
    for (size_t i = 0; i < session->layers.len; ++i) {
        ImageEditorLayer clone = {0};
        editor_imgedit_layer_copy(&clone, &session->layers.items[i]);
        array_push(&snapshot, clone);
    }
    array_push(&session->undo_stack, snapshot);
    if (session->undo_stack.len > limit) {
        free_layers(&session->undo_stack.items[0]);
        array_remove(&session->undo_stack, 0);
    }
    clear_history(&session->redo_stack);
}

bool editor_imgedit_history_step(ImageEditorSession *session, bool redo) {
    ImageEditorHistory *source = redo ? &session->redo_stack : &session->undo_stack;
    ImageEditorHistory *target = redo ? &session->undo_stack : &session->redo_stack;
    if (!source->len) return false;
    array_push(target, session->layers);
    session->layers = array_pop(source);
    const int max = session->layers.len ? (int)session->layers.len - 1 : 0;
    if (session->active_layer > max) session->active_layer = max;
    if (session->active_layer < 0) session->active_layer = 0;
    session->dirty = true;
    return true;
}

static int min_int(int a, int b) { return a < b ? a : b; }
static int max_int(int a, int b) { return a > b ? a : b; }
static int clamp_int(int value, int min, int max) {
    return min_int(max_int(value, min), max);
}

static float clamp_channel(float value) {
    return value < 0.0f ? 0.0f : value > 255.0f ? 255.0f : value;
}

static bool same_color(RgbaColor a, RgbaColor b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static ImageEditorLayer *layer_at(ImageEditorSession *session, int index) {
    if (index < 0 || (size_t)index >= session->layers.len) return NULL;
    return &session->layers.items[index];
}

static ImageEditorLayer *active_layer(ImageEditorSession *session) {
    return layer_at(session, session->active_layer);
}

static size_t canvas_bytes(const ImageEditorSession *session) {
    return (size_t)session->width * (size_t)session->height * 4;
}

static const float kTwoPi = 6.28318530718f;

/**
 * @brief Writes one RGBA8 pixel into a layer's buffer; a no-op if (x, y) falls outside the canvas.
 */
static void set_pixel(ImageEditorLayer *layer, int width, int height, int x, int y, RgbaColor c) {
    if (x < 0 || y < 0 || x >= width || y >= height) return;
    size_t i = ((size_t)y * (size_t)width + (size_t)x) * 4;
    layer->pixels.items[i] = c.r;
    layer->pixels.items[i + 1] = c.g;
    layer->pixels.items[i + 2] = c.b;
    layer->pixels.items[i + 3] = c.a;
}

/**
 * @brief Reads one RGBA8 pixel from a layer's buffer; fully transparent black if outside the canvas.
 */
static RgbaColor get_pixel(const ImageEditorLayer *layer, int width, int height, int x, int y) {
    if (x < 0 || y < 0 || x >= width || y >= height) return (RgbaColor){0, 0, 0, 0};
    size_t i = ((size_t)y * (size_t)width + (size_t)x) * 4;
    const unsigned char *pixel = &layer->pixels.items[i];
    return (RgbaColor){pixel[0], pixel[1], pixel[2], pixel[3]};
}

// Stamps a filled disc of diameter `size` (the brush size) centered at
// (cx, cy) -- the brush shape shared by Pencil/Eraser strokes, the Line
// tool, and the Rectangle/Ellipse outline modes.
static void stamp_brush(ImageEditorLayer *layer, int width, int height, int cx, int cy, int size, RgbaColor c) {
    float radius = (float)size / 2.0f;
    int r = (int)ceilf(radius);
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if ((float)(dx * dx + dy * dy) > radius * radius) continue;
            set_pixel(layer, width, height, cx + dx, cy + dy, c);
        }
    }
}

// Bresenham line with a brush stamp at each step for strokes and straight lines.
static void brush_line(ImageEditorLayer *layer, int width, int height, int x0, int y0, int x1, int y1, int size,
                       RgbaColor c) {
    int dx = abs(x1 - x0), sx = x1 >= x0 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y1 >= y0 ? 1 : -1;
    int err = dx + dy;
    int x = x0, y = y0;
    while (true) {
        stamp_brush(layer, width, height, x, y, size, c);
        if (x == x1 && y == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y += sy;
        }
    }
}

bool editor_imgedit_stroke_to(ImageEditorSession *sess, int x0, int y0, int x1, int y1) {
    ImageEditorLayer *layer = active_layer(sess);
    if (!layer) return false;
    RgbaColor c = sess->tool == IMAGE_TOOL_ERASER ? (RgbaColor){0, 0, 0, 0} : sess->primary_color;
    brush_line(layer, sess->width, sess->height, x0, y0, x1, y1, sess->brush_size, c);
    return true;
}

bool editor_imgedit_commit_line(ImageEditorSession *sess, int x0, int y0, int x1, int y1) {
    ImageEditorLayer *layer = active_layer(sess);
    if (!layer) return false;
    brush_line(layer, sess->width, sess->height, x0, y0, x1, y1, sess->brush_size, sess->primary_color);
    return true;
}

bool editor_imgedit_commit_rect(ImageEditorSession *sess, int x0, int y0, int x1, int y1, bool filled) {
    ImageEditorLayer *layer = active_layer(sess);
    if (!layer) return false;
    int lo_x = min_int(x0, x1), hi_x = max_int(x0, x1);
    int lo_y = min_int(y0, y1), hi_y = max_int(y0, y1);
    if (filled) {
        for (int y = lo_y; y <= hi_y; y++) {
            for (int x = lo_x; x <= hi_x; x++) set_pixel(layer, sess->width, sess->height, x, y, sess->primary_color);
        }
    } else {
        brush_line(layer, sess->width, sess->height, lo_x, lo_y, hi_x, lo_y, sess->brush_size, sess->primary_color);
        brush_line(layer, sess->width, sess->height, lo_x, hi_y, hi_x, hi_y, sess->brush_size, sess->primary_color);
        brush_line(layer, sess->width, sess->height, lo_x, lo_y, lo_x, hi_y, sess->brush_size, sess->primary_color);
        brush_line(layer, sess->width, sess->height, hi_x, lo_y, hi_x, hi_y, sess->brush_size, sess->primary_color);
    }
    return true;
}

bool editor_imgedit_commit_ellipse(ImageEditorSession *sess, int x0, int y0, int x1, int y1, bool filled) {
    ImageEditorLayer *layer = active_layer(sess);
    if (!layer) return false;
    int lo_x = min_int(x0, x1), hi_x = max_int(x0, x1);
    int lo_y = min_int(y0, y1), hi_y = max_int(y0, y1);
    float rx = (float)(hi_x - lo_x) / 2.0f, ry = (float)(hi_y - lo_y) / 2.0f;
    float cx = (float)(lo_x + hi_x) / 2.0f, cy = (float)(lo_y + hi_y) / 2.0f;
    if (rx < 0.5f || ry < 0.5f) return false;
    if (filled) {
        for (int y = lo_y; y <= hi_y; y++) {
            for (int x = lo_x; x <= hi_x; x++) {
                float nx = ((float)x + 0.5f - cx) / rx;
                float ny = ((float)y + 0.5f - cy) / ry;
                if (nx * nx + ny * ny <= 1.0f) set_pixel(layer, sess->width, sess->height, x, y, sess->primary_color);
            }
        }
    } else {
        int steps = max_int(32, (int)((rx + ry) * 2.0f));
        for (int i = 0; i < steps; i++) {
            float t = (float)i / (float)steps * kTwoPi;
            int px = (int)roundf(cx + rx * cosf(t));
            int py = (int)roundf(cy + ry * sinf(t));
            stamp_brush(layer, sess->width, sess->height, px, py, sess->brush_size, sess->primary_color);
        }
    }
    return true;
}

bool editor_imgedit_flood_fill(ImageEditorSession *sess, int x, int y) {
    if (x < 0 || y < 0 || x >= sess->width || y >= sess->height) return false;
    ImageEditorLayer *layer = active_layer(sess);
    if (!layer) return false;
    RgbaColor target = get_pixel(layer, sess->width, sess->height, x, y);
    RgbaColor fill = sess->primary_color;
    if (same_color(target, fill)) return false;
    size_t count = (size_t)sess->width * (size_t)sess->height;
    unsigned char *visited = xcalloc((count + 7) / 8, 1);
    ImageEditorPoints stack = {0};
    array_push(&stack, ((ImageEditorPoint){x, y}));
    while (stack.len) {
        ImageEditorPoint point = stack.items[--stack.len];
        int cx = point.first, cy = point.second;
        if (cx < 0 || cy < 0 || cx >= sess->width || cy >= sess->height) continue;
        size_t vi = (size_t)cy * (size_t)sess->width + (size_t)cx;
        unsigned char mask = (unsigned char)(1u << (vi % 8));
        if (visited[vi / 8] & mask) continue;
        if (!same_color(get_pixel(layer, sess->width, sess->height, cx, cy), target)) continue;
        visited[vi / 8] |= mask;
        set_pixel(layer, sess->width, sess->height, cx, cy, fill);
        array_push(&stack, ((ImageEditorPoint){cx + 1, cy}));
        array_push(&stack, ((ImageEditorPoint){cx - 1, cy}));
        array_push(&stack, ((ImageEditorPoint){cx, cy + 1}));
        array_push(&stack, ((ImageEditorPoint){cx, cy - 1}));
    }
    array_free(&stack);
    free(visited);
    return true;
}

bool editor_imgedit_pick_color(ImageEditorSession *sess, int x, int y) {
    editor_imgedit_composite(sess);
    if (x < 0 || y < 0 || x >= sess->width || y >= sess->height) return false;
    size_t i = ((size_t)y * (size_t)sess->width + (size_t)x) * 4;
    if (i + 3 >= sess->composite.len) return false;
    const unsigned char *pixel = &sess->composite.items[i];
    sess->primary_color = (RgbaColor){pixel[0], pixel[1], pixel[2], pixel[3]};
    return true;
}

bool editor_imgedit_selection_contains(const ImageEditorSelection *sel, int px, int py) {
    switch (sel->kind) {
        case IMAGE_SELECTION_NONE:
            return false;
        case IMAGE_SELECTION_RECT: {
            int lo_x = min_int(sel->x0, sel->x1), hi_x = max_int(sel->x0, sel->x1);
            int lo_y = min_int(sel->y0, sel->y1), hi_y = max_int(sel->y0, sel->y1);
            return px >= lo_x && px <= hi_x && py >= lo_y && py <= hi_y;
        }
        case IMAGE_SELECTION_ELLIPSE: {
            int lo_x = min_int(sel->x0, sel->x1), hi_x = max_int(sel->x0, sel->x1);
            int lo_y = min_int(sel->y0, sel->y1), hi_y = max_int(sel->y0, sel->y1);
            float rx = (float)(hi_x - lo_x) / 2.0f, ry = (float)(hi_y - lo_y) / 2.0f;
            if (rx < 0.5f || ry < 0.5f) return false;
            float cx = (float)(lo_x + hi_x) / 2.0f, cy = (float)(lo_y + hi_y) / 2.0f;
            float nx = ((float)px + 0.5f - cx) / rx;
            float ny = ((float)py + 0.5f - cy) / ry;
            return nx * nx + ny * ny <= 1.0f;
        }
        case IMAGE_SELECTION_LASSO: {
            // Standard ray-casting point-in-polygon test, implicitly
            // closing the path from its last point back to its first.
            size_t n = sel->lasso_points.len;
            if (n < 3) return false;
            bool inside = false;
            for (size_t i = 0, j = n - 1; i < n; j = i++) {
                int xi = sel->lasso_points.items[i].first, yi = sel->lasso_points.items[i].second;
                int xj = sel->lasso_points.items[j].first, yj = sel->lasso_points.items[j].second;
                bool crosses = (yi > py) != (yj > py);
                if (crosses && (float)px <
                                   (float)(xj - xi) * (float)(py - yi) / (float)(yj - yi) +
                                       (float)xi) {
                    inside = !inside;
                }
            }
            return inside;
        }
    }
    return false;
}

// Bounding box of `sel`, clamped to [0, width) x [0, height) -- lets
// DeleteSelection/MoveSelection iterate just the relevant pixels instead
// of the whole canvas. Yields an empty (x1 < x0) box for an empty/None
// selection, which every caller below already treats as "nothing to do".
void editor_imgedit_selection_bounds(const ImageEditorSelection *sel, int width, int height,
                                     int *out_x0, int *out_y0, int *out_x1, int *out_y1) {
    if (sel->kind == IMAGE_SELECTION_NONE) {
        *out_x0 = *out_y0 = 0;
        *out_x1 = *out_y1 = -1;
        return;
    }
    if (sel->kind == IMAGE_SELECTION_LASSO) {
        if (sel->lasso_points.len == 0) {
            *out_x0 = *out_y0 = 0;
            *out_x1 = *out_y1 = -1;
            return;
        }
        *out_x0 = *out_x1 = sel->lasso_points.items[0].first;
        *out_y0 = *out_y1 = sel->lasso_points.items[0].second;
        for (size_t i = 0; i < sel->lasso_points.len; ++i) {
            ImageEditorPoint p = sel->lasso_points.items[i];
            *out_x0 = min_int(*out_x0, p.first);
            *out_x1 = max_int(*out_x1, p.first);
            *out_y0 = min_int(*out_y0, p.second);
            *out_y1 = max_int(*out_y1, p.second);
        }
    } else {
        *out_x0 = min_int(sel->x0, sel->x1);
        *out_x1 = max_int(sel->x0, sel->x1);
        *out_y0 = min_int(sel->y0, sel->y1);
        *out_y1 = max_int(sel->y0, sel->y1);
    }
    *out_x0 = clamp_int(*out_x0, 0, width - 1);
    *out_x1 = clamp_int(*out_x1, 0, width - 1);
    *out_y0 = clamp_int(*out_y0, 0, height - 1);
    *out_y1 = clamp_int(*out_y1, 0, height - 1);
}

bool editor_imgedit_delete_selection(ImageEditorSession *sess) {
    if (sess->selection.kind == IMAGE_SELECTION_NONE) return false;
    ImageEditorLayer *layer = active_layer(sess);
    if (!layer) return false;
    int x0, y0, x1, y1;
    editor_imgedit_selection_bounds(&sess->selection, sess->width, sess->height, &x0, &y0, &x1, &y1);
    for (int py = y0; py <= y1; py++) {
        for (int px = x0; px <= x1; px++) {
            if (editor_imgedit_selection_contains(&sess->selection, px, py)) {
                set_pixel(layer, sess->width, sess->height, px, py, (RgbaColor){0, 0, 0, 0});
            }
        }
    }
    return true;
}

bool editor_imgedit_move_selection(ImageEditorSession *sess, int dx, int dy) {
    if (dx == 0 && dy == 0) return false;
    ImageEditorLayer *layer = active_layer(sess);
    if (!layer) return false;
    const bool whole_layer = sess->selection.kind == IMAGE_SELECTION_NONE;
    int x0, y0, x1, y1;
    if (whole_layer) {
        x0 = 0;
        y0 = 0;
        x1 = sess->width - 1;
        y1 = sess->height - 1;
    } else {
        editor_imgedit_selection_bounds(&sess->selection, sess->width, sess->height, &x0, &y0, &x1, &y1);
    }
    int w = x1 - x0 + 1, h = y1 - y0 + 1;
    if (w <= 0 || h <= 0) return false;
    // Snapshot the moved region first (cutting straight from `layer` while
    // reading it would read back already-cleared/already-stamped pixels
    // on overlap between source and destination), then clear the source,
    // then stamp the snapshot at the offset position -- classic cut/paste,
    // not an in-place shift.
    unsigned char *patch = xcalloc((size_t)w * (size_t)h, 4);
    for (int py = y0; py <= y1; py++) {
        for (int px = x0; px <= x1; px++) {
            if (!whole_layer && !editor_imgedit_selection_contains(&sess->selection, px, py)) continue;
            RgbaColor c = get_pixel(layer, sess->width, sess->height, px, py);
            size_t pi = ((size_t)(py - y0) * (size_t)w + (size_t)(px - x0)) * 4;
            patch[pi] = c.r;
            patch[pi + 1] = c.g;
            patch[pi + 2] = c.b;
            patch[pi + 3] = c.a;
            set_pixel(layer, sess->width, sess->height, px, py, (RgbaColor){0, 0, 0, 0});
        }
    }
    for (int py = 0; py < h; py++) {
        for (int px = 0; px < w; px++) {
            size_t pi = ((size_t)py * (size_t)w + (size_t)px) * 4;
            if (patch[pi + 3] == 0) continue;  // nothing captured here (outside a non-rect selection) -- don't punch a hole
            RgbaColor c = {patch[pi], patch[pi + 1], patch[pi + 2], patch[pi + 3]};
            set_pixel(layer, sess->width, sess->height, x0 + px + dx, y0 + py + dy, c);
        }
    }
    free(patch);
    if (!whole_layer) {
        if (sess->selection.kind == IMAGE_SELECTION_LASSO) {
            for (size_t i = 0; i < sess->selection.lasso_points.len; ++i) {
                ImageEditorPoint *p = &sess->selection.lasso_points.items[i];
                p->first += dx;
                p->second += dy;
            }
        } else {
            sess->selection.x0 += dx;
            sess->selection.x1 += dx;
            sess->selection.y0 += dy;
            sess->selection.y1 += dy;
        }
    }
    return true;
}

void editor_imgedit_composite(ImageEditorSession *sess) {
    if (!sess->dirty) return;
    size_t n = canvas_bytes(sess);
    array_resize(&sess->composite, n);
    if (n) memset(sess->composite.items, 0, n);
    for (size_t index = 0; index < sess->layers.len; ++index) {
        const ImageEditorLayer *layer = &sess->layers.items[index];
        if (!layer->visible || layer->opacity <= 0.0f) continue;
        for (size_t i = 0; i + 3 < n; i += 4) {
            float src_a = ((float)(layer->pixels.items[i + 3]) / 255.0f) * layer->opacity;
            if (src_a <= 0.0f) continue;
            float dst_a = (float)(sess->composite.items[i + 3]) / 255.0f;
            float out_a = src_a + dst_a * (1.0f - src_a);
            for (size_t c = 0; c < 3; c++) {
                float src = (float)(layer->pixels.items[i + c]);
                float dst = (float)(sess->composite.items[i + c]);
                float out = out_a > 0.0f ? (src * src_a + dst * dst_a * (1.0f - src_a)) / out_a : 0.0f;
                sess->composite.items[i + c] = (unsigned char)clamp_channel(out);
            }
            sess->composite.items[i + 3] = (unsigned char)clamp_channel(out_a * 255.0f);
        }
    }
    sess->dirty = false;
}

void editor_imgedit_seed(ImageEditorSession *session, int buffer_id, int width, int height,
                         const unsigned char *pixels, RgbaColor fill) {
    session->buffer_id = buffer_id;
    session->active = true;
    session->width = width;
    session->height = height;

    ImageEditorLayer layer;
    editor_imgedit_layer_init(&layer);
    str_set(&layer.name, SV_LIT("Background"));
    array_resize(&layer.pixels, canvas_bytes(session));
    if (pixels) {
        memcpy(layer.pixels.items, pixels, layer.pixels.len);
    } else {
        for (size_t i = 0; i < layer.pixels.len; i += 4) {
            layer.pixels.items[i] = fill.r;
            layer.pixels.items[i + 1] = fill.g;
            layer.pixels.items[i + 2] = fill.b;
            layer.pixels.items[i + 3] = fill.a;
        }
    }
    array_push(&session->layers, layer);
}

void editor_imgedit_add_layer(ImageEditorSession *session, size_t undo_limit) {
    editor_imgedit_checkpoint(session, undo_limit);
    ImageEditorLayer layer;
    editor_imgedit_layer_init(&layer);
    str_appendf(&layer.name, "Layer %zu", session->layers.len + 1);
    array_resize(&layer.pixels, canvas_bytes(session));
    size_t index = (size_t)clamp_int(session->active_layer + 1, 0, (int)session->layers.len);
    array_insert(&session->layers, index, layer);
    session->active_layer = (int)index;
}

bool editor_imgedit_delete_layer(ImageEditorSession *session, size_t undo_limit) {
    ImageEditorLayer *layer = active_layer(session);
    if (session->layers.len <= 1 || !layer) return false;
    editor_imgedit_checkpoint(session, undo_limit);
    editor_imgedit_layer_free(layer);
    array_remove(&session->layers, (size_t)session->active_layer);
    session->active_layer = min_int(session->active_layer, (int)session->layers.len - 1);
    return true;
}

bool editor_imgedit_duplicate_layer(ImageEditorSession *session, size_t undo_limit) {
    ImageEditorLayer *layer = active_layer(session);
    if (!layer) return false;
    editor_imgedit_checkpoint(session, undo_limit);
    ImageEditorLayer copy;
    editor_imgedit_layer_init(&copy);
    editor_imgedit_layer_copy(&copy, layer);
    str_append_cstr(&copy.name, " copy");
    size_t index = (size_t)session->active_layer + 1;
    array_insert(&session->layers, index, copy);
    session->active_layer = (int)index;
    return true;
}

bool editor_imgedit_move_layer(ImageEditorSession *session, int delta, size_t undo_limit) {
    ImageEditorLayer *layer = active_layer(session);
    if (!layer || delta < -session->active_layer ||
        delta >= (int)session->layers.len - session->active_layer) return false;
    int index = session->active_layer + delta;
    editor_imgedit_checkpoint(session, undo_limit);
    ImageEditorLayer other = session->layers.items[index];
    session->layers.items[index] = *layer;
    *layer = other;
    session->active_layer = index;
    return true;
}

bool editor_imgedit_set_active_layer(ImageEditorSession *session, int index) {
    if (!layer_at(session, index)) return false;
    session->active_layer = index;
    return true;
}

bool editor_imgedit_rename_layer(ImageEditorSession *session, int index, StrView name) {
    ImageEditorLayer *layer = layer_at(session, index);
    if (!layer) return false;
    str_set(&layer->name, name);
    return true;
}

bool editor_imgedit_apply_pixels(ImageEditorSession *session, int index, const unsigned char *pixels,
                                 size_t length, size_t undo_limit) {
    ImageEditorLayer *layer = index < 0 ? active_layer(session) : layer_at(session, index);
    if (!layer || length != canvas_bytes(session)) return false;
    editor_imgedit_checkpoint(session, undo_limit);
    if (session->selection.kind == IMAGE_SELECTION_NONE) {
        array_resize(&layer->pixels, length);
        memmove(layer->pixels.items, pixels, length);
    } else {
        for (int y = 0; y < session->height; ++y) {
            for (int x = 0; x < session->width; ++x) {
                if (!editor_imgedit_selection_contains(&session->selection, x, y)) continue;
                size_t offset = ((size_t)y * (size_t)session->width + (size_t)x) * 4;
                memmove(layer->pixels.items + offset, pixels + offset, 4);
            }
        }
    }
    return true;
}

bool editor_imgedit_blur_layer(ImageEditorSession *session, int index, int radius, size_t undo_limit) {
    ImageEditorLayer *layer = index < 0 ? active_layer(session) : layer_at(session, index);
    if (!layer || radius <= 0) return false;
    size_t length = layer->pixels.len;
    unsigned char *blurred = xmalloc(length);
    memcpy(blurred, layer->pixels.items, length);
    procgen_box_blur(blurred, session->width, session->height, radius);
    bool changed = editor_imgedit_apply_pixels(session, index, blurred, length, undo_limit);
    free(blurred);
    return changed;
}

void editor_imgedit_remember_color(ImageEditorSession *session, RgbaColor color) {
    enum { MAX_RECENT_COLORS = 12 };
    ImageEditorColors *recent = &session->recent_colors;
    size_t write = 0;
    for (size_t read = 0; read < recent->len; ++read) {
        if (!same_color(recent->items[read], color)) recent->items[write++] = recent->items[read];
    }
    recent->len = write;
    array_insert(recent, 0, color);
    if (recent->len > MAX_RECENT_COLORS) recent->len = MAX_RECENT_COLORS;
}

static const float zoom_step = 1.25f;
static const float wheel_pan_step = 50.0f;

static float clamp_zoom(float zoom) {
    if (zoom < 0.05f) return 0.05f;
    if (zoom > 20.0f) return 20.0f;
    return zoom;
}

static void pan_limits(const ImageEditorSession *session, int *x, int *y) {
    *x = max_int(0, (int)((float)session->width * session->zoom) - session->viewport_w);
    *y = max_int(0, (int)((float)session->height * session->zoom) - session->viewport_h);
}

static void clamp_pan(ImageEditorSession *session) {
    int x, y;
    pan_limits(session, &x, &y);
    session->pan_x = clamp_int(session->pan_x, 0, x);
    session->pan_y = clamp_int(session->pan_y, 0, y);
}

void editor_imgedit_resize(ImageEditorSession *session, int width, int height) {
    session->viewport_w = width;
    session->viewport_h = height;
    clamp_pan(session);
}

void editor_imgedit_zoom(ImageEditorSession *session, float zoom) {
    if (session->width <= 0 || session->height <= 0) return;
    zoom = clamp_zoom(zoom);
    float ratio = zoom / session->zoom;
    float half_width = (float)session->viewport_w / 2.0f;
    float half_height = (float)session->viewport_h / 2.0f;
    float center_x = (float)session->pan_x + half_width;
    float center_y = (float)session->pan_y + half_height;
    session->zoom = zoom;
    session->pan_x = (int)(center_x * ratio - half_width);
    session->pan_y = (int)(center_y * ratio - half_height);
    clamp_pan(session);
}

static bool control_down(void) {
    return gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
}

void editor_imgedit_wheel(ImageEditorSession *session, float dx, float dy) {
    if (control_down() && dy != 0.0f) {
        editor_imgedit_zoom(session, session->zoom * powf(zoom_step, dy));
        return;
    }
    int x, y;
    pan_limits(session, &x, &y);
    if (dx != 0.0f) session->pan_x = clamp_int(session->pan_x + (int)(dx * wheel_pan_step), 0, x);
    if (dy != 0.0f) session->pan_y = clamp_int(session->pan_y + (int)(-dy * wheel_pan_step), 0, y);
}

static void fit_canvas(ImageEditorSession *session) {
    if (session->width <= 0 || session->height <= 0 || session->viewport_w <= 0 || session->viewport_h <= 0) return;
    float x = (float)session->viewport_w / (float)session->width;
    float y = (float)session->viewport_h / (float)session->height;
    session->zoom = clamp_zoom(x < y ? x : y);
    session->pan_x = session->pan_y = 0;
}

ImageEditorInputAction editor_imgedit_keyboard(ImageEditorSession *session, int leader_key, bool has_bindings,
                                               size_t undo_limit, ImageEditorUndoFn undo, void *context) {
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) return IMAGE_EDITOR_INPUT_EXIT;
    if (control_down() && gfx_is_key_pressed(GFX_KEY_R)) return IMAGE_EDITOR_INPUT_REDO;
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp == ':') return IMAGE_EDITOR_INPUT_COMMAND;
        if (cp == leader_key && has_bindings) return IMAGE_EDITOR_INPUT_LEADER;
        switch (cp) {
            case '+': editor_imgedit_zoom(session, session->zoom * zoom_step); break;
            case '-': editor_imgedit_zoom(session, session->zoom / zoom_step); break;
            case '=': fit_canvas(session); break;
            case '[': session->brush_size = max_int(1, session->brush_size - 1); break;
            case ']': session->brush_size = min_int(64, session->brush_size + 1); break;
            case 'u': undo(context, session->buffer_id); break;
            case 'b': session->tool = IMAGE_TOOL_PENCIL; break;
            case 'x': session->tool = IMAGE_TOOL_ERASER; break;
            case 'l': session->tool = IMAGE_TOOL_LINE; break;
            case 'r': session->tool = IMAGE_TOOL_RECTANGLE; break;
            case 'c': session->tool = IMAGE_TOOL_ELLIPSE; break;
            case 'f': session->tool = IMAGE_TOOL_BUCKET; break;
            case 'i': session->tool = IMAGE_TOOL_EYEDROPPER; break;
            case 'h': session->tool = IMAGE_TOOL_PAN; break;
            case 'm': session->tool = IMAGE_TOOL_SELECT_RECT; break;
            case 'o': session->tool = IMAGE_TOOL_SELECT_ELLIPSE; break;
            case 'w': session->tool = IMAGE_TOOL_LASSO; break;
            case 'v': session->tool = IMAGE_TOOL_MOVE; break;
        }
    }
    if ((gfx_is_key_pressed(GFX_KEY_DELETE) || gfx_is_key_pressed(GFX_KEY_BACKSPACE)) &&
        session->selection.kind != IMAGE_SELECTION_NONE) {
        editor_imgedit_checkpoint(session, undo_limit);
        if (editor_imgedit_delete_selection(session)) return IMAGE_EDITOR_INPUT_MODIFIED;
    }
    return IMAGE_EDITOR_INPUT_NONE;
}

static void end_stroke(ImageEditorSession *session) {
    session->stroking = false;
    session->last_x = session->last_y = -1;
}

static void start_stroke(ImageEditorSession *session, int x, int y) {
    session->stroking = true;
    session->stroke_start_x = x;
    session->stroke_start_y = y;
}

static bool pointer_press(ImageEditorSession *session, int x, int y, size_t undo_limit) {
    switch (session->tool) {
        case IMAGE_TOOL_PENCIL:
        case IMAGE_TOOL_ERASER:
        case IMAGE_TOOL_LINE:
        case IMAGE_TOOL_RECTANGLE:
        case IMAGE_TOOL_ELLIPSE:
            editor_imgedit_checkpoint(session, undo_limit);
            start_stroke(session, x, y);
            session->last_x = x;
            session->last_y = y;
            if (session->tool == IMAGE_TOOL_PENCIL || session->tool == IMAGE_TOOL_ERASER)
                return editor_imgedit_stroke_to(session, x, y, x, y);
            break;
        case IMAGE_TOOL_BUCKET:
            editor_imgedit_checkpoint(session, undo_limit);
            return editor_imgedit_flood_fill(session, x, y);
        case IMAGE_TOOL_EYEDROPPER:
            if (editor_imgedit_pick_color(session, x, y)) editor_imgedit_remember_color(session, session->primary_color);
            break;
        case IMAGE_TOOL_MOVE:
            editor_imgedit_checkpoint(session, undo_limit);
            start_stroke(session, x, y);
            break;
        case IMAGE_TOOL_SELECT_RECT:
        case IMAGE_TOOL_SELECT_ELLIPSE:
            start_stroke(session, x, y);
            break;
        case IMAGE_TOOL_LASSO:
            session->stroking = true;
            session->selection.kind = IMAGE_SELECTION_LASSO;
            array_clear(&session->selection.lasso_points);
            array_push(&session->selection.lasso_points, ((ImageEditorPoint){x, y}));
            break;
        case IMAGE_TOOL_PAN:
            break;
    }
    return false;
}

static bool pointer_drag(ImageEditorSession *session, int x, int y) {
    if (session->tool == IMAGE_TOOL_PENCIL || session->tool == IMAGE_TOOL_ERASER) {
        bool changed = editor_imgedit_stroke_to(session, session->last_x, session->last_y, x, y);
        session->last_x = x;
        session->last_y = y;
        return changed;
    }
    if (session->tool == IMAGE_TOOL_LASSO) {
        ImageEditorPoints *points = &session->selection.lasso_points;
        if (!points->len || points->items[points->len - 1].first != x || points->items[points->len - 1].second != y)
            array_push(points, ((ImageEditorPoint){x, y}));
    }
    return false;
}

static bool pointer_release(ImageEditorSession *session, int x, int y, bool filled) {
    int start_x = session->stroke_start_x, start_y = session->stroke_start_y;
    ImageEditorSelection *selection = &session->selection;
    switch (session->tool) {
        case IMAGE_TOOL_LINE:
            return editor_imgedit_commit_line(session, start_x, start_y, x, y);
        case IMAGE_TOOL_RECTANGLE:
            return editor_imgedit_commit_rect(session, start_x, start_y, x, y, filled);
        case IMAGE_TOOL_ELLIPSE:
            return editor_imgedit_commit_ellipse(session, start_x, start_y, x, y, filled);
        case IMAGE_TOOL_SELECT_RECT:
        case IMAGE_TOOL_SELECT_ELLIPSE:
            selection->kind = session->tool == IMAGE_TOOL_SELECT_RECT ? IMAGE_SELECTION_RECT : IMAGE_SELECTION_ELLIPSE;
            selection->x0 = start_x;
            selection->y0 = start_y;
            selection->x1 = x;
            selection->y1 = y;
            break;
        case IMAGE_TOOL_LASSO:
            if (selection->lasso_points.len < 3) selection->kind = IMAGE_SELECTION_NONE;
            break;
        case IMAGE_TOOL_MOVE:
            return editor_imgedit_move_selection(session, x - start_x, y - start_y);
        default:
            break;
    }
    return false;
}

bool editor_imgedit_pointer(ImageEditorSession *session, ImageEditorPointer pointer, size_t undo_limit) {
    if (!pointer.active) {
        if (session->stroking) end_stroke(session);
        return false;
    }
    if (session->tool == IMAGE_TOOL_PAN) return false;
    if (pointer.left_pressed && pointer.in_canvas)
        return pointer_press(session, pointer.x, pointer.y, undo_limit);
    if (!session->stroking) return false;
    if (pointer.left_down) return pointer_drag(session, pointer.x, pointer.y);
    if (pointer.left_released) {
        bool changed = pointer_release(session, pointer.x, pointer.y, pointer.shift);
        end_stroke(session);
        return changed;
    }
    return false;
}

void editor_imgedit_pan_drag(ImageEditorSession *session, ImageEditorPanDrag *drag, float x, float y,
                             bool active, bool in_canvas) {
    if (active && in_canvas &&
        ((session->tool == IMAGE_TOOL_PAN && gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) ||
         gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE))) {
        *drag = (ImageEditorPanDrag){true, session->buffer_id, x, y, session->pan_x, session->pan_y};
    }
    if (!drag->active || drag->buffer_id != session->buffer_id) return;
    if (!gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT) && !gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_MIDDLE)) {
        drag->active = false;
        return;
    }
    int max_x, max_y;
    pan_limits(session, &max_x, &max_y);
    session->pan_x = clamp_int(drag->start_pan_x - (int)(x - drag->start_mouse_x), 0, max_x);
    session->pan_y = clamp_int(drag->start_pan_y - (int)(y - drag->start_mouse_y), 0, max_y);
}

bool editor_imgedit_export(ImageEditorSession *session, const char *path) {
#if defined(__EMSCRIPTEN__)
    (void)session;
    (void)path;
    return false;
#else
    // Preserve the pending upload when export runs before rendering.
    bool needs_upload = session->dirty;
    editor_imgedit_composite(session);
    session->dirty = needs_upload;
    GfxImage image = {
        .data = session->composite.items,
        .width = session->width,
        .height = session->height,
        .mipmaps = 1,
        .format = GFX_PIXEL_FORMAT_R8G8B8A8,
    };
    return gfx_export_image(image, path);
#endif
}
