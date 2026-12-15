// state.dump's `areas` (agent_rpc_internal.h): one JSON shape per editor
// area, the oracle tools/editor_replay_diff.py compares old and new builds
// with. Session lists come out in buffer-id order (pdf: pane-id order).

#include "agent_rpc.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)

#include <stdint.h>
#include <stdlib.h>

#include "agent_rpc_internal.h"
#include "base/map.h"
#include "base/sort.h"
#include "cad_doc.h"
#include "editor_bridge.h"
#include "editor_cad.h"
#include "editor_html.h"
#include "editor_image.h"
#include "editor_imgedit.h"
#include "editor_model3d.h"
#include "editor_notebook.h"
#include "editor_office.h"
#include "editor_pdf.h"
#include "editor_pres.h"
#include "editor_register.h"
#include "editor_sheet.h"
#include "editor_state.h"
#include "editor_term.h"
#include "vterm.h"

// --- Small shapes ---------------------------------------------------------

static void dump_color(JsonValue *out, RgbaColor color) {
    json_set_object(out);
    arpc_set_num(out, "r", color.r);
    arpc_set_num(out, "g", color.g);
    arpc_set_num(out, "b", color.b);
    arpc_set_num(out, "a", color.a);
}

static void dump_point(JsonValue *out, double x, double y) {
    json_set_object(out);
    arpc_set_num(out, "x", x);
    arpc_set_num(out, "y", y);
}

static void dump_ids(JsonValue *out, const int *ids, size_t len) {
    json_set_array(out);
    for (size_t i = 0; i < len; i++) arpc_push_num(out, (double)(long long)ids[i]);
}

static void dump_spans(JsonValue *out, const PickerHlSpan *spans, size_t count) {
    json_set_array(out);
    for (size_t i = 0; i < count; i++) {
        JsonValue entry;
        json_init(&entry);
        json_set_object(&entry);
        arpc_set_num(&entry, "row", spans[i].row);
        arpc_set_num(&entry, "col_start", spans[i].col_start);
        arpc_set_num(&entry, "col_end", spans[i].col_end);
        arpc_set_str(&entry, "hl_group", str_view(&spans[i].hl_group));
        arpc_set_bool(&entry, "bg", spans[i].bg);
        arpc_push(out, &entry);
    }
}

// The picker's filtered results, or (cmdline) the command line's completions.
static void dump_picker_items(JsonValue *out, const EditorState *editor, bool cmdline) {
    json_set_array(out);
    const size_t count = editor_picker_items_count(editor, cmdline);
    Str display = STR_INIT, data = STR_INIT, key = STR_INIT;
    for (size_t i = 0; i < count; i++) {
        editor_picker_item(editor, cmdline, i, &display, &data, &key);
        JsonValue entry;
        json_init(&entry);
        json_set_object(&entry);
        arpc_set_str(&entry, "display", str_view(&display));
        arpc_set_str(&entry, "data", str_view(&data));
        arpc_set_str(&entry, "key", str_view(&key));
        size_t nspans = 0;
        const PickerHlSpan *spans = editor_picker_item_spans(editor, cmdline, i, &nspans);
        dump_spans(arpc_set(&entry, "spans"), spans, nspans);
        arpc_push(out, &entry);
    }
    str_free(&display);
    str_free(&data);
    str_free(&key);
}

static bool dump_parse_cad(AgentRpcCall *call, JsonValue *out, Str *text) {
    JsonValue parsed;
    json_init(&parsed);
    const bool ok = json_parse(str_view(text), &parsed);
    str_free(text);
    if (!ok) return arpc_fail(call, -32603, "could not serialize CAD state");
    json_free(out);
    *out = parsed;
    return true;
}

// --- Buffers --------------------------------------------------------------

static void dump_marks(JsonValue *out, EditorState *editor) {
    json_set_array(out);
    for (int id = 0; id < arpc_buffer_count(editor); ++id) {
        const BufferCore *buffer = editor_buffer_core_at(editor, id);
        JsonValue entry;
        json_init(&entry);
        json_set_object(&entry);
        arpc_set_num(&entry, "buffer_id", id);
        JsonValue *marks = arpc_set(&entry, "marks");
        json_set_object(marks);
        for (char name = 'a'; name <= 'z'; ++name) {
            CursorPos position;
            if (editor_buffer_mark_get(buffer, name, &position)) {
                const char key[2] = {name, '\0'};
                arpc_cursor_json(arpc_set(marks, key), position.row, position.col);
            }
        }
        if (buffer->has_last_jump) {
            arpc_cursor_json(arpc_set(&entry, "last_jump_from"), buffer->last_jump_from.row, buffer->last_jump_from.col);
        } else {
            arpc_set_null(&entry, "last_jump_from");
        }
        arpc_push(out, &entry);
    }
}

static void dump_folds(JsonValue *out, EditorState *editor) {
    json_set_array(out);
    for (int id = 0; id < arpc_buffer_count(editor); ++id) {
        const BufferCore *buffer = editor_buffer_core_at(editor, id);
        JsonValue entry;
        json_init(&entry);
        json_set_object(&entry);
        arpc_set_num(&entry, "buffer_id", id);
        arpc_set_num(&entry, "level", buffer->fold_level);
        arpc_set_bool(&entry, "enabled", buffer->fold_enabled);
        arpc_set_bool(&entry, "providers_suppressed", buffer->fold_providers_suppressed);
        JsonValue *closed = arpc_set(&entry, "closed_before_disable");
        json_set_array(closed);
        for (size_t i = 0; i < buffer->folds_closed_before_disable.len; i++)
            arpc_push_num(closed, buffer->folds_closed_before_disable.items[i]);
        JsonValue *folds = arpc_set(&entry, "folds");
        json_set_array(folds);
        for (size_t i = 0; i < buffer->folds.len; i++) {
            const FoldSpan *fold = &buffer->folds.items[i];
            JsonValue range;
            json_init(&range);
            json_set_object(&range);
            arpc_set_num(&range, "start_row", fold->start_row);
            arpc_set_num(&range, "end_row", fold->end_row);
            arpc_set_bool(&range, "closed", fold->closed);
            arpc_set_str(&range, "provider", str_view(&fold->provider));
            arpc_push(folds, &range);
        }
        arpc_push(out, &entry);
    }
}

