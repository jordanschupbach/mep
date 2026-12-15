#include "editor_sheet.h"

#include "base/mem.h"
#include "editor_state.h"
#include "formula.h"

#include <math.h>

#include <limits.h>

SheetSession *editor_sheet_find(const EditorState *editor, int buffer_id) {
    SheetSession **slot = intmap_get(&editor->sheetdocs_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

size_t editor_sheet_count(const EditorState *editor) {
    return intmap_len(&editor->sheetdocs_);
}

const SheetSession *editor_sheet_at(const EditorState *editor, size_t index) {
    SheetSession **slot = intmap_value_at(&editor->sheetdocs_, index);
    return slot ? *slot : NULL;
}

static void clear_history(EditorSheetHistory *history) {
    for (size_t i = 0; i < history->len; ++i) sheet_workbook_free(&history->items[i]);
    array_clear(history);
}

typedef struct SheetTextStash {
    EditorSheetViews views;
    float zoom;
    int cursor_col;
} SheetTextStash;

static void free_views(EditorSheetViews *views) {
    for (size_t i = 0; i < views->len; ++i) sheet_view_free(&views->items[i]);
    array_free(views);
}

void editor_sheet_stash_view(EditorState *editor, SheetSession *session) {
    IntMap *map = &editor->sheet_text_stash_;
    if (!map->core.value_size) intmap_init(map, sizeof(SheetTextStash));
    bool added;
    SheetTextStash *stash = intmap_put(map, (uint64_t)session->buffer_id, &added);
    if (!added) free_views(&stash->views);
    *stash = (SheetTextStash){session->views, session->zoom, session->cursor_col};
    session->views = (EditorSheetViews){0};
}

void editor_sheet_restore_view(EditorState *editor, SheetSession *session) {
    SheetTextStash stash;
    if (!intmap_remove(&editor->sheet_text_stash_, (uint64_t)session->buffer_id, &stash)) return;
    if (stash.views.len == session->wb.sheets.len) {
        free_views(&session->views);
        session->views = stash.views;
        for (size_t i = 0; i < session->views.len; ++i) sheet_mark_order_dirty(&session->views.items[i]);
    } else {
        free_views(&stash.views);
    }
    session->zoom = stash.zoom;
    session->cursor_col = stash.cursor_col;
}

bool editor_sheet_encode(SheetSession *session, Str *out, Str *error) {
    Workbook *wb = &session->wb;
    StrView format = str_view(&wb->source_format);
    const EditorSheetBytes *original = &session->original_bytes;
    if (sv_eq_cstr(format, "xlsx")) return sheet_save_xlsx(wb, original->items, original->len, out, error);
    if (sv_eq_cstr(format, "ods")) return sheet_save_ods(wb, original->items, original->len, out, error);
    if (sv_eq_cstr(format, "csv")) return sheet_save_csv(wb, out, error);
    str_set(error, SV_LIT("unknown spreadsheet format"));
    return false;
}

void editor_sheet_take_original(SheetSession *session, Str *bytes) {
    array_free(&session->original_bytes);
    session->original_bytes = (EditorSheetBytes){(unsigned char *)bytes->ptr, bytes->len, bytes->cap};
    *bytes = (Str){0};
}

static void free_session(SheetSession *session) {
    sheet_workbook_free(&session->wb);
    array_free(&session->original_bytes);
    free_views(&session->views);
    clear_history(&session->undo_stack);
    array_free(&session->undo_stack);
    clear_history(&session->redo_stack);
    array_free(&session->redo_stack);
    sheet_value_tally_list_free(&session->menu_values);
    array_free(&session->menu_checked);
    str_free(&session->find_query);
    str_free(&session->edit_buffer);
    free(session);
}

SheetSession *editor_sheet_create(EditorState *editor, int buffer_id, Workbook *wb,
                                 const unsigned char *bytes, size_t size) {
    IntMap *map = &editor->sheetdocs_;
    if (!map->core.value_size) intmap_init(map, sizeof(SheetSession *));
    bool added;
    SheetSession **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    if (!added) free_session(*slot);
    SheetSession *session = xcalloc(1, sizeof *session);
    *slot = session;
    session->buffer_id = buffer_id;
    session->wb = *wb;
    sheet_workbook_init(wb);
    if (size) {
        array_resize(&session->original_bytes, size);
        memcpy(session->original_bytes.items, bytes, size);
    }
    session->zoom = 1.0f;
    session->resizing_col = session->resizing_row = -1;
    session->header_menu_col = -1;
    session->autofit_request = session->rowfit_request = -1;
    return session;
}

void editor_sheet_remove(EditorState *editor, int buffer_id) {
    SheetSession *session;
    if (intmap_remove(&editor->sheetdocs_, (uint64_t)buffer_id, &session)) free_session(session);
}

void editor_sheet_free_all(EditorState *editor) {
    IntMap *map = &editor->sheetdocs_;
    for (size_t i = 0; i < intmap_len(map); ++i) {
        SheetSession **slot = intmap_value_at(map, i);
        free_session(*slot);
    }
    intmap_free(map);
    map = &editor->sheet_text_stash_;
    for (size_t i = 0; i < intmap_len(map); ++i) {
        SheetTextStash *stash = intmap_value_at(map, i);
        free_views(&stash->views);
    }
    intmap_free(map);
}

static int clamp(int value, int high) {
    if (value < 0) return 0;
    return value > high ? high : value;
}

void editor_sheet_ensure_views(SheetSession *session) {
    EditorSheetViews *views = &session->views;
    size_t count = session->wb.sheets.len;
    while (views->len > count) sheet_view_free(&views->items[--views->len]);
    if (views->len < count) {
        array_reserve(views, count);
        while (views->len < count) {
            size_t index = views->len++;
            SheetView *view = &views->items[index];
            sheet_view_init(view);
            if (sheet_looks_like_header(&session->wb.sheets.items[index])) view->freeze_rows = 1;
        }
    }
    if (session->active_sheet < 0) session->active_sheet = 0;
    if (count && (size_t)session->active_sheet >= count) session->active_sheet = (int)count - 1;
}

void editor_sheet_reclamp_cursor(SheetSession *session) {
    editor_sheet_ensure_views(session);
    if (!session->wb.sheets.len) return;
    SheetView *view = &session->views.items[session->active_sheet];
    sheet_ensure_order(view, &session->wb, session->active_sheet);
    if (sheet_display_count(view) <= 0) {
        session->cursor_row = 0;
        return;
    }
    if (sheet_display_of_row(view, session->cursor_row) >= 0) return;
    int display = sheet_nearest_visible_display(view, session->cursor_row);
    int row = sheet_row_at_display(view, display);
    if (row >= 0) session->cursor_row = row;
}

void editor_sheet_move_rows(SheetSession *session, SheetView *view, int delta) {
    if (!delta) return;
    sheet_ensure_order(view, &session->wb, session->active_sheet);
    int count = sheet_display_count(view);
    if (count <= 0) {
        session->cursor_row = clamp(session->cursor_row + delta, INT_MAX);
        return;
    }
    int display = sheet_display_of_row(view, session->cursor_row);
    if (display < 0) display = sheet_nearest_visible_display(view, session->cursor_row);
    int next = clamp(display + delta, INT_MAX);
    if (next >= count) {
        // With no sort or filter, users can move into empty rows below the data.
        if (view->sort.col < 0 && !view->filters.len) {
            session->cursor_row = next;
            return;
        }
        next = count - 1;
    }
    int row = sheet_row_at_display(view, next);
    if (row >= 0) session->cursor_row = row;
}

void editor_sheet_clamp_after_swap(SheetSession *session) {
    if (!session->wb.sheets.len) return;
    session->active_sheet = clamp(session->active_sheet, (int)session->wb.sheets.len - 1);
    const Sheet *sheet = &session->wb.sheets.items[session->active_sheet];
    session->cursor_row = clamp(session->cursor_row, sheet->max_row);
    session->cursor_col = clamp(session->cursor_col, sheet->max_col);
    for (size_t i = 0; i < session->views.len; ++i) sheet_mark_order_dirty(&session->views.items[i]);
}

void editor_sheet_checkpoint(SheetSession *session, size_t limit) {
    Workbook copy;
    sheet_workbook_init(&copy);
    sheet_workbook_assign(&copy, &session->wb);
    array_push(&session->undo_stack, copy);
    if (session->undo_stack.len > limit) {
        sheet_workbook_free(&session->undo_stack.items[0]);
        array_remove(&session->undo_stack, 0);
    }
    clear_history(&session->redo_stack);
}

bool editor_sheet_history_step(SheetSession *session, bool redo) {
    EditorSheetHistory *from = redo ? &session->redo_stack : &session->undo_stack;
    EditorSheetHistory *to = redo ? &session->undo_stack : &session->redo_stack;
    if (!from->len) return false;
    array_push(to, session->wb);
    session->wb = from->items[--from->len];
    session->modified = true;
    editor_sheet_clamp_after_swap(session);
    return true;
}

void editor_sheet_open_menu(SheetSession *session, int col, int value_cap, int row_cap) {
    session->header_menu_col = col;
    session->header_menu_scroll = 0;
    sheet_value_tally_list_free(&session->menu_values);
    array_clear(&session->menu_checked);
    session->menu_values_truncated = false;
    if (col < 0) return;
    editor_sheet_ensure_views(session);
    if (!session->wb.sheets.len) return;
    SheetView *view = &session->views.items[session->active_sheet];
    sheet_ensure_order(view, &session->wb, session->active_sheet);
    sheet_distinct_values(&session->wb, session->active_sheet, view, col, value_cap, row_cap,
                          &session->menu_values_truncated, &session->menu_values);
    const StrList *picked = NULL;
    for (size_t i = 0; i < view->filters.len; ++i) {
        const SheetFilter *filter = &view->filters.items[i];
        if (filter->col == col && filter->op == SHEET_FILTER_ONE_OF) picked = &filter->values;
    }
    array_resize(&session->menu_checked, session->menu_values.len);
    for (size_t i = 0; i < session->menu_values.len; ++i) {
        bool checked = !picked;
        if (picked) {
            StrView value = str_view(&session->menu_values.items[i].value);
            for (size_t j = 0; j < picked->len; ++j)
                if (sv_eq(str_view(&picked->items[j]), value)) checked = true;
        }
        session->menu_checked.items[i] = (char)checked;
    }
}

SheetView *editor_sheet_active_view(SheetSession *session) {
    if (!session) return NULL;
    editor_sheet_ensure_views(session);
    return session->wb.sheets.len ? &session->views.items[session->active_sheet] : NULL;
}

static Sheet *active_sheet(SheetSession *session) {
    return &session->wb.sheets.items[session->active_sheet];
}

static void refresh_order(SheetSession *session, SheetView *view) {
    sheet_rebuild_order(view, &session->wb, session->active_sheet);
    editor_sheet_reclamp_cursor(session);
}

void editor_sheet_resize(SheetSession *session, int width, int height) {
    if (!session) return;
    session->viewport_w = width;
    session->viewport_h = height;
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    if (view->order_dirty || view->total_rows != active_sheet(session)->max_row + 1)
        refresh_order(session, view);
    SheetGeom geom = sheet_make_geom(view, session->zoom);
    SheetPaneMetrics metrics = sheet_measure_pane(&geom, width, height);
    int display = sheet_display_of_row(view, session->cursor_row);
    if (display < 0) display = sheet_nearest_visible_display(view, session->cursor_row);
    sheet_follow_cursor(&geom, &session->scroll_disp, &session->scroll_col, display, session->cursor_col,
                        metrics.avail_w, metrics.avail_h);
    int count = sheet_display_count(view);
    session->scroll_disp = clamp(session->scroll_disp, count > 0 ? count - 1 : 0);
    session->scroll_col = clamp(session->scroll_col, INT_MAX);
}

void editor_sheet_font_metrics(SheetSession *session, float line_height, float char_width) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    if (fabsf(view->font_line_height - line_height) > 0.01f) view->font_line_height = line_height;
    if (char_width > 0.0f && fabsf(view->font_char_w - char_width) > 0.01f) view->font_char_w = char_width;
    int largest = active_sheet(session)->max_row;
    if (session->cursor_row > largest) largest = session->cursor_row;
    if (session->last_row_drawn > largest) largest = session->last_row_drawn;
    view->row_label_digits = sheet_digit_count(largest + 1);
}

static void append_column(Str *status, int col) {
    Str letters = formula_column_index_to_letters(col);
    str_append(status, str_view(&letters));
    str_free(&letters);
}

void editor_sheet_sort(SheetSession *session, int col, SheetSort sort, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    sort.col = col < 0 ? session->cursor_col : col;
    view->sort = sort;
    sheet_mark_order_dirty(view);
    refresh_order(session, view);
    str_set(status, SV_LIT("sorted by column "));
    append_column(status, sort.col);
    str_append_cstr(status, sort.descending ? " (descending)" : " (ascending)");
    str_append_cstr(status, " -- view only, :w still writes the original order");
}

void editor_sheet_clear_sort(SheetSession *session, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    sheet_sort_init(&view->sort);
    sheet_mark_order_dirty(view);
    refresh_order(session, view);
    str_set(status, SV_LIT("sort cleared"));
}

static void clear_filters(SheetFilterList *filters, int col) {
    size_t keep = 0;
    for (size_t i = 0; i < filters->len; ++i) {
        SheetFilter *filter = &filters->items[i];
        if (col < 0 || filter->col == col) sheet_filter_free(filter);
        else filters->items[keep++] = *filter;
    }
    filters->len = keep;
}

void editor_sheet_filter(SheetSession *session, const SheetFilter *filter, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    SheetFilter copy;
    sheet_filter_init(&copy);
    sheet_filter_assign(&copy, filter);
    clear_filters(&view->filters, copy.col);
    array_push(&view->filters, copy);
    sheet_mark_order_dirty(view);
    refresh_order(session, view);
    str_set(status, SV_LIT("filter on column "));
    append_column(status, copy.col);
    str_appendf(status, ": showing %d of %d rows", view->visible_rows, view->total_rows);
    if (view->visible_rows <= view->freeze_rows) str_append_cstr(status, " -- nothing matched");
}

void editor_sheet_clear_filters(SheetSession *session, int col, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    clear_filters(&view->filters, col);
    sheet_mark_order_dirty(view);
    refresh_order(session, view);
    str_clear(status);
    str_appendf(status, "filters cleared -- showing all %d rows", view->total_rows);
}

void editor_sheet_freeze(SheetSession *session, int rows, int cols, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    view->freeze_rows = clamp(rows < 0 ? session->cursor_row : rows, INT_MAX);
    view->freeze_cols = clamp(cols < 0 ? session->cursor_col : cols, INT_MAX);
    sheet_mark_order_dirty(view);
    refresh_order(session, view);
    if (!view->freeze_rows && !view->freeze_cols) {
        str_set(status, SV_LIT("header rows and columns unfrozen"));
    } else {
        str_clear(status);
        str_appendf(status, "frozen: %d row(s), %d column(s)", view->freeze_rows, view->freeze_cols);
    }
}

bool editor_sheet_find_cell(SheetSession *session, StrView query, bool ignore_case, bool forward, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return false;
    if (query.len) str_set(&session->find_query, query);
    if (!session->find_query.len) {
        str_set(status, SV_LIT("E: no previous sheet search"));
        return false;
    }
    sheet_ensure_order(view, &session->wb, session->active_sheet);
    int from = sheet_display_of_row(view, session->cursor_row);
    if (from < 0) from = sheet_nearest_visible_display(view, session->cursor_row);
    int display = 0, col = 0;
    if (!sheet_find_next(&session->wb, session->active_sheet, view, str_view(&session->find_query),
                         ignore_case, from, session->cursor_col, forward, &display, &col)) {
        str_set(status, SV_LIT("E486: Pattern not found: "));
        str_append(status, str_view(&session->find_query));
        return false;
    }
    int row = sheet_row_at_display(view, display);
    if (row >= 0) session->cursor_row = row;
    session->cursor_col = col;
    str_set(status, SV_LIT("/"));
    str_append(status, str_view(&session->find_query));
    str_append_cstr(status, "  ");
    append_column(status, col);
    str_appendf(status, "%d", row + 1);
    return true;
}

bool editor_sheet_apply_order(SheetSession *session, bool force, size_t undo_limit, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return false;
    sheet_ensure_order(view, &session->wb, session->active_sheet);
    if (!force && sheet_apply_would_move_formula(&session->wb, session->active_sheet, view)) {
        str_set(status, SV_LIT("E: a row with a formula would move -- :MepSheetApply! to do it anyway"));
        return false;
    }
    editor_sheet_checkpoint(session, undo_limit);
    SheetApplyResult result = sheet_apply_order_to_data(&session->wb, session->active_sheet, view);
    if (!result.changed) {
        if (session->undo_stack.len)
            sheet_workbook_free(&session->undo_stack.items[--session->undo_stack.len]);
        str_set(status, SV_LIT("the file is already in this order"));
        return false;
    }
    session->modified = true;
    refresh_order(session, view);
    str_clear(status);
    str_appendf(status, "applied: %d row(s) moved", result.moved_rows);
    if (result.hidden_rows > 0) str_appendf(status, ", %d filtered-out row(s) kept at the end", result.hidden_rows);
    str_append_cstr(status, " -- :w to save");
    return true;
}

void editor_sheet_step_col_width(SheetSession *session, int delta, bool all, bool selection, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    int first = session->cursor_col, last = session->cursor_col;
    if (all) {
        first = 0;
        last = active_sheet(session)->max_col;
    } else if (selection && session->has_selection) {
        if (session->sel_anchor_col < first) first = session->sel_anchor_col;
        if (session->sel_anchor_col > last) last = session->sel_anchor_col;
    }
    for (int col = first; col <= last; ++col) sheet_set_col_width(view, col, sheet_stored_col_width(view, col) + delta);
    if (all) {
        str_set(status, SV_LIT("all columns"));
    } else if (last > first) {
        str_set(status, SV_LIT("columns "));
        append_column(status, first);
        str_push(status, '-');
        append_column(status, last);
    } else {
        str_set(status, SV_LIT("column "));
        append_column(status, session->cursor_col);
    }
    str_appendf(status, ": %dpx", sheet_stored_col_width(view, session->cursor_col));
}

static int drawn_height(const SheetGeom *geom, float zoom, int row) {
    return (int)lroundf((float)sheet_row_height(geom, row) / zoom);
}

static void step_height(SheetView *view, const SheetGeom *geom, float zoom, int row, int delta, int floor) {
    int height = drawn_height(geom, zoom, row);
    int want = height + delta;
    if (delta < 0) {
        int minimum = floor < height ? floor : height;
        if (want < minimum) want = minimum;
    }
    sheet_set_row_height(view, row, want);
}

void editor_sheet_step_row_height(SheetSession *session, int delta, bool all, bool selection, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    sheet_ensure_order(view, &session->wb, session->active_sheet);
    float zoom = fmaxf(0.01f, session->zoom);
    SheetGeom geom = sheet_make_geom(view, zoom);
    int floor = drawn_height(&geom, zoom, -1);
    int last = active_sheet(session)->max_row;
    if (all) {
        for (int row = 0; row <= last; ++row) step_height(view, &geom, zoom, row, delta, floor);
        str_set(status, SV_LIT("all rows"));
    } else if (selection && session->has_selection && session->sel_anchor_row != session->cursor_row) {
        if (session->sel_anchor_row > last) last = session->sel_anchor_row;
        if (session->cursor_row > last) last = session->cursor_row;
        int count = 0;
        for (int row = 0; row <= last; ++row) {
            if (!sheet_display_range_contains(view, session->sel_anchor_row, session->cursor_row, row)) continue;
            step_height(view, &geom, zoom, row, delta, floor);
            ++count;
        }
        str_clear(status);
        str_appendf(status, "%d rows", count);
    } else {
        step_height(view, &geom, zoom, session->cursor_row, delta, floor);
        str_clear(status);
        str_appendf(status, "row %d", session->cursor_row + 1);
    }
    str_appendf(status, ": %dpx", drawn_height(&geom, zoom, session->cursor_row));
}

void editor_sheet_toggle_wrap(SheetSession *session, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    view->wrapped = !view->wrapped;
    if (view->wrapped) {
        session->rowfit_request = -1;
        session->rowfit_pending = true;
    } else {
        intmap_clear(&view->row_h);
        str_set(status, SV_LIT("wrap off: rows back to one line"));
    }
}

bool editor_sheet_yank(SheetSession *session, char what, Str *clipboard, bool *linewise, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return false;
    sheet_ensure_order(view, &session->wb, session->active_sheet);
    SheetIntList range = {0};
    const int *rows = &session->cursor_row;
    size_t count = 1;
    int first = session->cursor_col, last = session->cursor_col;
    if (what == 'r') {
        first = 0;
        last = active_sheet(session)->max_col;
    } else if (what == 'v' && session->has_selection) {
        sheet_display_range_rows(view, session->sel_anchor_row, session->cursor_row, &range);
        rows = range.items;
        count = range.len;
        if (session->sel_anchor_col < first) first = session->sel_anchor_col;
        if (session->sel_anchor_col > last) last = session->sel_anchor_col;
    }
    str_free(clipboard);
    if (count == 1 && first == last && what != 'r') {
        *clipboard = sheet_csv_cell_text(&session->wb, session->active_sheet, rows[0], first);
        *linewise = false;
        str_set(status, SV_LIT("yanked cell "));
        append_column(status, first);
        str_appendf(status, "%d", rows[0] + 1);
    } else {
        *clipboard = sheet_block_to_csv(&session->wb, session->active_sheet, rows, count, first, last);
        *linewise = true;
        str_clear(status);
        str_appendf(status, "yanked %zu %s x %d %s as CSV", count, count == 1 ? "row" : "rows",
                    last - first + 1, last == first ? "column" : "columns");
    }
    array_free(&range);
    return true;
}

void editor_sheet_paste(SheetSession *session, StrView text, bool linewise, size_t undo_limit, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    if (!text.len) {
        str_set(status, SV_LIT("nothing to paste"));
        return;
    }
    sheet_ensure_order(view, &session->wb, session->active_sheet);
    editor_sheet_checkpoint(session, undo_limit);
    int sheet = session->active_sheet;
    if (!linewise) {
        while (text.len && (text.ptr[text.len - 1] == '\n' || text.ptr[text.len - 1] == '\r')) --text.len;
        sheet_set_cell_raw(&session->wb, sheet, session->cursor_row, session->cursor_col, text);
        str_set(status, SV_LIT("pasted into "));
        append_column(status, session->cursor_col);
        str_appendf(status, "%d", session->cursor_row + 1);
    } else {
        Workbook block;
        sheet_workbook_init(&block);
        sheet_load_csv((const unsigned char *)text.ptr, text.len, &block, NULL);
        const Sheet *source = &block.sheets.items[0];
        int count = sheet_display_count(view);
        int start = sheet_display_of_row(view, session->cursor_row);
        int appended = active_sheet(session)->max_row;
        for (int row = 0; row <= source->max_row; ++row) {
            int target;
            if (start < 0) target = session->cursor_row + row;
            else if (start + row < count) target = sheet_row_at_display(view, start + row);
            else target = ++appended;
            for (int col = 0; col <= source->max_col; ++col) {
                const Cell *cell = sheet_find_cell(source, row, col);
                sheet_set_cell_raw(&session->wb, sheet, target, session->cursor_col + col,
                                   cell ? str_view(&cell->raw) : SV_LIT(""));
            }
        }
        str_clear(status);
        str_appendf(status, "pasted %d x %d cells", source->max_row + 1, source->max_col + 1);
        sheet_workbook_free(&block);
    }
    session->modified = true;
    sheet_mark_order_dirty(view);
}

const SheetView *editor_sheet_ordered_view(SheetSession *session) {
    SheetView *view = editor_sheet_active_view(session);
    if (view) sheet_ensure_order(view, &session->wb, session->active_sheet);
    return view;
}

static void append_stat_number(Str *status, const char *label, double number) {
    SheetValue value = {.kind = SHEET_CELL_NUMBER, .number = number};
    Str formatted = sheet_format_value(&value);
    str_append_cstr(status, label);
    str_append(status, str_view(&formatted));
    str_free(&formatted);
}

void editor_sheet_report_stats(SheetSession *session, int col, bool selection, Str *status) {
    const SheetView *view = editor_sheet_ordered_view(session);
    if (!view) return;
    int target = col < 0 ? session->cursor_col : col;
    int first = view->freeze_rows, last = sheet_display_count(view) - 1;
    if (selection && session->has_selection) {
        int a = sheet_display_of_row(view, session->sel_anchor_row);
        int b = sheet_display_of_row(view, session->cursor_row);
        if (a >= 0 && b >= 0) {
            first = a < b ? a : b;
            last = a < b ? b : a;
        }
    }
    SheetColumnStats stats = sheet_compute_stats(&session->wb, session->active_sheet, view, target, first, last);
    str_clear(status);
    append_column(status, target);
    str_appendf(status, ": %d rows, %d non-empty, %d distinct", stats.count, stats.nonempty, stats.distinct);
    if (stats.numeric > 0) {
        str_appendf(status, " | %d numeric:", stats.numeric);
        append_stat_number(status, " sum ", stats.sum);
        append_stat_number(status, ", mean ", stats.mean);
        append_stat_number(status, ", min ", stats.min);
        append_stat_number(status, ", max ", stats.max);
    }
}

EditorSheetInputResult editor_sheet_mouse_cursor(SheetSession *session, int row, int col, bool extend, bool visual) {
    if (!session) return EDITOR_SHEET_STAY;
    EditorSheetInputResult mode = EDITOR_SHEET_STAY;
    if (extend) {
        if (!session->has_selection) {
            session->has_selection = true;
            session->sel_anchor_row = session->cursor_row;
            session->sel_anchor_col = session->cursor_col;
        }
        if (row != session->cursor_row || col != session->cursor_col) mode = EDITOR_SHEET_VISUAL;
    } else {
        session->has_selection = false;
        if (visual) mode = EDITOR_SHEET_NORMAL;
    }
    session->cursor_row = clamp(row, INT_MAX);
    session->cursor_col = clamp(col, INT_MAX);
    return mode;
}

bool editor_sheet_load(StrView path, const unsigned char *bytes, size_t size, Workbook *wb, Str *error) {
    if (sheet_is_csv_path(path)) return sheet_load_csv(bytes, size, wb, error);
    if (sheet_is_xlsx_path(path)) return sheet_load_xlsx(bytes, size, wb, error);
    if (sheet_is_ods_path(path)) return sheet_load_ods(bytes, size, wb, error);
    str_set(error, SV_LIT("unsupported spreadsheet format"));
    return false;
}
