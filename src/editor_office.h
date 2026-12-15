#ifndef MEP_EDITOR_OFFICE_H
#define MEP_EDITOR_OFFICE_H

// One WYSIWYG office-document pane (.docx/.odt/.rtf), keyed by buffer id
// like the image, PDF and sheet sessions: the buffer's own lines stay a
// dummy and the document lives here. Sessions are boxed in
// EditorState::officedocs_ (an IntMap of OfficeSession *), so pointers to
// them stay valid across inserts. editor_office.c holds the session store,
// cursor motion, undo, formatting and the OfficeNormal/Insert/Visual keys;
// drawing (and word-wrap, which needs font metrics) is the UI's, which
// feeds its results back through the setters below.
//
// Shared with C++ as one struct (C_MIGRATION_PLAN.md, pattern 2); the
// history and wrap-line arrays carry C++ size()/[] members for readers.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "office_doc.h"

typedef struct EditorOfficeHistory {
    OfficeParaList *items;  // full paragraph-list snapshots
    size_t len, cap;
#ifdef __cplusplus
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
#endif
} EditorOfficeHistory;

typedef struct EditorOfficeWrapLine {
    int start, end;  // [start,end) byte range of one visual line
} EditorOfficeWrapLine;

typedef struct EditorOfficeWrapLines {
    EditorOfficeWrapLine *items;
    size_t len, cap;
#ifdef __cplusplus
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    const EditorOfficeWrapLine &operator[](size_t i) const { return items[i]; }
#endif
} EditorOfficeWrapLines;

typedef struct OfficeSession {
    int buffer_id;
    OfficeDocument doc;
    // The file's own original bytes, kept from open time so a later save
    // doesn't need to re-read the file from disk and can copy every
    // untouched ZIP entry straight through.
    Str original_bytes;

    // Cursor position: paragraph index + a byte offset into that
    // paragraph's flat text -- deliberately word-wrap-*oblivious*, see
    // Mode::OfficeNormal's own comment for why this mirrors the main
    // buffer's own no-soft-wrap motion model rather than being a new
    // pattern.
    int cursor_para, cursor_col;

    // Visual-mode selection anchor (Mode::OfficeVisual); the selection
    // itself is always [min(anchor,cursor), max(anchor,cursor)) by
    // paragraph+col comparison, not stored separately.
    bool has_selection;
    int sel_anchor_para, sel_anchor_col;

    bool modified;
    // Snapshot-based undo/redo, mirroring Buffer's own full-copy
    // convention exactly (not diffs) -- pushed once per
    // insert-session/operator/format-toggle, never per keystroke.
    EditorOfficeHistory undo_stack, redo_stack;

    int viewport_w, viewport_h;
    // Scroll position: index of the topmost paragraph currently drawn,
    // plus which of ITS word-wrapped visual lines to start at (in case a
    // single paragraph is taller than the viewport). Adjusted a paragraph
    // at a time to keep cursor_para in view.
    int scroll_para;
    int scroll_line_in_para;
    // Last cursor_para DrawPane's scroll-follow scan saw (-1 = never run
    // yet), driving the same per-frame catch-up cap the text editor uses
    // so a paragraph's anchored image/table slides into view over a few
    // frames instead of jumping in one.
    int scroll_follow_last_cursor_para;

    // Zoom: `zoom` is a residual multiplier kept within a settled band,
    // larger drifts folded into base_font_pt -- per session, independent
    // of the editor's font size.
    float zoom;
    float base_font_pt;

    // Theme colours (Ctrl-R, as in the PDF, image, HTML and slide viewers;
    // on by default): the page drawn as the editor's -- its paper the
    // theme's OfficePage, its text the theme's Normal. Off, the page is the
    // document as it prints. Drawing only; the file keeps its own look.
    // Read or set from Lua as mep.office_theme.
    bool theme_colors;

    // Table-cell navigation: -1 means "not currently inside a table",
    // otherwise an index into doc.tables. Deliberately separate from
    // cursor_para/cursor_col (a table is anchored to a paragraph via
    // OfficePara::table_ref rather than having a flow position of its own).
    int in_table_edit;
    int table_cursor_row, table_cursor_col;
    // While editing one cell's text (i/a inside a table) -- char edits go
    // to the cell at table_cursor_row/col instead of a paragraph.
    bool table_cell_editing;
    // Byte offset into the cell being edited (cells are plain text).
    int table_cell_col;

    // Word-wrap of the cursor's own paragraph, cached from the last time
    // the UI drew it (the model cannot word-wrap: that needs font
    // metrics). j/k's visual-line motion reads this last-frame answer.
    // cursor_wrap_lines_para guards against stale data from a different
    // paragraph; callers check it against cursor_para before trusting
    // cursor_wrap_lines.
    int cursor_wrap_lines_para;
    EditorOfficeWrapLines cursor_wrap_lines;
#ifdef __cplusplus
    // Created and freed by editor_office_* only (boxed in EditorState).
    OfficeSession() = delete;
    OfficeSession(const OfficeSession &) = delete;
    OfficeSession &operator=(const OfficeSession &) = delete;
    ~OfficeSession() = delete;
#endif
} OfficeSession;

