#ifndef MEP_EDITOR_IMGEDIT_H
#define MEP_EDITOR_IMGEDIT_H

#include "base/array.h"
#include "base/str.h"
#include <stdbool.h>

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_IMGEDIT_FIELD(cxx, c) cxx
#define MEP_IMGEDIT_DEFAULT(value) = value
enum class ImageEditorTool : int {
    Pencil, Eraser, Line, Rectangle, Ellipse, Bucket, Eyedropper, Pan, SelectRect, SelectEllipse, Lasso, Move
};
enum class ImageEditorSelectionKind : int { None, Rect, Ellipse, Lasso };
#else
#define MEP_IMGEDIT_FIELD(cxx, c) c
#define MEP_IMGEDIT_DEFAULT(value)
typedef enum ImageEditorTool {
    IMAGE_TOOL_PENCIL, IMAGE_TOOL_ERASER, IMAGE_TOOL_LINE, IMAGE_TOOL_RECTANGLE, IMAGE_TOOL_ELLIPSE,
    IMAGE_TOOL_BUCKET, IMAGE_TOOL_EYEDROPPER, IMAGE_TOOL_PAN, IMAGE_TOOL_SELECT_RECT, IMAGE_TOOL_SELECT_ELLIPSE,
    IMAGE_TOOL_LASSO, IMAGE_TOOL_MOVE
} ImageEditorTool;
typedef enum ImageEditorSelectionKind {
    IMAGE_SELECTION_NONE, IMAGE_SELECTION_RECT, IMAGE_SELECTION_ELLIPSE, IMAGE_SELECTION_LASSO
} ImageEditorSelectionKind;
#endif

typedef struct RgbaColor {
    unsigned char r MEP_IMGEDIT_DEFAULT(0), g MEP_IMGEDIT_DEFAULT(0), b MEP_IMGEDIT_DEFAULT(0), a MEP_IMGEDIT_DEFAULT(255);
#ifdef __cplusplus
    bool operator==(const RgbaColor &other) const {
        return r == other.r && g == other.g && b == other.b && a == other.a;
    }
#endif
} RgbaColor;

typedef struct ImageEditorPoint {
    int first, second;
} ImageEditorPoint;

typedef ARRAY(ImageEditorPoint) ImageEditorPoints;
typedef ARRAY(unsigned char) ImageEditorPixels;
typedef ARRAY(RgbaColor) ImageEditorColors;

typedef struct ImageEditorSelection {
    ImageEditorSelectionKind kind;
    int x0, y0, x1, y1;
    MEP_IMGEDIT_FIELD(mep_cxx::ListField<ImageEditorPoint>, ImageEditorPoints) lasso_points;
} ImageEditorSelection;

typedef struct ImageEditorLayer {
    MEP_IMGEDIT_FIELD(mep_cxx::StrField, Str) name;
    MEP_IMGEDIT_FIELD(mep_cxx::ListField<unsigned char>, ImageEditorPixels) pixels;
    bool visible;
    float opacity;
#ifdef __cplusplus
    ImageEditorLayer();
    ~ImageEditorLayer();
    ImageEditorLayer(const ImageEditorLayer &other);
    ImageEditorLayer &operator=(const ImageEditorLayer &other);
    ImageEditorLayer(ImageEditorLayer &&other) noexcept;
    ImageEditorLayer &operator=(ImageEditorLayer &&other) noexcept;
#endif
} ImageEditorLayer;

typedef ARRAY(ImageEditorLayer) ImageEditorLayers;
typedef ARRAY(ImageEditorLayers) ImageEditorHistory;

typedef struct ImageEditorSession {
    int buffer_id;
    bool active;
    int width, height;
    MEP_IMGEDIT_FIELD(mep_cxx::ListField<ImageEditorLayer>, ImageEditorLayers) layers;
    int active_layer;

    ImageEditorTool tool;
    int brush_size;
    RgbaColor primary_color, secondary_color;
    MEP_IMGEDIT_FIELD(mep_cxx::ListField<RgbaColor>, ImageEditorColors) recent_colors;

    int pan_x, pan_y, viewport_w, viewport_h;
    float zoom;
    ImageEditorHistory undo_stack, redo_stack;

    bool stroking;
    int stroke_start_x, stroke_start_y, last_x, last_y;
    bool show_grid;
    ImageEditorSelection selection;
    MEP_IMGEDIT_FIELD(mep_cxx::ListField<unsigned char>, ImageEditorPixels) composite;
    bool dirty;
#ifdef __cplusplus
    ImageEditorSession();
    ~ImageEditorSession();
#endif
} ImageEditorSession;

typedef enum ImageEditorInputAction {
    IMAGE_EDITOR_INPUT_NONE,
    IMAGE_EDITOR_INPUT_EXIT,
    IMAGE_EDITOR_INPUT_REDO,
    IMAGE_EDITOR_INPUT_COMMAND,
    IMAGE_EDITOR_INPUT_LEADER,
    IMAGE_EDITOR_INPUT_MODIFIED
} ImageEditorInputAction;

typedef void (*ImageEditorUndoFn)(void *context, int buffer_id);

typedef struct ImageEditorPointer {
    int x, y;
    bool active, in_canvas;
    bool left_pressed, left_down, left_released, shift;
} ImageEditorPointer;

typedef struct ImageEditorPanDrag {
    bool active;
    int buffer_id;
    float start_mouse_x, start_mouse_y;
    int start_pan_x, start_pan_y;
} ImageEditorPanDrag;

#undef MEP_IMGEDIT_FIELD
#undef MEP_IMGEDIT_DEFAULT

struct EditorState;