// --- Sessions -------------------------------------------------------------

static void dump_terminal(JsonValue *out, const EditorTerminalSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "job_id", session->job_id);
    arpc_set_str(out, "title", str_view(&session->title));
    ARPC_SET(out, "ignore_ansi_backgrounds", session->ignore_ansi_backgrounds);
    ARPC_SET(out, "connecting", session->connecting);
    ARPC_SET(out, "exited", session->exited);
    ARPC_SET(out, "exit_code", session->exit_code);
    ARPC_SET(out, "scroll_offset", session->scroll_offset);
    ARPC_SET(out, "last_rows", session->last_rows);
    ARPC_SET(out, "last_cols", session->last_cols);
    arpc_set_num(out, "grid_x", (double)session->grid_x);
    arpc_set_num(out, "grid_y", (double)session->grid_y);
    arpc_set_num(out, "cell_w", (double)session->cell_w);
    arpc_set_num(out, "cell_h", (double)session->cell_h);
    ARPC_SET(out, "grid_cols", session->grid_cols);
    ARPC_SET(out, "grid_rows", session->grid_rows);
    ARPC_SET(out, "sel_active", session->sel_active);
    ARPC_SET(out, "sel_anchor_row", session->sel_anchor_row);
    ARPC_SET(out, "sel_anchor_col", session->sel_anchor_col);
    ARPC_SET(out, "sel_head_row", session->sel_head_row);
    ARPC_SET(out, "sel_head_col", session->sel_head_col);
    JsonValue *timer = arpc_set(out, "run_timer");
    json_set_object(timer);
    arpc_set_num(timer, "state", (int)session->run_timer.state);
    arpc_set_str(timer, "label", str_view(&session->run_timer.label));
    const Vt *term = session->vterm;
    if (term) {
        arpc_cursor_json(arpc_set(out, "cursor"), vt_cursor_row(term), vt_cursor_col(term));
        ARPC_SET(out, "cursor_visible", vt_cursor_visible(term));
        ARPC_SET(out, "alt_screen", vt_alt_screen_active(term));
        ARPC_SET(out, "application_cursor_keys", vt_application_cursor_keys(term));
        ARPC_SET(out, "bracketed_paste", vt_bracketed_paste(term));
        arpc_set_num(out, "mouse_tracking", (int)vt_mouse_tracking(term));
        ARPC_SET(out, "mouse_sgr", vt_mouse_sgr(term));
        ARPC_SET(out, "scrollback_lines", vt_scrollback_lines(term));
        JsonValue *screen = arpc_set(out, "screen");
        json_set_array(screen);
        Str line = STR_INIT;
        for (int row = 0; row < vt_rows(term); ++row) {
            str_clear(&line);
            for (int col = 0; col < vt_cols(term); ++col) {
                const VTermCell *cell = vt_at(term, row, col);
                if (cell->width > 0) str_append_cstr(&line, cell->ch[0] ? cell->ch : " ");
            }
            size_t keep = line.len;
            while (keep > 0 && line.ptr[keep - 1] == ' ') keep--;
            arpc_push_str(screen, sv_make(line.ptr, keep));
        }
        str_free(&line);
    }
}

static void dump_pdf(JsonValue *out, const PdfSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "pane_id", session->pane_id);
    ARPC_SET(out, "page", session->page);
    arpc_set_num(out, "page_count", session->doc ? pdf_file_page_count(session->doc->file) : 0);
    arpc_set_num(out, "scroll_y", (double)session->scroll_y);
    ARPC_SET(out, "pan_x", session->pan_x);
    ARPC_SET(out, "viewport_w", session->viewport_w);
    ARPC_SET(out, "viewport_h", session->viewport_h);
    arpc_set_num(out, "zoom", (double)session->zoom);
    arpc_set_num(out, "rendered_scale", (double)session->rendered_scale);
    ARPC_SET(out, "theme_colors", session->theme_colors);
    ARPC_SET(out, "search_active", session->search_active);
    arpc_set_str(out, "search_input", str_view(&session->search_input));
    arpc_set_str(out, "search_query", str_view(&session->search_query));
    ARPC_SET(out, "search_current", session->search_current);
    ARPC_SET(out, "nav_goto_active", session->nav_goto_active);
    arpc_set_str(out, "nav_goto_input", str_view(&session->nav_goto_input));
    ARPC_SET(out, "selecting", session->selecting);
    ARPC_SET(out, "sel_page", session->sel_page);
    ARPC_SET(out, "sel_anchor_dx", session->sel_anchor_dx);
    ARPC_SET(out, "sel_anchor_dy", session->sel_anchor_dy);
    ARPC_SET(out, "sel_head_dx", session->sel_head_dx);
    ARPC_SET(out, "sel_head_dy", session->sel_head_dy);
    ARPC_SET(out, "caret_page", session->caret_page);
    ARPC_SET(out, "caret_glyph", session->caret_glyph);
    ARPC_SET(out, "caret_row", session->caret_row);
    ARPC_SET(out, "caret_col", session->caret_col);
    ARPC_SET(out, "visual_active", session->visual_active);
    ARPC_SET(out, "visual_anchor_row", session->visual_anchor_row);
    ARPC_SET(out, "visual_anchor_col", session->visual_anchor_col);
    ARPC_SET(out, "visual_anchor_page", session->visual_anchor_page);
    ARPC_SET(out, "annot_leader", session->annot_leader);
    ARPC_SET(out, "active_color", session->active_color);
    ARPC_SET(out, "note_input_active", session->note_input_active);
    arpc_set_str(out, "note_input", str_view(&session->note_input));
    arpc_set_num(out, "note_caret", (double)(long long)session->note_caret);
    JsonValue *matches = arpc_set(out, "search_matches");
    json_set_array(matches);
    for (size_t i = 0; i < session->search_matches.len; i++) {
        const PdfTextHit *match = &session->search_matches.items[i];
        JsonValue entry;
        json_init(&entry);
        json_set_object(&entry);
        ARPC_SET(&entry, "page", match->page);
        arpc_set_str(&entry, "context", str_view(&match->context));
        ARPC_SET(&entry, "context_hl_start", match->context_hl_start);
        ARPC_SET(&entry, "context_hl_end", match->context_hl_end);
        arpc_push(matches, &entry);
    }
}

