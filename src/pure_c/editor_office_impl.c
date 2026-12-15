#include "editor.h"
#include "editor_office.h"
#include "base/fs.h"
#include "base/mem.h"
#include "image_doc.h"
#include <stdlib.h>

void ed_reload_office_buffer(EditorState *e, int buffer_id, StrView path, const unsigned char *bytes, size_t len) {
    editor_office_reload(e, buffer_id, path, bytes, len);
}

bool ed_is_office_buffer(EditorState *e, int buffer_id) {
    return editor_office_find(e, buffer_id) != NULL;
}

const OfficeSession *ed_get_office(EditorState *e, int buffer_id) {
    return editor_office_find(e, buffer_id);
}

OfficeSession *ed_get_office_mutable(EditorState *e, int buffer_id) {
    return editor_office_find(e, buffer_id);
}

void ed_resize_office_viewport(EditorState *e, int buffer_id, int w, int h) {
    editor_office_resize_viewport(e, buffer_id, w, h);
}

void ed_toggle_office_format(EditorState *e, char which) {
    editor_office_toggle_format(e, which);
}

bool ed_office_format_active(EditorState *e, char which) {
    return editor_office_format_active(e, which);
}

void ed_set_office_font_family(EditorState *e, DocFontFamily family) {
    editor_office_set_font_family(e, family);
}

void ed_set_office_font_size_pt(EditorState *e, float pt) {
    editor_office_set_font_size(e, pt);
}

void ed_set_office_color(EditorState *e, unsigned char r, unsigned char g, unsigned char b) {
    editor_office_set_color(e, r, g, b);
}

void ed_clear_office_color(EditorState *e) {
    editor_office_clear_color(e);
}

void ed_set_office_highlight(EditorState *e, unsigned char r, unsigned char g, unsigned char b) {
    editor_office_set_highlight(e, r, g, b);
}

void ed_clear_office_highlight(EditorState *e) {
    editor_office_clear_highlight(e);
}

void ed_toggle_office_superscript(EditorState *e) {
    editor_office_toggle_script(e, true);
}

void ed_toggle_office_subscript(EditorState *e) {
    editor_office_toggle_script(e, false);
}

void ed_set_office_alignment(EditorState *e, DocAlign align) {
    editor_office_set_alignment(e, align);
}

bool ed_office_alignment_active(EditorState *e, DocAlign align) {
    return editor_office_alignment_active(e, align);
}

void ed_set_office_list_kind(EditorState *e, DocListKind kind) {
    editor_office_set_list_kind(e, kind);
}

bool ed_office_list_kind_active(EditorState *e, DocListKind kind) {
    return editor_office_list_kind_active(e, kind);
}

void ed_insert_office_text(EditorState *e, StrView utf8) {
    editor_office_insert_text(e, utf8);
}

void ed_enter_office_table(EditorState *e, int table_ref) {
    editor_office_enter_table(e, table_ref);
}

void ed_exit_office_table(EditorState *e) {
    editor_office_exit_table(e);
}

void ed_move_office_table_cell(EditorState *e, int dr, int dc) {
    editor_office_move_table_cell(e, dr, dc);
}

void ed_set_office_scroll(EditorState *e, int buffer_id, int scroll_para, int scroll_line_in_para) {
    editor_office_set_scroll(e, buffer_id, scroll_para, scroll_line_in_para);
}

void ed_set_office_scroll_follow_cursor_para(EditorState *e, int buffer_id, int cursor_para) {
    editor_office_set_scroll_follow(e, buffer_id, cursor_para);
}

void ed_set_office_cursor_para(EditorState *e, int buffer_id, int para) {
    editor_office_set_cursor_para(e, buffer_id, para);
}

void ed_set_office_zoom(EditorState *e, float factor) {
    editor_office_set_zoom(e, factor);
}

void ed_undo_office(EditorState *e) {
    editor_office_undo(e);
}

void ed_redo_office(EditorState *e) {
    editor_office_redo(e);
}

bool ed_move_office_cursor_visual_line(EditorState *e, OfficeSession *sess, int dir) {
    (void)e;
    return editor_office_move_visual_line(sess, dir);
}

void ed_handle_office_normal_input(EditorState *e) {
    editor_office_handle_normal_input(e);
}

void ed_handle_office_insert_input(EditorState *e) {
    editor_office_handle_insert_input(e);
}

void ed_handle_office_visual_input(EditorState *e) {
    editor_office_handle_visual_input(e);
}

void ed_push_undo_office(EditorState *e) {
    editor_office_push_undo(e);
}

bool ed_office_superscript_active_internal(EditorState *e, bool super) {
    return editor_office_script_active(e, super);
}

void ed_wheel_scroll_office(EditorState *e, float dx, float dy) {
    editor_office_wheel(e, dx, dy);
}

int ed_office_host_current_buffer(EditorState *e) {
    return ed_cur_pane(e)->buffer_id;
}
void ed_office_host_enter_command(EditorState *e) {
    ed_enter_command(e);
}
bool ed_office_host_leader(EditorState *e) {
    if (!e->whichkey_bindings_.len) return false;
    ed_trigger_which_key(e);
    return true;
}

int editor_office_host_current_buffer(const EditorState *e) {
    return ed_office_host_current_buffer((EditorState *)e);
}
void editor_office_host_enter_command(EditorState *e) {
    ed_office_host_enter_command(e);
}
bool editor_office_host_leader(EditorState *e) {
    return ed_office_host_leader(e);
}

