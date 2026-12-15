#include "editor.h"
#include "editor_pres.h"
#include <stdio.h>

bool ed_is_pres_buffer(EditorState *e, int buffer_id) {
    return editor_pres_find(e, buffer_id) != NULL;
}

const PresSession *ed_get_pres(EditorState *e, int buffer_id) {
    return editor_pres_find(e, buffer_id);
}

PresSession *ed_get_pres_mutable(EditorState *e, int buffer_id) {
    return editor_pres_find(e, buffer_id);
}

PresShape *ed_pres_selected_shape(EditorState *e, PresSession *sess) {
    (void)e;
    return editor_pres_selected_shape(sess);
}

PresSlide *ed_pres_current_slide(EditorState *e, PresSession *sess) {
    (void)e;
    return editor_pres_current_slide(sess);
}

void ed_pres_push_undo(EditorState *e, PresSession *sess) {
    (void)e;
    editor_pres_push_undo(sess);
}

void ed_pres_mark_modified(EditorState *e, PresSession *sess) {
    editor_pres_mark_modified(e, sess);
}

void ed_pres_undo(EditorState *e, PresSession *sess) {
    editor_pres_undo(e, sess);
}

void ed_pres_redo(EditorState *e, PresSession *sess) {
    editor_pres_redo(e, sess);
}

void ed_pres_goto_slide(EditorState *e, PresSession *sess, int slide) {
    editor_pres_goto_slide(e, sess, slide);
}

void ed_pres_select(EditorState *e, PresSession *sess, int shape) {
    editor_pres_select(e, sess, shape);
}

int ed_pres_shape_at(EditorState *e, const PresSession *sess, double x, double y) {
    (void)e;
    return editor_pres_shape_at(sess, x, y);
}

void ed_pres_add_slide(EditorState *e, PresSession *sess, bool duplicate) {
    editor_pres_add_slide(e, sess, duplicate);
}

void ed_pres_delete_slide(EditorState *e, PresSession *sess) {
    editor_pres_delete_slide(e, sess);
}

void ed_pres_move_slide(EditorState *e, PresSession *sess, int delta) {
    editor_pres_move_slide(e, sess, delta);
}

void ed_pres_add_shape(EditorState *e, PresSession *sess, PresShapeKind kind) {
    editor_pres_add_shape(e, sess, kind);
}

bool ed_pres_insert_image(EditorState *e, PresSession *sess, StrView path) {
    return editor_pres_insert_image(e, sess, path);
}

void ed_pres_delete_shape(EditorState *e, PresSession *sess) {
    editor_pres_delete_shape(e, sess);
}

void ed_pres_duplicate_shape(EditorState *e, PresSession *sess) {
    editor_pres_duplicate_shape(e, sess);
}

void ed_pres_copy_shape(EditorState *e, PresSession *sess) {
    editor_pres_copy_shape(e, sess);
}

void ed_pres_paste_shape(EditorState *e, PresSession *sess) {
    editor_pres_paste_shape(e, sess);
}

void ed_pres_restack(EditorState *e, PresSession *sess, int delta) {
    editor_pres_restack(e, sess, delta);
}

void ed_pres_toggle_style(EditorState *e, PresSession *sess, char which) {
    editor_pres_toggle_style(e, sess, which);
}

void ed_pres_step_font_size(EditorState *e, PresSession *sess, double factor) {
    editor_pres_step_font_size(e, sess, factor);
}

void ed_pres_set_align(EditorState *e, PresSession *sess, PresAlign align) {
    editor_pres_set_align(e, sess, align);
}

void ed_pres_toggle_bullets(EditorState *e, PresSession *sess) {
    editor_pres_toggle_bullets(e, sess);
}

void ed_pres_set_color(EditorState *e, PresSession *sess, int which, StrView rgb) {
    editor_pres_set_color(e, sess, which, rgb);
}

void ed_pres_set_background(EditorState *e, PresSession *sess, StrView rgb) {
    editor_pres_set_background(e, sess, rgb);
}

void ed_pres_begin_text(EditorState *e, PresSession *sess, int para, int off) {
    editor_pres_begin_text(e, sess, para, off);
}

void ed_pres_math(EditorState *e, PresSession *sess, StrView tex) {
    editor_pres_math(e, sess, tex);
}

void ed_pres_edit_equation(EditorState *e, PresSession *sess) {
    editor_pres_edit_equation(e, sess);
}

void ed_pres_end_text(EditorState *e, PresSession *sess) {
    editor_pres_end_text(e, sess);
}

void ed_pres_set_shape_text(EditorState *e, PresSession *sess, StrView text) {
    editor_pres_set_shape_text(e, sess, text);
}

