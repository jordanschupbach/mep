#include "editor.h"
#include "editor_internal.h"
#include "editor_normal.h"
#include "html_doc.h"
#include "image_doc.h"
#include "indent.h"

Pane *editor_normal_host_pane(EditorState *e) { return ed_cur_pane(e); }
BufferCore *editor_normal_host_buffer(EditorState *e) { return ed_buf(e); }
LuaEnvState *editor_normal_host_lua(const EditorState *e) { return e->lua_; }

void editor_normal_host_apply_operator(EditorState *e, char op, CursorPos start, CursorPos end, bool linewise) {
    ed_apply_operator(e, op, start, end, linewise);
}

int editor_normal_host_query(const EditorState *state, EditorNormalQuery q, int arg) {
    EditorState *ed = (EditorState *)state;
    switch (q) {
            case NORMAL_Q_TERMINAL_BUFFER: return ed_is_terminal_buffer(ed, arg);
            case NORMAL_Q_IMAGE_BUFFER: return ed_is_image_buffer(ed, arg);
            case NORMAL_Q_MAIL_BUFFER: return ed_is_mail_buffer(ed, arg);
            case NORMAL_Q_NOTEBOOK_BUFFER: return ed_is_notebook_buffer(ed, arg);
            case NORMAL_Q_RMD_NOTEBOOK: return ed_is_rmd_notebook(ed, arg);
            case NORMAL_Q_SVG_BUFFER: return image_is_svg_path(str_view(&ed_buf(ed)->filename));
            case NORMAL_Q_HTML_BUFFER: return html_is_path(str_view(&ed_buf(ed)->filename));
            case NORMAL_Q_MEPML_BUFFER: return ed_is_mepml_buffer(ed);
            case NORMAL_Q_MEPML_PRESENT_VIEW:
                return ed_mepml_present_active(ed) && ed_cur_pane(ed)->buffer_id == ed_mepml_present_view_buffer(ed);
            case NORMAL_Q_MEPML_PRESENT_PAGE: return ed_mepml_present_page(ed);
            case NORMAL_Q_MEPML_TERMINAL_RUN: return ed_mepml_terminal_run_at(ed, arg);
            case NORMAL_Q_RMD_CHUNK: return ed_notebook_rmd_chunk_at_cursor(ed);
            case NORMAL_Q_DASHBOARD: return ed_should_show_dashboard(ed);
            case NORMAL_Q_HAS_WHICHKEY: return ed->whichkey_bindings_.len != 0;
            case NORMAL_Q_PICKER_PREVIEW: return ed_picker_preview(ed).len != 0;
            case NORMAL_Q_POPOUT_PREVIEW: return ed_sidebar_popout_active(ed) && ed_sidebar_popout_preview(ed).len != 0;
            case NORMAL_Q_SIDEBAR_HAS_TABS: {
                const SidebarInstance *sb = arg ? ed_find_sidebar(ed, arg) : NULL;
                return sb && sb->tabs.len != 0;
            }
            case NORMAL_Q_HAS_LAST_SEARCH: return ed->last_search_.len != 0;
        }
        return 0;
}

static void open_line(EditorState *e, bool below) {
    ed_push_undo(e);
    BufferCore *buf = ed_buf(e);
    CursorPos *cursor = &ed_cur_pane(e)->cursor;
    int anchor = ed_fold_aware_open_row(e, cursor->row, below);
    int row = below ? anchor + 1 : anchor;
    Str ft = LspFiletype(str_view(&buf->filename));
    Str indent = {0};
    if (ed_internal_is_lisp_filetype(str_view(&ft))) {
        if (row > 0)
            indent = ed_internal_lisp_newline_indent(&buf->lines, row - 1, str_view(&buf->lines.items[row - 1]));
    } else if (below) {
        indent = indent_newline(str_view(&buf->lines.items[anchor]), str_view(&ft));
    } else {
        StrView line = str_view(&buf->lines.items[anchor]);
        size_t n = 0;
        while (n < line.len && (line.ptr[n] == ' ' || line.ptr[n] == '\t')) n++;
        indent = str_from(sv_make(line.ptr, n));
    }
    str_free(&ft);
    array_insert(&buf->lines, (size_t)row, indent);
    ed_shift_marks_for_line_edit(e, row, 1);
    ed_shift_folds_for_line_edit(e, row, 1);
    ed_shift_decorations_for_line_edit(e, row, 1);
    *cursor = (CursorPos){row, (int)indent.len};
    ed_enter_insert(e);
}

