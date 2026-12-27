// C entry points shared with the editor subsystems and Lua bindings.
#include "editor.h"
#include "editor_bridge.h"
#include "ui_state.h"
#include "base/mem.h"
#include "lua_env.h"
#include <stdlib.h>
#include <sys/stat.h>

static void take_string(Str *out, Str value) {
    str_free(out);
    *out = value;
}

static void append_strings(StrList *out, const StrList *list) {
    for (size_t i = 0; i < list->len; i++)
        strlist_push(out, str_view(&list->items[i]));
}
static void append_owned(StrList *out, StrList list) {
    append_strings(out, &list);
    strlist_free(&list);
}
static const PickerItemRecordList *picker_items(const EditorState *editor, bool cmdline) {
    return cmdline ? ed_cmdline_completion_items((EditorState *)editor)
                   : ed_picker_filtered_results((EditorState *)editor);
}

EditorState *editor_new(void) {
    EditorState *editor = xcalloc(1, sizeof *editor);
    ed_init(editor);
    return editor;
}

void editor_free(EditorState *editor) {
    if (editor) {
        ed_free(editor);
        free(editor);
    }
}

void editor_buffer_load_file(EditorState *editor, const char *path) {
    ed_load_file(editor, sv_from_cstr(path), false);
}

void editor_command_run(EditorState *editor, const char *command) {
    ed_run_command(editor, sv_from_cstr(command));
}

int editor_buffer_line_count(const EditorState *editor) {
    return ed_line_count_for_lua((EditorState *)editor);
}

size_t editor_buffer_line_size(const EditorState *editor, int row) {
    Str line = ed_get_line_for_lua((EditorState *)editor, row);
    size_t len = line.len;
    str_free(&line);
    return len;
}

void editor_buffer_rewrite_line(EditorState *editor, int row) {
    Str line = ed_get_line_for_lua(editor, row);
    ed_set_line_for_lua(editor, row, str_view(&line));
    str_free(&line);
}

int editor_notify_sidebar_id(EditorState *editor) {
    return ed_notify_sidebar_id(editor);
}

void editor_notify_refresh_pane(EditorState *editor) {
    ed_refresh_notify_pane(editor);
}

void editor_hl_group_for_filename(const char *name, Str *out) {
    take_string(out, HlGroupForFilename(sv_from_cstr(name)));
}

void editor_completion_scan_buffer_words(const EditorState *editor, const char *prefix, StrList *out) {
    EditorState *e = (EditorState *)editor;
    append_owned(out, ed_completion_scan_buffer_words(e, sv_from_cstr(prefix)));
}

bool editor_completion_path_prefix(const EditorState *editor, const char *prefix, int col, const char *line, Str *dir,
                                   Str *base) {
    EditorState *e = (EditorState *)editor;
    CompletionPathPrefix r = ed_completion_path_prefix_for(e, sv_from_cstr(prefix), col, sv_from_cstr(line));
    bool found = r.found;
    if (found) {
        str_set(dir, str_view(&r.dir));
        str_set(base, str_view(&r.base));
    }
    completion_path_prefix_free(&r);
    return found;
}

void editor_completion_invalidate_query(EditorState *editor) {
    ed_invalidate_completion_query(editor);
}

size_t editor_completion_item_count(const EditorState *editor) {
    return ed_completion_items((EditorState *)editor)->len;
}

const char *editor_completion_item_text(const EditorState *editor, size_t index) {
    EditorState *e = (EditorState *)editor;
    return str_cstr(&ed_completion_items(e)->items[index].text);
}

void editor_snippet_splice(EditorState *editor, int row, const char *before, const char *after, const StrList *body) {
    ed_snippet_splice(editor, row, sv_from_cstr(before), sv_from_cstr(after), body);
}

void editor_snippet_jump(EditorState *editor, int delta) {
    ed_snippet_jump(editor, delta);
}

bool editor_snippet_active(EditorState *editor) {
    return ed_snippet_active(editor);
}

bool editor_snippet_choice_cycle(EditorState *editor, int dir) {
    return ed_snippet_choice_cycle(editor, dir);
}

void editor_snippet_info(EditorState *editor, int *out) {
    const SnippetInfo info = ed_snippet_info_now(editor);
    const int values[8] = {
        info.depth,         info.num, info.s.row, info.s.col, info.e.row, info.e.col, info.selected ? 1 : 0,
        info.choice ? 1 : 0};
    for (int i = 0; i < 8; i++)
        out[i] = values[i];
}

void editor_float_close(EditorState *editor) {
    ed_close_float_pane(editor, false);
}

bool editor_float_open(EditorState *editor, StrView path, int row, bool save_on_close, int on_close_ref,
                       bool escape_dismiss) {
    return ed_open_float_pane(editor, path, row, save_on_close, on_close_ref, escape_dismiss);
}

void editor_hover_close(EditorState *editor) {
    ed_close_hover(editor);
}

void editor_hover_focus_enter(EditorState *editor) {
    ed_enter_hover_focus(editor);
}

void editor_preview_begin(EditorState *editor, const char *title, StrView text) {
    ed_begin_preview(editor, sv_from_cstr(title), text);
}

void editor_preview_set_action(EditorState *editor, int key_cp, const char *hint, int on_action_ref) {
    ed_set_preview_action(editor, key_cp, sv_from_cstr(hint), on_action_ref);
}

void editor_preview_update(EditorState *editor, StrView text) {
    ed_update_preview(editor, text);
}

const char *editor_preview_title(const EditorState *editor) {
    return str_cstr(&editor->preview_title_);
}

void editor_preview_close(EditorState *editor) {
    ed_close_preview(editor);
}

const char *editor_preview_closed_by_leader(const EditorState *editor) {
    return str_cstr(&editor->preview_closed_by_leader_);
}

void editor_sidebar_set_double_click(EditorState *editor, int id, bool on) {
    ed_set_sidebar_double_click_activate(editor, id, on);
}

void editor_sidebar_open(EditorState *editor, int id, bool focus) {
    ed_open_sidebar(editor, id, focus);
}

void editor_sidebar_open_pane(EditorState *editor, int id) {
    ed_sidebar_open_pane(editor, id);
}

void editor_sidebar_close(EditorState *editor, int id) {
    ed_close_sidebar(editor, id);
}

void editor_sidebar_toggle(EditorState *editor, int id, bool focus) {
    ed_toggle_sidebar(editor, id, focus);
}

int editor_sidebar_for_pane_buffer(EditorState *editor, int buffer_id) {
    return ed_sidebar_id_for_pane_buffer(editor, buffer_id);
}

bool editor_sidebar_is_open(EditorState *editor, int id) {
    return ed_is_sidebar_open(editor, id);
}

void editor_sidebar_set_on_key(EditorState *editor, int id, int ref) {
    ed_set_sidebar_on_key(editor, id, ref);
}

void editor_sidebar_set_help(EditorState *editor, int id, const StrList *keys, const StrList *descs) {
    EdStrPairList rows = {0};
    for (size_t i = 0; i < keys->len; i++) {
        EdStrPair pair = {keys->items[i], descs->items[i]};
        array_push(&rows, pair);
    }
    ed_set_sidebar_help(editor, id, &rows);
    array_free(&rows);
}

void editor_sidebar_toggle_help(EditorState *editor, int id) {
    ed_toggle_sidebar_help(editor, id);
}

bool editor_sidebar_help_open(EditorState *editor, int id) {
    return ed_sidebar_help_open(editor, id);
}

void editor_sidebar_set_on_tab(EditorState *editor, int id, int ref) {
    ed_set_sidebar_on_tab(editor, id, ref);
}

void editor_sidebar_select_tab(EditorState *editor, int id, int index) {
    ed_select_sidebar_tab(editor, id, index);
}

int editor_sidebar_active_tab(EditorState *editor, int id) {
    return ed_sidebar_active_tab(editor, id);
}

void editor_sidebar_set_on_preview(EditorState *editor, int id, int ref) {
    ed_set_sidebar_on_preview(editor, id, ref);
}

bool editor_sidebar_popout_active(EditorState *editor) {
    return ed_sidebar_popout_active(editor);
}

int editor_sidebar_popout_id(EditorState *editor) {
    return ed_sidebar_popout_id(editor);
}

void editor_sidebar_popout_toggle(EditorState *editor, int id) {
    ed_toggle_sidebar_popout(editor, id);
}

void editor_sidebar_popout_open(EditorState *editor, int id) {
    ed_open_sidebar_popout_only(editor, id);
}

void editor_sidebar_popout_close(EditorState *editor) {
    ed_close_sidebar_popout(editor);
}

int editor_sidebar_cursor(EditorState *editor) {
    return ed_sidebar_cursor(editor);
}

int editor_current_buffer_id(EditorState *editor) {
    return ed_current_buffer_id(editor);
}