static void dump_html(JsonValue *out, const HtmlSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    arpc_set_str(out, "source", str_view(&session->source));
    arpc_set_str(out, "origin", str_view(&session->origin));
    ARPC_SET(out, "css_px_images", session->css_px_images);
    arpc_set_num(out, "scroll_y", (double)session->scroll_y);
    ARPC_SET(out, "viewport_w", session->viewport_w);
    ARPC_SET(out, "viewport_h", session->viewport_h);
    arpc_set_num(out, "scroll_anim_target", (double)session->scroll_anim_target);
    arpc_set_num(out, "zoom", (double)session->zoom);
    ARPC_SET(out, "theme_colors", session->theme_colors);
    ARPC_SET(out, "omnibar_active", session->omnibar_active);
    ARPC_SET(out, "chrome", session->chrome);
    arpc_set_str(out, "omnibar_text", str_view(&session->omnibar_text));
    ARPC_SET(out, "omnibar_select_all", session->omnibar_select_all);
    arpc_set_str(out, "find_query", str_view(&session->find_query));
    arpc_set_str(out, "search_query", str_view(&session->search_query));
    ARPC_SET(out, "search_current", session->search_current);
    arpc_set_num(out, "omnibar_cursor", (double)(long long)session->omnibar_cursor);
    arpc_set_num(out, "history_index", (double)(long long)session->history_index);
    JsonValue *history = arpc_set(out, "history");
    json_set_array(history);
    for (size_t i = 0; i < session->history.len; i++) {
        JsonValue entry;
        json_init(&entry);
        json_set_object(&entry);
        arpc_set_str(&entry, "origin", str_view(&session->history.items[i].origin));
        arpc_set_str(&entry, "source", str_view(&session->history.items[i].source));
        arpc_push(history, &entry);
    }
    arpc_set_num(out, "find_match_count", (double)(long long)session->find_matches.len);
    arpc_set_num(out, "search_match_count", (double)(long long)session->search_matches.len);
}

static void dump_office(JsonValue *out, const OfficeSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "cursor_para", session->cursor_para);
    ARPC_SET(out, "cursor_col", session->cursor_col);
    ARPC_SET(out, "has_selection", session->has_selection);
    ARPC_SET(out, "sel_anchor_para", session->sel_anchor_para);
    ARPC_SET(out, "sel_anchor_col", session->sel_anchor_col);
    ARPC_SET(out, "modified", session->modified);
    ARPC_SET(out, "viewport_w", session->viewport_w);
    ARPC_SET(out, "viewport_h", session->viewport_h);
    ARPC_SET(out, "scroll_para", session->scroll_para);
    ARPC_SET(out, "scroll_line_in_para", session->scroll_line_in_para);
    arpc_set_num(out, "zoom", (double)session->zoom);
    arpc_set_num(out, "base_font_pt", (double)session->base_font_pt);
    ARPC_SET(out, "theme_colors", session->theme_colors);
    ARPC_SET(out, "in_table_edit", session->in_table_edit);
    ARPC_SET(out, "table_cursor_row", session->table_cursor_row);
    ARPC_SET(out, "table_cursor_col", session->table_cursor_col);
    ARPC_SET(out, "table_cell_editing", session->table_cell_editing);
    ARPC_SET(out, "table_cell_col", session->table_cell_col);
    JsonValue *paragraphs = arpc_set(out, "paragraphs");
    json_set_array(paragraphs);
    for (size_t i = 0; i < session->doc.paragraphs.len; i++) {
        const OfficePara *paragraph = &session->doc.paragraphs.items[i];
        JsonValue entry;
        json_init(&entry);
        json_set_object(&entry);
        arpc_set_str(&entry, "text", str_view(&paragraph->text));
        arpc_set_num(&entry, "align", (int)paragraph->align);
        ARPC_SET(&entry, "heading_level", paragraph->heading_level);
        arpc_set_num(&entry, "list_kind", (int)paragraph->list_kind);
        ARPC_SET(&entry, "table_ref", paragraph->table_ref);
        ARPC_SET(&entry, "image_ref", paragraph->image_ref);
        arpc_push(paragraphs, &entry);
    }
    arpc_set_str(out, "source_format", str_view(&session->doc.source_format));
    arpc_set_num(out, "table_count", (double)(long long)session->doc.tables.len);
    arpc_set_num(out, "image_count", (double)(long long)session->doc.images.len);
    arpc_set_num(out, "undo_depth", (double)(long long)session->undo_stack.len);
    arpc_set_num(out, "redo_depth", (double)(long long)session->redo_stack.len);
}