int editor_normal_host_action(EditorState *ed, EditorNormalAction action, int a, int b) {
    switch (action) {
            case NORMAL_A_UNDO: ed_undo(ed); break;
            case NORMAL_A_REDO: ed_redo(ed); break;
            case NORMAL_A_PUSH_UNDO: ed_push_undo(ed); break;
            case NORMAL_A_SCROLL_HALF_PAGE: ed_scroll_half_page(ed, a != 0); break;
            case NORMAL_A_SCROLL_FULL_PAGE: ed_scroll_full_page(ed, a != 0); break;
            case NORMAL_A_SCROLL_CURSOR_TO: ed_scroll_cursor_to(ed, (char)(a)); break;
            case NORMAL_A_INCREMENT: ed_increment_number_at_cursor(ed, a); break;
            case NORMAL_A_JUMP_BACK: ed_jump_list_back(ed); break;
            case NORMAL_A_JUMP_FORWARD: ed_jump_list_forward(ed); break;
            case NORMAL_A_MOVE_LINES: ed_move_lines_at_cursor(ed, a); break;
            case NORMAL_A_ENTER_NORMAL: ed_enter_normal(ed); break;
            case NORMAL_A_ENTER_INSERT: ed_enter_insert(ed); break;
            case NORMAL_A_ENTER_VISUAL: ed_enter_visual(ed, a != 0); break;
            case NORMAL_A_ENTER_VISUAL_BLOCK: ed_enter_visual_block(ed); break;
            case NORMAL_A_ENTER_COMMAND: ed_enter_command(ed); break;
            case NORMAL_A_ENTER_SEARCH: ed_enter_search(ed, a != 0); break;
            case NORMAL_A_SEARCH_REPEAT:
                if (ed->last_search_.len != 0) ed_perform_search(ed, a == 'n' ? ed->last_search_forward_ : !ed->last_search_forward_);
                break;
            case NORMAL_A_SEARCH_WORD: ed_search_word_under_cursor(ed, a != 0); break;
            case NORMAL_A_JOIN: ed_join_lines(ed, a, b != 0); break;
            case NORMAL_A_PASTE:
                if (b & (1 << 8)) ed_paste_before(ed, a, (char)(b & 0xff));
                else ed_paste_after(ed, a, (char)(b & 0xff));
                break;
            case NORMAL_A_REPLACE_CHARS: ed_replace_chars_at_cursor(ed, a, b); break;
            case NORMAL_A_OPEN_LINE: open_line(ed, a != 0); break;
            case NORMAL_A_INSERT_KEY: ed_process_insert_key(ed, a); break;
            case NORMAL_A_VISUAL_KEY: ed_process_visual_key(ed, a); break;
            case NORMAL_A_CYCLE_PANE: ed_cycle_pane(ed, a); break;
            case NORMAL_A_CLOSE_PANE: ed_close_pane(ed); break;
            case NORMAL_A_SPLIT_PANE: ed_split_current_pane(ed, a ? SPLIT_VERTICAL : SPLIT_HORIZONTAL, SV_LIT(""), true); break;
            case NORMAL_A_CLOSE_FLOAT: ed_close_float_pane(ed, a != 0); break;
            case NORMAL_A_SYNC_MODE: ed_sync_mode_to_active_pane_buffer(ed); break;
            case NORMAL_A_ORG_EXPORT: ed_try_run_org_export(ed, (char)(a)); break;
            case NORMAL_A_ORG_BABEL: ed_try_run_org_babel_at_cursor(ed); break;
            case NORMAL_A_RECOMPUTE_FOLDS: ed_recompute_lazy_fold_providers(ed); break;
            case NORMAL_A_UPDATE_FOLDS: ed_update_folds(ed); break;
            case NORMAL_A_WHICHKEY: ed_trigger_which_key(ed); break;
            case NORMAL_A_DASHBOARD_ACTIVATE: ed_activate_dashboard_selection(ed); break;
            case NORMAL_A_DASHBOARD_MOVE: ed_move_dashboard_selection(ed, a); break;
            case NORMAL_A_DASHBOARD_SHORTCUT: return ed_activate_dashboard_shortcut(ed, (char)(a));
            case NORMAL_A_VIRTUAL_LINE_STEP: return ed_virtual_line_step(ed, a != 0);
            case NORMAL_A_VIRTUAL_LINE_ACTIVATE: return ed_virtual_line_activate(ed);
            case NORMAL_A_FIGURE_STEP: return ed_scroll_figure_step(ed, a != 0);
            case NORMAL_A_MEPML_TAB_STEP: return ed_mepml_tab_step(ed, a != 0);
            case NORMAL_A_MEPML_TERMINAL_FOCUS: return ed_mepml_terminal_focus(ed, a);
            case NORMAL_A_MEPML_TERMINAL_STOP: ed_mepml_terminal_stop(ed, a); break;
            case NORMAL_A_MEPML_PRESENT_GOTO: ed_mepml_present_goto(ed, a); break;
            case NORMAL_A_MEPML_PRESENT_CARET_OFF: ed_mepml_present_set_caret(ed, false); break;
            case NORMAL_A_MAIL_ACTIVATE: return ed_mail_activate(ed);
            case NORMAL_A_MAIL_KEY: return ed_mail_handle_key(ed, a, b);
            case NORMAL_A_NOTEBOOK_RUN_CELL: ed_notebook_run_cell(ed, ed_cur_pane(ed)->buffer_id, a); break;
            case NORMAL_A_NOTEBOOK_RUN_AT_CURSOR: ed_notebook_run_cell_at_cursor(ed, a != 0, b != 0); break;
            case NORMAL_A_SVG_TOGGLE: ed_svg_toggle_view(ed); break;
            case NORMAL_A_HTML_VIEW: ed_convert_text_buffer_to_html(ed, ed_cur_pane(ed)->buffer_id); break;
            case NORMAL_A_CLOSE_SIDEBAR:
                ed_restore_from_overlay(ed);
                ed_close_sidebar(ed, a);
                break;
            case NORMAL_A_SCROLL_PICKER_PREVIEW: ed_scroll_picker_preview(ed, a); break;
            case NORMAL_A_SCROLL_POPOUT_PREVIEW: ed_scroll_sidebar_popout_preview(ed, a); break;
            case NORMAL_A_WORKSPACE_NEXT: ed_workspace_next(ed); break;
            case NORMAL_A_WORKSPACE_PREVIOUS: ed_workspace_previous(ed); break;
            case NORMAL_A_WORKSPACE_SWITCH: ed_workspace_switch(ed, a); break;
            case NORMAL_A_TAB_NEW: ed_tab_new(ed, SV_LIT("")); break;
            case NORMAL_A_TAB_MOVE_BUFFER: ed_move_active_buffer_to_new_tab(ed); break;
            case NORMAL_A_TAB_NEXT: ed_tab_next(ed); break;
            case NORMAL_A_TAB_PREVIOUS: ed_tab_previous(ed); break;
        }
        return 0;
}

void editor_normal_host_operator_search(EditorState *e, char key, char op, CursorPos start) {
    bool forward = key == 'n' ? e->last_search_forward_ : !e->last_search_forward_;
    CursorPos saved = ed_cur_pane(e)->cursor;
    ed_cur_pane(e)->cursor = start;
    CursorPos result;
    bool wrapped = false;
    if (ed_find_next(e, str_view(&e->last_search_), forward, &result, &wrapped)) {
        ed_apply_operator(e, op, start, result, false);
        str_clear(&e->status_message_);
        if (wrapped) str_append_cstr(&e->status_message_, forward ? "search hit BOTTOM, continuing at TOP"
                                                                  : "search hit TOP, continuing at BOTTOM");
    } else {
        ed_cur_pane(e)->cursor = saved;
        ed_clamp_cursor(e);
        str_set(&e->status_message_, SV_LIT("E486: Pattern not found: "));
        str_append(&e->status_message_, str_view(&e->last_search_));
    }
}

bool editor_normal_host_lua_command(const EditorState *e, const char *name, int *ref) {
    const int *entry = strmap_get(&e->lua_commands_, sv_from_cstr(name));
    if (!entry) return false;
    *ref = *entry;
    return true;
}