void editor_sidebar_cursor_widget_id(EditorState *editor, int id, Str *out) {
    take_string(out, ed_sidebar_cursor_widget_id(editor, id));
}

int editor_sidebar_focused_id(EditorState *editor) {
    return ed_focused_sidebar_id(editor);
}

void editor_sidebar_focus_row(EditorState *editor, int id, int row) {
    ed_focus_sidebar_row(editor, id, row);
}

bool editor_sidebars_toggle_all(EditorState *editor) {
    return ed_toggle_all_sidebars(editor);
}

bool editor_sidebars_hidden(EditorState *editor) {
    return ed_sidebars_hidden(editor);
}

void editor_picker_set_selected(EditorState *editor, int index) {
    ed_set_picker_selected(editor, index);
}

void editor_picker_set_query(EditorState *editor, const char *query) {
    ed_set_picker_query(editor, sv_from_cstr(query));
}

bool editor_picker_is_open(EditorState *editor) {
    return ed_is_picker_open(editor);
}

void editor_picker_close_discarding(EditorState *editor) {
    ed_close_picker_discarding_callbacks(editor);
}

void editor_picker_set_hint(EditorState *editor, const char *hint, bool replace_standard) {
    ed_set_picker_hint(editor, sv_from_cstr(hint), replace_standard);
}

void editor_picker_preview_file(EditorState *editor, const char *path, int max_lines, bool visual) {
    ed_preview_file(editor, sv_from_cstr(path), max_lines, visual);
}

bool editor_picker_selected_data(EditorState *editor, Str *out) {
    if (!ed_is_picker_open(editor))
        return false;
    const PickerItemRecordList *items = ed_picker_filtered_results(editor);
    int index = ed_picker_selected(editor);
    if (index < 0 || (size_t)index >= items->len)
        return false;
    str_set(out, str_view(&items->items[index].data));
    return true;
}

void editor_picker_set_tabs(EditorState *editor, const StrList *tabs, int active) {
    ed_set_picker_tabs(editor, tabs, active);
}

void editor_lua_get_line(EditorState *editor, int row, Str *out) {
    take_string(out, ed_get_line_for_lua(editor, row));
}

void editor_lua_set_line(EditorState *editor, int row, StrView text) {
    ed_set_line_for_lua(editor, row, text);
}

void editor_lua_visual_selection(EditorState *editor, Str *out) {
    take_string(out, ed_current_visual_selection_text(editor));
}

void editor_lua_cursor(EditorState *editor, int *row, int *col) {
    ed_get_cursor_for_lua(editor, row, col);
}

void editor_lua_set_cursor(EditorState *editor, int row, int col) {
    ed_set_cursor_for_lua(editor, row, col);
}

void editor_lua_visual_change(EditorState *editor) {
    ed_change_visual_selection_for_lua(editor);
}

void editor_lua_enter_normal(EditorState *editor) {
    ed_enter_normal_for_lua(editor);
}

void editor_lua_enter_insert(EditorState *editor) {
    ed_enter_insert_for_lua(editor);
}

bool editor_lua_is_insert_mode(EditorState *editor) {
    return ed_is_insert_mode_for_lua(editor);
}

bool editor_can_insert_at_text_cursor(EditorState *editor) {
    return ed_can_insert_at_text_cursor(editor);
}

void editor_register_lua_command(EditorState *editor, const char *name, int ref) {
    ed_register_lua_command(editor, sv_from_cstr(name), ref);
}

void editor_register_which_key_group(EditorState *editor, const char *prefix, const char *label, int icon,
                                     const char *icon_hl) {
    ed_register_which_key_group(editor, sv_from_cstr(prefix), sv_from_cstr(label), icon, sv_from_cstr(icon_hl));
}

void editor_pane_navigate(EditorState *editor, const char *dir) {
    ed_navigate_pane_direction(editor, sv_from_cstr(dir));
}

void editor_pane_focus_top_left(EditorState *editor) {
    ed_focus_top_left_pane(editor);
}

void editor_pane_resize_active(EditorState *editor, const char *dir, float step) {
    ed_resize_active_pane(editor, sv_from_cstr(dir), step);
}

void editor_pane_set_active_share(EditorState *editor, float fraction) {
    ed_set_active_pane_share(editor, fraction);
}

int editor_active_tab_id(EditorState *editor) {
    return ed_active_tab_id(editor);
}

int editor_active_pane_id(EditorState *editor) {
    return ed_active_pane_id(editor);
}

bool editor_pane_focus_by_id(EditorState *editor, int pane_id) {
    return ed_focus_pane_by_id_for_lua(editor, pane_id);
}

void editor_tab_split_bottom(EditorState *editor, int buffer_id, float share) {
    ed_split_tab_bottom(editor, buffer_id, share);
}

void editor_tab_split_left(EditorState *editor, int buffer_id, float share) {
    ed_split_tab_left(editor, buffer_id, share);
}

void editor_tab_split_right(EditorState *editor, int buffer_id, float share) {
    ed_split_tab_right(editor, buffer_id, share);
}

void editor_pane_split_right_path(EditorState *editor, const char *path) {
    ed_split_pane_right(editor, sv_from_cstr(path));
}

void editor_pane_split_below_path(EditorState *editor, const char *path) {
    ed_split_pane_below(editor, sv_from_cstr(path));
}

void editor_tab_new_with_buffer(EditorState *editor, int buffer_id) {
    ed_tab_new_with_buffer(editor, buffer_id);
}

void editor_pane_maximize_toggle(EditorState *editor) {
    ed_toggle_pane_maximize(editor);
}

bool editor_pane_is_maximized(EditorState *editor) {
    return ed_is_pane_maximized(editor);
}

const char *editor_current_theme_name(EditorState *editor) {
    return ed_current_theme_name(editor);
}

void editor_pane_open_buffer_id_in_tab(EditorState *editor, int buffer_id) {
    ed_pane_open_buffer_id_in_tab(editor, buffer_id);
}

void editor_pane_open_path_in_tab(EditorState *editor, const char *path) {
    ed_pane_open_buffer_in_tab(editor, sv_from_cstr(path));
}

void editor_pane_next_buffer_tab(EditorState *editor) {
    ed_pane_next_buffer_tab(editor);
}

void editor_pane_prev_buffer_tab(EditorState *editor) {
    ed_pane_prev_buffer_tab(editor);
}

void editor_pane_close_buffer_tab(EditorState *editor) {
    ed_pane_close_buffer_tab(editor);
}

void editor_pane_move_buffer_tab_to_neighbor(EditorState *editor, const char *dir) {
    ed_pane_move_buffer_tab_to_neighbor(editor, sv_from_cstr(dir));
}

void editor_pane_reorder_buffer_tab(EditorState *editor, int delta) {
    ed_move_pane_buffer_tab(editor, delta);
}

void editor_pane_swap_direction(EditorState *editor, const char *dir) {
    ed_swap_pane_direction(editor, sv_from_cstr(dir));
}

void editor_layout_apply(EditorState *editor, const char *kind) {
    ed_apply_layout(editor, sv_from_cstr(kind));
}

void editor_open_scratch_buffer(EditorState *editor) {
    ed_open_scratch_buffer(editor);
}

void editor_zen_toggle(EditorState *editor) {
    ed_toggle_zen_mode(editor);
}

void editor_menubar_toggle(EditorState *editor) {
    ed_toggle_menu_bar(editor);
}

void editor_border_toggle(EditorState *editor) {
    ed_toggle_border(editor);
}

void editor_tabbar_set_visible(EditorState *editor, bool on) {
    ed_set_tab_bar_visible(editor, on);
}

bool editor_tabbar_visible(EditorState *editor) {
    return ed_is_tab_bar_visible(editor);
}

void editor_statusbar_set_visible(EditorState *editor, bool on) {
    ed_set_status_bar_visible(editor, on);
}

bool editor_statusbar_visible(EditorState *editor) {
    return ed_is_status_bar_visible(editor);
}

void editor_panebar_set_visible(EditorState *editor, bool on) {
    ed_set_pane_bar_visible(editor, on);
}

bool editor_panebar_visible(EditorState *editor) {
    return ed_is_pane_bar_visible(editor);
}

void editor_menubar_set_visible(EditorState *editor, bool on) {
    ed_set_menu_bar_visible(editor, on);
}

bool editor_menubar_visible(EditorState *editor) {
    return ed_is_menu_bar_visible(editor);
}

void editor_menubar_set_tap_toggle(EditorState *editor, bool on) {
    ed_set_menu_bar_tap_toggle(editor, on);
}

bool editor_menubar_tap_toggle_enabled(EditorState *editor) {
    return ed_menu_bar_tap_toggle_enabled(editor);
}

void editor_set_statusline_ref(EditorState *editor, int ref) {
    ed_set_statusline_ref(editor, ref);
}