static void dump_sheet(JsonValue *out, const SheetSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "active_sheet", session->active_sheet);
    ARPC_SET(out, "cursor_row", session->cursor_row);
    ARPC_SET(out, "cursor_col", session->cursor_col);
    ARPC_SET(out, "has_selection", session->has_selection);
    ARPC_SET(out, "sel_anchor_row", session->sel_anchor_row);
    ARPC_SET(out, "sel_anchor_col", session->sel_anchor_col);
    ARPC_SET(out, "modified", session->modified);
    ARPC_SET(out, "viewport_w", session->viewport_w);
    ARPC_SET(out, "viewport_h", session->viewport_h);
    ARPC_SET(out, "scroll_disp", session->scroll_disp);
    ARPC_SET(out, "scroll_col", session->scroll_col);
    arpc_set_num(out, "zoom", (double)session->zoom);
    ARPC_SET(out, "resizing_col", session->resizing_col);
    ARPC_SET(out, "resizing_row", session->resizing_row);
    ARPC_SET(out, "drag_selecting", session->drag_selecting);
    ARPC_SET(out, "header_menu_col", session->header_menu_col);
    ARPC_SET(out, "header_menu_scroll", session->header_menu_scroll);
    arpc_set_str(out, "find_query", str_view(&session->find_query));
    ARPC_SET(out, "editing", session->editing);
    arpc_set_str(out, "edit_buffer", str_view(&session->edit_buffer));
    ARPC_SET(out, "edit_cursor", session->edit_cursor);
    arpc_set_str(out, "source_format", str_view(&session->wb.source_format));
    JsonValue *sheets = arpc_set(out, "sheets");
    json_set_array(sheets);
    for (size_t s = 0; s < session->wb.sheets.len; s++) {
        const Sheet *sheet = &session->wb.sheets.items[s];
        JsonValue entry;
        json_init(&entry);
        json_set_object(&entry);
        arpc_set_str(&entry, "name", str_view(&sheet->name));
        ARPC_SET(&entry, "max_row", sheet->max_row);
        ARPC_SET(&entry, "max_col", sheet->max_col);
        JsonValue *cells = arpc_set(&entry, "cells");
        json_set_array(cells);
        size_t *order = intmap_sorted_order(&sheet->cells);
        for (size_t i = 0; i < intmap_len(&sheet->cells); ++i) {
            const size_t index = order[i];
            const uint64_t key = intmap_key_at(&sheet->cells, index);
            const Cell *cell = (const Cell *)intmap_value_at(&sheet->cells, index);
            JsonValue value;
            json_init(&value);
            arpc_cursor_json(&value, (int)(key >> 32), (int)(key & UINT32_MAX));
            arpc_set_str(&value, "raw", str_view(&cell->raw));
            arpc_push(cells, &value);
        }
        free(order);
        arpc_push(sheets, &entry);
    }
    arpc_set_num(out, "undo_depth", (double)(long long)session->undo_stack.len);
    arpc_set_num(out, "redo_depth", (double)(long long)session->redo_stack.len);
}

static void dump_pres(JsonValue *out, const PresSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "slide", session->slide);
    ARPC_SET(out, "selected", session->selected);
    ARPC_SET(out, "caret_para", session->caret_para);
    ARPC_SET(out, "caret_off", session->caret_off);
    ARPC_SET(out, "modified", session->modified);
    ARPC_SET(out, "presenting", session->presenting);
    ARPC_SET(out, "theme_colors", session->theme_colors);
    ARPC_SET(out, "math_from_typing", session->math_from_typing);
    ARPC_SET(out, "has_clipboard", session->has_clipboard);
    ARPC_SET(out, "palette", session->palette);
    ARPC_SET(out, "drag_handle", session->drag_handle);
    ARPC_SET(out, "drag_moved", session->drag_moved);
    arpc_set_num(out, "drag", (int)session->drag);
    arpc_set_num(out, "slide_count", (double)(long long)session->doc.slides.len);
    arpc_set_str(out, "title", str_view(&session->doc.title));
    arpc_set_str(out, "author", str_view(&session->doc.author));
    arpc_set_num(out, "undo_depth", (double)(long long)session->undo_stack.len);
    arpc_set_num(out, "redo_depth", (double)(long long)session->redo_stack.len);
}

static void dump_notebook(JsonValue *out, const NotebookSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "next_uid", session->next_uid);
    ARPC_SET(out, "running_uid", session->running_uid);
    arpc_set_str(out, "running_kernel", str_view(&session->running_kernel));
    ARPC_SET(out, "running_request_id", session->running_request_id);
    ARPC_SET(out, "running_job", session->running_job);
    ARPC_SET(out, "next_request_id", session->next_request_id);
    ARPC_SET(out, "next_execution_count", session->next_execution_count);
    arpc_set_num(out, "format", (int)session->format);
    JsonValue *queue = arpc_set(out, "run_queue");
    json_set_array(queue);
    for (size_t i = 0; i < session->run_queue.len; i++) arpc_push_num(queue, session->run_queue.items[i]);
    JsonValue *kernels = arpc_set(out, "kernels");
    json_set_object(kernels);
    for (size_t i = 0; i < session->kernels.len; i++) {
        const NotebookKernelEntry *k = &session->kernels.items[i];
        const NotebookKernelProc *kernel = &k->proc;
        JsonValue *entry = json_object_set(kernels, str_view(&k->name));
        json_set_object(entry);
        ARPC_SET(entry, "job", kernel->job);
        ARPC_SET(entry, "generation", kernel->generation);
        ARPC_SET(entry, "ready", kernel->ready);
        arpc_set_str(entry, "status", str_view(&kernel->status));
        arpc_set_str(entry, "version", str_view(&kernel->version));
        arpc_set_str(entry, "last_error", str_view(&kernel->last_error));
    }
    arpc_set_num(out, "cell_count", (double)(long long)session->spans.len);
}

