#include "editor.h"
#include "editor_image.h"
#include "editor_imgedit.h"

static void undo_image(void *ctx, int buffer_id) {
    ed_undo_image_editor(ctx, buffer_id);
}

bool ed_is_image_editor_active(EditorState *e, int buffer_id) {
    const ImageEditorSession *session = ed_get_image_editor(e, buffer_id);
    return session && session->active;
}

const ImageEditorSession *ed_get_image_editor(EditorState *e, int buffer_id) {
    return editor_imgedit_find(e, buffer_id);
}

ImageEditorSession *ed_get_image_editor_mutable(EditorState *e, int buffer_id) {
    return editor_imgedit_find(e, buffer_id);
}

void ed_enter_image_editor(EditorState *e) {
    int buffer_id = ed_cur_pane(e)->buffer_id;
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (session) {
        session->active = true;
        e->mode_ = EDITOR_MODE_IMAGE_EDITOR;
        return;
    }
    const ImageSession *image = ed_get_image(e, buffer_id);
    if (!image || !image->doc)
        return;
    const ImageData doc = *image->doc;
    if (doc.width <= 0 || doc.height <= 0)
        return;
    ImageEditorSession sess;
    editor_imgedit_init(&sess);
    editor_imgedit_seed(&sess, buffer_id, doc.width, doc.height, doc.pixels, (RgbaColor){0});
    // Start from the plain viewer's own pan/zoom so opening the editor
    // doesn't visually jump.
    sess.zoom = image->zoom;
    sess.pan_x = image->pan_x;
    sess.pan_y = image->pan_y;
    editor_imgedit_store(e, &sess);
    e->mode_ = EDITOR_MODE_IMAGE_EDITOR;
}

void ed_exit_image_editor(EditorState *e) {
    if (!ed_is_image_buffer(e, ed_cur_pane(e)->buffer_id))
        return;
    // Deliberately doesn't erase the session from image_editors_ -- layers/
    // undo history/tool state all survive so re-pressing 'e' resumes
    // exactly where this left off (see EnterImageEditor's own comment).
    ImageEditorSession *session = ed_get_image_editor_mutable(e, ed_cur_pane(e)->buffer_id);
    if (session)
        session->active = false;
    e->mode_ = EDITOR_MODE_IMAGE;
}

void ed_resize_image_editor_viewport(EditorState *e, int buffer_id, int w, int h) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (session)
        editor_imgedit_resize(session, w, h);
}

void ed_apply_image_editor_zoom(EditorState *e, ImageEditorSession *sess, float new_zoom) {
    (void)e;
    editor_imgedit_zoom(sess, new_zoom);
}

void ed_wheel_scroll_image_editor(EditorState *e, float dx, float dy) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, ed_cur_pane(e)->buffer_id);
    if (session)
        editor_imgedit_wheel(session, dx, dy);
}

void ed_push_undo_image_editor(EditorState *e, int buffer_id) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (!session)
        return;
    editor_imgedit_checkpoint(session, kMaxUndo);
}

void ed_image_editor_mark_modified(EditorState *e, ImageEditorSession *sess) {
    ed_buffer_at(e, (size_t)sess->buffer_id)->modified = true;
    sess->dirty = true;
}

void ed_undo_image_editor(EditorState *e, int buffer_id) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (!session)
        return;
    if (!editor_imgedit_history_step(session, false)) {
        str_set(&e->status_message_, SV_LIT("Already at oldest change"));
        return;
    }
    ed_image_editor_mark_modified(e, session);
}

void ed_redo_image_editor(EditorState *e, int buffer_id) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (!session)
        return;
    if (!editor_imgedit_history_step(session, true)) {
        str_set(&e->status_message_, SV_LIT("Already at newest change"));
        return;
    }
    ed_image_editor_mark_modified(e, session);
}

void ed_image_editor_push_recent_color(EditorState *e, ImageEditorSession *sess, RgbaColor color) {
    (void)e;
    editor_imgedit_remember_color(sess, color);
}

void ed_image_editor_composite(EditorState *e, ImageEditorSession *sess) {
    (void)e;
    editor_imgedit_composite(sess);
}

void ed_image_editor_add_layer(EditorState *e, int buffer_id) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (!session)
        return;
    editor_imgedit_add_layer(session, kMaxUndo);
    ed_image_editor_mark_modified(e, session);
}

void ed_image_editor_delete_layer(EditorState *e, int buffer_id) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (!session)
        return;
    if (session->layers.len <= 1) {
        str_set(&e->status_message_, SV_LIT("Cannot delete the last layer"));
        return;
    }
    if (editor_imgedit_delete_layer(session, kMaxUndo))
        ed_image_editor_mark_modified(e, session);
}

void ed_image_editor_duplicate_layer(EditorState *e, int buffer_id) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (session && editor_imgedit_duplicate_layer(session, kMaxUndo))
        ed_image_editor_mark_modified(e, session);
}