void editor_set_winbar_click_ref(EditorState *editor, int ref) {
    ed_set_winbar_click_ref(editor, ref);
}

void editor_buffer_delete_for_lua(EditorState *editor, int id, bool force) {
    ed_buffer_delete_for_lua(editor, id, force);
}

void editor_buffer_set_drag_resolver(EditorState *editor, int id, int ref) {
    ed_set_buffer_drag_resolver(editor, id, ref);
}

int editor_namespace_create(EditorState *editor, const char *name) {
    return ed_create_namespace(editor, sv_from_cstr(name));
}

void editor_namespace_clear(EditorState *editor, int ns) {
    ed_clear_namespace(editor, ns);
}

void editor_namespace_clear_in_buffer(EditorState *editor, int buffer_id, int ns) {
    ed_clear_namespace_in_buffer(editor, buffer_id, ns);
}

int editor_buffer_create_for_lua(EditorState *editor) {
    return ed_create_buffer_for_lua(editor);
}

bool editor_buffer_on_screen(EditorState *editor, int id) {
    return ed_is_buffer_on_screen(editor, id);
}

void editor_buffer_set_on_enter(EditorState *editor, int id, int ref) {
    ed_set_buffer_on_enter(editor, id, ref);
}

void editor_buffer_set_on_write(EditorState *editor, int id, int ref) {
    ed_set_buffer_on_write(editor, id, ref);
}

void editor_buffer_set_on_image_toggle(EditorState *editor, int id, int ref) {
    ed_set_buffer_on_image_toggle(editor, id, ref);
}

void editor_buffer_set_filename_for_lua(EditorState *editor, int id, const char *name) {
    ed_set_buffer_filename_for_lua(editor, id, sv_from_cstr(name));
}

void editor_buffer_set_hide_line_numbers(EditorState *editor, int id, bool on) {
    ed_set_buffer_hide_line_numbers(editor, id, on);
}

void editor_buffer_set_footer(EditorState *editor, int id, const char *text, const char *hl) {
    ed_set_buffer_footer(editor, id, sv_from_cstr(text), sv_from_cstr(hl));
}

void editor_buffer_set_no_wrap(EditorState *editor, int id, bool on) {
    ed_set_buffer_no_wrap(editor, id, on);
}

void editor_buffer_set_row_cursor(EditorState *editor, int id, bool on) {
    ed_set_buffer_row_cursor(editor, id, on);
}

void editor_buffer_set_unlisted(EditorState *editor, int id, bool on) {
    ed_set_buffer_unlisted(editor, id, on);
}

bool editor_buffer_modified_for_lua(EditorState *editor, int id) {
    return ed_buffer_modified_for_lua(editor, id);
}

void editor_buffer_switch_for_lua(EditorState *editor, int id) {
    ed_switch_to_buffer_for_lua(editor, id);
}

int editor_buffer_open_beside(EditorState *editor, int id, const char *dir) {
    return ed_open_buffer_beside(editor, id, sv_from_cstr(dir));
}

void editor_buffer_filename_for_lua(EditorState *editor, int id, Str *out) {
    take_string(out, ed_buffer_filename_for_lua(editor, id));
}

int editor_buffer_count_for_lua(EditorState *editor) {
    return ed_buffer_count_for_lua(editor);
}

bool editor_pane_focus_showing_buffer(EditorState *editor, int id) {
    return ed_focus_pane_showing_buffer(editor, id);
}

bool editor_jump_to_buffer(EditorState *editor, int id) {
    return ed_jump_to_buffer(editor, id);
}

bool editor_reveal_buffer(EditorState *editor, int id, bool to_top) {
    return ed_reveal_buffer(editor, id, to_top);
}

int editor_buffer_text_cols(EditorState *editor, int id) {
    return ed_text_cols_for_buffer(editor, id);
}

bool editor_buffer_is_live(EditorState *editor, int id) {
    return ed_buffer_is_live(editor, id);
}

int editor_buffer_workspace_id(EditorState *editor, int id) {
    return ed_buffer_workspace_id(editor, id);
}

int editor_buffer_cursor_row(EditorState *editor, int id) {
    return ed_cursor_row_for_buffer(editor, id);
}

bool editor_buffer_save_by_id(EditorState *editor, int id, bool force) {
    return ed_save_buffer_by_id(editor, id, force);
}

bool editor_buffer_changed_on_disk(EditorState *editor, int id) {
    return ed_buffer_changed_on_disk(editor, id);
}

bool editor_buffer_reload_from_disk(EditorState *editor, int id, bool force) {
    return ed_reload_buffer_from_disk(editor, id, force);
}

bool editor_spell_ready(EditorState *editor) {
    return ed_spell_ready(editor);
}

bool editor_spell_is_bad(EditorState *editor, StrView word) {
    return ed_spell_is_bad(editor, word);
}

void editor_spell_suggest(EditorState *editor, StrView word, StrList *out) {
    append_owned(out, ed_spell_suggest(editor, word));
}

void editor_spell_add_good(EditorState *editor, StrView word) {
    ed_spell_add_good(editor, word);
}

void editor_spell_add_wrong(EditorState *editor, StrView word) {
    ed_spell_add_wrong(editor, word);
}

int editor_spell_fix_visual_selection(EditorState *editor) {
    return ed_fix_spelling_in_visual_selection(editor);
}

int editor_spell_fix_word_under_cursor(EditorState *editor) {
    return ed_fix_spelling_word_under_cursor(editor);
}

void editor_confirm_begin(EditorState *editor, const char *msg, bool default_yes, int ref) {
    ed_begin_confirm(editor, sv_from_cstr(msg), default_yes, ref);
}

void editor_dap_toggle_breakpoint(EditorState *editor) {
    ed_dap_toggle_breakpoint(editor);
}

bool editor_termsend_register(EditorState *editor, int source, int target) {
    return ed_termsend_register(editor, source, target);
}

int editor_termsend_target(EditorState *editor, int source) {
    return ed_termsend_target(editor, source);
}

void editor_termsend_unregister(EditorState *editor, int source) {
    ed_termsend_unregister(editor, source);
}

void editor_direnv_set_pending(EditorState *editor, bool pending) {
    ed_set_direnv_pending(editor, pending);
}

void editor_file_preview_visual(EditorState *editor, int buffer_id, const char *title, const char *path) {
    ed_set_file_preview_visual(editor, buffer_id, sv_from_cstr(title), sv_from_cstr(path));
}

void editor_file_preview_clear(EditorState *editor) {
    ed_clear_file_preview(editor);
}

void editor_roam_graph_close(EditorState *editor) {
    ed_close_roam_graph_discarding_callback(editor);
}

bool editor_project_add(EditorState *editor, const char *path) {
    return ed_add_project(editor, sv_from_cstr(path));
}

void editor_project_remove(EditorState *editor, const char *path) {
    ed_remove_project(editor, sv_from_cstr(path));
}

void editor_worktree_dir_override_set(EditorState *editor, const char *dir) {
    ed_set_worktree_dir_override(editor, sv_from_cstr(dir));
}

void editor_colorize(EditorState *editor) {
    ed_colorize(editor);
}

void editor_completion_source_ref_set(EditorState *editor, int ref) {
    ed_set_completion_source_ref(editor, ref);
}

void editor_completion_accept_hook_set(EditorState *editor, int ref) {
    ed_set_completion_accept_hook_ref(editor, ref);
}

void editor_completion_resolve_hook_set(EditorState *editor, int ref) {
    ed_set_completion_resolve_hook_ref(editor, ref);
}

void editor_inline_suggestion_clear(EditorState *editor) {
    ed_clear_inline_suggestion(editor);
}

void editor_inline_suggestion_accept_hook_set(EditorState *editor, int ref) {
    ed_set_inline_suggestion_accept_hook_ref(editor, ref);
}

void editor_insert_tab_hook_set(EditorState *editor, int ref) {
    ed_set_insert_tab_hook_ref(editor, ref);
}

void editor_directory_open_hook_set(EditorState *editor, int ref) {
    ed_set_directory_open_hook_ref(editor, ref);
}

void editor_quit_unsaved_hook_set(EditorState *editor, int ref) {
    ed_set_quit_unsaved_hook_ref(editor, ref);
}

void editor_hints_begin(EditorState *editor) {
    ed_begin_hints(editor);
}

void editor_quick_jump_begin(EditorState *editor) {
    ed_begin_quick_jump(editor);
}

void editor_quick_jump_feed(EditorState *editor, const char *text) {
    ed_quick_jump_feed(editor, sv_from_cstr(text));
}

bool editor_quick_jump_pick(EditorState *editor, const char *label) {
    return ed_quick_jump_pick(editor, sv_from_cstr(label));
}

float editor_char_width_px(void) {
    return GetCharWidthPx();
}

