#ifndef MEP_EDITOR_ORGVIEW_H
#define MEP_EDITOR_ORGVIEW_H

// Kanban board / Gantt chart panes over a .org buffer.
//
// Unlike the sheet/office/PDF sessions, a Kanban/Gantt session does NOT
// stand in for the buffer's lines (those buffers keep a dummy line): the
// buffer's lines stay its real, saved org text throughout, and a session
// is a disposable parsed outline + UI state layered over it (see
// org_doc.h's top comment). Every mutation below goes through the same
// undo-backed line edits an ordinary text edit would (the host's
// replace_lines / move_lines) rather than a separate snapshot stack, and
// always finishes by re-parsing `outline` from the fresh lines -- never a
// partial in-memory patch, so a stray index can't drift out of sync with
// the text it describes.
//
// Sessions are boxed in EditorState::kanban_views_ / gantt_views_ (IntMaps
// of session pointers by buffer id), so pointers to them stay valid; a
// buffer's current view (EditorOrgViewMode) is EditorState::org_view_mode_
// (absent = Text). editor_orgview.c holds the store, the board/chart edits
// and the KanbanNormal/Insert and GanttNormal/Insert keys; drawing and
// mouse interaction are the UI's (ui_orgview.cpp), which writes the
// geometry and drag fields back into the session.
//
// Shared with C++ as one struct (C_MIGRATION_PLAN.md, pattern 2): C++ sees
// `edit_buffer` as a std::string-shaped field, the outline through
// org_doc.h's OrgOutline view, the enums as GanttSession::RulerScale /
// DragMode and `collapsed_headlines` as a set of ints.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "org_doc.h"

#ifdef __cplusplus
// The C++ spellings of the enums below (same values).
enum class OrgViewMode { Text, Kanban, Gantt };
enum class GanttRulerScale { Days, Months, Years };
enum class GanttDragMode { Move, ResizeStart, ResizeEnd };
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;

// Starting width of the Gantt label column (GanttSession::label_col_w).
#define EDITOR_GANTT_LABEL_COL_W 220

typedef enum EditorOrgViewMode { EDITOR_ORG_VIEW_TEXT, EDITOR_ORG_VIEW_KANBAN, EDITOR_ORG_VIEW_GANTT } EditorOrgViewMode;
typedef enum EditorGanttRulerScale { EDITOR_GANTT_DAYS, EDITOR_GANTT_MONTHS, EDITOR_GANTT_YEARS } EditorGanttRulerScale;
typedef enum EditorGanttDragMode {
    EDITOR_GANTT_DRAG_MOVE,
    EDITOR_GANTT_DRAG_RESIZE_START,
    EDITOR_GANTT_DRAG_RESIZE_END
} EditorGanttDragMode;

// A set of headline indices, kept sorted.
typedef struct EditorOrgIntSet {
    int *items;
    size_t len, cap;
} EditorOrgIntSet;

bool editor_org_intset_has(const EditorOrgIntSet *set, int value);
void editor_org_intset_add(EditorOrgIntSet *set, int value);
/** @brief Removes `value`; returns whether it was present. */
bool editor_org_intset_remove(EditorOrgIntSet *set, int value);
void editor_org_intset_clear(EditorOrgIntSet *set);
void editor_org_intset_free(EditorOrgIntSet *set);

#ifdef __cplusplus
}  // extern "C"

// EditorOrgIntSet read and edited like a std::unordered_set<int>.
struct EditorOrgIntSetField {
    int *items;
    size_t len, cap;
    size_t count(int v) const { return editor_org_intset_has(c(), v) ? 1 : 0; }
    void insert(int v) { editor_org_intset_add(c(), v); }
    size_t erase(int v) { return editor_org_intset_remove(c(), v) ? 1 : 0; }
    void clear() { editor_org_intset_clear(c()); }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    const int *begin() const { return items; }
    const int *end() const { return items + len; }
    EditorOrgIntSet *c() { return reinterpret_cast<EditorOrgIntSet *>(this); }
    const EditorOrgIntSet *c() const { return reinterpret_cast<const EditorOrgIntSet *>(this); }
};
static_assert(sizeof(EditorOrgIntSetField) == sizeof(EditorOrgIntSet), "EditorOrgIntSetField must match EditorOrgIntSet");
#define MEP_ORGVIEW_FIELD(cxx, c) cxx