void ed_image_editor_move_layer(EditorState *e, int buffer_id, int delta) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (session && editor_imgedit_move_layer(session, delta, kMaxUndo))
        ed_image_editor_mark_modified(e, session);
}

bool ed_save_image_editor_png(EditorState *e, ImageEditorSession *sess, StrView path) {
#if defined(__EMSCRIPTEN__)
    (void)sess;
    (void)path;
    str_set(&e->status_message_,
            SV_LIT("E-Image editor save isn't supported in the browser build yet (see IMAGE_EDITOR.md)"));
    return false;
#else
    Str filename = str_from(path);
    bool ok = editor_imgedit_export(sess, str_cstr(&filename));
    str_set(&e->status_message_, ok ? SV_LIT("\"") : SV_LIT("E212: Can't write \""));
    str_append(&e->status_message_, str_view(&filename));
    str_append_cstr(&e->status_message_, ok ? "\" written" : "\"");
    str_free(&filename);
    return ok;
#endif
}

int ed_new_image_editor_buffer(EditorState *e, int width, int height, RgbaColor fill) {
    if (width <= 0 || height <= 0)
        return -1;
    int buffer_id = ed_create_empty_buffer(e);
    ImageEditorSession sess;
    editor_imgedit_init(&sess);
    editor_imgedit_seed(&sess, buffer_id, width, height, NULL, fill);
    editor_imgedit_store(e, &sess);
    Pane *pane = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, pane);
    pane->buffer_tabs.items[pane->buffer_tab_index] = buffer_id;
    pane->buffer_id = buffer_id;
    pane->cursor = (CursorPos){0};
    pane->scroll_row = 0;
    e->mode_ = EDITOR_MODE_IMAGE_EDITOR;
    str_clear(&e->status_message_);
    return buffer_id;
}

bool ed_image_editor_set_active_layer(EditorState *e, int buffer_id, int layer_index) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    return session && editor_imgedit_set_active_layer(session, layer_index);
}

bool ed_image_editor_rename_layer(EditorState *e, int buffer_id, int layer_index, StrView name) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    return session && editor_imgedit_rename_layer(session, layer_index, name);
}

bool ed_image_editor_apply_pixels(EditorState *e, int buffer_id, int layer_index, const EdByteList *pixels) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (!session || !editor_imgedit_apply_pixels(session, layer_index, pixels->items, pixels->len, kMaxUndo))
        return false;
    ed_image_editor_mark_modified(e, session);
    return true;
}

bool ed_image_editor_blur_layer(EditorState *e, int buffer_id, int layer_index, int radius) {
    ImageEditorSession *session = ed_get_image_editor_mutable(e, buffer_id);
    if (!session || !editor_imgedit_blur_layer(session, layer_index, radius, kMaxUndo))
        return false;
    ed_image_editor_mark_modified(e, session);
    return true;
}

bool ed_image_editor_export_png(EditorState *e, int buffer_id, StrView path) {
    ImageEditorSession *sess = ed_get_image_editor_mutable(e, buffer_id);
    if (!sess || !ed_save_image_editor_png(e, sess, path))
        return false;
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    // Exporting a copy of a named buffer leaves changes pending in its file.
    if (!buf->filename.len)
        buf->modified = false;
    else {
        Str resolved = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
        if (sv_eq(str_view(&resolved), path))
            buf->modified = false;
        str_free(&resolved);
    }
    return true;
}

void ed_handle_image_editor_input(EditorState *e) {
    ImageEditorSession *sess = ed_get_image_editor_mutable(e, ed_cur_pane(e)->buffer_id);
    if (!sess) {
        e->mode_ = EDITOR_MODE_NORMAL;
        return;
    }

    switch (
        editor_imgedit_keyboard(sess, (int)e->leader_key_, e->whichkey_bindings_.len != 0, kMaxUndo, undo_image, e)) {
    case IMAGE_EDITOR_INPUT_EXIT:
        ed_exit_image_editor(e);
        break;
    case IMAGE_EDITOR_INPUT_REDO:
        ed_redo_image_editor(e, sess->buffer_id);
        break;
    case IMAGE_EDITOR_INPUT_COMMAND:
        ed_enter_command(e);
        break;
    case IMAGE_EDITOR_INPUT_LEADER:
        ed_trigger_which_key(e);
        break;
    case IMAGE_EDITOR_INPUT_MODIFIED:
        ed_image_editor_mark_modified(e, sess);
        break;
    case IMAGE_EDITOR_INPUT_NONE:
        break;
    }
}

void ed_handle_image_editor_pointer(EditorState *e, ImageEditorSession *sess, ImageEditorPointer pointer) {
    if (editor_imgedit_pointer(sess, pointer, kMaxUndo))
        ed_image_editor_mark_modified(e, sess);
}

void ImageEditorSelectionBounds(const ImageEditorSelection *sel, int width, int height, int *x0, int *y0, int *x1,
                                int *y1) {
    editor_imgedit_selection_bounds(sel, width, height, x0, y0, x1, y1);
}