int editor_pres_new_buffer(EditorState *editor, const char *path) {
    return ed_new_presentation_buffer(editor, sv_from_cstr(path));
}

int editor_sidebar_create(EditorState *editor, const char *title, const char *position, int size,
                          const char *tab_group) {
    return ed_create_sidebar(editor, sv_from_cstr(title), sv_from_cstr(position), size, sv_from_cstr(tab_group));
}

void editor_sidebar_set_payload(EditorState *editor, int id, SidebarPayload *next) {
    ed_set_sidebar_payload(editor, id, next);
}

void editor_sidebar_set_tabs(EditorState *editor, int id, const StrList *tabs, int active) {
    ed_set_sidebar_tabs(editor, id, tabs, active);
}

void editor_active_root(const EditorState *editor, Str *out) {
    take_string(out, ed_active_root((EditorState *)editor));
}

void editor_picker_open(EditorState *editor, const char *title, const PickerItemRecordList *items, int on_select,
                        int on_query_change, int on_key, int on_select_change, bool raw_results) {
    ed_open_picker(editor, sv_from_cstr(title), items, on_select, on_query_change, on_key, on_select_change,
                   raw_results);
}

void editor_picker_set_items(EditorState *editor, const PickerItemRecordList *items) {
    ed_set_picker_items(editor, items);
}

void editor_picker_set_preview(EditorState *editor, StrView text, const PickerHlSpanList *spans, const char *glyph) {
    ed_set_picker_preview(editor, text, spans, sv_from_cstr(glyph));
}

void editor_hover_show(EditorState *editor, const char *title, StrView text, bool sticky, const PickerHlSpanList *spans,
                       int width, int formatted_width, int reflow_ref) {
    ed_show_hover(editor, sv_from_cstr(title), text, sticky, spans, width, formatted_width, reflow_ref);
}

void editor_sidebar_set_parent_column(EditorState *editor, int id, bool on, StrView text, const PickerHlSpanList *spans,
                                      const char *title, int current_row) {
    ed_set_sidebar_parent_column(editor, id, on, text, spans, sv_from_cstr(title), current_row);
}

void editor_sidebar_set_popout_preview(EditorState *editor, StrView text, const PickerHlSpanList *spans,
                                       const char *title, int current_row) {
    ed_set_sidebar_popout_preview(editor, text, spans, sv_from_cstr(title), current_row);
}

void editor_file_preview_text(EditorState *editor, int buffer_id, const char *title, StrView text,
                              const PickerHlSpanList *spans) {
    ed_set_file_preview_text(editor, buffer_id, sv_from_cstr(title), text, spans);
}

const IntMap *editor_current_buffer_decorations(const EditorState *editor) {
    EditorState *e = (EditorState *)editor;
    return ed_current_buffer_decorations(e);
}

int editor_decoration_add(EditorState *editor, int ns, const Decoration *decoration) {
    // The Lua caller owns its decoration. The editor consumes its argument.
    Decoration copy = {0};
    editor_decoration_copy(&copy, decoration);
    return ed_add_decoration(editor, ns, copy);
}

int editor_decoration_add_to_buffer(EditorState *editor, int buffer_id, int ns, const Decoration *decoration) {
    Decoration copy = {0};
    editor_decoration_copy(&copy, decoration);
    return ed_add_decoration_to_buffer(editor, buffer_id, ns, copy);
}

bool editor_term_selection_release_by_id(EditorState *editor, int buffer_id) {
    return ed_terminal_selection_release(editor, buffer_id);
}

void editor_term_paste_by_id(EditorState *editor, int buffer_id) {
    ed_terminal_paste_by_id(editor, buffer_id);
}

void editor_sheet_commit_edit_by_id(EditorState *editor, int buffer_id) {
    ed_sheet_commit_edit(editor, buffer_id);
}

void editor_sheet_begin_edit_at_end_by_id(EditorState *editor, int buffer_id) {
    ed_sheet_begin_edit(editor, buffer_id, EDITOR_SHEET_EDIT_END);
}

void editor_sheet_cursor_from_mouse_by_id(EditorState *editor, int buffer_id, int row, int col, bool extend) {
    ed_sheet_set_cursor_from_mouse(editor, buffer_id, row, col, extend);
}

void editor_office_insert_image_prompt(EditorState *editor) {
    ed_insert_office_image_prompt(editor);
}

void editor_office_insert_table_prompt(EditorState *editor) {
    ed_insert_office_table_prompt(editor);
}

void editor_office_insert_math_prompt(EditorState *editor) {
    ed_insert_office_math(editor);
}

void editor_pane_focus(EditorState *editor, int pane_id) {
    ed_focus_pane_by_id(editor, pane_id);
}

void editor_prompt_begin_native(EditorState *editor, const char *title, const char *default_text,
                                EditorPromptCallback on_done) {
    ed_begin_prompt_native_2(editor, sv_from_cstr(title), sv_from_cstr(default_text), on_done, false);
}

void editor_save_file(EditorState *editor, const char *path) {
    ed_save_file(editor, sv_from_cstr(path), false);
}

void editor_buffer_filename(const EditorState *editor, int buffer_id, Str *out) {
    EditorState *e = (EditorState *)editor;
    str_set(out, str_view(&ed_get_buffer(e, buffer_id)->filename));
}

void editor_imgedit_exit(EditorState *editor) {
    ed_exit_image_editor(editor);
}

void editor_imgedit_undo_by_id(EditorState *editor, int buffer_id) {
    ed_undo_image_editor(editor, buffer_id);
}

void editor_imgedit_redo_by_id(EditorState *editor, int buffer_id) {
    ed_redo_image_editor(editor, buffer_id);
}

void editor_imgedit_add_layer_by_id(EditorState *editor, int buffer_id) {
    ed_image_editor_add_layer(editor, buffer_id);
}

void editor_imgedit_duplicate_layer_by_id(EditorState *editor, int buffer_id) {
    ed_image_editor_duplicate_layer(editor, buffer_id);
}

void editor_imgedit_delete_layer_by_id(EditorState *editor, int buffer_id) {
    ed_image_editor_delete_layer(editor, buffer_id);
}

void editor_imgedit_move_layer_by_id(EditorState *editor, int buffer_id, int delta) {
    ed_image_editor_move_layer(editor, buffer_id, delta);
}

void editor_imgedit_push_undo_by_id(EditorState *editor, int buffer_id) {
    ed_push_undo_image_editor(editor, buffer_id);
}

void editor_imgedit_mark_modified(EditorState *editor, ImageEditorSession *sess) {
    ed_image_editor_mark_modified(editor, sess);
}

bool editor_imgedit_apply_pixels_by_id(EditorState *editor, int buffer_id, int layer_index, const unsigned char *pixels,
                                       size_t len) {
    EdByteList bytes = {(unsigned char *)pixels, len, len};
    return ed_image_editor_apply_pixels(editor, buffer_id, layer_index, &bytes);
}

bool editor_imgedit_blur_layer_by_id(EditorState *editor, int buffer_id, int layer_index, int radius) {
    return ed_image_editor_blur_layer(editor, buffer_id, layer_index, radius);
}

void editor_imgedit_handle_pointer(EditorState *editor, ImageEditorSession *sess, ImageEditorPointer pointer) {
    ed_handle_image_editor_pointer(editor, sess, pointer);
}

int editor_youtube_buffer_id(EditorState *editor) {
    return ed_youtube_buffer_id(editor);
}

void editor_youtube_toggle(EditorState *editor) {
    ed_toggle_youtube(editor);
}

void editor_orgview_host(EditorState *editor, EditorOrgHost *out) {
    *out = ed_org_view_host(editor);
}

StrView editor_roam_graph_title(const EditorState *editor) {
    EditorState *e = (EditorState *)editor;
    return ed_roam_graph_title(e);
}

void editor_roam_graph_query(const EditorState *editor, Str *out) {
    take_string(out, ed_roam_graph_query((EditorState *)editor));
}

size_t editor_roam_graph_node_count(const EditorState *editor) {
    return ed_roam_graph_nodes((EditorState *)editor)->len;
}

int editor_roam_graph_node_hop(const EditorState *editor, size_t index) {
    EditorState *e = (EditorState *)editor;
    return ed_roam_graph_nodes(e)->items[index].hop;
}

StrView editor_roam_graph_node_title(const EditorState *editor, size_t index) {
    EditorState *e = (EditorState *)editor;
    return str_view(&ed_roam_graph_nodes(e)->items[index].title);
}

StrView editor_roam_graph_node_path(const EditorState *editor, size_t index) {
    EditorState *e = (EditorState *)editor;
    return str_view(&ed_roam_graph_nodes(e)->items[index].path);
}

size_t editor_roam_graph_edge_count(const EditorState *editor) {
    return ed_roam_graph_edges((EditorState *)editor)->len;
}