static void dump_image(JsonValue *out, const ImageSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "pan_x", session->pan_x);
    ARPC_SET(out, "pan_y", session->pan_y);
    ARPC_SET(out, "viewport_w", session->viewport_w);
    ARPC_SET(out, "viewport_h", session->viewport_h);
    ARPC_SET(out, "fit_to_pane", session->fit_to_pane);
    ARPC_SET(out, "theme_colors", session->theme_colors);
    arpc_set_num(out, "zoom", (double)session->zoom);
    if (session->doc) {
        ARPC_SET(out, "width", session->doc->width);
        ARPC_SET(out, "height", session->doc->height);
    }
}

static void dump_image_editor(JsonValue *out, const ImageEditorSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "active", session->active);
    ARPC_SET(out, "width", session->width);
    ARPC_SET(out, "height", session->height);
    ARPC_SET(out, "active_layer", session->active_layer);
    ARPC_SET(out, "brush_size", session->brush_size);
    ARPC_SET(out, "pan_x", session->pan_x);
    ARPC_SET(out, "pan_y", session->pan_y);
    ARPC_SET(out, "viewport_w", session->viewport_w);
    ARPC_SET(out, "viewport_h", session->viewport_h);
    ARPC_SET(out, "stroking", session->stroking);
    ARPC_SET(out, "stroke_start_x", session->stroke_start_x);
    ARPC_SET(out, "stroke_start_y", session->stroke_start_y);
    ARPC_SET(out, "last_x", session->last_x);
    ARPC_SET(out, "last_y", session->last_y);
    ARPC_SET(out, "show_grid", session->show_grid);
    arpc_set_num(out, "zoom", (double)session->zoom);
    arpc_set_num(out, "tool", (int)session->tool);
    dump_color(arpc_set(out, "primary_color"), session->primary_color);
    dump_color(arpc_set(out, "secondary_color"), session->secondary_color);
    JsonValue *recent = arpc_set(out, "recent_colors");
    json_set_array(recent);
    for (size_t i = 0; i < session->recent_colors.len; i++) dump_color(json_array_push(recent), session->recent_colors.items[i]);
    JsonValue *selection = arpc_set(out, "selection");
    json_set_object(selection);
    arpc_set_num(selection, "kind", (int)session->selection.kind);
    dump_point(arpc_set(selection, "start"), session->selection.x0, session->selection.y0);
    dump_point(arpc_set(selection, "end"), session->selection.x1, session->selection.y1);
    JsonValue *points = arpc_set(selection, "points");
    json_set_array(points);
    for (size_t i = 0; i < session->selection.lasso_points.len; i++) {
        const ImageEditorPoint *p = &session->selection.lasso_points.items[i];
        dump_point(json_array_push(points), p->first, p->second);
    }
    JsonValue *layers = arpc_set(out, "layers");
    json_set_array(layers);
    for (size_t i = 0; i < session->layers.len; i++) {
        const ImageEditorLayer *layer = &session->layers.items[i];
        JsonValue entry;
        json_init(&entry);
        json_set_object(&entry);
        arpc_set_str(&entry, "name", str_view(&layer->name));
        ARPC_SET(&entry, "visible", layer->visible);
        arpc_set_num(&entry, "opacity", (double)layer->opacity);
        arpc_push(layers, &entry);
    }
    arpc_set_num(out, "undo_depth", (double)(long long)session->undo_stack.len);
    arpc_set_num(out, "redo_depth", (double)(long long)session->redo_stack.len);
}

static bool dump_cad_sketch(AgentRpcCall *call, JsonValue *out, const CadSketchSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "pixels_per_unit", session->pixels_per_unit);
    ARPC_SET(out, "viewport_w", session->viewport_w);
    ARPC_SET(out, "viewport_h", session->viewport_h);
    ARPC_SET(out, "view_fitted", session->view_fitted);
    ARPC_SET(out, "construction", session->construction);
    ARPC_SET(out, "show_constraints", session->show_constraints);
    ARPC_SET(out, "snap", session->snap);
    ARPC_SET(out, "grid", session->grid);
    ARPC_SET(out, "generation", session->generation);
    arpc_set_str(out, "message", str_view(&session->message));
    dump_point(arpc_set(out, "view_centre"), session->view_centre.x, session->view_centre.y);
    arpc_set_num(out, "tool", (int)session->tool);
    arpc_set_num(out, "dragging", (double)(long long)session->dragging);
    Str text = STR_INIT;
    cad_doc_write_sketch(&session->sketch, &text);
    if (!dump_parse_cad(call, arpc_set(out, "geometry"), &text)) return false;
    arpc_sketch_diagnosis_json(arpc_set(out, "diagnosis"), &session->diagnosis);
    dump_ids(arpc_set(out, "selected_points"), session->selected_points.items, session->selected_points.len);
    dump_ids(arpc_set(out, "selected_entities"), session->selected_entities.items, session->selected_entities.len);
    JsonValue *pending = arpc_set(out, "pending");
    json_set_array(pending);
    for (size_t i = 0; i < session->pending.len; i++)
        dump_point(json_array_push(pending), session->pending.items[i].x, session->pending.items[i].y);
    arpc_set_num(out, "profile_count", (double)(long long)session->profiles.len);
    return true;
}