struct EditorState;

#ifdef __cplusplus
extern "C" {
#endif

// -- Sessions --
OfficeSession *editor_office_find(const struct EditorState *editor, int buffer_id);
/** @brief The session under the current pane, or NULL. */
OfficeSession *editor_office_current(const struct EditorState *editor);
/** @brief A new session for `buffer_id` holding `doc` (taken; left initialised and empty) and a copy of `bytes`. */
OfficeSession *editor_office_create(struct EditorState *editor, int buffer_id, OfficeDocument *doc, const unsigned char *bytes,
                                    size_t len);
void editor_office_free_all(struct EditorState *editor);
size_t editor_office_count(const struct EditorState *editor);
const OfficeSession *editor_office_at(const struct EditorState *editor, size_t index);
/** @brief Decodes `bytes` by `path`'s extension (.docx/.odt/.rtf) into `out` (initialised); false with *error set. */
bool editor_office_load(StrView path, const unsigned char *bytes, size_t len, OfficeDocument *out, Str *error);
/** @brief Re-decodes into an existing session in place, resetting cursor, scroll and undo; sets the status on failure. */
void editor_office_reload(struct EditorState *editor, int buffer_id, StrView path, const unsigned char *bytes, size_t len);

// -- The UI's per-frame results --
void editor_office_resize_viewport(struct EditorState *editor, int buffer_id, int w, int h);
void editor_office_set_scroll(struct EditorState *editor, int buffer_id, int scroll_para, int scroll_line_in_para);
void editor_office_set_scroll_follow(struct EditorState *editor, int buffer_id, int cursor_para);
void editor_office_set_cursor_para(struct EditorState *editor, int buffer_id, int para);
/** @brief Replaces the cached wrap of paragraph `cursor_para` with `n` lines. */
void editor_office_set_cursor_wrap_lines(struct EditorState *editor, int buffer_id, int cursor_para, const EditorOfficeWrapLine *lines,
                                         size_t n);

// -- Editing (each as the editor's method of the same name) --
bool editor_office_move_visual_line(OfficeSession *sess, int dir);
void editor_office_push_undo(struct EditorState *editor);
void editor_office_undo(struct EditorState *editor);
void editor_office_redo(struct EditorState *editor);
void editor_office_toggle_format(struct EditorState *editor, char which);
bool editor_office_format_active(const struct EditorState *editor, char which);
void editor_office_apply_format(struct EditorState *editor, void (*apply)(DocFormat *fmt, void *ctx), void *ctx);
void editor_office_set_font_family(struct EditorState *editor, DocFontFamily family);
void editor_office_set_font_size(struct EditorState *editor, float pt);
void editor_office_set_color(struct EditorState *editor, unsigned char r, unsigned char g, unsigned char b);
void editor_office_clear_color(struct EditorState *editor);
void editor_office_set_highlight(struct EditorState *editor, unsigned char r, unsigned char g, unsigned char b);
void editor_office_clear_highlight(struct EditorState *editor);
void editor_office_toggle_script(struct EditorState *editor, bool super);
bool editor_office_script_active(const struct EditorState *editor, bool super);
void editor_office_set_alignment(struct EditorState *editor, DocAlign align);
bool editor_office_alignment_active(const struct EditorState *editor, DocAlign align);
void editor_office_set_list_kind(struct EditorState *editor, DocListKind kind);
bool editor_office_list_kind_active(const struct EditorState *editor, DocListKind kind);
void editor_office_insert_text(struct EditorState *editor, StrView utf8);
// The bodies of the insert prompts (the prompts themselves are the host's).
void editor_office_insert_math(struct EditorState *editor, int buffer_id, StrView latex);
void editor_office_insert_table(struct EditorState *editor, int buffer_id, int rows, int cols);
void editor_office_insert_image(struct EditorState *editor, int buffer_id, StrView bytes, int natural_w, int natural_h);
void editor_office_enter_table(struct EditorState *editor, int table_ref);
void editor_office_exit_table(struct EditorState *editor);
void editor_office_move_table_cell(struct EditorState *editor, int dr, int dc);
void editor_office_set_zoom(struct EditorState *editor, float factor);
void editor_office_wheel(struct EditorState *editor, float dx, float dy);
void editor_office_handle_normal_input(struct EditorState *editor);
void editor_office_handle_insert_input(struct EditorState *editor);
void editor_office_handle_visual_input(struct EditorState *editor);

// -- Host (the C++ editor, defined in editor_office.cpp until it is C) --
int editor_office_host_current_buffer(const struct EditorState *editor);
void editor_office_host_enter_command(struct EditorState *editor);
/** @brief Opens the leader (which-key) menu if any bindings exist; false when there are none. */
bool editor_office_host_leader(struct EditorState *editor);

#ifdef __cplusplus
}
#endif

#endif  // MEP_EDITOR_OFFICE_H