void editor_roam_graph_edge(const EditorState *editor, size_t index, int *a, int *b) {
    EditorState *e = (EditorState *)editor;
    const RoamGraphEdge *edge = &ed_roam_graph_edges(e)->items[index];
    *a = edge->a;
    *b = edge->b;
}

size_t editor_roam_graph_filtered(const EditorState *editor, int *out) {
    EditorState *e = (EditorState *)editor;
    EdIntList v = ed_roam_graph_filtered_indices(e);
    size_t n = v.len;
    for (size_t i = 0; i < n; i++)
        out[i] = v.items[i];
    array_free(&v);
    return n;
}

StrView editor_prompt_title(const EditorState *editor) {
    EditorState *e = (EditorState *)editor;
    return ed_prompt_title(e);
}

StrView editor_prompt_input(const EditorState *editor) {
    EditorState *e = (EditorState *)editor;
    return ed_prompt_input(e);
}

StrView editor_confirm_message(const EditorState *editor) {
    EditorState *e = (EditorState *)editor;
    return ed_confirm_message(e);
}

StrView editor_select_title(const EditorState *editor) {
    EditorState *e = (EditorState *)editor;
    return ed_select_title(e);
}

size_t editor_select_item_count(const EditorState *editor) {
    return ed_select_items((EditorState *)editor)->len;
}

StrView editor_select_item(const EditorState *editor, size_t index) {
    EditorState *e = (EditorState *)editor;
    return str_view(&ed_select_items(e)->items[index]);
}

void editor_whichkey_title(const EditorState *editor, Str *out) {
    EditorState *e = (EditorState *)editor;
    Str seq = ed_which_key_sequence_display(ed_which_key_prefix(e));
    str_set(out, SV_LIT("<Space>"));
    str_append(out, str_view(&seq));
    str_free(&seq);
}

void editor_whichkey_entries(const EditorState *editor, StrList *keys, StrList *labels, StrList *icons,
                             StrList *icon_hls) {
    EditorState *e = (EditorState *)editor;
    WhichKeyDisplayEntryList entries = ed_which_key_display_entries(e);
    for (size_t i = 0; i < entries.len; i++) {
        WhichKeyDisplayEntry *entry = &entries.items[i];
        strlist_push(keys, str_view(&entry->key));
        strlist_push(labels, str_view(&entry->label));
        Str icon = entry->icon ? Utf8FromCodepoint(entry->icon) : (Str){0};
        strlist_push(icons, str_view(&icon));
        str_free(&icon);
        strlist_push(icon_hls, str_view(&entry->icon_hl));
    }
    which_key_display_entry_list_free(&entries);
}

int editor_notebook_cell_at_cursor(EditorState *editor) {
    return ed_notebook_cell_at_cursor(editor);
}

void editor_notebook_run_cell_at_cursor(EditorState *editor, bool advance, bool insert_below) {
    ed_notebook_run_cell_at_cursor(editor, advance, insert_below);
}

void editor_notebook_set_python(EditorState *editor, const char *command) {
    ed_set_notebook_python(editor, sv_from_cstr(command));
}

void editor_notebook_set_fig_path(EditorState *editor, const char *prefix) {
    ed_set_notebook_fig_path(editor, sv_from_cstr(prefix));
}

void editor_notebook_open_figure(EditorState *editor, int buffer_id, int cell_index, int out_index) {
    ed_notebook_open_figure(editor, buffer_id, cell_index, out_index);
}

void editor_notebook_figure_path(EditorState *editor, int buffer_id, int cell_index, int out_index, Str *out) {
    take_string(out, ed_notebook_figure_path(editor, buffer_id, cell_index, out_index));
}

void editor_notebook_set_kernels(EditorState *editor, const NbKernelSpec *specs, size_t n) {
    NbKernelSpecArray list = {(NbKernelSpec *)specs, n, n};
    ed_set_notebook_kernels(editor, &list);
}

void editor_notebook_cell_kernel_for(EditorState *editor, int buffer_id, int cell_index, Str *out) {
    take_string(out, ed_notebook_cell_kernel_name(editor, buffer_id, cell_index));
}

bool editor_notebook_set_cell_kernel(EditorState *editor, int buffer_id, int cell_index, const char *name) {
    return ed_notebook_set_cell_kernel(editor, buffer_id, cell_index, sv_from_cstr(name));
}

void editor_notebook_default_kernel_name(const EditorState *editor, int buffer_id, Str *out) {
    take_string(out, ed_notebook_default_kernel_name((EditorState *)editor, buffer_id));
}

void editor_notebook_cell_language_at_row(EditorState *editor, int buffer_id, int row, Str *out) {
    take_string(out, ed_notebook_cell_language_at_row(editor, buffer_id, row));
}

bool editor_notebook_cell_lsp_context(EditorState *editor, int buffer_id, int row, int *first_row, int *end_row,
                                      Str *language) {
    return ed_notebook_cell_lsp_context(editor, buffer_id, row, first_row, end_row, language);
}

void editor_pdf_preview_match(EditorState *editor, int buffer_id, int index) {
    ed_set_picker_doc_preview(editor, PICKER_DOC_PREVIEW_KIND_PDF, buffer_id, index);
}

void editor_pdf_set_note_latex_png(EditorState *editor, const char *key, const char *png) {
    ed_set_pdf_note_latex_png(editor, sv_from_cstr(key), sv_from_cstr(png));
}

const BufferCore *editor_buffer_core_at(const EditorState *editor, int buffer_id) {
    EditorState *e = (EditorState *)editor;
    return ed_get_buffer(e, buffer_id);
}

int editor_buffer_find_or_create(EditorState *editor, StrView path) {
    return ed_find_or_create_buffer_for_lua(editor, path);
}

void editor_buffer_insert_text_at(EditorState *editor, int buffer_id, int *row, int *col, StrView text) {
    CursorPos end = ed_insert_text_at(editor, buffer_id, (CursorPos){*row, *col}, text);
    *row = end.row;
    *col = end.col;
}

void editor_buffer_set_line_at(EditorState *editor, int buffer_id, int row, StrView text) {
    ed_set_line_at(editor, buffer_id, row, text);
}

void editor_buffer_replace_lines_at(EditorState *editor, int buffer_id, int start_row, int end_row,
                                    const StrList *lines) {
    ed_replace_lines_at(editor, buffer_id, start_row, end_row, lines);
}

void editor_buffer_set_lines_for_lua(EditorState *editor, int buffer_id, StrList *lines) {
    ed_set_buffer_lines_for_lua_2(editor, buffer_id, lines, false);
}

void editor_file_load(EditorState *editor, StrView path) {
    ed_load_file(editor, path, false);
}

bool editor_file_save(EditorState *editor, StrView path) {
    return ed_save_file(editor, path, false);
}

void editor_command_run_sv(EditorState *editor, StrView command) {
    ed_run_command(editor, command);
}

void editor_pane_resize_active_sv(EditorState *editor, StrView direction, float step) {
    ed_resize_active_pane(editor, direction, step);
}

void editor_pane_split_with_buffer_tab(EditorState *editor, int source_pane_id, int buffer_id, int dest_pane_id,
                                       bool horizontal, bool before) {
    ed_split_pane_with_buffer_tab(editor, source_pane_id, buffer_id, dest_pane_id,
                                  horizontal ? SPLIT_HORIZONTAL : SPLIT_VERTICAL, before);
}

int editor_workspace_resolve_arg(const EditorState *editor, StrView arg) {
    return ed_resolve_workspace_arg((EditorState *)editor, arg);
}

bool editor_workspace_switch(EditorState *editor, int id) {
    return ed_workspace_switch(editor, id);
}

void editor_workspace_create(EditorState *editor, StrView name, bool attach_existing) {
    ed_workspace_create(editor, name, attach_existing);
}

void editor_workspace_remove(EditorState *editor, StrView arg, bool force) {
    ed_workspace_remove(editor, arg, force);
}

int editor_project_resolve_arg(const EditorState *editor, StrView arg) {
    return ed_resolve_project_arg((EditorState *)editor, arg);
}

bool editor_project_switch(EditorState *editor, int id) {
    return ed_project_switch(editor, id);
}

int editor_project_load(EditorState *editor, StrView root, bool *restored) {
    return ed_project_load(editor, root, restored);
}

bool editor_project_close(EditorState *editor, int id, bool force) {
    return ed_project_close(editor, id, force);
}

const char *editor_mode_name(int mode, bool replace_mode) {
    return ModeName((EditorMode)mode, replace_mode, false);
}

int editor_imgedit_new_buffer(EditorState *editor, int width, int height, RgbaColor fill) {
    return ed_new_image_editor_buffer(editor, width, height, fill);
}