static bool dump_cad(AgentRpcCall *call, JsonValue *out, const CadSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "from_import", session->from_import);
    arpc_set_str(out, "source_path", str_view(&session->source_path));
    ARPC_SET(out, "tessellation_valid", session->tessellation_valid);
    ARPC_SET(out, "volume", session->volume);
    ARPC_SET(out, "triangle_count", session->triangle_count);
    ARPC_SET(out, "view_fitted", session->view_fitted);
    ARPC_SET(out, "camera_target_pinned", session->camera_target_pinned);
    ARPC_SET(out, "camera_distance_pinned", session->camera_distance_pinned);
    ARPC_SET(out, "selected_feature", session->selected_feature);
    ARPC_SET(out, "viewport_w", session->viewport_w);
    ARPC_SET(out, "viewport_h", session->viewport_h);
    ARPC_SET(out, "generation", session->generation);
    arpc_set_str(out, "message", str_view(&session->message));
    arpc_set_num(out, "camera_yaw", (double)session->camera_yaw);
    arpc_set_num(out, "camera_pitch", (double)session->camera_pitch);
    arpc_set_num(out, "camera_distance", (double)session->camera_distance);
    JsonValue *target = arpc_set(out, "camera_target");
    json_set_object(target);
    arpc_set_num(target, "x", (double)session->camera_target.x);
    arpc_set_num(target, "y", (double)session->camera_target.y);
    arpc_set_num(target, "z", (double)session->camera_target.z);
    arpc_set_num(out, "view", (int)session->view);
    dump_ids(arpc_set(out, "failed_features"), session->failed_features.items, session->failed_features.len);
    dump_ids(arpc_set(out, "imported_bodies"), session->imported_bodies.items, session->imported_bodies.len);
    Str text = STR_INIT;
    cad_doc_write(&session->document, &text);
    return dump_parse_cad(call, arpc_set(out, "document"), &text);
}

static void dump_model3d(JsonValue *out, const Model3DSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "blend_import_pending", session->blend_import_pending);
    arpc_set_str(out, "blend_import_status", str_view(&session->blend_import_status));
    ARPC_SET(out, "modified", session->modified);
    ARPC_SET(out, "dragging", session->dragging);
    ARPC_SET(out, "viewport_w", session->viewport_w);
    ARPC_SET(out, "viewport_h", session->viewport_h);
    ARPC_SET(out, "show_grid", session->show_grid);
    ARPC_SET(out, "wireframe", session->wireframe);
    ARPC_SET(out, "show_textures", session->show_textures);
    ARPC_SET(out, "unlit", session->unlit);
    ARPC_SET(out, "snap_enabled", session->snap_enabled);
    ARPC_SET(out, "scene_generation", session->scene_generation);
    ARPC_SET(out, "mesh_edit_mode", session->mesh_edit_mode);
    arpc_set_num(out, "camera_yaw", (double)session->camera_yaw);
    arpc_set_num(out, "camera_pitch", (double)session->camera_pitch);
    arpc_set_num(out, "camera_distance", (double)session->camera_distance);
    arpc_set_num(out, "camera_fov", (double)session->camera_fov);
    arpc_vec3_json(arpc_set(out, "camera_target"), &session->camera_target);
    arpc_set_num(out, "tool", (int)session->tool);
    dump_ids(arpc_set(out, "selection"), session->selection.items, session->selection.len);
    dump_ids(arpc_set(out, "vertex_selection"), session->vertex_selection.items, session->vertex_selection.len);
    JsonValue *objects = arpc_set(out, "objects");
    json_set_array(objects);
    for (size_t i = 0; i < session->scene.objects.len; i++)
        arpc_object_json(json_array_push(objects), &session->scene, &session->scene.objects.items[i]);
    arpc_set_num(out, "undo_depth", (double)(long long)session->undo_stack.len);
    arpc_set_num(out, "redo_depth", (double)(long long)session->redo_stack.len);
}

static void dump_viewer(JsonValue *out, const ViewerSession *session) {
    json_set_object(out);
    ARPC_SET(out, "buffer_id", session->buffer_id);
    ARPC_SET(out, "generation", session->generation);
    ARPC_SET(out, "view_fitted", session->view_fitted);
    ARPC_SET(out, "camera_target_pinned", session->camera_target_pinned);
    ARPC_SET(out, "camera_distance_pinned", session->camera_distance_pinned);
    ARPC_SET(out, "time_from", session->time_from);
    ARPC_SET(out, "time_to", session->time_to);
    ARPC_SET(out, "time", session->time);
    ARPC_SET(out, "playing", session->playing);
    ARPC_SET(out, "play_rate", session->play_rate);
    ARPC_SET(out, "loop", session->loop);
    arpc_set_str(out, "script_path", str_view(&session->script_path));
    arpc_set_str(out, "message", str_view(&session->message));
    ARPC_SET(out, "running", session->running);
    ARPC_SET(out, "viewport_w", session->viewport_w);
    ARPC_SET(out, "viewport_h", session->viewport_h);
    ARPC_SET(out, "show_legend", session->show_legend);
    ARPC_SET(out, "show_mesh_lines", session->show_mesh_lines);
    arpc_set_num(out, "camera_yaw", (double)session->camera_yaw);
    arpc_set_num(out, "camera_pitch", (double)session->camera_pitch);
    arpc_set_num(out, "camera_distance", (double)session->camera_distance);
    JsonValue *target = arpc_set(out, "camera_target");
    json_set_object(target);
    arpc_set_num(target, "x", (double)session->camera_target.x);
    arpc_set_num(target, "y", (double)session->camera_target.y);
    arpc_set_num(target, "z", (double)session->camera_target.z);
    arpc_set_num(out, "item_count", (double)(long long)session->scene.items.len);
    arpc_set_num(out, "label_count", (double)(long long)session->scene.labels.len);
    ARPC_SET(out, "has_field", session->scene.has_field);
    ARPC_SET(out, "field_min", session->scene.field_min);
    ARPC_SET(out, "field_max", session->scene.field_max);
    arpc_set_str(out, "units", str_view(&session->scene.units));
    arpc_set_str(out, "caption", str_view(&session->scene.caption));
}

