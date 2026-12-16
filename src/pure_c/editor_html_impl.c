// Buffer, pane and Lua hooks used by the HTML session store.
#include "editor.h"
#include "editor_html.h"
#include "lua_env.h"

bool editor_html_host_modified(const EditorState *e, int id) {
    return ed_buffer_at_2((EditorState *)e, (size_t)id)->modified;
}
int editor_html_host_current_buffer(const EditorState *e) {
    return ed_current_buffer_id((EditorState *)e);
}
void editor_html_host_show_buffer(EditorState *e, int id) {
    Pane *pane = ed_cur_pane(e);
    if (id >= 0) pane->buffer_id = id;
    pane->cursor = (CursorPos){0};
    pane->scroll_row = 0;
}
int editor_html_host_find_buffer(EditorState *e, StrView filename) {
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_in_active_workspace(e, (int)i)) continue;
        const BufferCore *buf = ed_buffer_at(e, i);
        if (!buf->deleted && sv_eq(str_view(&buf->filename), filename)) return (int)i;
    }
    return -1;
}
int editor_html_host_create_buffer(EditorState *e, StrView filename) {
    int id = ed_create_empty_buffer(e);
    editor_html_host_set_filename(e, id, filename);
    return id;
}
void editor_html_host_set_filename(EditorState *e, int id, StrView filename) {
    str_set(&ed_buffer_at(e, (size_t)id)->filename, filename);
}
void editor_html_host_filename(const EditorState *e, int id, Str *out) {
    str_set(out, str_view(&ed_buffer_at_2((EditorState *)e, (size_t)id)->filename));
}
void editor_html_host_set_lines(EditorState *e, int id, StrList *lines) {
    StrList *dst = &ed_buffer_at(e, (size_t)id)->lines;
    strlist_free(dst);
    *dst = *lines;
    *lines = (StrList){0};
}
void editor_html_host_text(const EditorState *e, int id, Str *out) {
    const StrList *lines = &ed_buffer_at_2((EditorState *)e, (size_t)id)->lines;
    for (size_t i = 0; i < lines->len; i++) {
        str_append(out, str_view(&lines->items[i]));
        str_push(out, '\n');
    }
}
void editor_html_host_sync_mode(EditorState *e) {
    ed_sync_mode_to_active_pane_buffer(e);
}
bool editor_html_host_has_command(const EditorState *e, const char *name) {
    return e->lua_ && strmap_has(&e->lua_commands_, sv_from_cstr(name));
}
bool editor_html_host_run_command(EditorState *e, const char *name, StrView arg) {
    const int *ref = strmap_get(&e->lua_commands_, sv_from_cstr(name));
    if (!ref || !e->lua_) return false;
    lua_env_call_ref_with_string(e->lua_, *ref, arg);
    return true;
}
void editor_html_host_open_search(EditorState *e, int id) {
    if (!e->lua_) return;
    Str arg = str_printf("%d", id);
    lua_env_call_global_2_strings(e->lua_, "mep_html_search", str_view(&arg), SV_LIT(""));
    str_free(&arg);
}
bool editor_html_host_is_mail(const EditorState *e, int id) {
    return ed_is_mail_buffer((EditorState *)e, id);
}
bool editor_html_host_mail_key(EditorState *e, int cp) {
    return ed_mail_html_key(e, cp);
}
void editor_html_host_enter_command(EditorState *e) {
    ed_enter_command(e);
}
bool editor_html_host_which_key(EditorState *e) {
    if (!e->whichkey_bindings_.len) return false;
    ed_trigger_which_key(e);
    return true;
}
void editor_html_host_preview_match(EditorState *e, int id, int index) {
    ed_set_picker_doc_preview(e, PICKER_DOC_PREVIEW_KIND_HTML, id, index);
}
bool ed_is_html_buffer(EditorState *e, int buffer_id) {
    return editor_html_find(e, buffer_id) != NULL;
}
const HtmlSession *ed_get_html(EditorState *e, int buffer_id) {
    return editor_html_find(e, buffer_id);
}
void ed_restyle_html_for_viewport(EditorState *e, int buffer_id, float viewport_w, float viewport_h, bool dark) {
    editor_html_restyle_for_viewport(e, buffer_id, viewport_w, viewport_h, dark);
}
void ed_sync_html_viewport_state(EditorState *e, int buffer_id, float scroll_y, float view_w, float view_h) {
    editor_html_sync_viewport_state(e, buffer_id, scroll_y, view_w, view_h);
}
void ed_advance_html_scroll_animation(EditorState *e, int buffer_id, float max_scroll, float dt) {
    editor_html_advance_scroll_animation(e, buffer_id, max_scroll, dt);
}
void ed_clear_html_fixed_panels(EditorState *e, int buffer_id) {
    editor_html_clear_fixed_panels(e, buffer_id);
}
void ed_add_html_fixed_panel(EditorState *e, int buffer_id, DomNode *node, float x, float y, float w, float h,
                             float max_scroll) {
    editor_html_add_fixed_panel(e, buffer_id, node, x, y, w, h, max_scroll);
}
bool ed_scroll_html_fixed_panel_at(EditorState *e, float mouse_x, float mouse_y, float dy) {
    return editor_html_scroll_fixed_panel_at(e, mouse_x, mouse_y, dy);
}
EdIntList ed_html_buffer_ids(EditorState *e) {
    EditorHtmlIdList ids = {0};
    editor_html_buffer_ids(e, &ids);
    return (EdIntList){ids.items, ids.len, ids.cap};
}
void ed_resize_html_viewport(EditorState *e, int buffer_id, int w, int h) {
    editor_html_resize_viewport(e, buffer_id, w, h);
}
void ed_clamp_html_scroll(EditorState *e, int buffer_id, float max_scroll) {
    editor_html_clamp_scroll(e, buffer_id, max_scroll);
}
void ed_advance_html_media(EditorState *e, int buffer_id, double seconds) {
    editor_html_advance_media(e, buffer_id, seconds);
}
bool ed_pump_html_scripts(EditorState *e, int buffer_id) {
    return editor_html_pump_scripts(e, buffer_id);
}
bool ed_settle_html_scripts(EditorState *e, int buffer_id, int budget_ms) {
    return editor_html_settle_scripts(e, buffer_id, budget_ms);
}
bool ed_click_html_node(EditorState *e, int buffer_id, DomNode *node) {
    return editor_html_click_node(e, buffer_id, node);
}
bool ed_hover_html_node(EditorState *e, int buffer_id, DomNode *node) {
    return editor_html_hover_node(e, buffer_id, node);
}
const DomNode *ed_html_focused_field(EditorState *e, int buffer_id) {
    return editor_html_focused_field(e, buffer_id);
}
void ed_open_html_in_place(EditorState *e, StrView origin, StrView source, const unsigned char *bytes, size_t len) {
    editor_html_open_in_place(e, origin, source, bytes, len);
}
void ed_reload_html_buffer(EditorState *e, int buffer_id, StrView origin, StrView source, const unsigned char *bytes,
                           size_t len) {
    editor_html_reload_buffer(e, buffer_id, origin, source, bytes, len);
}
void ed_navigate_html_buffer(EditorState *e, int buffer_id, StrView origin, StrView source, const unsigned char *bytes,
                             size_t len) {
    editor_html_navigate_buffer(e, buffer_id, origin, source, bytes, len);
}
bool ed_navigate_html_history(EditorState *e, int buffer_id, int direction) {
    return editor_html_navigate_history(e, buffer_id, direction);
}
void ed_begin_html_omnibar_edit(EditorState *e, int buffer_id) {
    editor_html_begin_omnibar_edit(e, buffer_id);
}
Str ed_html_title(EditorState *e, int buffer_id) {
    return str_from(editor_html_title(e, buffer_id));
}
HtmlSourceLineList ed_html_source_lines(EditorState *e, int buffer_id) {
    HtmlSourceLineList lines = {0};
    editor_html_source_lines(e, buffer_id, &lines);
    return lines;
}
void ed_scroll_html_to(EditorState *e, int buffer_id, float y) {
    editor_html_scroll_to(e, buffer_id, y);
}
void ed_request_html_lines(EditorState *e, int buffer_id) {
    editor_html_request_lines(e, buffer_id);
}
bool ed_take_html_lines_request(EditorState *e, int buffer_id) {
    return editor_html_take_lines_request(e, buffer_id);
}
bool ed_html_lines_stale(EditorState *e, int buffer_id, float total_h) {
    return editor_html_lines_stale(e, buffer_id, total_h);
}
void ed_set_html_lines(EditorState *e, int buffer_id, const HtmlTextLineList *lines, float total_h, bool open_picker) {
    HtmlTextLineList copy = {0};
    for (size_t i = 0; i < lines->len; i++) {
        HtmlTextLine line;
        html_text_line_init(&line);
        html_text_line_copy(&line, &lines->items[i]);
        array_push(&copy, line);
    }
    editor_html_set_lines(e, buffer_id, &copy, total_h, open_picker);
}
const HtmlMatchList *ed_html_find(EditorState *e, int buffer_id, StrView query) {
    return editor_html_find_text(e, buffer_id, query);
}
void ed_html_goto_match(EditorState *e, int buffer_id, int index) {
    editor_html_goto_match(e, buffer_id, index);
}
void ed_html_step_match(EditorState *e, HtmlSession *sess, int delta) {
    editor_html_step_match(e, sess, delta);
}
void ed_clear_html_search(EditorState *e, HtmlSession *sess) {
    editor_html_clear_search(e, sess);
}
void ed_convert_html_buffer_to_text(EditorState *e, int buffer_id) {
    editor_html_convert_to_text(e, buffer_id);
}
void ed_convert_text_buffer_to_html(EditorState *e, int buffer_id) {
    editor_html_convert_to_html(e, buffer_id);
}
int ed_html_toggle_view(EditorState *e) {
    return editor_html_toggle_view(e);
}
void ed_handle_html_input(EditorState *e) {
    editor_html_handle_input(e);
}
void ed_wheel_scroll_html(EditorState *e, float dx, float dy) {
    editor_html_wheel_scroll(e, dx, dy);
}