bool editor_imgedit_export_png_by_id(EditorState *editor, int buffer_id, StrView path) {
    return ed_image_editor_export_png(editor, buffer_id, path);
}

size_t editor_register_count(const EditorState *editor) {
    return intmap_len(ed_registers((EditorState *)editor));
}

const Register *editor_register_at(const EditorState *editor, size_t index, char *name) {
    EditorState *e = (EditorState *)editor;
    const IntMap *map = ed_registers(e);
    *name = (char)intmap_key_at(map, index);
    return *(Register **)intmap_value_at(map, index);
}

void editor_search_state(const EditorState *editor, Str *query, Str *last_query, CursorPos *anchor, StrList *history) {
    EditorState *e = (EditorState *)editor;
    str_set(query, ed_search_query(e));
    str_set(last_query, ed_last_search(e));
    *anchor = ed_search_anchor(e);
    append_strings(history, ed_search_history(e));
}

void editor_picker_strings(const EditorState *editor, Str *title, Str *hint, Str *query, Str *preview_text,
                           Str *preview_glyph, StrList *tabs) {
    EditorState *e = (EditorState *)editor;
    str_set(title, ed_picker_title(e));
    str_set(hint, ed_picker_hint(e));
    str_set(query, ed_picker_query(e));
    str_set(preview_text, ed_picker_preview(e));
    str_set(preview_glyph, ed_picker_preview_glyph(e));
    append_strings(tabs, ed_picker_tabs(e));
}

size_t editor_picker_items_count(const EditorState *editor, bool cmdline) {
    return picker_items(editor, cmdline)->len;
}

void editor_picker_item(const EditorState *editor, bool cmdline, size_t index, Str *display, Str *data, Str *key) {
    const PickerItemRecord *item = &picker_items(editor, cmdline)->items[index];
    str_set(display, str_view(&item->display));
    str_set(data, str_view(&item->data));
    str_set(key, str_view(&item->key));
}

const PickerHlSpan *editor_picker_item_spans(const EditorState *editor, bool cmdline, size_t index, size_t *count) {
    const PickerHlSpanList *spans = &picker_items(editor, cmdline)->items[index].spans;
    *count = spans->len;
    return spans->items;
}

const PickerHlSpan *editor_picker_preview_spans(const EditorState *editor, size_t *count) {
    EditorState *e = (EditorState *)editor;
    const PickerHlSpanList *spans = ed_picker_preview_spans(e);
    *count = spans->len;
    return spans->items;
}

void editor_preview_texts(const EditorState *editor, StrView *title, StrView *text, StrView *action_hint) {
    EditorState *e = (EditorState *)editor;
    *title = ed_preview_title(e);
    *text = ed_preview_text(e);
    *action_hint = ed_preview_action_hint(e);
}

void editor_file_preview_tick(EditorState *editor) {
    ed_tick_file_preview(editor);
}

int editor_file_preview_view(const EditorState *editor, bool picker, int *anchor_buffer, StrView *title, StrView *text,
                             StrView *pending_path, StrView *info, const PickerHlSpan **spans, size_t *span_count,
                             const unsigned char **rgba, size_t *rgba_len, int *w, int *h, unsigned *generation) {
    EditorState *e = (EditorState *)editor;
    const FilePreview *fp = picker ? ed_get_picker_file_preview(e) : ed_get_file_preview(e);
    *anchor_buffer = fp->anchor_buffer;
    *title = str_view(&fp->title);
    *text = str_view(&fp->text);
    *pending_path = str_view(&fp->pending_path);
    *info = str_view(&fp->info);
    *spans = fp->spans.items;
    *span_count = fp->spans.len;
    *rgba = fp->rgba.items;
    *rgba_len = fp->rgba.len;
    *w = fp->w;
    *h = fp->h;
    *generation = fp->generation;
    return (int)fp->kind;
}

int editor_picker_doc_preview(const EditorState *editor, int *buffer_id, int *pane_id, int *index) {
    EditorState *e = (EditorState *)editor;
    const PickerDocPreview *dp = ed_get_picker_doc_preview(e);
    *buffer_id = dp->buffer_id;
    *pane_id = dp->pane_id;
    *index = dp->index;
    return (int)dp->kind;
}

void editor_org_settings_select_ui(EditorState *editor, int index, bool begin_edit) {
    ed_org_settings_select(editor, index, begin_edit);
}

void editor_org_settings_list_choose_ui(EditorState *editor, int choice_index) {
    ed_org_settings_list_choose(editor, choice_index);
}

void editor_org_settings_set_wide_lines(EditorState *editor, const size_t *ranges, size_t count) {
    EdSizePairList lines = {0};
    for (size_t i = 0; i < count; i++) {
        EdSizePair pair = {ranges[2 * i], ranges[2 * i + 1]};
        array_push(&lines, pair);
    }
    ed_set_org_settings_wide_lines(editor, &lines);
    array_free(&lines);
}

void editor_completion_item(const EditorState *editor, size_t index, Str *text, Str *kind, Str *detail, Str *doc) {
    EditorState *e = (EditorState *)editor;
    const CompletionCandidate *item = &ed_completion_items(e)->items[index];
    str_set(text, str_view(&item->text));
    str_set(kind, str_view(&item->kind));
    str_set(detail, str_view(&item->detail));
    str_set(doc, str_view(&item->doc));
}

void editor_lua_replace_lines(EditorState *editor, int start_row, int end_row, const StrList *lines) {
    ed_replace_lines_for_lua(editor, start_row, end_row, lines);
}

void editor_list_directory(const EditorState *editor, StrView dir, void (*add)(void *ctx, StrView name, bool is_dir),
                           void *ctx) {
    EditorState *e = (EditorState *)editor;
    DirEntryList entries = ed_list_directory(e, dir);
    for (size_t i = 0; i < entries.len; i++) {
        DirEntry *entry = &entries.items[i];
        add(ctx, str_view(&entry->name), entry->is_dir);
    }
    dir_entry_list_free(&entries);
}

void editor_org_table_auto_align(EditorState *editor) {
    ed_org_table_auto_align(editor);
}

bool editor_org_conceal_toggle(EditorState *editor) {
    return ed_toggle_org_conceal(editor);
}

bool editor_org_plain_toggle(EditorState *editor) {
    return ed_toggle_org_plain_pane(editor);
}

bool editor_org_plain_active_pane(const EditorState *editor) {
    return ed_org_plain_active_pane((EditorState *)editor);
}

bool editor_org_table_wrap_toggle(EditorState *editor) {
    return ed_toggle_org_table_wrap(editor);
}

void editor_org_table_wrap_scan(EditorState *editor, bool force) {
    ed_org_table_wrap_scan(editor, force);
}

bool editor_org_table_wrap_stale(EditorState *editor) {
    return ed_org_table_wrap_stale(editor);
}

void editor_md_toggle_checkbox(EditorState *editor) {
    ed_md_toggle_checkbox(editor);
}

void editor_md_compute_folds(EditorState *editor) {
    ed_md_compute_folds(editor);
}

void editor_md_table_align(EditorState *editor) {
    ed_md_table_align(editor);
}

void editor_md_table_insert_row(EditorState *editor) {
    ed_md_table_insert_row(editor);
}

void editor_md_table_insert_col(EditorState *editor) {
    ed_md_table_insert_col(editor);
}

bool editor_md_conceal_moved(EditorState *editor, int ns, int from, int to) {
    return ed_md_conceal_moved(editor, ns, from, to);
}

void editor_md_conceal(EditorState *editor, int ns) {
    ed_md_conceal(editor, ns);
}

void editor_org_highlight_emphasis(EditorState *editor, int ns) {
    ed_org_highlight_emphasis(editor, ns, NULL);
}

void editor_org_link_scan(EditorState *editor, int ns) {
    ed_org_link_scan(editor, ns, NULL);
}

bool editor_org_rescan_rows(EditorState *editor, int link_ns, int emphasis_ns, const int *rows, size_t n) {
    EdIntList list = {(int *)rows, n, n};
    return ed_org_link_scan(editor, link_ns, &list) && ed_org_highlight_emphasis(editor, emphasis_ns, &list);
}

bool editor_org_block_settings_open(EditorState *editor) {
    return ed_open_org_block_settings_at_cursor(editor);
}

void editor_org_latex_fragments(EditorState *editor, bool delta, int cursor_row, StrView variant,
                                OrgDocLatexFragments *out) {
    OrgDocLatexFragments fragments =
        delta ? ed_org_latex_scan_delta(editor, cursor_row, variant) : ed_org_latex_scan_fragments(editor);
    // Move each fragment, including its body and parts, into the caller's arrays.
    for (size_t i = 0; i < fragments.blocks.len; i++)
        array_push(&out->blocks, fragments.blocks.items[i]);
    for (size_t i = 0; i < fragments.inlines.len; i++)
        array_push(&out->inlines, fragments.inlines.items[i]);
    array_free(&fragments.blocks);
    array_free(&fragments.inlines);
}

