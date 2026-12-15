#include "editor.h"
#include "editor_notify.h"

static int create(void *ctx) { return ed_create_sidebar(ctx, SV_LIT("Notifications"), SV_LIT("right"), 44, SV_LIT("")); }
static bool is_open(void *ctx, int id) { return ed_is_sidebar_open(ctx, id); }
static bool visible(void *ctx, int id) {
    (void)id;
    return ed_is_notify_panel_visible(ctx);
}
static void close_panel(void *ctx, int id) { ed_close_sidebar(ctx, id); }
static void open_panel(void *ctx, int id) { ed_open_sidebar(ctx, id, true); }

static void set_rows(void *ctx, int id, const EditorNotifyRow *rows, size_t count) {
    SidebarPayload payload = {0};
    const StrView empty = SV_LIT("");
    SidebarStoredSection *section = editor_sidebar_add_section(&payload, empty, empty, false);
    for (size_t i = 0; i < count; i++) {
        SidebarWidgetView widget = {0};
        widget.id = widget.icon = widget.image = widget.tooltip = widget.trailing_icon = empty;
        widget.text = rows[i].text;
        widget.highlight = sv_from_cstr(rows[i].highlight);
        widget.drag_buffer_id = -1;
        widget.image_rows = 8;
        editor_sidebar_add_widget(section, &widget);
    }
    ed_set_sidebar_payload(ctx, id, &payload);
    editor_sidebar_payload_free(&payload, NULL, NULL);
}

static const EditorNotifyPanelOps panel = {create, is_open, visible, close_panel, open_panel, set_rows};

void ed_set_status_message(EditorState *e, StrView msg) { editor_status_set(e, msg); }

void ed_notify(EditorState *e, StrView msg, EditorNotifyLevel level) {
    ed_notify_2(e, msg, level, (NotifyOptions){0});
}

void ed_notify_2(EditorState *e, StrView msg, EditorNotifyLevel level, NotifyOptions opts) {
    editor_notify_push(e, msg, level, str_view(&opts.subtitle), opts.preview, opts.preview_len,
                       opts.preview_width, opts.preview_height, opts.always_toast);
    notify_options_free(&opts);
}

int ed_unread_notify_count(EditorState *e) { return editor_notify_unread_count(e); }
EditorNotifyLevel ed_unread_notify_max_level(EditorState *e) { return editor_notify_unread_max_level(e); }
void ed_mark_notifications_read(EditorState *e) { editor_notify_mark_read(e); }

bool ed_is_notify_panel_visible(EditorState *e) {
    if (!e->notify_sidebar_id_) return false;
    if (ed_is_sidebar_open(e, e->notify_sidebar_id_)) return true;
    IntMap *buffers = &e->sidebar_pane_buffers_;
    for (size_t i = 0; i < intmap_len(buffers); ++i)
        if (*(int *)intmap_value_at(buffers, i) == e->notify_sidebar_id_ &&
            ed_is_buffer_on_screen(e, (int)intmap_key_at(buffers, i))) return true;
    return false;
}

void ed_prune_expired_toasts(EditorState *e, double now) {
    editor_notify_prune(e, now);
    editor_notify_panel_update(e, &panel, e);
}

void ed_dismiss_toast(EditorState *e, int id) { editor_notify_dismiss(e, id); }
void ed_dismiss_all_toasts(EditorState *e) { editor_notify_dismiss_all(e); }
void ed_clear_notify_history(EditorState *e) { editor_notify_clear_history(e); }
void ed_toggle_notify_history_panel(EditorState *e) { editor_notify_panel_toggle(e, &panel, e); }
int ed_notify_sidebar_id(EditorState *e) { return editor_notify_panel_id(e, &panel, e); }
void ed_refresh_notify_pane(EditorState *e) { editor_notify_panel_refresh(e, &panel, e); }