#ifdef __cplusplus
extern "C" {
#endif

void editor_imgedit_layer_init(ImageEditorLayer *layer);
void editor_imgedit_layer_free(ImageEditorLayer *layer);
void editor_imgedit_layer_copy(ImageEditorLayer *layer, const ImageEditorLayer *source);
void editor_imgedit_layer_move(ImageEditorLayer *layer, ImageEditorLayer *source);
void editor_imgedit_init(ImageEditorSession *session);
void editor_imgedit_free(ImageEditorSession *session);
ImageEditorSession *editor_imgedit_find(const struct EditorState *editor, int buffer_id);
ImageEditorSession *editor_imgedit_at(const struct EditorState *editor, size_t index);
size_t editor_imgedit_count(const struct EditorState *editor);
void editor_imgedit_store(struct EditorState *editor, ImageEditorSession *session);
void editor_imgedit_remove(struct EditorState *editor, int buffer_id);
void editor_imgedit_free_all(struct EditorState *editor);
void editor_imgedit_checkpoint(ImageEditorSession *session, size_t limit);
bool editor_imgedit_history_step(ImageEditorSession *session, bool redo);

void editor_imgedit_resize(ImageEditorSession *session, int width, int height);
void editor_imgedit_zoom(ImageEditorSession *session, float zoom);
void editor_imgedit_wheel(ImageEditorSession *session, float dx, float dy);
ImageEditorInputAction editor_imgedit_keyboard(ImageEditorSession *session, int leader_key, bool has_bindings,
                                               size_t undo_limit, ImageEditorUndoFn undo, void *context);
bool editor_imgedit_pointer(ImageEditorSession *session, ImageEditorPointer pointer, size_t undo_limit);

void editor_imgedit_pan_drag(ImageEditorSession *session, ImageEditorPanDrag *drag, float x, float y,
                             bool active, bool in_canvas);
bool editor_imgedit_export(ImageEditorSession *session, const char *path);

void editor_imgedit_seed(ImageEditorSession *session, int buffer_id, int width, int height,
                         const unsigned char *pixels, RgbaColor fill);
void editor_imgedit_add_layer(ImageEditorSession *session, size_t undo_limit);
bool editor_imgedit_delete_layer(ImageEditorSession *session, size_t undo_limit);
bool editor_imgedit_duplicate_layer(ImageEditorSession *session, size_t undo_limit);
bool editor_imgedit_move_layer(ImageEditorSession *session, int delta, size_t undo_limit);
bool editor_imgedit_set_active_layer(ImageEditorSession *session, int index);
bool editor_imgedit_rename_layer(ImageEditorSession *session, int index, StrView name);
bool editor_imgedit_apply_pixels(ImageEditorSession *session, int index, const unsigned char *pixels,
                                 size_t length, size_t undo_limit);
bool editor_imgedit_blur_layer(ImageEditorSession *session, int index, int radius, size_t undo_limit);
void editor_imgedit_remember_color(ImageEditorSession *session, RgbaColor color);

bool editor_imgedit_stroke_to(ImageEditorSession *sess, int x0, int y0, int x1, int y1);
bool editor_imgedit_commit_line(ImageEditorSession *sess, int x0, int y0, int x1, int y1);
bool editor_imgedit_commit_rect(ImageEditorSession *sess, int x0, int y0, int x1, int y1, bool filled);
bool editor_imgedit_commit_ellipse(ImageEditorSession *sess, int x0, int y0, int x1, int y1, bool filled);
bool editor_imgedit_flood_fill(ImageEditorSession *sess, int x, int y);
bool editor_imgedit_pick_color(ImageEditorSession *sess, int x, int y);
bool editor_imgedit_delete_selection(ImageEditorSession *sess);
bool editor_imgedit_move_selection(ImageEditorSession *sess, int dx, int dy);
void editor_imgedit_composite(ImageEditorSession *sess);
bool editor_imgedit_selection_contains(const ImageEditorSelection *sel, int px, int py);
void editor_imgedit_selection_bounds(const ImageEditorSelection *sel, int width, int height,
                                     int *out_x0, int *out_y0, int *out_x1, int *out_y1);

#ifdef __cplusplus
}

inline ImageEditorLayer::ImageEditorLayer() { editor_imgedit_layer_init(this); }
inline ImageEditorLayer::~ImageEditorLayer() { editor_imgedit_layer_free(this); }
inline ImageEditorLayer::ImageEditorLayer(const ImageEditorLayer &other) : ImageEditorLayer() {
    editor_imgedit_layer_copy(this, &other);
}
inline ImageEditorLayer &ImageEditorLayer::operator=(const ImageEditorLayer &other) {
    editor_imgedit_layer_copy(this, &other);
    return *this;
}
inline ImageEditorLayer::ImageEditorLayer(ImageEditorLayer &&other) noexcept : ImageEditorLayer() {
    editor_imgedit_layer_move(this, &other);
}
inline ImageEditorLayer &ImageEditorLayer::operator=(ImageEditorLayer &&other) noexcept {
    editor_imgedit_layer_move(this, &other);
    return *this;
}
inline ImageEditorSession::ImageEditorSession() { editor_imgedit_init(this); }
inline ImageEditorSession::~ImageEditorSession() { editor_imgedit_free(this); }

static_assert(sizeof(mep_cxx::ListField<ImageEditorLayer>) == sizeof(ImageEditorLayers));
static_assert(sizeof(mep_cxx::ListField<ImageEditorPoint>) == sizeof(ImageEditorPoints));
static_assert(sizeof(mep_cxx::ListField<unsigned char>) == sizeof(ImageEditorPixels));
static_assert(sizeof(mep_cxx::ListField<RgbaColor>) == sizeof(ImageEditorColors));
#endif

#endif