extern "C" {
#else
#define MEP_ORGVIEW_FIELD(cxx, c) c
#endif

// One Kanban-board pane's state, keyed by buffer id.
typedef struct KanbanSession {
    int buffer_id;
    OrgDocOutline outline;
    int focused_column;
    int focused_row;

    // KanbanInsert live rename state (a card title is plain text).
    bool editing;
    MEP_ORGVIEW_FIELD(mep_cxx::StrField, Str) edit_buffer;
    int edit_cursor;
    int editing_headline_index;  // -1 when none

    // Press/move-threshold/release drag state, scoped per buffer since
    // more than one pane could show a Kanban view at once.
    bool dragging;
    int drag_headline_index;  // -1 when none
    float drag_start_x, drag_start_y;
    bool drag_threshold_passed;
    // True when this drag started from the "+ New Card" chip rather than
    // an existing card (drag_headline_index is -1 then); release creates
    // the card in drop_column instead of moving one.
    bool drag_is_new_card;
    // A header drag targets a gap between columns rather than a card row.
    bool drag_is_column;
    int drag_column_index;  // -1 when none
    int column_drop_slot;   // -1 when none
    // Live drop-target preview, committed only on release (-1 when none).
    int drop_column;
    int drop_row;

    // The content area the UI last drew this board into, read back by its
    // mouse handling so hit-testing needs no geometry of its own.
    float content_x, content_y, content_w, content_h;
    // The "+ New Card" chip's own screen rect, same refresh/read-back split.
    float new_card_chip_x, new_card_chip_y, new_card_chip_w, new_card_chip_h;
} KanbanSession;

// One Gantt-chart pane's state, keyed by buffer id. Same disposable
// outline convention as KanbanSession.
typedef struct GanttSession {
    int buffer_id;
    OrgDocOutline outline;

    // Zoom (pixels per calendar day) and pan (the day ordinal --
    // org_day_number's value -- at the timeline's left edge). ruler_scale
    // only changes the calendar grid/labels; task placement stays
    // day-accurate at every scale.
    float pixels_per_day;  // 24 at first
    long long anchor_day;
    MEP_ORGVIEW_FIELD(GanttRulerScale, EditorGanttRulerScale) ruler_scale;
    int focused_row;
    // Summary tasks fold without touching the org hierarchy.
    MEP_ORGVIEW_FIELD(EditorOrgIntSetField, EditorOrgIntSet) collapsed_headlines;
    bool pending_fold_command;  // a leading `z` for Vim-style folds

    // Label column width, user-resizable by dragging the divider at
    // content_x + label_col_w; starts at EDITOR_GANTT_LABEL_COL_W.
    float label_col_w;
    bool resizing_label_col;

    bool dragging;
    int drag_headline_index;  // -1 when none
    MEP_ORGVIEW_FIELD(GanttDragMode, EditorGanttDragMode) drag_mode;
    float drag_start_x;
    // Pre-drag timestamps the live mouse position is diffed against, and
    // fallen back to if the drag ends before the threshold.
    // drag_orig_deadline may be absent (dragging a milestone's virtual
    // right edge to create a deadline): callers then use
    // drag_orig_scheduled.
    OrgDocTimestamp drag_orig_scheduled, drag_orig_deadline;

    // GanttInsert live rename state, as KanbanSession's.
    bool editing;
    MEP_ORGVIEW_FIELD(mep_cxx::StrField, Str) edit_buffer;
    int edit_cursor;
    int editing_headline_index;  // -1 when none

    // As KanbanSession's: refreshed when drawn, read by mouse handling.
    float content_x, content_y, content_w, content_h;
#ifdef __cplusplus
    using RulerScale = GanttRulerScale;
    using DragMode = GanttDragMode;
#endif
} GanttSession;

// What the board/chart edits need from the editor, filled in by the C++
// Editor for each call (the buffer is the current pane's).
typedef struct EditorOrgHost {
    void *ctx;
    int buffer_id;        // the current pane's buffer
    bool is_org_buffer;   // whether that buffer is a .org file
    int leader;           // the leader key's character
    bool which_key_bound; // whether any which-key binding exists
    // The current buffer's lines.
    const StrList *(*lines)(void *ctx);
    // Replaces lines [start, end) with `with` (an undoable edit).
    void (*replace_lines)(void *ctx, int start, int end, const StrList *with);
    // Moves lines [start, end] after `dest_row` (":m", undoable).
    void (*move_lines)(void *ctx, int start, int end, int dest_row);
    void (*undo)(void *ctx);
    void (*redo)(void *ctx);
    void (*enter_command)(void *ctx);
    void (*trigger_which_key)(void *ctx);
    void (*sync_mode)(void *ctx);
    // Asks for a new card's title, then adds it to `column`.
    void (*prompt_new_card)(void *ctx, StrView column);
    // Asks for a progress value, then sets headline `index`'s progress.
    void (*prompt_progress)(void *ctx, int index, StrView current);
} EditorOrgHost;

/** @brief The buffer's current org view (EDITOR_ORG_VIEW_TEXT when none). */
EditorOrgViewMode editor_orgview_mode(const struct EditorState *editor, int buffer_id);
KanbanSession *editor_kanban_find(const struct EditorState *editor, int buffer_id);
GanttSession *editor_gantt_find(const struct EditorState *editor, int buffer_id);
void editor_orgview_free_all(struct EditorState *editor);

/** @brief The board's columns, TODO keywords then DONE ones (appended to `out`). */
void editor_kanban_columns(const KanbanSession *session, StrList *out);
/** @brief Indices of the cards in a column, document order (appended to `out`). */
void editor_kanban_cards_in_column(const KanbanSession *session, int column, OrgIntArray *out);
/** @brief Indices of the scheduled headlines not hidden by a folded ancestor. */
void editor_gantt_rows(const GanttSession *session, OrgIntArray *out);

void editor_orgview_open_kanban(struct EditorState *editor, const EditorOrgHost *host);
void editor_orgview_open_gantt(struct EditorState *editor, const EditorOrgHost *host);
void editor_orgview_close(struct EditorState *editor, const EditorOrgHost *host);

void editor_kanban_set_card_column(struct EditorState *editor, const EditorOrgHost *host, int index, StrView keyword);
void editor_kanban_move_card_before(struct EditorState *editor, const EditorOrgHost *host, int index, int before);
void editor_kanban_rename_card(struct EditorState *editor, const EditorOrgHost *host, int index, StrView title);
/** @brief Adds a level-1 card at the end; returns its index, or -1. */
int editor_kanban_new_card(struct EditorState *editor, const EditorOrgHost *host, StrView keyword, StrView title);
void editor_kanban_begin_rename_new_card(struct EditorState *editor, const EditorOrgHost *host, int index);
void editor_kanban_delete_card(struct EditorState *editor, const EditorOrgHost *host, int index);
/** @brief Writes a default "#+TODO: TODO | DONE" line if the file has none. */
void editor_kanban_ensure_todo_line(struct EditorState *editor, const EditorOrgHost *host);
/** @brief Appends a TODO-side column; returns its index, or -1. */
int editor_kanban_add_column(struct EditorState *editor, const EditorOrgHost *host, StrView name);
void editor_kanban_rename_column(struct EditorState *editor, const EditorOrgHost *host, int column, StrView name);
void editor_kanban_move_column(struct EditorState *editor, const EditorOrgHost *host, int column, int before);
void editor_kanban_delete_column(struct EditorState *editor, const EditorOrgHost *host, int column);

void editor_gantt_shift_headline(struct EditorState *editor, const EditorOrgHost *host, int index, int delta_days);
void editor_gantt_set_headline_date(struct EditorState *editor, const EditorOrgHost *host, int index, bool is_deadline,
                                    long long new_day);
void editor_gantt_set_headline_progress(struct EditorState *editor, const EditorOrgHost *host, int index, int progress);
void editor_gantt_begin_rename(struct EditorState *editor, const EditorOrgHost *host, int index);
void editor_gantt_rename_headline(struct EditorState *editor, const EditorOrgHost *host, int index, StrView title);

void editor_kanban_normal_input(struct EditorState *editor, const EditorOrgHost *host);
void editor_kanban_insert_input(struct EditorState *editor, const EditorOrgHost *host);
void editor_gantt_normal_input(struct EditorState *editor, const EditorOrgHost *host);
void editor_gantt_insert_input(struct EditorState *editor, const EditorOrgHost *host);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // MEP_EDITOR_ORGVIEW_H