void editor_org_buffer_literal_spans(const EditorState *editor, OrgLiteralSpanArray *out) {
    EditorState *e = (EditorState *)editor;
    OrgLiteralSpanList spans = ed_buffer_literal_spans(e);
    for (size_t i = 0; i < spans.len; i++)
        array_push(out, spans.items[i]);
    array_free(&spans);
}

void editor_org_image_scan_current(EditorState *editor) {
    ed_org_image_scan(editor);
}

void editor_org_doc_dir_current(const EditorState *editor, Str *out) {
    take_string(out, ed_org_document_dir((EditorState *)editor));
}

void editor_org_doc_base_current(const EditorState *editor, Str *out) {
    take_string(out, ed_org_document_base((EditorState *)editor));
}

void editor_org_resolve_path_current(const EditorState *editor, StrView path, Str *out) {
    take_string(out, ed_org_resolve_path((EditorState *)editor, path));
}

void editor_roam_graph_open(EditorState *editor, const char *title, const StrList *ids, const StrList *titles,
                            const StrList *paths, const int *hops, const int *edges, size_t n_edges, int on_select) {
    RoamGraphNodeList nodes = {0};
    RoamGraphEdgeList list = {0};
    for (size_t i = 0; i < ids->len; i++) {
        RoamGraphNode node = {ids->items[i], titles->items[i], paths->items[i], hops[i]};
        array_push(&nodes, node);
    }
    for (size_t i = 0; i < n_edges; i++) {
        RoamGraphEdge edge = {edges[2 * i], edges[2 * i + 1]};
        array_push(&list, edge);
    }
    ed_open_roam_graph(editor, sv_from_cstr(title), &nodes, &list, on_select);
    array_free(&nodes);
    array_free(&list);
}

void editor_open_file_to_right(EditorState *editor, const char *path, int keep_buffer) {
    ed_open_file_to_right(editor, sv_from_cstr(path), keep_buffer);
}

void editor_list_directory_entries(const EditorState *editor, StrView dir,
                                   void (*add)(void *ctx, StrView name, bool is_dir, double mtime), void *ctx) {
    EditorState *e = (EditorState *)editor;
    DirEntryList entries = ed_list_directory(e, dir);
    for (size_t i = 0; i < entries.len; i++) {
        DirEntry *entry = &entries.items[i];
        add(ctx, str_view(&entry->name), entry->is_dir, entry->mtime);
    }
    dir_entry_list_free(&entries);
}

void editor_retarget_buffers_for_renamed_path(EditorState *editor, const char *from, const char *to) {
    ed_retarget_buffers_for_renamed_path(editor, sv_from_cstr(from), sv_from_cstr(to));
}

void editor_close_buffers_for_removed_path(EditorState *editor, const char *path) {
    ed_close_buffers_for_removed_path(editor, sv_from_cstr(path));
}

bool editor_buffer_resolved_filename(EditorState *editor, int id, Str *out) {
    if (!ed_buffer_is_live(editor, id) || ed_get_terminal(editor, id))
        return false;
    const BufferCore *buffer = ed_get_buffer(editor, id);
    if (!buffer->filename.len)
        return false;
    take_string(out, ed_resolve_buffer_path(editor, buffer, str_view(&buffer->filename)));
    return true;
}

void editor_prompt_begin(EditorState *editor, const char *title, const char *default_text, int on_done_ref,
                         bool masked) {
    ed_begin_prompt(editor, sv_from_cstr(title), sv_from_cstr(default_text), on_done_ref, masked);
}

void editor_select_begin(EditorState *editor, const char *title, const StrList *items, int on_done_ref,
                         int on_key_ref) {
    ed_begin_select(editor, sv_from_cstr(title), items, on_done_ref, on_key_ref);
}

void editor_lua_add_latex_inline_span(EditorState *editor, int row, int col_start, int col_end, StrView path,
                                      int first_row, int last_row, size_t identity) {
    ed_add_org_latex_inline_span(editor, row, col_start, col_end, path, first_row, last_row, identity);
}

void editor_lua_clear_latex_inline_spans(EditorState *editor) {
    ed_clear_org_latex_inline_spans(editor);
}

int editor_lua_visual_range(const EditorState *editor, int *out) {
    EditorState *e = (EditorState *)editor;
    if (!ed_has_visual_selection(e))
        return -1;
    if (ed_is_visual_block(e)) {
        ed_visual_block_range(e, &out[0], &out[2], &out[1], &out[3]);
        if (out[3] < 0)
            out[3] = out[1];
        return 2;
    }
    CursorPos start, end;
    ed_visual_range(e, &start, &end);
    out[0] = start.row;
    out[1] = start.col;
    out[2] = end.row;
    out[3] = end.col;
    return ed_current_mode(e) == EDITOR_MODE_VISUAL_LINE ? 1 : 0;
}

void editor_lua_insert_text(EditorState *editor, StrView text) {
    ed_insert_text_for_lua(editor, text);
}

void editor_clipboard_read(EditorState *editor, Str *out) {
    take_string(out, ed_system_clipboard_read(editor));
}

void editor_clipboard_write(EditorState *editor, StrView text) {
    ed_system_clipboard_write(editor, text);
}

void editor_lua_map(EditorState *editor, bool visual, const char *key, int ref, const char *description) {
    ed_register_lua_mapping(editor, visual ? EDITOR_MODE_VISUAL : EDITOR_MODE_NORMAL, sv_from_cstr(key), ref,
                            sv_from_cstr(description));
}

void editor_mapping_descriptions(const EditorState *editor, Str *modes, StrList *keys, StrList *descriptions) {
    EditorState *e = (EditorState *)editor;
    MappingDescriptionList list = ed_all_mapping_descriptions(e);
    for (size_t i = 0; i < list.len; i++) {
        MappingDescription *d = &list.items[i];
        str_push(modes, d->mode);
        strlist_push(keys, str_view(&d->key));
        strlist_push(descriptions, str_view(&d->description));
    }
    mapping_description_list_free(&list);
}

void editor_leader_bindings(const EditorState *editor, StrList *sequences, StrList *descriptions) {
    EditorState *e = (EditorState *)editor;
    const WhichKeyBindingList *list = ed_all_which_key_bindings(e);
    for (size_t i = 0; i < list->len; i++) {
        const WhichKeyBinding *b = &list->items[i];
        Str sequence = ed_which_key_sequence_display(str_view(&b->sequence));
        strlist_push(sequences, str_view(&sequence));
        str_free(&sequence);
        strlist_push(descriptions, str_view(&b->description));
    }
}

void editor_register_which_key(EditorState *editor, const char *sequence, const char *description, int ref, int icon,
                               const char *icon_hl) {
    ed_register_which_key(editor, sv_from_cstr(sequence), sv_from_cstr(description), ref, icon, sv_from_cstr(icon_hl));
}

void editor_load_file_sv(EditorState *editor, StrView path) {
    ed_load_file(editor, path, false);
}

void editor_request_pane_pick(EditorState *editor, StrView path) {
    ed_request_pane_pick(editor, path);
}

void editor_dap_breakpoint_lines(const EditorState *editor, const char *filename, void (*add)(void *ctx, int value),
                                 void *ctx) {
    EditorState *e = (EditorState *)editor;
    EdIntList list = ed_dap_breakpoint_lines(e, sv_from_cstr(filename));
    for (size_t i = 0; i < list.len; i++)
        add(ctx, list.items[i]);
    array_free(&list);
}

void editor_termsend_candidates(const EditorState *editor, void (*add)(void *ctx, int value), void *ctx) {
    EditorState *e = (EditorState *)editor;
    EdIntList list = ed_termsend_candidates(e);
    for (size_t i = 0; i < list.len; i++)
        add(ctx, list.items[i]);
    array_free(&list);
}

void editor_pane_buffers_in_active_tab(const EditorState *editor, void (*add)(void *ctx, int value), void *ctx) {
    EditorState *e = (EditorState *)editor;
    EdIntList list = ed_pane_buffers_in_active_tab(e);
    for (size_t i = 0; i < list.len; i++)
        add(ctx, list.items[i]);
    array_free(&list);
}

void editor_active_todo_clear(EditorState *editor) {
    ed_clear_active_todo(editor);
}

void editor_active_todo_set(EditorState *editor, StrView text, long long start) {
    ed_set_active_todo(editor, text, start);
}

int editor_svg_toggle_view(EditorState *editor) {
    return ed_svg_toggle_view(editor);
}

void editor_completion_keyword_triggers_set(EditorState *editor, const char *filetype, const StrList *words) {
    ed_set_completion_keyword_triggers(editor, sv_from_cstr(filetype), words);
}