void ed_pres_toggle_presenting(EditorState *e, PresSession *sess) {
    editor_pres_toggle_presenting(e, sess);
}

void ed_handle_pres_normal_input(EditorState *e) {
    editor_pres_handle_normal_input(e);
}

void ed_handle_pres_insert_input(EditorState *e) {
    editor_pres_handle_insert_input(e);
}

void ed_pres_insert_text(EditorState *e, PresSession *sess, StrView text) {
    editor_pres_insert_text(e, sess, text);
}

void ed_pres_backspace(EditorState *e, PresSession *sess, bool forward) {
    editor_pres_backspace(e, sess, forward);
}

void ed_pres_split_paragraph(EditorState *e, PresSession *sess) {
    editor_pres_split_paragraph(e, sess);
}

void ed_wheel_pres(EditorState *e, float dy) {
    editor_pres_wheel(e, dy);
}

void editor_pres_host_mark_buffer(EditorState *e, int id) {
    if (id >= 0 && id < ed_buffer_count_for_lua(e)) ed_buffer_at(e, (size_t)id)->modified = true;
}

void ed_pres_host_enter_command(EditorState *e) {
    ed_enter_command(e);
}
void ed_pres_host_begin_command(EditorState *e, const char *text) {
    ed_begin_command(e, sv_from_cstr(text));
}
bool ed_pres_host_leader(EditorState *e) {
    if (!e->whichkey_bindings_.len) return false;
    ed_trigger_which_key(e);
    return true;
}
int ed_pres_host_current_buffer(EditorState *e) {
    return ed_cur_pane(e)->buffer_id;
}

void editor_pres_host_enter_command(EditorState *e) {
    ed_pres_host_enter_command(e);
}
void editor_pres_host_begin_command(EditorState *e, const char *text) {
    ed_pres_host_begin_command(e, text);
}
bool editor_pres_host_leader(EditorState *e) {
    return ed_pres_host_leader(e);
}
int editor_pres_host_current_buffer(const EditorState *e) {
    return ed_pres_host_current_buffer((EditorState *)e);
}

static int create_presentation(EditorState *e, StrView path, PresDeck *deck) {
    int id = ed_create_empty_buffer(e);
    str_set(&ed_buffer_at(e, (size_t)id)->filename, path);
    editor_pres_create(e, id, deck);
    return id;
}

static void show_presentation(EditorState *e, int id) {
    Pane *pane = ed_cur_pane(e);
    pane->buffer_id = id;
    pane->cursor = (CursorPos){0};
    pane->scroll_row = 0;
}

int ed_new_presentation_buffer(EditorState *e, StrView path) {
    PresDeck deck;
    pres_deck_init(&deck);
    pres_new_presentation(&deck);
    int id = create_presentation(e, path, &deck);
    show_presentation(e, id);
    e->mode_ = EDITOR_MODE_PRES_NORMAL;
    str_set(&e->status_message_, SV_LIT("new presentation "));
    str_append(&e->status_message_, path.len ? path : SV_LIT("(:w name.pptx or name.odp to save)"));
    return id;
}

void ed_open_pres_in_place(EditorState *e, StrView path) {
    int id = -1;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_in_active_workspace(e, (int)i)) continue;
        BufferCore *buf = ed_buffer_at(e, i);
        if (!buf->deleted && buf->filename.len && sv_eq(str_view(&buf->filename), path) &&
            ed_is_pres_buffer(e, (int)i)) {
            id = (int)i;
            break;
        }
    }
    if (id < 0) {
        PresDeck deck;
        pres_deck_init(&deck);
        Str filename = str_from(path);
        FILE *probe = fopen(str_cstr(&filename), "rb");
        str_clear(&e->status_message_);
        if (!probe) {
            pres_new_presentation(&deck);
            str_appendf(&e->status_message_, "\"%s\" [New presentation]", str_cstr(&filename));
        } else {
            fclose(probe);
            Str error = {0};
            if (!pres_load(str_view(&filename), &deck, &error)) {
                str_appendf(&e->status_message_, "E: \"%s\": %s", str_cstr(&filename), str_cstr(&error));
                str_free(&error);
                str_free(&filename);
                pres_deck_free(&deck);
                return;
            }
            str_free(&error);
            str_appendf(&e->status_message_, "\"%s\" %zu slide%s", str_cstr(&filename), deck.slides.len,
                        deck.slides.len == 1 ? "" : "s");
        }
        id = create_presentation(e, str_view(&filename), &deck);
        str_free(&filename);
    }
    show_presentation(e, id);
    e->pending_g_ = false;
}

bool ed_pres_export(EditorState *e, PresSession *sess, StrView path, Str *error) {
    (void)e;
    return editor_pres_export(sess, path, error);
}
