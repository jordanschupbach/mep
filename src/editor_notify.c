#include "editor_state.h"

#include "base/array.h"
#include "base/mem.h"

enum { max_toasts = 5, max_history = 200 };

void editor_status_set(EditorState *editor, StrView message) {
    str_set(&editor->status_message_, message);
}

static double timeout_seconds(EditorNotifyLevel level) {
    switch (level) {
        case EDITOR_NOTIFY_ERROR: return 8.0;
        case EDITOR_NOTIFY_WARN: return 6.0;
        case EDITOR_NOTIFY_INFO: return 4.0;
        case EDITOR_NOTIFY_DEBUG: return 3.0;
    }
    return 4.0;
}

static void entry_free(EditorNotifyEntry *entry) {
    str_free(&entry->message);
    str_free(&entry->subtitle);
    EditorNotifyPreview *preview = (EditorNotifyPreview *)entry->preview;
    if (preview && --preview->refs == 0) free(preview);
}

static void clear(EditorNotifyList *list) {
    for (size_t i = 0; i < list->len; i++) entry_free(&list->items[i]);
    array_clear(list);
}

static void remove_at(EditorNotifyList *list, size_t at) {
    entry_free(&list->items[at]);
    array_remove(list, at);
}

void editor_notify_push(EditorState *editor, StrView message, EditorNotifyLevel level, StrView subtitle,
                        const unsigned char *rgba, size_t size, int w, int h, bool always_toast) {
    bool toast = editor->notify_toasts_enabled_ && (level >= editor->notify_toast_min_level_ || always_toast);
    EditorNotifyPreview *preview = NULL;
    if (rgba && size) {
        if (size > SIZE_MAX - sizeof *preview) abort();
        preview = xmalloc(sizeof *preview + size);
        unsigned char *pixels = (unsigned char *)(preview + 1);
        memcpy(pixels, rgba, size);
        *preview = (EditorNotifyPreview){pixels, size, w, h, toast ? 2u : 1u};
    }

    EditorNotifyEntry entry = {
        .id = editor->next_notify_id_++,
        .message = str_from(message),
        .subtitle = str_from(subtitle),
        .preview = preview,
        .level = level,
        .created_at = editor->last_notify_now_,
        .expires_at = editor->last_notify_now_ + timeout_seconds(level),
    };
    if (toast) {
        EditorNotifyEntry duplicate = entry;
        duplicate.message = str_from(message);
        duplicate.subtitle = str_from(subtitle);
        array_push(&editor->toasts_, duplicate);
        if (editor->toasts_.len > max_toasts) remove_at(&editor->toasts_, 0);
    }
    array_insert(&editor->notify_history_, 0, entry);
    if (editor->notify_history_.len > max_history) {
        entry_free(&editor->notify_history_.items[--editor->notify_history_.len]);
    }
    editor_status_set(editor, str_view(&entry.message));
    editor->notify_pane_dirty_ = true;
}

void editor_notify_free(EditorState *editor) {
    str_free(&editor->status_message_);
    clear(&editor->toasts_);
    clear(&editor->notify_history_);
    array_free(&editor->toasts_);
    array_free(&editor->notify_history_);
}

void editor_notify_prune(EditorState *editor, double now) {
    editor->last_notify_now_ = now;
    EditorNotifyList *toasts = &editor->toasts_;
    for (size_t i = 0; i < toasts->len;) {
        double expires = toasts->items[i].expires_at;
        if (expires > 0 && now >= expires) remove_at(toasts, i);
        else i++;
    }
}

void editor_notify_dismiss(EditorState *editor, int id) {
    EditorNotifyList *toasts = &editor->toasts_;
    for (size_t i = 0; i < toasts->len; i++) {
        if (toasts->items[i].id == id) {
            remove_at(toasts, i);
            return;
        }
    }
}

void editor_notify_dismiss_all(EditorState *editor) { clear(&editor->toasts_); }