void editor_lua_set_buffer_lines(EditorState *editor, int buffer_id, StrList *lines, bool reset_undo) {
    ed_set_buffer_lines_for_lua_2(editor, buffer_id, lines, reset_undo);
}

long long editor_lua_file_preview_kind(const char *path, Str *kind) {
    take_string(kind, ed_file_preview_kind(sv_from_cstr(path)));
    struct stat st;
    if (sv_eq(str_view(kind), SV_LIT("dir")) || sv_eq(str_view(kind), SV_LIT("missing")) || stat(path, &st) != 0 ||
        !S_ISREG(st.st_mode))
        return 0;
    return (long long)st.st_size;
}

bool editor_read_lines_for_path(const EditorState *editor, const char *path, int max_lines, StrList *out) {
    EditorState *e = (EditorState *)editor;
    StrList lines = {0};
    bool ok = ed_read_lines_for_path(e, sv_from_cstr(path), max_lines, &lines);
    if (ok)
        append_strings(out, &lines);
    strlist_free(&lines);
    return ok;
}

bool editor_read_disk_lines(const EditorState *editor, const char *path, StrList *out) {
    EditorState *e = (EditorState *)editor;
    StrList lines = {0};
    bool ok = ed_read_disk_lines(e, sv_from_cstr(path), &lines);
    if (ok)
        append_strings(out, &lines);
    strlist_free(&lines);
    return ok;
}

void editor_buffer_label_for_lua(const EditorState *editor, int id, Str *out) {
    take_string(out, ed_buffer_label_for_lua((EditorState *)editor, id));
}

bool editor_buffer_in_active_workspace(const EditorState *editor, int id) {
    return ed_buffer_in_active_workspace((EditorState *)editor, id);
}

void editor_lua_command_names(const EditorState *editor, StrList *out) {
    EditorState *e = (EditorState *)editor;
    append_owned(out, ed_lua_command_names(e));
}

void editor_list_projects(const EditorState *editor, StrList *out) {
    EditorState *e = (EditorState *)editor;
    append_owned(out, ed_list_projects(e));
}

void editor_file_tree_rows(const EditorState *editor, const char *root, const StrList *expanded, bool show_hidden,
                           const StrList *ignored,
                           void (*add)(void *ctx, StrView path, StrView name, bool is_dir, int depth, bool expanded),
                           void *ctx) {
    EditorState *e = (EditorState *)editor;
    FileTreeRowList list = ed_build_file_tree_rows(e, sv_from_cstr(root), expanded, show_hidden, ignored);
    for (size_t i = 0; i < list.len; i++) {
        FileTreeRow *row = &list.items[i];
        add(ctx, str_view(&row->full_path), str_view(&row->name), row->is_dir, row->depth, row->expanded);
    }
    file_tree_row_list_free(&list);
}

void editor_project_readme_path(const EditorState *editor, const char *dir, Str *out) {
    take_string(out, ed_project_readme_path((EditorState *)editor, sv_from_cstr(dir)));
}

void editor_url_under_cursor(const EditorState *editor, Str *out) {
    take_string(out, ed_url_under_cursor((EditorState *)editor));
}

void editor_list_urls(const EditorState *editor, StrList *out) {
    EditorState *e = (EditorState *)editor;
    append_owned(out, ed_list_urls(e));
}

bool editor_lsp_word_at_cursor(const EditorState *editor, Str *out) {
    EditorState *e = (EditorState *)editor;
    return ed_lsp_word_at_cursor(e, out);
}

void editor_lsp_apply_text_edit(EditorState *editor, int start_line, int start_char, int end_line, int end_char,
                                const char *new_text) {
    ed_lsp_apply_text_edit(editor, start_line, start_char, end_line, end_char, sv_from_cstr(new_text));
}

void editor_lsp_apply_edits_current_buffer(EditorState *editor, const int *ranges, const StrList *texts) {
    LspTextEditList edits = {0};
    for (size_t i = 0; i < texts->len; i++) {
        LspTextEdit edit = {ranges[4 * i], ranges[4 * i + 1], ranges[4 * i + 2], ranges[4 * i + 3], texts->items[i]};
        array_push(&edits, edit);
    }
    ed_lsp_apply_edits_current_buffer(editor, &edits);
    array_free(&edits);
}

void editor_lsp_diag_wrap(const char *text, int width, StrList *out) {
    append_owned(out, LspDiagWrap(sv_from_cstr(text), width));
}

void editor_lsp_filetype(const char *name, Str *out) {
    take_string(out, LspFiletype(sv_from_cstr(name)));
}

void editor_lsp_abspath(const char *name, Str *out) {
    take_string(out, LspAbspath(sv_from_cstr(name)));
}

void editor_icon_for_filename(const char *name, Str *out) {
    take_string(out, IconForFilename(sv_from_cstr(name)));
}

void editor_settings_begin_panel(EditorState *editor, EditorSettingRowList *rows, StrView title, int on_change_ref) {
    editor_org_settings_begin_panel(editor, ed_org_settings_host(), rows, title, on_change_ref);
}

void editor_inline_suggestion_set(EditorState *editor, StrView text, int row, int col) {
    ed_set_inline_suggestion(editor, text, row, col);
}

StrView editor_inline_suggestion_text(const EditorState *editor) {
    EditorState *e = (EditorState *)editor;
    return ed_inline_suggestion_text(e);
}

bool editor_inline_suggestion_visible(const EditorState *editor) {
    return ed_inline_suggestion_visible((EditorState *)editor);
}

int editor_inline_suggestion_accept_partial(EditorState *editor, bool whole_line) {
    return ed_accept_inline_suggestion_partial(editor, whole_line);
}

bool editor_inline_suggestion_accept(EditorState *editor) {
    return ed_accept_inline_suggestion(editor);
}

void editor_unsaved_buffers(const EditorState *editor, void (*add)(void *ctx, int id, StrView name), void *ctx) {
    EditorState *e = (EditorState *)editor;
    EdIntStrPairList list = ed_unsaved_buffer_list(e);
    for (size_t i = 0; i < list.len; i++)
        add(ctx, list.items[i].first, str_view(&list.items[i].second));
    ed_int_str_pair_list_free(&list);
}

int editor_reload_changed_buffers_under(EditorState *editor, const char *root, StrList *conflicts) {
    StrList list = {0};
    int reloaded = ed_reload_changed_buffers_under(editor, sv_from_cstr(root), &list);
    append_owned(conflicts, list);
    return reloaded;
}

bool editor_quick_jump_matches(const EditorState *editor,
                               void (*add)(void *ctx, int pane_id, int row, int col, const char *label), void *ctx) {
    EditorState *e = (EditorState *)editor;
    if (!ed_is_quick_jump_active(e))
        return false;
    const QuickJumpMatchList *matches = ed_quick_jump_matches(e);
    for (size_t i = 0; i < matches->len; i++) {
        const QuickJumpMatch *m = &matches->items[i];
        add(ctx, m->pane_id, m->row, m->col, str_cstr(&m->label));
    }
    return true;
}

void editor_last_frame_stats(const EditorState *editor, double *ms, unsigned long *frames) {
    EditorState *e = (EditorState *)editor;
    const FrameStats *s = ed_last_frame_stats(e);
    ms[0] = s->work_ms;
    ms[1] = s->hooks_ms;
    ms[2] = s->draw_ms;
    ms[3] = s->swap_ms;
    ms[4] = s->end;
    *frames = s->frames;
}

float editor_font_size_px(void) {
    return GetFontSizePx();
}

void editor_set_font_size_px(float px) {
    SetFontSizePx(px);
}

bool editor_math_render_fast_png(const char *body, float px, const char *path) {
    return MathRenderFastPng(sv_from_cstr(body), px, sv_from_cstr(path));
}

bool editor_completion_resolve_info(const EditorState *editor, StrView text, Str *detail, Str *doc) {
    EditorState *e = (EditorState *)editor;
    return ed_completion_resolve_info(e, text, detail, doc);
}

void editor_hover_texts(const EditorState *editor, StrView *title, StrView *text) {
    EditorState *e = (EditorState *)editor;
    *title = ed_hover_title(e);
    *text = ed_hover_text(e);
}

const PickerHlSpan *editor_hover_line_spans(const EditorState *editor, int row, size_t *count) {
    EditorState *e = (EditorState *)editor;
    const PickerHlSpanList *spans = ed_hover_line_spans(e, row);
    *count = spans->len;
    return spans->items;
}

void editor_hover_set_visible_rows(EditorState *editor, int rows) {
    ed_set_hover_visible_rows(editor, rows);
}

void editor_hover_reflow(EditorState *editor, int columns) {
    LuaEnvState *lua = ed_lua(editor);
    if (lua)
        lua_env_call_ref_with_int(lua, ed_hover_reflow_ref(editor), columns);
}
