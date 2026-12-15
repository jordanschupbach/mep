#ifndef MEP_EDITOR_IMAGE_H
#define MEP_EDITOR_IMAGE_H

#include "image_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;

typedef struct ImageSession {
    int buffer_id;
    ImageData *doc;
    int pan_x, pan_y;
    int viewport_w, viewport_h;
    float zoom;
    bool fit_to_pane;
    int decode_generation;
    int nav_prev_ref, nav_next_ref;
    int return_ref;
    bool theme_colors;
} ImageSession;

ImageSession *editor_image_find(const struct EditorState *editor, int buffer_id);
ImageSession *editor_image_at(const struct EditorState *editor, size_t index);
size_t editor_image_count(const struct EditorState *editor);
// Transfer decoded pixels and preserve an existing session's view settings.
void editor_image_store(struct EditorState *editor, int buffer_id, ImageData *doc);
void editor_image_remove(struct EditorState *editor, int buffer_id);
void editor_image_free_all(struct EditorState *editor);
void editor_image_resize(ImageSession *session, int w, int h);
void editor_image_zoom(ImageSession *session, float zoom);
void editor_image_pan_limits(const ImageSession *session, int *x, int *y);

bool editor_image_decode(const struct EditorState *editor, StrView path, const unsigned char *bytes, size_t len,
                         ImageData *doc, Str *error);

typedef enum EditorImageAction {
    EDITOR_IMAGE_NONE,
    EDITOR_IMAGE_LUA,
    EDITOR_IMAGE_COMMAND,
    EDITOR_IMAGE_WHICH_KEY,
    EDITOR_IMAGE_EDIT,
    EDITOR_IMAGE_TOGGLE_SVG,
} EditorImageAction;

EditorImageAction editor_image_input(ImageSession *session, bool svg, bool has_which_key, int leader, int *lua_ref);
void editor_image_wheel(ImageSession *session, float dx, float dy);

#ifdef __cplusplus
}
#endif

#endif