void ed_set_office_cursor_wrap_lines(EditorState *e, int id, int para, const EdIntPairList *lines) {
    EditorOfficeWrapLine *wrap = xmalloc(xmul(lines->len, sizeof *wrap));
    for (size_t i = 0; i < lines->len; ++i)
        wrap[i] = (EditorOfficeWrapLine){lines->items[i].first, lines->items[i].second};
    editor_office_set_cursor_wrap_lines(e, id, para, wrap, lines->len);
    free(wrap);
}

void ed_open_office_in_place(EditorState *e, StrView path, const unsigned char *bytes, size_t len) {
    int id = -1;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_in_active_workspace(e, (int)i)) continue;
        BufferCore *buf = ed_buffer_at(e, i);
        if (!buf->deleted && buf->filename.len && sv_eq(str_view(&buf->filename), path)) {
            id = (int)i;
            break;
        }
    }
    if (id < 0) {
        OfficeDocument doc;
        office_doc_init(&doc);
        Str error = {0};
        if (!editor_office_load(path, bytes, len, &doc, &error)) {
            str_set(&e->status_message_, SV_LIT("E-\""));
            str_append(&e->status_message_, path);
            str_append_cstr(&e->status_message_, "\": ");
            str_append(&e->status_message_, str_view(&error));
            str_free(&error);
            office_doc_free(&doc);
            return;
        }
        str_free(&error);
        id = ed_create_empty_buffer(e);
        str_set(&ed_buffer_at(e, (size_t)id)->filename, path);
        editor_office_create(e, id, &doc, bytes, len);
    }
    Pane *pane = ed_cur_pane(e);
    pane->buffer_id = id;
    pane->cursor = (CursorPos){0};
    pane->scroll_row = 0;
    e->pending_g_ = false;
    str_clear(&e->status_message_);
}

typedef struct OfficeFormatAction {
    void (*apply)(void *, DocFormat *);
    void *ctx;
} OfficeFormatAction;

static void apply_format(DocFormat *fmt, void *ctx) {
    OfficeFormatAction *action = ctx;
    action->apply(action->ctx, fmt);
}

void ed_apply_office_format_field_over_selection(EditorState *e, void (*apply)(void *, DocFormat *), void *ctx) {
    OfficeFormatAction action = {apply, ctx};
    editor_office_apply_format(e, apply_format, &action);
}

typedef struct OfficePrompt {
    EditorState *editor;
    int id, rows;
} OfficePrompt;

static EditorPromptCallback prompt_callback(EditorState *e, int id, int rows, void (*fn)(void *, StrView)) {
    OfficePrompt *prompt = xmalloc(sizeof *prompt);
    *prompt = (OfficePrompt){e, id, rows};
    return (EditorPromptCallback){fn, prompt, free};
}

static void insert_math(void *ctx, StrView latex) {
    OfficePrompt *p = ctx;
    editor_office_insert_math(p->editor, p->id, latex);
}

static int dimension(StrView text, int limit) {
    Str value = str_from(text);
    int n = atoi(str_cstr(&value));
    str_free(&value);
    return n < 1 ? 1 : n > limit ? limit : n;
}

static void insert_table(void *ctx, StrView cols) {
    OfficePrompt *p = ctx;
    editor_office_insert_table(p->editor, p->id, p->rows, dimension(cols, 20));
}

static void prompt_columns(void *ctx, StrView rows) {
    OfficePrompt *p = ctx;
    EditorPromptCallback cb = prompt_callback(p->editor, p->id, dimension(rows, 50), insert_table);
    ed_begin_prompt_native(p->editor, SV_LIT("Insert table (cols):"), SV_LIT("2"), cb, false);
}

static void insert_image(void *ctx, StrView path) {
    if (!path.len) return;
    OfficePrompt *p = ctx;
    Str filename = str_from(path), bytes = {0}, error = {0};
    ImageData probe = {0};
    if (!fs_read_file(str_cstr(&filename), &bytes))
        str_appendf(&error, "Insert image: can't read \"%s\"", str_cstr(&filename));
    else if (!image_data_load(&probe, (const unsigned char *)bytes.ptr, bytes.len))
        str_appendf(&error, "Insert image: \"%s\" isn't a decodable image", str_cstr(&filename));
    else
        editor_office_insert_image(p->editor, p->id, str_view(&bytes), probe.width, probe.height);
    if (error.len) ed_notify(p->editor, str_view(&error), EDITOR_NOTIFY_ERROR);
    image_data_free(&probe);
    str_free(&error);
    str_free(&filename);
    str_free(&bytes);
}

void ed_insert_office_math(EditorState *e) {
    int id = ed_cur_pane(e)->buffer_id;
    if (ed_is_office_buffer(e, id))
        ed_begin_prompt_native(e, SV_LIT("Insert math (LaTeX):"), SV_LIT(""), prompt_callback(e, id, 0, insert_math),
                               false);
}

void ed_insert_office_table_prompt(EditorState *e) {
    int id = ed_cur_pane(e)->buffer_id;
    if (ed_is_office_buffer(e, id))
        ed_begin_prompt_native(e, SV_LIT("Insert table (rows):"), SV_LIT("2"),
                               prompt_callback(e, id, 0, prompt_columns), false);
}

void ed_insert_office_image_prompt(EditorState *e) {
    int id = ed_cur_pane(e)->buffer_id;
    if (ed_is_office_buffer(e, id))
        ed_begin_prompt_native(e, SV_LIT("Insert image (path):"), SV_LIT(""), prompt_callback(e, id, 0, insert_image),
                               false);
}
