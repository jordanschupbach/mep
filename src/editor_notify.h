#ifndef MEP_EDITOR_NOTIFY_H
#define MEP_EDITOR_NOTIFY_H

#include "base/str.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
enum class EditorNotifyLevel : int { Debug, Info, Warn, Error };
extern "C" {
#else
typedef enum EditorNotifyLevel {
    EDITOR_NOTIFY_DEBUG, EDITOR_NOTIFY_INFO, EDITOR_NOTIFY_WARN, EDITOR_NOTIFY_ERROR
} EditorNotifyLevel;
#endif

typedef struct EditorNotifyPreview {
    const unsigned char *rgba;
    size_t size;
    int w, h;
    size_t refs;
} EditorNotifyPreview;

typedef struct EditorNotifyEntry {
    int id;
#ifdef __cplusplus
    mep_cxx::StrField message, subtitle;
#else
    Str message, subtitle;
#endif
    const EditorNotifyPreview *preview;
    EditorNotifyLevel level;
    double created_at, expires_at;
} EditorNotifyEntry;

typedef struct EditorNotifyList {
    EditorNotifyEntry *items;
    size_t len, cap;
} EditorNotifyList;

struct EditorState;

typedef struct EditorNotifyRow {
    StrView text;
    const char *highlight;
} EditorNotifyRow;

typedef struct EditorNotifyPanelOps {
    int (*create)(void *context);
    bool (*is_open)(void *context, int id);
    bool (*is_visible)(void *context, int id);
    void (*close)(void *context, int id);
    void (*open)(void *context, int id);
    void (*set_rows)(void *context, int id, const EditorNotifyRow *rows, size_t count);
} EditorNotifyPanelOps;

void editor_status_set(struct EditorState *editor, StrView message);
int editor_notify_panel_id(struct EditorState *editor, const EditorNotifyPanelOps *ops, void *context);
void editor_notify_panel_update(struct EditorState *editor, const EditorNotifyPanelOps *ops, void *context);
void editor_notify_panel_toggle(struct EditorState *editor, const EditorNotifyPanelOps *ops, void *context);
void editor_notify_panel_refresh(struct EditorState *editor, const EditorNotifyPanelOps *ops, void *context);

void editor_notify_push(struct EditorState *editor, StrView message, EditorNotifyLevel level, StrView subtitle,
                        const unsigned char *rgba, size_t size, int w, int h, bool always_toast);
void editor_notify_free(struct EditorState *editor);
void editor_notify_prune(struct EditorState *editor, double now);
void editor_notify_dismiss(struct EditorState *editor, int id);
void editor_notify_dismiss_all(struct EditorState *editor);
void editor_notify_clear_history(struct EditorState *editor);
void editor_notify_mark_read(struct EditorState *editor);
int editor_notify_unread_count(const struct EditorState *editor);
EditorNotifyLevel editor_notify_unread_max_level(const struct EditorState *editor);

#ifdef __cplusplus
}
#endif

#endif