void editor_notify_mark_read(EditorState *editor) { editor->notify_seen_id_ = editor->next_notify_id_ - 1; }

void editor_notify_clear_history(EditorState *editor) {
    clear(&editor->notify_history_);
    editor_notify_mark_read(editor);
}

int editor_notify_unread_count(const EditorState *editor) {
    int count = 0;
    for (size_t i = 0; i < editor->notify_history_.len; i++) {
        const EditorNotifyEntry *entry = &editor->notify_history_.items[i];
        if (entry->id <= editor->notify_seen_id_) break;
        if (entry->level >= EDITOR_NOTIFY_INFO) count++;
    }
    return count;
}

EditorNotifyLevel editor_notify_unread_max_level(const EditorState *editor) {
    EditorNotifyLevel top = EDITOR_NOTIFY_DEBUG;
    for (size_t i = 0; i < editor->notify_history_.len; i++) {
        const EditorNotifyEntry *entry = &editor->notify_history_.items[i];
        if (entry->id <= editor->notify_seen_id_) break;
        if (entry->level > top) top = entry->level;
    }
    return top;
}

static const char *level_tag(EditorNotifyLevel level) {
    switch (level) {
        case EDITOR_NOTIFY_ERROR: return "[ERROR] ";
        case EDITOR_NOTIFY_WARN: return "[WARN] ";
        case EDITOR_NOTIFY_DEBUG: return "[DEBUG] ";
        default: return "[INFO] ";
    }
}

static void refresh_panel(EditorState *editor, const EditorNotifyPanelOps *ops, void *context) {
    EditorNotifyRow rows[max_history] = {0};
    Str texts[max_history];
    size_t count = editor->notify_history_.len;
    for (size_t i = 0; i < count; i++) {
        const EditorNotifyEntry *entry = &editor->notify_history_.items[i];
        texts[i] = str_from(sv_from_cstr(level_tag(entry->level)));
        str_append(&texts[i], str_view(&entry->message));
        if (entry->subtitle.len) {
            str_append_cstr(&texts[i], " -- ");
            str_append(&texts[i], str_view(&entry->subtitle));
        }
        const char *highlight = entry->level == EDITOR_NOTIFY_ERROR ? "Error" :
                                entry->level == EDITOR_NOTIFY_WARN ? "Warn" : "";
        rows[i] = (EditorNotifyRow){str_view(&texts[i]), highlight};
    }
    ops->set_rows(context, editor->notify_sidebar_id_, rows, count);
    for (size_t i = 0; i < count; i++) str_free(&texts[i]);
    editor_notify_mark_read(editor);
}

int editor_notify_panel_id(EditorState *editor, const EditorNotifyPanelOps *ops, void *context) {
    if (!editor->notify_sidebar_id_) editor->notify_sidebar_id_ = ops->create(context);
    return editor->notify_sidebar_id_;
}

void editor_notify_panel_update(EditorState *editor, const EditorNotifyPanelOps *ops, void *context) {
    if (!editor->notify_pane_dirty_) return;
    editor->notify_pane_dirty_ = false;
    if (editor->notify_sidebar_id_ && ops->is_visible(context, editor->notify_sidebar_id_))
        refresh_panel(editor, ops, context);
}

void editor_notify_panel_toggle(EditorState *editor, const EditorNotifyPanelOps *ops, void *context) {
    int id = editor_notify_panel_id(editor, ops, context);
    if (ops->is_open(context, id)) {
        ops->close(context, id);
        return;
    }
    refresh_panel(editor, ops, context);
    ops->open(context, id);
}

void editor_notify_panel_refresh(EditorState *editor, const EditorNotifyPanelOps *ops, void *context) {
    int id = editor_notify_panel_id(editor, ops, context);
    refresh_panel(editor, ops, context);
    // The caller opens the refreshed history in a pane.
    if (ops->is_open(context, id)) ops->close(context, id);
}
