#include "editor.h"
#include "base/fs.h"
#include "editor_image.h"
#include "editor_imgedit.h"

bool ed_is_image_buffer(EditorState *e, int buffer_id) { return editor_image_find(e, buffer_id) != NULL; }

const ImageSession *ed_get_image(EditorState *e, int buffer_id) { return editor_image_find(e, buffer_id); }

void ed_resize_image_viewport(EditorState *e, int buffer_id, int w, int h) {
    editor_image_resize(editor_image_find(e, buffer_id), w, h);
}

bool ed_decode_viewer_image(EditorState *e, StrView path, const unsigned char *bytes, size_t len, ImageData *doc,
                            Str *error) {
    Str detail = {0};
    bool ok = editor_image_decode(e, path, bytes, len, doc, &detail);
    if (!ok && error) str_set(error, str_view(&detail));
    str_free(&detail);
    return ok;
}

static bool decode_image(EditorState *e, StrView path, const unsigned char *bytes, size_t len, ImageData *doc) {
    Str error = {0};
    bool ok = ed_decode_viewer_image(e, path, bytes, len, doc, &error);
    if (!ok) {
        str_set(&e->status_message_, SV_LIT("E-\""));
        str_append(&e->status_message_, path);
        str_append_cstr(&e->status_message_, "\": ");
        str_append(&e->status_message_, str_view(&error));
    }
    str_free(&error);
    return ok;
}

void ed_open_image_in_place(EditorState *e, StrView path, const unsigned char *bytes, size_t len) {
    int id = -1;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_in_active_workspace(e, (int)i)) continue;
        const BufferCore *buf = ed_buffer_at(e, i);
        if (!buf->deleted && buf->filename.len && sv_eq(str_view(&buf->filename), path)) {
            id = (int)i;
            break;
        }
    }
    // Reopening a picture refreshes it from the supplied bytes, including
    // figures that the language UI periodically replaces at the same path.
    if (id < 0 || ed_is_image_buffer(e, id)) {
        ImageData doc = {0};
        if (!decode_image(e, path, bytes, len, &doc)) {
            image_data_free(&doc);
            return;
        }
        if (id < 0) {
            id = ed_create_empty_buffer(e);
            str_set(&ed_buffer_at(e, (size_t)id)->filename, path);
        }
        editor_image_store(e, id, &doc);
        image_data_free(&doc);
    } else if (image_is_svg_path(path)) {
        if (ed_buffer_at(e, (size_t)id)->modified) {
            str_set(&e->status_message_, SV_LIT("\""));
            str_append(&e->status_message_, path);
            str_append_cstr(&e->status_message_, "\" has unsaved changes -- showing the source (:w, then Ctrl-V to render)");
        } else if (!ed_convert_text_buffer_to_svg(e, id)) {
            return;
        }
    }
    // Seed against the old buffer so switching pictures preserves sibling tabs.
    Pane *pane = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, pane);
    if (pane->buffer_tabs.len) pane->buffer_tabs.items[pane->buffer_tab_index] = id;
    pane->buffer_id = id;
    pane->cursor = (CursorPos){0};
    pane->scroll_row = 0;
    if (ed_is_image_buffer(e, id)) str_clear(&e->status_message_);
}

static bool read_svg(EditorState *e, const BufferCore *buf, Str *contents) {
    if (fs_read_file(str_cstr(&buf->filename), contents)) return true;
    str_set(&e->status_message_, SV_LIT("E484: Can't open file \""));
    str_append(&e->status_message_, str_view(&buf->filename));
    str_push(&e->status_message_, '"');
    str_free(contents);
    return false;
}

void ed_convert_svg_buffer_to_text(EditorState *e, int buffer_id) {
    if (!ed_is_image_buffer(e, buffer_id)) return;
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    if (ed_get_image_editor(e, buffer_id)) {
        if (buf->modified) {
            ed_set_status_message(e, SV_LIT("E-The image editor has unsaved changes (:w name.png to keep them)"));
            return;
        }
        editor_imgedit_remove(e, buffer_id);
    }
    Str content = {0};
    if (!read_svg(e, buf, &content)) return;
    editor_image_remove(e, buffer_id);
    editor_buffer_lines_load_file_text(&buf->lines, str_view(&content));
    str_free(&content);
    if (!buf->lines.len) strlist_push(&buf->lines, SV_LIT(""));
    buf->modified = false;
    e->change_epoch_++;
}

bool ed_convert_text_buffer_to_svg(EditorState *e, int buffer_id) {
    if (ed_is_image_buffer(e, buffer_id)) return true;
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    if (buf->modified) {
        ed_set_status_message(e, SV_LIT("E-Unsaved changes: :w first, then render the SVG"));
        return false;
    }
    Str bytes = {0};
    if (!read_svg(e, buf, &bytes)) return false;
    ImageData doc = {0};
    bool ok = decode_image(e, str_view(&buf->filename), (const unsigned char *)bytes.ptr, bytes.len, &doc);
    str_free(&bytes);
    if (ok) {
        editor_image_store(e, buffer_id, &doc);
        strlist_free(&buf->lines);
        strlist_push(&buf->lines, SV_LIT(""));
        e->change_epoch_++;
    }
    image_data_free(&doc);
    return ok;
}

int ed_svg_toggle_view(EditorState *e) {
    int id = ed_cur_pane(e)->buffer_id;
    if (id < 0 || (size_t)id >= e->buffers_.len) return -1;
    if (!image_is_svg_path(str_view(&ed_buffer_at(e, (size_t)id)->filename))) return -1;
    if (ed_is_image_buffer(e, id)) ed_convert_svg_buffer_to_text(e, id);
    else ed_convert_text_buffer_to_svg(e, id);
    ed_cur_pane(e)->cursor = (CursorPos){0};
    ed_cur_pane(e)->scroll_row = 0;
    ed_sync_mode_to_active_pane_buffer(e);
    return ed_is_image_buffer(e, id) ? 1 : 0;
}

void ed_handle_image_input(EditorState *e) {
    ImageSession *session = editor_image_find(e, ed_cur_pane(e)->buffer_id);
    if (!session) {
        e->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    int ref = 0;
    switch (editor_image_input(session, image_is_svg_path(str_view(&ed_buf(e)->filename)),
                               e->whichkey_bindings_.len != 0, (int)e->leader_key_, &ref)) {
        case EDITOR_IMAGE_LUA: ed_call_lua_ref(e, ref); break;
        case EDITOR_IMAGE_COMMAND: ed_enter_command(e); break;
        case EDITOR_IMAGE_WHICH_KEY: ed_trigger_which_key(e); break;
        case EDITOR_IMAGE_EDIT: ed_enter_image_editor(e); break;
        case EDITOR_IMAGE_TOGGLE_SVG: ed_svg_toggle_view(e); break;
        case EDITOR_IMAGE_NONE: break;
    }
}

void ed_wheel_scroll_image(EditorState *e, float dx, float dy) {
    editor_image_wheel(editor_image_find(e, ed_cur_pane(e)->buffer_id), dx, dy);
}
