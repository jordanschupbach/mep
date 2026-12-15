#ifndef MEP_EDITOR_SHEET_H
#define MEP_EDITOR_SHEET_H

#include "base/array.h"
#include "sheet_view.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_SHEET_SESSION_FIELD(cxx, c) cxx
#else
#define MEP_SHEET_SESSION_FIELD(cxx, c) c
#endif

typedef ARRAY(unsigned char) EditorSheetBytes;
typedef ARRAY(Workbook) EditorSheetHistory;
typedef ARRAY(SheetView) EditorSheetViews;
typedef ARRAY(char) EditorSheetChecks;

typedef struct SheetSession {
    int buffer_id;
    Workbook wb;
    MEP_SHEET_SESSION_FIELD(mep_cxx::ListField<unsigned char>, EditorSheetBytes) original_bytes;

    int active_sheet, cursor_row, cursor_col;
    bool has_selection;
    int sel_anchor_row, sel_anchor_col;
    bool modified;
    MEP_SHEET_SESSION_FIELD(mep_cxx::ListField<Workbook>, EditorSheetHistory) undo_stack, redo_stack;

    int viewport_w, viewport_h;
    // scroll_disp indexes the active display order, while cursor_row identifies a workbook row.
    int scroll_disp, scroll_col;
    MEP_SHEET_SESSION_FIELD(mep_cxx::ListField<SheetView>, EditorSheetViews) views;
    float zoom;
    float grid_x, grid_y, grid_w, grid_h;
    int resizing_col, resizing_row;
    float resize_start_mouse;
    int resize_start_size;
    bool drag_selecting;

    int header_menu_col, header_menu_scroll;
    SheetValueTallyList menu_values;
    MEP_SHEET_SESSION_FIELD(mep_cxx::ListField<char>, EditorSheetChecks) menu_checked;
    bool menu_values_truncated;
    MEP_SHEET_SESSION_FIELD(mep_cxx::StrField, Str) find_query;

    bool autofit_pending;
    int autofit_request;
    bool rowfit_pending;
    int rowfit_request;

    float edit_box_x, edit_box_y, edit_box_w, edit_box_h;
    float edit_text_x, edit_char_w;
    int edit_first_char, last_row_drawn;
    bool pending_y;

    bool editing;
    MEP_SHEET_SESSION_FIELD(mep_cxx::StrField, Str) edit_buffer;
    int edit_cursor;
} SheetSession;

#undef MEP_SHEET_SESSION_FIELD

typedef enum EditorSheetEditStart {
    EDITOR_SHEET_EDIT_START, EDITOR_SHEET_EDIT_END, EDITOR_SHEET_EDIT_REPLACE
} EditorSheetEditStart;

typedef enum EditorSheetInputAction {
    EDITOR_SHEET_YANK, EDITOR_SHEET_PASTE, EDITOR_SHEET_COMMAND, EDITOR_SHEET_LEADER, EDITOR_SHEET_FIND_PROMPT
} EditorSheetInputAction;

typedef enum EditorSheetInputResult {
    EDITOR_SHEET_STAY, EDITOR_SHEET_NORMAL, EDITOR_SHEET_INSERT, EDITOR_SHEET_VISUAL
} EditorSheetInputResult;

typedef struct EditorSheetInput {
    bool *pending_g;
    Str *status;
    size_t undo_limit;
    int leader;
    bool has_leader, ignore_case;
    void (*action)(void *context, EditorSheetInputAction action, int buffer_id, char argument);
    void *context;
} EditorSheetInput;

struct EditorState;

#ifdef __cplusplus
extern "C" {
#endif

SheetSession *editor_sheet_find(const struct EditorState *editor, int buffer_id);
SheetSession *editor_sheet_create(struct EditorState *editor, int buffer_id, Workbook *wb,
                                 const unsigned char *bytes, size_t size);
void editor_sheet_remove(struct EditorState *editor, int buffer_id);
void editor_sheet_free_all(struct EditorState *editor);
void editor_sheet_stash_view(struct EditorState *editor, SheetSession *session);
void editor_sheet_restore_view(struct EditorState *editor, SheetSession *session);
bool editor_sheet_encode(SheetSession *session, Str *out, Str *error);
void editor_sheet_take_original(SheetSession *session, Str *bytes);
size_t editor_sheet_count(const struct EditorState *editor);
const SheetSession *editor_sheet_at(const struct EditorState *editor, size_t index);

void editor_sheet_ensure_views(SheetSession *session);
void editor_sheet_reclamp_cursor(SheetSession *session);
void editor_sheet_move_rows(SheetSession *session, SheetView *view, int delta);
void editor_sheet_clamp_after_swap(SheetSession *session);
void editor_sheet_checkpoint(SheetSession *session, size_t limit);
bool editor_sheet_history_step(SheetSession *session, bool redo);

SheetView *editor_sheet_active_view(SheetSession *session);
void editor_sheet_resize(SheetSession *session, int width, int height);
void editor_sheet_font_metrics(SheetSession *session, float line_height, float char_width);
void editor_sheet_sort(SheetSession *session, int col, SheetSort sort, Str *status);
void editor_sheet_clear_sort(SheetSession *session, Str *status);
void editor_sheet_filter(SheetSession *session, const SheetFilter *filter, Str *status);
void editor_sheet_clear_filters(SheetSession *session, int col, Str *status);
void editor_sheet_freeze(SheetSession *session, int rows, int cols, Str *status);
bool editor_sheet_find_cell(SheetSession *session, StrView query, bool ignore_case, bool forward, Str *status);
bool editor_sheet_apply_order(SheetSession *session, bool force, size_t undo_limit, Str *status);
void editor_sheet_step_col_width(SheetSession *session, int delta, bool all, bool selection, Str *status);
void editor_sheet_step_row_height(SheetSession *session, int delta, bool all, bool selection, Str *status);
void editor_sheet_toggle_wrap(SheetSession *session, Str *status);

bool editor_sheet_begin_edit(SheetSession *session, EditorSheetEditStart where, size_t undo_limit);
bool editor_sheet_commit_edit(SheetSession *session);
void editor_sheet_set_caret(SheetSession *session, int byte_offset);
void editor_sheet_switch(SheetSession *session, bool next, Str *status);
void editor_sheet_zoom(SheetSession *session, float factor, bool reset, Str *status);
EditorSheetInputResult editor_sheet_grid_input(SheetSession *session, const EditorSheetInput *input, bool visual);
EditorSheetInputResult editor_sheet_edit_input(SheetSession *session);

const SheetView *editor_sheet_ordered_view(SheetSession *session);
void editor_sheet_report_stats(SheetSession *session, int col, bool selection, Str *status);
EditorSheetInputResult editor_sheet_mouse_cursor(SheetSession *session, int row, int col, bool extend, bool visual);
void editor_sheet_wheel(SheetSession *session, float dx, float dy, float *row_remainder, float *col_remainder,
                        float row_units, float col_units, Str *status);
bool editor_sheet_load(StrView path, const unsigned char *bytes, size_t size, Workbook *wb, Str *error);

bool editor_sheet_yank(SheetSession *session, char what, Str *clipboard, bool *linewise, Str *status);
void editor_sheet_paste(SheetSession *session, StrView text, bool linewise, size_t undo_limit, Str *status);

void editor_sheet_open_menu(SheetSession *session, int col, int value_cap, int row_cap);

#ifdef __cplusplus
}
#endif

#endif
