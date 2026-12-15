#include "editor.h"
#include "editor_html.h"

// The plain text editor can still open HTML source files. No browser
// sessions exist, including when shared view and accessibility code probes.
HtmlSession *editor_html_find(const EditorState *editor, int buffer_id) {
    (void)editor;
    (void)buffer_id;
    return NULL;
}
bool editor_html_session_remove(EditorState *editor, int buffer_id) {
    (void)editor;
    (void)buffer_id;
    return false;
}
void editor_html_free_all(EditorState *editor) { (void)editor; }
void editor_html_handle_input(EditorState *editor) { (void)editor; }
void editor_html_wheel_scroll(EditorState *editor, float dx, float dy) {
    (void)editor;
    (void)dx;
    (void)dy;
}

static void unavailable(EditorState *e) {
    ed_set_status_message(e, SV_LIT("The HTML pane is not in the pure-C build yet"));
}

bool ed_is_html_buffer(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
    return false;
}
const HtmlSession *ed_get_html(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
    return NULL;
}
void ed_restyle_html_for_viewport(EditorState *e, int buffer_id, float viewport_w, float viewport_h, bool dark) {
    (void)e;
    (void)buffer_id;
    (void)viewport_w;
    (void)viewport_h;
    (void)dark;
}
void ed_sync_html_viewport_state(EditorState *e, int buffer_id, float scroll_y, float view_w, float view_h) {
    (void)e;
    (void)buffer_id;
    (void)scroll_y;
    (void)view_w;
    (void)view_h;
}
void ed_advance_html_scroll_animation(EditorState *e, int buffer_id, float max_scroll, float dt) {
    (void)e;
    (void)buffer_id;
    (void)max_scroll;
    (void)dt;
}
void ed_clear_html_fixed_panels(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
}
void ed_add_html_fixed_panel(EditorState *e, int buffer_id, DomNode *node, float x, float y, float w, float h,
                             float max_scroll) {
    (void)e;
    (void)buffer_id;
    (void)node;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)max_scroll;
}
bool ed_scroll_html_fixed_panel_at(EditorState *e, float mouse_x, float mouse_y, float dy) {
    (void)e;
    (void)mouse_x;
    (void)mouse_y;
    (void)dy;
    return false;
}
EdIntList ed_html_buffer_ids(EditorState *e) {
    (void)e;
    return (EdIntList){0};
}
void ed_resize_html_viewport(EditorState *e, int buffer_id, int w, int h) {
    (void)e;
    (void)buffer_id;
    (void)w;
    (void)h;
}
void ed_clamp_html_scroll(EditorState *e, int buffer_id, float max_scroll) {
    (void)e;
    (void)buffer_id;
    (void)max_scroll;
}
void ed_advance_html_media(EditorState *e, int buffer_id, double seconds) {
    (void)e;
    (void)buffer_id;
    (void)seconds;
}
bool ed_pump_html_scripts(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
    return false;
}
bool ed_settle_html_scripts(EditorState *e, int buffer_id, int budget_ms) {
    (void)e;
    (void)buffer_id;
    (void)budget_ms;
    return false;
}
bool ed_click_html_node(EditorState *e, int buffer_id, DomNode *node) {
    (void)e;
    (void)buffer_id;
    (void)node;
    return false;
}
bool ed_hover_html_node(EditorState *e, int buffer_id, DomNode *node) {
    (void)e;
    (void)buffer_id;
    (void)node;
    return false;
}
const DomNode *ed_html_focused_field(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
    return NULL;
}
void ed_open_html_in_place(EditorState *e, StrView origin, StrView source, const unsigned char *bytes, size_t len) {
    (void)origin;
    (void)source;
    (void)bytes;
    (void)len;
    unavailable(e);
}
void ed_reload_html_buffer(EditorState *e, int buffer_id, StrView origin, StrView source, const unsigned char *bytes,
                           size_t len) {
    (void)buffer_id;
    (void)origin;
    (void)source;
    (void)bytes;
    (void)len;
    unavailable(e);
}
void ed_navigate_html_buffer(EditorState *e, int buffer_id, StrView origin, StrView source, const unsigned char *bytes,
                             size_t len) {
    (void)buffer_id;
    (void)origin;
    (void)source;
    (void)bytes;
    (void)len;
    unavailable(e);
}
bool ed_navigate_html_history(EditorState *e, int buffer_id, int direction) {
    (void)e;
    (void)buffer_id;
    (void)direction;
    return false;
}
void ed_begin_html_omnibar_edit(EditorState *e, int buffer_id) {
    (void)buffer_id;
    unavailable(e);
}
Str ed_html_title(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
    return (Str){0};
}
HtmlSourceLineList ed_html_source_lines(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
    return (HtmlSourceLineList){0};
}
void ed_scroll_html_to(EditorState *e, int buffer_id, float y) {
    (void)e;
    (void)buffer_id;
    (void)y;
}
void ed_request_html_lines(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
}
bool ed_take_html_lines_request(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
    return false;
}
bool ed_html_lines_stale(EditorState *e, int buffer_id, float total_h) {
    (void)e;
    (void)buffer_id;
    (void)total_h;
    return false;
}
void ed_set_html_lines(EditorState *e, int buffer_id, const HtmlTextLineList *lines, float total_h, bool open_picker) {
    (void)e;
    (void)buffer_id;
    (void)lines;
    (void)total_h;
    (void)open_picker;
}
const HtmlMatchList *ed_html_find(EditorState *e, int buffer_id, StrView query) {
    (void)e;
    (void)buffer_id;
    (void)query;
    return NULL;
}
void ed_html_goto_match(EditorState *e, int buffer_id, int index) {
    (void)e;
    (void)buffer_id;
    (void)index;
}
void ed_html_step_match(EditorState *e, HtmlSession *sess, int delta) {
    (void)e;
    (void)sess;
    (void)delta;
}
void ed_clear_html_search(EditorState *e, HtmlSession *sess) {
    (void)e;
    (void)sess;
}
void ed_convert_html_buffer_to_text(EditorState *e, int buffer_id) {
    (void)e;
    (void)buffer_id;
}
void ed_convert_text_buffer_to_html(EditorState *e, int buffer_id) {
    (void)buffer_id;
    unavailable(e);
}
int ed_html_toggle_view(EditorState *e) {
    unavailable(e);
    return -1;
}
void ed_handle_html_input(EditorState *e) { (void)e; }
void ed_wheel_scroll_html(EditorState *e, float dx, float dy) {
    (void)e;
    (void)dx;
    (void)dy;
}

size_t editor_html_count(const EditorState *e) {
    (void)e;
    return 0;
}
const HtmlSession *editor_html_at(const EditorState *e, size_t index) {
    (void)e;
    (void)index;
    return NULL;
}