// --- Session lists ----------------------------------------------------------

// Sessions sorted by their key (buffer id, or pane id for pdf): a stable
// sort of the store's order, as std::sort's result was for distinct keys.
typedef struct DumpEntry {
    int key;
    const void *session;
} DumpEntry;

static int dump_entry_cmp(const void *a, const void *b) {
    const int ka = ((const DumpEntry *)a)->key, kb = ((const DumpEntry *)b)->key;
    return (ka > kb) - (ka < kb);
}

typedef struct DumpList {
    DumpEntry *items;
    size_t len, cap;
} DumpList;

static void dump_list_sort(DumpList *list) {
    if (list->len > 1) qsort(list->items, list->len, sizeof *list->items, dump_entry_cmp);
}

#define DUMP_COLLECT(list, count_fn, at_fn, key_field, editor)                     \
    do {                                                                           \
        for (size_t i_ = 0; i_ < count_fn(editor); i_++) {                         \
            DumpEntry e_ = {at_fn(editor, i_)->key_field, at_fn(editor, i_)};      \
            array_push((list), e_);                                                \
        }                                                                          \
        dump_list_sort(list);                                                      \
    } while (0)

bool agent_rpc_dump_area(AgentRpcCall *call, StrView area, JsonValue *out) {
    EditorState *editor = call->editor;
    if (sv_eq_cstr(area, "mode")) {
        json_set_string(out, sv_from_cstr(editor_mode_name((int)editor->mode_, editor->replace_mode_)));
        return true;
    }
    if (sv_eq_cstr(area, "cursor")) {
        const Pane *pane = arpc_cur_pane(editor);
        arpc_pane_json(out, pane);
        arpc_set_num(out, "jumplist_index", pane->jumplist_index);
        JsonValue *jumps = arpc_set(out, "jumplist");
        json_set_array(jumps);
        for (size_t i = 0; i < pane->jumplist.len; i++) {
            const JumpEntry *jump = &pane->jumplist.items[i];
            JsonValue entry;
            json_init(&entry);
            arpc_cursor_json(&entry, jump->pos.row, jump->pos.col);
            arpc_set_num(&entry, "buffer_id", jump->buffer_id);
            arpc_push(jumps, &entry);
        }
        return true;
    }
    if (sv_eq_cstr(area, "registers")) {
        json_set_object(out);
        const size_t count = editor_register_count(editor);
        for (size_t i = 0; i < count; i++) {
            char name = 0;
            const Register *reg = editor_register_at(editor, i, &name);
            const char key[2] = {name, '\0'};
            JsonValue *entry = json_object_set(out, sv_make(key, 1));
            json_set_object(entry);
            arpc_set_str(entry, "text", str_view(&reg->text));
            arpc_set_bool(entry, "linewise", reg->linewise);
            arpc_set_bool(entry, "blockwise", reg->blockwise);
        }
        return true;
    }
    if (sv_eq_cstr(area, "marks")) {
        dump_marks(out, editor);
        return true;
    }
    if (sv_eq_cstr(area, "folds")) {
        dump_folds(out, editor);
        return true;
    }
    if (sv_eq_cstr(area, "search")) {
        Str query = STR_INIT, last = STR_INIT;
        CursorPos anchor = {0, 0};
        StrList history = {0};
        editor_search_state(editor, &query, &last, &anchor, &history);
        json_set_object(out);
        arpc_set_str(out, "query", str_view(&query));
        arpc_set_str(out, "last_query", str_view(&last));
        arpc_set_bool(out, "last_forward", editor->last_search_forward_);
        arpc_cursor_json(arpc_set(out, "anchor"), anchor.row, anchor.col);
        arpc_set_bool(out, "ignore_case", editor->ignore_case_);
        arpc_set_bool(out, "wrapscan", editor->wrapscan_);
        JsonValue *h = arpc_set(out, "history");
        json_set_array(h);
        for (size_t i = 0; i < history.len; i++) arpc_push_str(h, str_view(&history.items[i]));
        arpc_set_num(out, "history_index", editor->search_history_index_);
        str_free(&query);
        str_free(&last);
        strlist_free(&history);
        return true;
    }
    if (sv_eq_cstr(area, "picker")) {
        json_set_object(out);
        arpc_set_bool(out, "open", editor->picker_open_);
        if (!editor->picker_open_) return true;
        Str title = STR_INIT, hint = STR_INIT, query = STR_INIT, preview = STR_INIT, glyph = STR_INIT;
        StrList tabs = {0};
        editor_picker_strings(editor, &title, &hint, &query, &preview, &glyph, &tabs);
        arpc_set_str(out, "title", str_view(&title));
        arpc_set_str(out, "hint", str_view(&hint));
        arpc_set_bool(out, "hint_replaces_standard", editor->picker_hint_replaces_standard_);
        arpc_set_str(out, "query", str_view(&query));
        arpc_set_num(out, "selected", editor->picker_selected_);
        dump_picker_items(arpc_set(out, "items"), editor, false);
        arpc_set_str(out, "preview_text", str_view(&preview));
        arpc_set_str(out, "preview_glyph", str_view(&glyph));
        size_t nspans = 0;
        const PickerHlSpan *spans = editor_picker_preview_spans(editor, &nspans);
        dump_spans(arpc_set(out, "preview_spans"), spans, nspans);
        arpc_set_num(out, "preview_scroll", editor->picker_preview_scroll_);
        JsonValue *t = arpc_set(out, "tabs");
        json_set_array(t);
        for (size_t i = 0; i < tabs.len; i++) arpc_push_str(t, str_view(&tabs.items[i]));
        arpc_set_num(out, "active_tab", editor->picker_active_tab_);
        str_free(&title);
        str_free(&hint);
        str_free(&query);
        str_free(&preview);
        str_free(&glyph);
        strlist_free(&tabs);
        return true;
    }
    if (sv_eq_cstr(area, "completion")) {
        json_set_object(out);
        arpc_set_bool(out, "open", editor->completion_open_);
        if (editor->completion_open_) {
            arpc_set_num(out, "selected", editor->completion_selected_);
            arpc_set_num(out, "word_start_col", editor->completion_word_start_col_);
            arpc_set_bool(out, "user_selected", editor->completion_user_selected_);
            JsonValue *items = arpc_set(out, "items");
            json_set_array(items);
            Str text = STR_INIT, kind = STR_INIT, detail = STR_INIT, doc = STR_INIT;
            const size_t count = editor_completion_item_count(editor);
            for (size_t i = 0; i < count; i++) {
                editor_completion_item(editor, i, &text, &kind, &detail, &doc);
                JsonValue entry;
                json_init(&entry);
                json_set_object(&entry);
                arpc_set_str(&entry, "text", str_view(&text));
                arpc_set_str(&entry, "kind", str_view(&kind));
                arpc_set_str(&entry, "detail", str_view(&detail));
                arpc_set_str(&entry, "doc", str_view(&doc));
                arpc_push(items, &entry);
            }
            str_free(&text);
            str_free(&kind);
            str_free(&detail);
            str_free(&doc);
        }
        JsonValue *cmdline = arpc_set(out, "cmdline");
        json_set_object(cmdline);
        arpc_set_bool(cmdline, "open", editor->cmdline_completion_open_);
        if (editor->cmdline_completion_open_) {
            arpc_set_num(cmdline, "selected", editor->cmdline_completion_selected_);
            arpc_set_num(cmdline, "word_start", editor->cmdline_completion_word_start_);
            dump_picker_items(arpc_set(cmdline, "items"), editor, true);
        }
        return true;
    }
    DumpList list = {NULL, 0, 0};
    bool ok = true;
    bool known = true;
    json_set_array(out);
    if (sv_eq_cstr(area, "terminal")) {
        DUMP_COLLECT(&list, editor_term_count, editor_term_at, buffer_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_terminal(json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "pdf")) {
        DUMP_COLLECT(&list, editor_pdf_count, editor_pdf_at, pane_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_pdf(json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "html")) {
        DUMP_COLLECT(&list, editor_html_count, editor_html_at, buffer_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_html(json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "office")) {
        DUMP_COLLECT(&list, editor_office_count, editor_office_at, buffer_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_office(json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "sheet")) {
        DUMP_COLLECT(&list, editor_sheet_count, editor_sheet_at, buffer_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_sheet(json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "presentation")) {
        DUMP_COLLECT(&list, editor_pres_count, editor_pres_at, buffer_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_pres(json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "notebook")) {
        DUMP_COLLECT(&list, editor_notebook_count, editor_notebook_at, buffer_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_notebook(json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "image")) {
        DUMP_COLLECT(&list, editor_image_count, editor_image_at, buffer_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_image(json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "image_editor")) {
        DUMP_COLLECT(&list, editor_imgedit_count, editor_imgedit_at, buffer_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_image_editor(json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "sketch")) {
        DUMP_COLLECT(&list, editor_cad_sketch_count, editor_cad_sketch_at, buffer_id, editor);
        for (size_t i = 0; i < list.len && ok; i++) ok = dump_cad_sketch(call, json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "cad")) {
        DUMP_COLLECT(&list, editor_cad_count, editor_cad_at, buffer_id, editor);
        for (size_t i = 0; i < list.len && ok; i++) ok = dump_cad(call, json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "model")) {
        DUMP_COLLECT(&list, editor_model3d_count, editor_model3d_at, buffer_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_model3d(json_array_push(out), list.items[i].session);
    } else if (sv_eq_cstr(area, "viewer")) {
        DUMP_COLLECT(&list, editor_cad_viewer_count, editor_cad_viewer_at, buffer_id, editor);
        for (size_t i = 0; i < list.len; i++) dump_viewer(json_array_push(out), list.items[i].session);
    } else {
        known = false;
    }
    array_free(&list);
    if (!known) return arpc_fail_sv(call, -32602, "unknown state.dump area: ", area);
    return ok;
}

#endif  // !defined(__EMSCRIPTEN__) && !defined(_WIN32)
