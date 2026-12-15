#!/usr/bin/env python3
"""Generate the C entry points still implemented by the C++ editor."""

import argparse
from pathlib import Path



def F(ret, name, params, call):
    """A plain forwarder: `ret name(EditorState *editor, params)` -> editor->call."""
    signature = f"{ret} {name}(EditorState *editor{', ' + params if params else ''})"
    return signature, (f"editor->{call};" if ret == "void" else f"return editor->{call};")


# Keep the C signature and its current C++ implementation together.
FUNCTIONS = (
    ("EditorState *editor_new(void)", "return new Editor;"),
    ("void editor_free(EditorState *editor)", "delete static_cast<Editor *>(editor);"),
    ("void editor_buffer_load_file(EditorState *editor, const char *path)", "editor->LoadFile(path);"),
    ("void editor_command_run(EditorState *editor, const char *command)", "editor->RunCommand(command);"),
    ("int editor_buffer_line_count(const EditorState *editor)", "return editor->LineCountForLua();"),
    ("size_t editor_buffer_line_size(const EditorState *editor, int row)", "return editor->GetLineForLua(row).size();"),
    ("void editor_buffer_rewrite_line(EditorState *editor, int row)",
     "editor->SetLineForLua(row, editor->GetLineForLua(row));"),
    # Lua bindings (lua_bind_<area>.c) reaching areas still in C++.
    ("int editor_notify_sidebar_id(EditorState *editor)", "return editor->NotifySidebarId();"),
    ("void editor_notify_refresh_pane(EditorState *editor)", "editor->RefreshNotifyPane();"),
    ("void editor_hl_group_for_filename(const char *name, Str *out)",
     "str_set(out, mepc::sv(HlGroupForFilename(name)));"),
    ("void editor_completion_scan_buffer_words(const EditorState *editor, const char *prefix, StrList *out)",
     "for (const std::string &word : editor->CompletionScanBufferWords(prefix)) strlist_push(out, mepc::sv(word));"),
    ("bool editor_completion_path_prefix(const EditorState *editor, const char *prefix, int col, const char *line, "
     "Str *dir, Str *base)",
     "const Editor::CompletionPathPrefix r = editor->CompletionPathPrefixFor(prefix, col, line);\n"
     "    if (!r.found) return false;\n"
     "    str_set(dir, mepc::sv(r.dir));\n"
     "    str_set(base, mepc::sv(r.base));\n"
     "    return true;"),
    ("void editor_completion_invalidate_query(EditorState *editor)", "editor->InvalidateCompletionQuery();"),
    ("size_t editor_completion_item_count(const EditorState *editor)", "return editor->CompletionItems().size();"),
    ("const char *editor_completion_item_text(const EditorState *editor, size_t index)",
     "return editor->CompletionItems()[index].text.c_str();"),
    ("void editor_snippet_splice(EditorState *editor, int row, const char *before, const char *after, "
     "const StrList *body)",
     "editor->SnippetSplice(row, before, after, mepc::to_std(*body));"),
    ("void editor_snippet_jump(EditorState *editor, int delta)", "editor->SnippetJump(delta);"),
    ("bool editor_snippet_active(EditorState *editor)", "return editor->SnippetActive();"),
    ("bool editor_snippet_choice_cycle(EditorState *editor, int dir)", "return editor->SnippetChoiceCycle(dir);"),
    # out[8]: depth, num, s.row, s.col, e.row, e.col, selected, choice.
    ("void editor_snippet_info(EditorState *editor, int *out)",
     "const Editor::SnippetInfo info = editor->SnippetInfoNow();\n"
     "    const int values[8] = {info.depth, info.num, info.s.row, info.s.col, info.e.row, info.e.col,\n"
     "                           info.selected ? 1 : 0, info.choice ? 1 : 0};\n"
     "    for (int i = 0; i < 8; i++) out[i] = values[i];"),
    ("void editor_float_close(EditorState *editor)", "editor->CloseFloatPane();"),
    ("bool editor_float_open(EditorState *editor, StrView path, int row, bool save_on_close, int on_close_ref, "
     "bool escape_dismiss)",
     "return editor->OpenFloatPane(mepc::to_std(path), row, save_on_close, on_close_ref, escape_dismiss);"),
    ("void editor_hover_close(EditorState *editor)", "editor->CloseHover();"),
    ("void editor_hover_focus_enter(EditorState *editor)", "editor->EnterHoverFocus();"),
    ("void editor_preview_begin(EditorState *editor, const char *title, StrView text)",
     "editor->BeginPreview(title, mepc::to_std(text));"),
    ("void editor_preview_set_action(EditorState *editor, int key_cp, const char *hint, int on_action_ref)",
     "editor->SetPreviewAction(key_cp, hint, on_action_ref);"),
    ("void editor_preview_update(EditorState *editor, StrView text)", "editor->UpdatePreview(mepc::to_std(text));"),
    ("const char *editor_preview_title(const EditorState *editor)", "return editor->PreviewTitle().c_str();"),
    ("void editor_preview_close(EditorState *editor)", "editor->ClosePreview();"),
    ("const char *editor_preview_closed_by_leader(const EditorState *editor)",
     "return editor->PreviewClosedByLeader().c_str();"),
    ("void editor_sidebar_set_double_click(EditorState *editor, int id, bool on)",
     "editor->SetSidebarDoubleClickActivate(id, on);"),
    ("void editor_sidebar_open(EditorState *editor, int id, bool focus)", "editor->OpenSidebar(id, focus);"),
    ("void editor_sidebar_open_pane(EditorState *editor, int id)", "editor->SidebarOpenPane(id);"),
    ("void editor_sidebar_close(EditorState *editor, int id)", "editor->CloseSidebar(id);"),
    ("void editor_sidebar_toggle(EditorState *editor, int id, bool focus)", "editor->ToggleSidebar(id, focus);"),
    ("int editor_sidebar_for_pane_buffer(EditorState *editor, int buffer_id)",
     "return editor->SidebarIdForPaneBuffer(buffer_id);"),
    ("bool editor_sidebar_is_open(EditorState *editor, int id)", "return editor->IsSidebarOpen(id);"),
    ("void editor_sidebar_set_on_key(EditorState *editor, int id, int ref)", "editor->SetSidebarOnKey(id, ref);"),
    # keys[i] / descs[i] are one help row each.
    ("void editor_sidebar_set_help(EditorState *editor, int id, const StrList *keys, const StrList *descs)",
     "std::vector<std::pair<std::string, std::string>> rows;\n"
     "    for (size_t i = 0; i < keys->len; i++)\n"
     "        rows.emplace_back(mepc::to_std(keys->items[i]), mepc::to_std(descs->items[i]));\n"
     "    editor->SetSidebarHelp(id, std::move(rows));"),
    ("void editor_sidebar_toggle_help(EditorState *editor, int id)", "editor->ToggleSidebarHelp(id);"),
    ("bool editor_sidebar_help_open(EditorState *editor, int id)", "return editor->SidebarHelpOpen(id);"),
    ("void editor_sidebar_set_on_tab(EditorState *editor, int id, int ref)", "editor->SetSidebarOnTab(id, ref);"),
    ("void editor_sidebar_select_tab(EditorState *editor, int id, int index)",
     "editor->SelectSidebarTab(id, index);"),
    ("int editor_sidebar_active_tab(EditorState *editor, int id)", "return editor->SidebarActiveTab(id);"),
    ("void editor_sidebar_set_on_preview(EditorState *editor, int id, int ref)",
     "editor->SetSidebarOnPreview(id, ref);"),
    ("bool editor_sidebar_popout_active(EditorState *editor)", "return editor->SidebarPopoutActive();"),
    ("int editor_sidebar_popout_id(EditorState *editor)", "return editor->SidebarPopoutId();"),
    ("void editor_sidebar_popout_toggle(EditorState *editor, int id)", "editor->ToggleSidebarPopout(id);"),
    ("void editor_sidebar_popout_open(EditorState *editor, int id)", "editor->OpenSidebarPopoutOnly(id);"),
    ("void editor_sidebar_popout_close(EditorState *editor)", "editor->CloseSidebarPopout();"),
    ("int editor_sidebar_cursor(EditorState *editor)", "return editor->SidebarCursor();"),
    ("int editor_current_buffer_id(EditorState *editor)", "return editor->CurrentBufferId();"),
    ("void editor_sidebar_cursor_widget_id(EditorState *editor, int id, Str *out)",
     "str_set(out, mepc::sv(editor->SidebarCursorWidgetId(id)));"),
    ("int editor_sidebar_focused_id(EditorState *editor)", "return editor->FocusedSidebarId();"),
    ("void editor_sidebar_focus_row(EditorState *editor, int id, int row)", "editor->FocusSidebarRow(id, row);"),
    ("bool editor_sidebars_toggle_all(EditorState *editor)", "return editor->ToggleAllSidebars();"),
    ("bool editor_sidebars_hidden(EditorState *editor)", "return editor->SidebarsHidden();"),
    ("void editor_picker_set_selected(EditorState *editor, int index)", "editor->SetPickerSelected(index);"),
    ("void editor_picker_set_query(EditorState *editor, const char *query)", "editor->SetPickerQuery(query);"),
    ("bool editor_picker_is_open(EditorState *editor)", "return editor->IsPickerOpen();"),
    ("void editor_picker_close_discarding(EditorState *editor)", "editor->ClosePickerDiscardingCallbacks();"),
    ("void editor_picker_set_hint(EditorState *editor, const char *hint, bool replace_standard)",
     "editor->SetPickerHint(hint, replace_standard);"),
    ("void editor_picker_preview_file(EditorState *editor, const char *path, int max_lines, bool visual)",
     "editor->PreviewFile(path, max_lines, visual);"),
    # The highlighted filtered result's data; false when the picker is
    # closed or nothing is selected.
    ("bool editor_picker_selected_data(EditorState *editor, Str *out)",
     "if (!editor->IsPickerOpen()) return false;\n"
     "    const auto &items = editor->PickerFilteredResults();\n"
     "    const int index = editor->PickerSelected();\n"
     "    if (index < 0 || static_cast<size_t>(index) >= items.size()) return false;\n"
     "    str_set(out, mepc::sv(items[static_cast<size_t>(index)].data));\n"
     "    return true;"),
    ("void editor_picker_set_tabs(EditorState *editor, const StrList *tabs, int active)",
     "editor->SetPickerTabs(mepc::to_std(*tabs), active);"),
    ("void editor_lua_get_line(EditorState *editor, int row, Str *out)",
     "str_set(out, mepc::sv(editor->GetLineForLua(row)));"),
    ("void editor_lua_set_line(EditorState *editor, int row, StrView text)",
     "editor->SetLineForLua(row, mepc::to_std(text));"),
    ("void editor_lua_visual_selection(EditorState *editor, Str *out)",
     "str_set(out, mepc::sv(editor->CurrentVisualSelectionText()));"),
    ("void editor_lua_cursor(EditorState *editor, int *row, int *col)", "editor->GetCursorForLua(row, col);"),
    ("void editor_lua_set_cursor(EditorState *editor, int row, int col)", "editor->SetCursorForLua(row, col);"),
    ("void editor_lua_visual_change(EditorState *editor)", "editor->ChangeVisualSelectionForLua();"),
    ("void editor_lua_enter_normal(EditorState *editor)", "editor->EnterNormalForLua();"),
    ("void editor_lua_enter_insert(EditorState *editor)", "editor->EnterInsertForLua();"),
    ("bool editor_lua_is_insert_mode(EditorState *editor)", "return editor->IsInsertModeForLua();"),
    ("bool editor_can_insert_at_text_cursor(EditorState *editor)", "return editor->CanInsertAtTextCursor();"),
    ("void editor_register_lua_command(EditorState *editor, const char *name, int ref)",
     "editor->RegisterLuaCommand(name, ref);"),
    ("void editor_register_which_key_group(EditorState *editor, const char *prefix, const char *label, int icon, "
     "const char *icon_hl)",
     "editor->RegisterWhichKeyGroup(prefix, label, icon, icon_hl);"),
    F("void", "editor_pane_navigate", "const char *dir", "NavigatePaneDirection(dir)"),
    F("void", "editor_pane_focus_top_left", "", "FocusTopLeftPane()"),
    F("void", "editor_pane_resize_active", "const char *dir, float step", "ResizeActivePane(dir, step)"),
    F("void", "editor_pane_set_active_share", "float fraction", "SetActivePaneShare(fraction)"),
    F("int", "editor_active_tab_id", "", "ActiveTabId()"),
    F("int", "editor_active_pane_id", "", "ActivePaneId()"),
    F("bool", "editor_pane_focus_by_id", "int pane_id", "FocusPaneByIdForLua(pane_id)"),
    F("void", "editor_tab_split_bottom", "int buffer_id, float share", "SplitTabBottom(buffer_id, share)"),
    F("void", "editor_tab_split_left", "int buffer_id, float share", "SplitTabLeft(buffer_id, share)"),
    F("void", "editor_tab_split_right", "int buffer_id, float share", "SplitTabRight(buffer_id, share)"),
    F("void", "editor_pane_split_right_path", "const char *path", "SplitPaneRight(path)"),
    F("void", "editor_pane_split_below_path", "const char *path", "SplitPaneBelow(path)"),
    F("void", "editor_tab_new_with_buffer", "int buffer_id", "TabNewWithBuffer(buffer_id)"),
    F("void", "editor_pane_maximize_toggle", "", "TogglePaneMaximize()"),
    F("bool", "editor_pane_is_maximized", "", "IsPaneMaximized()"),
    F("const char *", "editor_current_theme_name", "", "CurrentThemeName()"),
    F("void", "editor_pane_open_buffer_id_in_tab", "int buffer_id", "PaneOpenBufferIdInTab(buffer_id)"),
    F("void", "editor_pane_open_path_in_tab", "const char *path", "PaneOpenBufferInTab(path)"),
    F("void", "editor_pane_next_buffer_tab", "", "PaneNextBufferTab()"),
    F("void", "editor_pane_prev_buffer_tab", "", "PanePrevBufferTab()"),
    F("void", "editor_pane_close_buffer_tab", "", "PaneCloseBufferTab()"),
    F("void", "editor_pane_move_buffer_tab_to_neighbor", "const char *dir", "PaneMoveBufferTabToNeighbor(dir)"),
    F("void", "editor_pane_reorder_buffer_tab", "int delta", "MovePaneBufferTab(delta)"),
    F("void", "editor_pane_swap_direction", "const char *dir", "SwapPaneDirection(dir)"),
    F("void", "editor_layout_apply", "const char *kind", "ApplyLayout(kind)"),
    F("void", "editor_open_scratch_buffer", "", "OpenScratchBuffer()"),
    F("void", "editor_zen_toggle", "", "ToggleZenMode()"),
    F("void", "editor_menubar_toggle", "", "ToggleMenuBar()"),
    F("void", "editor_border_toggle", "", "ToggleBorder()"),
    F("void", "editor_tabbar_set_visible", "bool on", "SetTabBarVisible(on)"),
    F("bool", "editor_tabbar_visible", "", "IsTabBarVisible()"),
    F("void", "editor_statusbar_set_visible", "bool on", "SetStatusBarVisible(on)"),
    F("bool", "editor_statusbar_visible", "", "IsStatusBarVisible()"),
    F("void", "editor_panebar_set_visible", "bool on", "SetPaneBarVisible(on)"),
    F("bool", "editor_panebar_visible", "", "IsPaneBarVisible()"),
    F("void", "editor_menubar_set_visible", "bool on", "SetMenuBarVisible(on)"),
    F("bool", "editor_menubar_visible", "", "IsMenuBarVisible()"),
    F("void", "editor_menubar_set_tap_toggle", "bool on", "SetMenuBarTapToggle(on)"),
    F("bool", "editor_menubar_tap_toggle_enabled", "", "MenuBarTapToggleEnabled()"),
    F("void", "editor_set_statusline_ref", "int ref", "SetStatuslineRef(ref)"),
    F("void", "editor_set_winbar_click_ref", "int ref", "SetWinbarClickRef(ref)"),
    F("void", "editor_buffer_delete_for_lua", "int id, bool force", "BufferDeleteForLua(id, force)"),
    F("void", "editor_buffer_set_drag_resolver", "int id, int ref", "SetBufferDragResolver(id, ref)"),
    F("int", "editor_namespace_create", "const char *name", "CreateNamespace(name)"),
    F("void", "editor_namespace_clear", "int ns", "ClearNamespace(ns)"),
    F("void", "editor_namespace_clear_in_buffer", "int buffer_id, int ns", "ClearNamespaceInBuffer(buffer_id, ns)"),
    F("int", "editor_buffer_create_for_lua", "", "CreateBufferForLua()"),
    F("bool", "editor_buffer_on_screen", "int id", "IsBufferOnScreen(id)"),
    F("void", "editor_buffer_set_on_enter", "int id, int ref", "SetBufferOnEnter(id, ref)"),
    F("void", "editor_buffer_set_on_write", "int id, int ref", "SetBufferOnWrite(id, ref)"),
    F("void", "editor_buffer_set_on_image_toggle", "int id, int ref", "SetBufferOnImageToggle(id, ref)"),
    F("void", "editor_buffer_set_filename_for_lua", "int id, const char *name", "SetBufferFilenameForLua(id, name)"),
    F("void", "editor_buffer_set_hide_line_numbers", "int id, bool on", "SetBufferHideLineNumbers(id, on)"),
    F("void", "editor_buffer_set_footer", "int id, const char *text, const char *hl", "SetBufferFooter(id, text, hl)"),
    F("void", "editor_buffer_set_no_wrap", "int id, bool on", "SetBufferNoWrap(id, on)"),
    F("void", "editor_buffer_set_row_cursor", "int id, bool on", "SetBufferRowCursor(id, on)"),
    F("void", "editor_buffer_set_unlisted", "int id, bool on", "SetBufferUnlisted(id, on)"),
    F("bool", "editor_buffer_modified_for_lua", "int id", "BufferModifiedForLua(id)"),
    F("void", "editor_buffer_switch_for_lua", "int id", "SwitchToBufferForLua(id)"),
    F("int", "editor_buffer_open_beside", "int id, const char *dir", "OpenBufferBeside(id, dir)"),
    ("void editor_buffer_filename_for_lua(EditorState *editor, int id, Str *out)",
     "str_set(out, mepc::sv(editor->BufferFilenameForLua(id)));"),
    F("int", "editor_buffer_count_for_lua", "", "BufferCountForLua()"),
    F("bool", "editor_pane_focus_showing_buffer", "int id", "FocusPaneShowingBuffer(id)"),
    F("bool", "editor_jump_to_buffer", "int id", "JumpToBuffer(id)"),
    F("bool", "editor_reveal_buffer", "int id, bool to_top", "RevealBuffer(id, to_top)"),
    F("int", "editor_buffer_text_cols", "int id", "TextColsForBuffer(id)"),
    F("bool", "editor_buffer_is_live", "int id", "BufferIsLive(id)"),
    F("int", "editor_buffer_workspace_id", "int id", "BufferWorkspaceId(id)"),
    F("int", "editor_buffer_cursor_row", "int id", "CursorRowForBuffer(id)"),
    F("bool", "editor_buffer_save_by_id", "int id, bool force", "SaveBufferById(id, force)"),
    F("bool", "editor_buffer_changed_on_disk", "int id", "BufferChangedOnDisk(id)"),
    F("bool", "editor_buffer_reload_from_disk", "int id, bool force", "ReloadBufferFromDisk(id, force)"),
    F("bool", "editor_spell_ready", "", "SpellReady()"),
    F("bool", "editor_spell_is_bad", "StrView word", "SpellIsBad(mepc::to_std(word))"),
    ("void editor_spell_suggest(EditorState *editor, StrView word, StrList *out)",
     "for (const std::string &s : editor->SpellSuggest(mepc::to_std(word))) strlist_push(out, mepc::sv(s));"),
    F("void", "editor_spell_add_good", "StrView word", "SpellAddGood(mepc::to_std(word))"),
    F("void", "editor_spell_add_wrong", "StrView word", "SpellAddWrong(mepc::to_std(word))"),
    F("int", "editor_spell_fix_visual_selection", "", "FixSpellingInVisualSelection()"),
    F("int", "editor_spell_fix_word_under_cursor", "", "FixSpellingWordUnderCursor()"),
    F("void", "editor_confirm_begin", "const char *msg, bool default_yes, int ref", "BeginConfirm(msg, default_yes, ref)"),
    F("void", "editor_dap_toggle_breakpoint", "", "DapToggleBreakpoint()"),
    F("bool", "editor_termsend_register", "int source, int target", "TermsendRegister(source, target)"),
    F("int", "editor_termsend_target", "int source", "TermsendTarget(source)"),
    F("void", "editor_termsend_unregister", "int source", "TermsendUnregister(source)"),
    F("void", "editor_direnv_set_pending", "bool pending", "SetDirenvPending(pending)"),
    F("void", "editor_file_preview_visual", "int buffer_id, const char *title, const char *path",
      "SetFilePreviewVisual(buffer_id, title, path)"),
    F("void", "editor_file_preview_clear", "", "ClearFilePreview()"),
    F("void", "editor_roam_graph_close", "", "CloseRoamGraphDiscardingCallback()"),
    F("bool", "editor_project_add", "const char *path", "AddProject(path)"),
    F("void", "editor_project_remove", "const char *path", "RemoveProject(path)"),
    F("void", "editor_worktree_dir_override_set", "const char *dir", "SetWorktreeDirOverride(dir)"),
    F("void", "editor_colorize", "", "Colorize()"),
    F("void", "editor_completion_source_ref_set", "int ref", "SetCompletionSourceRef(ref)"),
    F("void", "editor_completion_accept_hook_set", "int ref", "SetCompletionAcceptHookRef(ref)"),
    F("void", "editor_completion_resolve_hook_set", "int ref", "SetCompletionResolveHookRef(ref)"),
    F("void", "editor_inline_suggestion_clear", "", "ClearInlineSuggestion()"),
    F("void", "editor_inline_suggestion_accept_hook_set", "int ref", "SetInlineSuggestionAcceptHookRef(ref)"),
    F("void", "editor_insert_tab_hook_set", "int ref", "SetInsertTabHookRef(ref)"),
    F("void", "editor_directory_open_hook_set", "int ref", "SetDirectoryOpenHookRef(ref)"),
    F("void", "editor_quit_unsaved_hook_set", "int ref", "SetQuitUnsavedHookRef(ref)"),
    F("void", "editor_hints_begin", "", "BeginHints()"),
    F("void", "editor_quick_jump_begin", "", "BeginQuickJump()"),
    F("void", "editor_quick_jump_feed", "const char *text", "QuickJumpFeed(text)"),
    F("bool", "editor_quick_jump_pick", "const char *label", "QuickJumpPick(label)"),
    ("float editor_char_width_px(void)", "return GetCharWidthPx();"),
    F("int", "editor_pres_new_buffer", "const char *path", "NewPresentationBuffer(path)"),
    F("int", "editor_sidebar_create", "const char *title, const char *position, int size, const char *tab_group",
      "CreateSidebar(title, position, size, tab_group)"),
    F("void", "editor_sidebar_set_payload", "int id, SidebarPayload *next", "SetSidebarPayload(id, next)"),
    F("void", "editor_sidebar_set_tabs", "int id, const StrList *tabs, int active",
      "SetSidebarTabs(id, mepc::to_std(*tabs), active)"),
    ("void editor_active_root(const EditorState *editor, Str *out)", "str_set(out, mepc::sv(editor->ActiveRoot()));"),
    F("void", "editor_picker_open", "const char *title, const PickerItemRecordList *items, int on_select, "
      "int on_query_change, int on_key, int on_select_change, bool raw_results",
      "OpenPicker(title, ItemsFromC(items), on_select, on_query_change, on_key, on_select_change, raw_results)"),
    F("void", "editor_picker_set_items", "const PickerItemRecordList *items", "SetPickerItems(ItemsFromC(items))"),
    F("void", "editor_picker_set_preview", "StrView text, const PickerHlSpanList *spans, const char *glyph",
      "SetPickerPreview(mepc::to_std(text), SpansFromC(spans), glyph)"),
    F("void", "editor_hover_show", "const char *title, StrView text, bool sticky, const PickerHlSpanList *spans, "
      "int width, int formatted_width, int reflow_ref",
      "ShowHover(title, mepc::to_std(text), sticky, SpansFromC(spans), width, formatted_width, reflow_ref)"),
    F("void", "editor_sidebar_set_parent_column", "int id, bool on, StrView text, const PickerHlSpanList *spans, "
      "const char *title, int current_row",
      "SetSidebarParentColumn(id, on, mepc::to_std(text), SpansFromC(spans), title, current_row)"),
    F("void", "editor_sidebar_set_popout_preview", "StrView text, const PickerHlSpanList *spans, const char *title, "
      "int current_row",
      "SetSidebarPopoutPreview(mepc::to_std(text), SpansFromC(spans), title, current_row)"),
    F("void", "editor_file_preview_text", "int buffer_id, const char *title, StrView text, const PickerHlSpanList *spans",
      "SetFilePreviewText(buffer_id, title, mepc::to_std(text), SpansFromC(spans))"),
    ("const IntMap *editor_current_buffer_decorations(const EditorState *editor)",
     "return &editor->CurrentBufferDecorations().map;"),
    F("int", "editor_decoration_add", "int ns, const Decoration *decoration", "AddDecoration(ns, *decoration)"),
    F("int", "editor_decoration_add_to_buffer", "int buffer_id, int ns, const Decoration *decoration",
      "AddDecorationToBuffer(buffer_id, ns, *decoration)"),
    # ui_terminal.c: the two terminal actions that touch the registers.
    F("bool", "editor_term_selection_release_by_id", "int buffer_id", "TerminalSelectionRelease(buffer_id)"),
    F("void", "editor_term_paste_by_id", "int buffer_id", "TerminalPasteById(buffer_id)"),
    # ui_sheet.c: the sheet actions that switch the editor's mode.
    F("void", "editor_sheet_commit_edit_by_id", "int buffer_id", "SheetCommitEdit(buffer_id)"),
    F("void", "editor_sheet_begin_edit_at_end_by_id", "int buffer_id",
      "SheetBeginEdit(buffer_id, SheetEditStart::AtEnd)"),
    F("void", "editor_sheet_cursor_from_mouse_by_id", "int buffer_id, int row, int col, bool extend",
      "SheetSetCursorFromMouse(buffer_id, row, col, extend)"),
    # ui_office.c: the Insert panel's prompts (the prompt machinery is still C++).
    F("void", "editor_office_insert_image_prompt", "", "InsertOfficeImagePrompt()"),
    F("void", "editor_office_insert_table_prompt", "", "InsertOfficeTablePrompt()"),
    F("void", "editor_office_insert_math_prompt", "", "InsertOfficeMath()"),
    # ui_pres.c (and later ui files): focus a pane, closing the float first when it is another.
    F("void", "editor_pane_focus", "int pane_id", "FocusPaneById(pane_id)"),
    # ui_imgedit.c: prompts, saving, and the image editor's buffer-level edits.
    ("void editor_prompt_begin_native(EditorState *editor, const char *title, const char *default_text, "
     "EditorPromptCallback on_done)",
     "static_cast<Editor *>(editor)->BeginPromptNative(title, default_text, on_done);"),
    F("void", "editor_save_file", "const char *path", "SaveFile(path)"),
    ("void editor_buffer_filename(const EditorState *editor, int buffer_id, Str *out)",
     "str_set(out, mepc::sv(std::string(editor->GetBuffer(buffer_id).filename)));"),
    F("void", "editor_imgedit_exit", "", "ExitImageEditor()"),
    F("void", "editor_imgedit_undo_by_id", "int buffer_id", "UndoImageEditor(buffer_id)"),
    F("void", "editor_imgedit_redo_by_id", "int buffer_id", "RedoImageEditor(buffer_id)"),
    F("void", "editor_imgedit_add_layer_by_id", "int buffer_id", "ImageEditorAddLayer(buffer_id)"),
    F("void", "editor_imgedit_duplicate_layer_by_id", "int buffer_id", "ImageEditorDuplicateLayer(buffer_id)"),
    F("void", "editor_imgedit_delete_layer_by_id", "int buffer_id", "ImageEditorDeleteLayer(buffer_id)"),
    F("void", "editor_imgedit_move_layer_by_id", "int buffer_id, int delta", "ImageEditorMoveLayer(buffer_id, delta)"),
    F("void", "editor_imgedit_push_undo_by_id", "int buffer_id", "PushUndoImageEditor(buffer_id)"),
    ("void editor_imgedit_mark_modified(EditorState *editor, ImageEditorSession *sess)",
     "static_cast<Editor *>(editor)->ImageEditorMarkModified(*sess);"),
    ("bool editor_imgedit_apply_pixels_by_id(EditorState *editor, int buffer_id, int layer_index, "
     "const unsigned char *pixels, size_t len)",
     "return static_cast<Editor *>(editor)->ImageEditorApplyPixels(buffer_id, layer_index, "
     "std::vector<unsigned char>(pixels, pixels + len));"),
    F("bool", "editor_imgedit_blur_layer_by_id", "int buffer_id, int layer_index, int radius",
      "ImageEditorBlurLayer(buffer_id, layer_index, radius)"),
    ("void editor_imgedit_handle_pointer(EditorState *editor, ImageEditorSession *sess, ImageEditorPointer pointer)",
     "static_cast<Editor *>(editor)->HandleImageEditorPointer(*sess, pointer);"),
    # ui_media.c: the floating viewer's mod1 gestures and the miniplayer's expand button.
    F("int", "editor_youtube_buffer_id", "", "YoutubeBufferId()"),
    F("void", "editor_youtube_toggle", "", "ToggleYoutube()"),
    # ui_orgview.c: the board/chart edits' host, and the roam graph's model (still C++).
    ("void editor_orgview_host(EditorState *editor, EditorOrgHost *out)",
     "*out = static_cast<Editor *>(editor)->OrgViewHost();"),
    ("StrView editor_roam_graph_title(const EditorState *editor)", "return mepc::sv(editor->RoamGraphTitle());"),
    ("void editor_roam_graph_query(const EditorState *editor, Str *out)",
     "str_set(out, mepc::sv(editor->RoamGraphQuery()));"),
    ("size_t editor_roam_graph_node_count(const EditorState *editor)", "return editor->RoamGraphNodes().size();"),
    ("int editor_roam_graph_node_hop(const EditorState *editor, size_t index)",
     "return editor->RoamGraphNodes()[index].hop;"),
    ("StrView editor_roam_graph_node_title(const EditorState *editor, size_t index)",
     "return mepc::sv(editor->RoamGraphNodes()[index].title);"),
    ("StrView editor_roam_graph_node_path(const EditorState *editor, size_t index)",
     "return mepc::sv(editor->RoamGraphNodes()[index].path);"),
    ("size_t editor_roam_graph_edge_count(const EditorState *editor)", "return editor->RoamGraphEdges().size();"),
    ("void editor_roam_graph_edge(const EditorState *editor, size_t index, int *a, int *b)",
     "const RoamGraphEdge &e = editor->RoamGraphEdges()[index];\n"
     "    *a = e.a;\n"
     "    *b = e.b;"),
    # Writes the matching node indices (at most node_count) to out; returns how many.
    ("size_t editor_roam_graph_filtered(const EditorState *editor, int *out)",
     "const std::vector<int> v = editor->RoamGraphFilteredIndices();\n"
     "    for (size_t i = 0; i < v.size(); i++) out[i] = v[i];\n"
     "    return v.size();"),
    # ui_overlays.c: the prompt/confirm/select overlays' and which-key's text (still C++ members).
    ("StrView editor_prompt_title(const EditorState *editor)", "return mepc::sv(editor->PromptTitle());"),
    ("StrView editor_prompt_input(const EditorState *editor)",
     "const std::string_view v = editor->PromptInput();\n"
     "    return StrView{v.data(), v.size()};"),
    ("StrView editor_confirm_message(const EditorState *editor)", "return mepc::sv(editor->ConfirmMessage());"),
    ("StrView editor_select_title(const EditorState *editor)", "return mepc::sv(editor->SelectTitle());"),
    ("size_t editor_select_item_count(const EditorState *editor)", "return editor->SelectItems().size();"),
    ("StrView editor_select_item(const EditorState *editor, size_t index)",
     "return mepc::sv(editor->SelectItems()[index]);"),
    ("void editor_whichkey_title(const EditorState *editor, Str *out)",
     "str_set(out, mepc::sv(\"<Space>\" + Editor::WhichKeySequenceDisplay(editor->WhichKeyPrefix())));"),
    # One row per entry; `icons` holds each icon's UTF-8 (empty for none).
    ("void editor_whichkey_entries(const EditorState *editor, StrList *keys, StrList *labels, StrList *icons, "
     "StrList *icon_hls)",
     "for (const WhichKeyDisplayEntry &e : editor->WhichKeyDisplayEntries()) {\n"
     "        strlist_push(keys, mepc::sv(e.key));\n"
     "        strlist_push(labels, mepc::sv(e.label));\n"
     "        strlist_push(icons, mepc::sv(e.icon != 0 ? Utf8FromCodepoint(e.icon) : std::string()));\n"
     "        strlist_push(icon_hls, mepc::sv(e.icon_hl));\n"
     "    }"),
    # lua_bind_notebook.c: the notebook methods still on the C++ editor (kernel registry, figures).
    F("int", "editor_notebook_cell_at_cursor", "", "NotebookCellAtCursor()"),
    F("void", "editor_notebook_run_cell_at_cursor", "bool advance, bool insert_below",
      "NotebookRunCellAtCursor(advance, insert_below)"),
    F("void", "editor_notebook_set_python", "const char *command", "SetNotebookPython(command)"),
    F("void", "editor_notebook_set_fig_path", "const char *prefix", "SetNotebookFigPath(prefix)"),
    F("void", "editor_notebook_open_figure", "int buffer_id, int cell_index, int out_index",
      "NotebookOpenFigure(buffer_id, cell_index, out_index)"),
    ("void editor_notebook_figure_path(EditorState *editor, int buffer_id, int cell_index, int out_index, Str *out)",
     "str_set(out, mepc::sv(editor->NotebookFigurePath(buffer_id, cell_index, out_index)));"),
    ("void editor_notebook_set_kernels(EditorState *editor, const NbKernelSpec *specs, size_t n)",
     "std::vector<NotebookKernelSpec> v;\n"
     "    for (size_t i = 0; i < n; i++) {\n"
     "        NotebookKernelSpec s;\n"
     "        s.name = mepc::to_std(specs[i].name);\n"
     "        s.display_name = mepc::to_std(specs[i].display_name);\n"
     "        s.language = mepc::to_std(specs[i].language);\n"
     "        s.command = mepc::to_std(specs[i].command);\n"
     "        s.mode = static_cast<NotebookKernelSpec::Mode>(specs[i].mode);\n"
     "        v.push_back(std::move(s));\n"
     "    }\n"
     "    editor->SetNotebookKernels(std::move(v));"),
    ("void editor_notebook_cell_kernel_for(EditorState *editor, int buffer_id, int cell_index, Str *out)",
     "str_set(out, mepc::sv(editor->NotebookCellKernelName(buffer_id, cell_index)));"),
    F("bool", "editor_notebook_set_cell_kernel", "int buffer_id, int cell_index, const char *name",
      "NotebookSetCellKernel(buffer_id, cell_index, name)"),
    ("void editor_notebook_default_kernel_name(const EditorState *editor, int buffer_id, Str *out)",
     "str_set(out, mepc::sv(editor->NotebookDefaultKernelName(buffer_id)));"),
    ("void editor_notebook_cell_language_at_row(EditorState *editor, int buffer_id, int row, Str *out)",
     "str_set(out, mepc::sv(editor->NotebookCellLanguageAtRow(buffer_id, row)));"),
    ("bool editor_notebook_cell_lsp_context(EditorState *editor, int buffer_id, int row, int *first_row, int *end_row, "
     "Str *language)",
     "std::string lang;\n"
     "    if (!editor->NotebookCellLspContext(buffer_id, row, first_row, end_row, &lang)) return false;\n"
     "    str_set(language, mepc::sv(lang));\n"
     "    return true;"),
    # lua_bind_pdf.c: the picker's document preview and the sticky-note LaTeX map (still C++).
    F("void", "editor_pdf_preview_match", "int buffer_id, int index",
      "SetPickerDocPreview(Editor::PickerDocPreview::kPdf, buffer_id, index)"),
    F("void", "editor_pdf_set_note_latex_png", "const char *key, const char *png", "SetPdfNoteLatexPng(key, png)"),
    # agent_rpc_*.c (the agent socket's methods): the editor functions still in C++.
    ("const BufferCore *editor_buffer_core_at(const EditorState *editor, int buffer_id)",
     "return &editor->GetBuffer(buffer_id);"),
    F("int", "editor_buffer_find_or_create", "StrView path", "FindOrCreateBufferForLua(mepc::to_std(path))"),
    # *row/*col: where to insert, then where the insertion ended.
    ("void editor_buffer_insert_text_at(EditorState *editor, int buffer_id, int *row, int *col, StrView text)",
     "const CursorPos end = editor->InsertTextAt(buffer_id, {*row, *col}, mepc::to_std(text));\n"
     "    *row = end.row;\n"
     "    *col = end.col;"),
    F("void", "editor_buffer_set_line_at", "int buffer_id, int row, StrView text",
      "SetLineAt(buffer_id, row, mepc::to_std(text))"),
    F("void", "editor_buffer_replace_lines_at", "int buffer_id, int start_row, int end_row, const StrList *lines",
      "ReplaceLinesAt(buffer_id, start_row, end_row, mepc::to_std(*lines))"),
    F("void", "editor_buffer_set_lines_for_lua", "int buffer_id, StrList *lines", "SetBufferLinesForLua(buffer_id, *lines)"),
    F("void", "editor_file_load", "StrView path", "LoadFile(mepc::to_std(path))"),
    F("bool", "editor_file_save", "StrView path", "SaveFile(mepc::to_std(path))"),
    F("void", "editor_command_run_sv", "StrView command", "RunCommand(mepc::to_std(command))"),
    F("void", "editor_pane_resize_active_sv", "StrView direction, float step",
      "ResizeActivePane(mepc::to_std(direction), step)"),
    F("void", "editor_pane_split_with_buffer_tab",
      "int source_pane_id, int buffer_id, int dest_pane_id, bool horizontal, bool before",
      "SplitPaneWithBufferTab(source_pane_id, buffer_id, dest_pane_id, "
      "horizontal ? SplitDir::Horizontal : SplitDir::Vertical, before)"),
    ("int editor_workspace_resolve_arg(const EditorState *editor, StrView arg)",
     "return editor->ResolveWorkspaceArg(mepc::to_std(arg));"),
    F("bool", "editor_workspace_switch", "int id", "WorkspaceSwitch(id)"),
    F("void", "editor_workspace_create", "StrView name, bool attach_existing",
      "WorkspaceCreate(mepc::to_std(name), attach_existing)"),
    F("void", "editor_workspace_remove", "StrView arg, bool force", "WorkspaceRemove(mepc::to_std(arg), force)"),
    ("int editor_project_resolve_arg(const EditorState *editor, StrView arg)",
     "return editor->ResolveProjectArg(mepc::to_std(arg));"),
    F("bool", "editor_project_switch", "int id", "ProjectSwitch(id)"),
    F("int", "editor_project_load", "StrView root, bool *restored", "ProjectLoad(mepc::to_std(root), restored)"),
    F("bool", "editor_project_close", "int id, bool force", "ProjectClose(id, force)"),
    ("const char *editor_mode_name(int mode, bool replace_mode)",
     "return ModeName(static_cast<Mode>(mode), replace_mode);"),
    F("int", "editor_imgedit_new_buffer", "int width, int height, RgbaColor fill",
      "NewImageEditorBuffer(width, height, fill)"),
    F("bool", "editor_imgedit_export_png_by_id", "int buffer_id, StrView path",
      "ImageEditorExportPng(buffer_id, mepc::to_std(path))"),
    # Registers in the C++ map's own iteration order (state.dump's order).
    ("size_t editor_register_count(const EditorState *editor)", "return editor->Registers().size();"),
    ("const Register *editor_register_at(const EditorState *editor, size_t index, char *name)",
     "const auto it = std::next(editor->Registers().begin(), static_cast<std::ptrdiff_t>(index));\n"
     "    *name = it->first;\n"
     "    return &it->second;"),
    ("void editor_search_state(const EditorState *editor, Str *query, Str *last_query, CursorPos *anchor, "
     "StrList *history)",
     "str_set(query, mepc::sv(editor->SearchQuery()));\n"
     "    str_set(last_query, mepc::sv(editor->LastSearch()));\n"
     "    *anchor = editor->SearchAnchor();\n"
     "    for (const std::string &entry : editor->SearchHistory()) strlist_push(history, mepc::sv(entry));"),
    ("void editor_picker_strings(const EditorState *editor, Str *title, Str *hint, Str *query, Str *preview_text, "
     "Str *preview_glyph, StrList *tabs)",
     "str_set(title, mepc::sv(editor->PickerTitle()));\n"
     "    str_set(hint, mepc::sv(editor->PickerHint()));\n"
     "    str_set(query, StrView{editor->PickerQuery().data(), editor->PickerQuery().size()});\n"
     "    str_set(preview_text, mepc::sv(editor->PickerPreview()));\n"
     "    str_set(preview_glyph, mepc::sv(editor->PickerPreviewGlyph()));\n"
     "    for (const std::string &tab : editor->PickerTabs()) strlist_push(tabs, mepc::sv(tab));"),
    # cmdline: the command line's completions; otherwise the picker's filtered results.
    ("size_t editor_picker_items_count(const EditorState *editor, bool cmdline)",
     "return (cmdline ? editor->CmdlineCompletionItems() : editor->PickerFilteredResults()).size();"),
    ("void editor_picker_item(const EditorState *editor, bool cmdline, size_t index, Str *display, Str *data, Str *key)",
     "const PickerItem &item = (cmdline ? editor->CmdlineCompletionItems() : editor->PickerFilteredResults())[index];\n"
     "    str_set(display, mepc::sv(item.display));\n"
     "    str_set(data, mepc::sv(item.data));\n"
     "    str_set(key, mepc::sv(item.key));"),
    ("const PickerHlSpan *editor_picker_item_spans(const EditorState *editor, bool cmdline, size_t index, size_t *count)",
     "const PickerItem &item = (cmdline ? editor->CmdlineCompletionItems() : editor->PickerFilteredResults())[index];\n"
     "    *count = item.spans.size();\n"
     "    return item.spans.data();"),
    ("const PickerHlSpan *editor_picker_preview_spans(const EditorState *editor, size_t *count)",
     "*count = editor->PickerPreviewSpans().size();\n"
     "    return editor->PickerPreviewSpans().data();"),
    # ui_overlays.c: the read-only preview float, the file preview floats (views, valid until the
    # preview changes; kind 0 none, 1 text, 2 image), the picker's document preview (kind 0 none,
    # 1 PDF, 2 HTML) and the settings popup's mouse.
    ("void editor_preview_texts(const EditorState *editor, StrView *title, StrView *text, StrView *action_hint)",
     "*title = mepc::sv(editor->PreviewTitle());\n"
     "    *text = mepc::sv(editor->PreviewText());\n"
     "    *action_hint = mepc::sv(editor->PreviewActionHint());"),
    F("void", "editor_file_preview_tick", "", "TickFilePreview()"),
    ("int editor_file_preview_view(const EditorState *editor, bool picker, int *anchor_buffer, StrView *title, "
     "StrView *text, StrView *pending_path, StrView *info, const PickerHlSpan **spans, size_t *span_count, "
     "const unsigned char **rgba, size_t *rgba_len, int *w, int *h, unsigned *generation)",
     "const Editor::FilePreview &fp = picker ? editor->GetPickerFilePreview() : editor->GetFilePreview();\n"
     "    *anchor_buffer = fp.anchor_buffer;\n"
     "    *title = mepc::sv(fp.title);\n"
     "    *text = mepc::sv(fp.text);\n"
     "    *pending_path = mepc::sv(fp.pending_path);\n"
     "    *info = mepc::sv(fp.info);\n"
     "    *spans = fp.spans.data();\n"
     "    *span_count = fp.spans.size();\n"
     "    *rgba = fp.rgba.data();\n"
     "    *rgba_len = fp.rgba.size();\n"
     "    *w = fp.w;\n"
     "    *h = fp.h;\n"
     "    *generation = fp.generation;\n"
     "    return static_cast<int>(fp.kind);"),
    ("int editor_picker_doc_preview(const EditorState *editor, int *buffer_id, int *pane_id, int *index)",
     "const Editor::PickerDocPreview &dp = editor->GetPickerDocPreview();\n"
     "    *buffer_id = dp.buffer_id;\n"
     "    *pane_id = dp.pane_id;\n"
     "    *index = dp.index;\n"
     "    return static_cast<int>(dp.kind);"),
    F("void", "editor_org_settings_select_ui", "int index, bool begin_edit", "OrgSettingsSelect(index, begin_edit)"),
    F("void", "editor_org_settings_list_choose_ui", "int choice_index", "OrgSettingsListChoose(choice_index)"),
    # `ranges` holds `count` (start, length) pairs.
    ("void editor_org_settings_set_wide_lines(EditorState *editor, const size_t *ranges, size_t count)",
     "std::vector<std::pair<size_t, size_t>> lines;\n"
     "    lines.reserve(count);\n"
     "    for (size_t i = 0; i < count; i++) lines.emplace_back(ranges[2 * i], ranges[2 * i + 1]);\n"
     "    editor->SetOrgSettingsWideLines(std::move(lines));"),
    ("void editor_completion_item(const EditorState *editor, size_t index, Str *text, Str *kind, Str *detail, Str *doc)",
     "const CompletionCandidate &item = editor->CompletionItems()[index];\n"
     "    str_set(text, mepc::sv(item.text));\n"
     "    str_set(kind, mepc::sv(item.kind));\n"
     "    str_set(detail, mepc::sv(item.detail));\n"
     "    str_set(doc, mepc::sv(item.doc));"),
    # lua_bind_org.c: the Org/Markdown editor calls still in C++.
    F("void", "editor_lua_replace_lines", "int start_row, int end_row, const StrList *lines",
      "ReplaceLinesForLua(start_row, end_row, mepc::to_std(*lines))"),
    # Calls add(ctx, name, is_dir) per entry of Editor::ListDirectory.
    ("void editor_list_directory(const EditorState *editor, StrView dir, void (*add)(void *ctx, StrView name, "
     "bool is_dir), void *ctx)",
     "for (const Editor::DirEntry &e : editor->ListDirectory(mepc::to_std(dir))) add(ctx, mepc::sv(e.name), e.is_dir);"),
    F("void", "editor_org_table_auto_align", "", "OrgTableAutoAlign()"),
    F("bool", "editor_org_conceal_toggle", "", "ToggleOrgConceal()"),
    F("bool", "editor_org_plain_toggle", "", "ToggleOrgPlainPane()"),
    ("bool editor_org_plain_active_pane(const EditorState *editor)", "return editor->OrgPlainActivePane();"),
    F("bool", "editor_org_table_wrap_toggle", "", "ToggleOrgTableWrap()"),
    F("void", "editor_org_table_wrap_scan", "bool force", "OrgTableWrapScan(force)"),
    F("bool", "editor_org_table_wrap_stale", "", "OrgTableWrapStale()"),
    F("void", "editor_md_toggle_checkbox", "", "MdToggleCheckbox()"),
    F("void", "editor_md_compute_folds", "", "MdComputeFolds()"),
    F("void", "editor_md_table_align", "", "MdTableAlign()"),
    F("void", "editor_md_table_insert_row", "", "MdTableInsertRow()"),
    F("void", "editor_md_table_insert_col", "", "MdTableInsertCol()"),
    F("void", "editor_md_conceal", "int ns", "MdConceal(ns)"),
    F("void", "editor_org_highlight_emphasis", "int ns", "OrgHighlightEmphasis(ns)"),
    F("void", "editor_org_link_scan", "int ns", "OrgLinkScan(ns)"),
    # rows: 0-based; false when a full rescan is needed.
    ("bool editor_org_rescan_rows(EditorState *editor, int link_ns, int emphasis_ns, const int *rows, size_t n)",
     "const std::vector<int> v(rows, rows + n);\n"
     "    return editor->OrgLinkScan(link_ns, &v) && editor->OrgHighlightEmphasis(emphasis_ns, &v);"),
    F("bool", "editor_org_block_settings_open", "", "OpenOrgBlockSettingsAtCursor()"),
    # delta: Editor::OrgLatexScanDelta(cursor_row, variant), else OrgLatexScanFragments. Appended to *out.
    ("void editor_org_latex_fragments(EditorState *editor, bool delta, int cursor_row, StrView variant, "
     "OrgDocLatexFragments *out)",
     "auto push = [](auto *a, auto v) {\n"
     "        a->items = static_cast<decltype(a->items)>(array_grow_(a->items, &a->cap, a->len + 1, sizeof *a->items));\n"
     "        a->items[a->len++] = v;\n"
     "    };\n"
     "    const OrgLatexFragments f = delta ? editor->OrgLatexScanDelta(cursor_row, mepc::to_std(variant))\n"
     "                                  : editor->OrgLatexScanFragments();\n"
     "    for (const OrgLatexBlockFragment &b : f.blocks) {\n"
     "        OrgDocLatexBlock c{b.start_row, b.end_row, str_from(mepc::sv(b.body))};\n"
     "        push(&out->blocks, c);\n"
     "    }\n"
     "    for (const OrgLatexInlineFragment &s : f.inlines) {\n"
     "        OrgDocLatexInline c{};\n"
     "        c.body = str_from(mepc::sv(s.body));\n"
     "        for (const OrgLatexInlinePart &part : s.parts) push(&c.parts, part);\n"
     "        push(&out->inlines, c);\n"
     "    }"),
    ("void editor_org_buffer_literal_spans(const EditorState *editor, OrgLiteralSpanArray *out)",
     "auto push = [](auto *a, auto v) {\n"
     "        a->items = static_cast<decltype(a->items)>(array_grow_(a->items, &a->cap, a->len + 1, sizeof *a->items));\n"
     "        a->items[a->len++] = v;\n"
     "    };\n"
     "    for (const OrgLiteralSpan &span : editor->BufferLiteralSpans()) push(out, span);"),
    F("void", "editor_org_image_scan_current", "", "OrgImageScan()"),
    ("void editor_org_doc_dir_current(const EditorState *editor, Str *out)",
     "str_set(out, mepc::sv(editor->OrgDocumentDir()));"),
    ("void editor_org_doc_base_current(const EditorState *editor, Str *out)",
     "str_set(out, mepc::sv(editor->OrgDocumentBase()));"),
    ("void editor_org_resolve_path_current(const EditorState *editor, StrView path, Str *out)",
     "str_set(out, mepc::sv(editor->OrgResolvePath(mepc::to_std(path))));"),
    # Node i is ids/titles/paths[i] with hops[i]; edge i joins nodes edges[2i] and edges[2i+1] (0-based).
    ("void editor_roam_graph_open(EditorState *editor, const char *title, const StrList *ids, const StrList *titles, "
     "const StrList *paths, const int *hops, const int *edges, size_t n_edges, int on_select)",
     "std::vector<RoamGraphNode> nodes(ids->len);\n"
     "    for (size_t i = 0; i < ids->len; i++) {\n"
     "        nodes[i].id = mepc::to_std(ids->items[i]);\n"
     "        nodes[i].title = mepc::to_std(titles->items[i]);\n"
     "        nodes[i].path = mepc::to_std(paths->items[i]);\n"
     "        nodes[i].hop = hops[i];\n"
     "    }\n"
     "    std::vector<RoamGraphEdge> list(n_edges);\n"
     "    for (size_t i = 0; i < n_edges; i++) {\n"
     "        list[i].a = edges[2 * i];\n"
     "        list[i].b = edges[2 * i + 1];\n"
     "    }\n"
     "    editor->OpenRoamGraph(title, std::move(nodes), std::move(list), on_select);"),
    F("void", "editor_open_file_to_right", "const char *path, int keep_buffer", "OpenFileToRight(path, keep_buffer)"),
    # lua_bind_fs.c / lua_bind_ref.c / lua_bind_prompt.c (still C++ in the editor).
    # Calls add(ctx, name, is_dir, mtime) per entry of Editor::ListDirectory (mtime as DirEntry has it).
    ("void editor_list_directory_entries(const EditorState *editor, StrView dir, void (*add)(void *ctx, StrView name, "
     "bool is_dir, double mtime), void *ctx)",
     "for (const Editor::DirEntry &e : editor->ListDirectory(mepc::to_std(dir))) add(ctx, mepc::sv(e.name), e.is_dir, "
     "e.mtime);"),
    F("void", "editor_retarget_buffers_for_renamed_path", "const char *from, const char *to",
      "RetargetBuffersForRenamedPath(from, to)"),
    F("void", "editor_close_buffers_for_removed_path", "const char *path", "CloseBuffersForRemovedPath(path)"),
    # False for a dead buffer, a terminal or an unnamed one; else *out = ResolveBufferPath of its filename.
    ("bool editor_buffer_resolved_filename(EditorState *editor, int id, Str *out)",
     "if (!editor->BufferIsLive(id) || editor->GetTerminal(id)) return false;\n"
     "    const Buffer &buffer = editor->GetBuffer(id);\n"
     "    if (buffer.filename.empty()) return false;\n"
     "    str_set(out, mepc::sv(editor->ResolveBufferPath(buffer, buffer.filename)));\n"
     "    return true;"),
    ("void editor_prompt_begin(EditorState *editor, const char *title, const char *default_text, int on_done_ref, "
     "bool masked)",
     "editor->BeginPrompt(title, default_text, on_done_ref, masked);"),
    ("void editor_select_begin(EditorState *editor, const char *title, const StrList *items, int on_done_ref, "
     "int on_key_ref)",
     "editor->BeginSelect(title, mepc::to_std(*items), on_done_ref, on_key_ref);"),
    F("void", "editor_lua_add_latex_inline_span",
      "int row, int col_start, int col_end, StrView path, int first_row, int last_row, size_t identity",
      "AddOrgLatexInlineSpan(row, col_start, col_end, mepc::to_std(path), first_row, last_row, identity)"),
    F("void", "editor_lua_clear_latex_inline_spans", "", "ClearOrgLatexInlineSpans()"),
    # lua_bind_lines.c / lua_bind_keymap.c / lua_bind_panels.c / lua_bind_runtime.c (still C++ in the editor).
    # -1 without a Visual selection, else 0 char / 1 line / 2 block; out[4] = start row/col, end row/col (0-based;
    # a block's columns are its left/right edge, right = left in to-end-of-line mode).
    ("int editor_lua_visual_range(const EditorState *editor, int *out)",
     "if (!editor->HasVisualSelection()) return -1;\n"
     "    if (editor->IsVisualBlock()) {\n"
     "        int top, bottom, left, right;\n"
     "        editor->VisualBlockRange(top, bottom, left, right);\n"
     "        out[0] = top;\n"
     "        out[1] = left;\n"
     "        out[2] = bottom;\n"
     "        out[3] = right < 0 ? left : right;\n"
     "        return 2;\n"
     "    }\n"
     "    CursorPos start, end;\n"
     "    editor->VisualRange(start, end);\n"
     "    out[0] = start.row;\n"
     "    out[1] = start.col;\n"
     "    out[2] = end.row;\n"
     "    out[3] = end.col;\n"
     "    return editor->CurrentMode() == Mode::VisualLine ? 1 : 0;"),
    F("void", "editor_lua_insert_text", "StrView text", "InsertTextForLua(mepc::to_std(text))"),
    ("void editor_clipboard_read(EditorState *editor, Str *out)",
     "str_set(out, mepc::sv(editor->SystemClipboardRead()));"),
    F("void", "editor_clipboard_write", "StrView text", "SystemClipboardWrite(mepc::to_std(text))"),
    F("void", "editor_lua_map", "bool visual, const char *key, int ref, const char *description",
      "RegisterLuaMapping(visual ? Mode::Visual : Mode::Normal, key, ref, description)"),
    # Per mep.map() binding with a description: modes->ptr[i] is its mode character.
    ("void editor_mapping_descriptions(const EditorState *editor, Str *modes, StrList *keys, StrList *descriptions)",
     "for (const Editor::MappingDescription &d : editor->AllMappingDescriptions()) {\n"
     "        str_push(modes, d.mode);\n"
     "        strlist_push(keys, mepc::sv(d.key));\n"
     "        strlist_push(descriptions, mepc::sv(d.description));\n"
     "    }"),
    # Per mep.leader_map() binding: its sequence as displayed (WhichKeySequenceDisplay) and description.
    ("void editor_leader_bindings(const EditorState *editor, StrList *sequences, StrList *descriptions)",
     "for (const WhichKeyBinding &b : editor->AllWhichKeyBindings()) {\n"
     "        strlist_push(sequences, mepc::sv(Editor::WhichKeySequenceDisplay(b.sequence)));\n"
     "        strlist_push(descriptions, mepc::sv(b.description));\n"
     "    }"),
    F("void", "editor_register_which_key", "const char *sequence, const char *description, int ref, int icon, "
      "const char *icon_hl", "RegisterWhichKey(sequence, description, ref, icon, icon_hl)"),
    F("void", "editor_load_file_sv", "StrView path", "LoadFile(mepc::to_std(path))"),
    F("void", "editor_request_pane_pick", "StrView path", "RequestPanePick(mepc::to_std(path))"),
    # The int lists below call add(ctx, value) per element, in order.
    ("void editor_dap_breakpoint_lines(const EditorState *editor, const char *filename, "
     "void (*add)(void *ctx, int value), void *ctx)",
     "for (int line : editor->DapBreakpointLines(filename)) add(ctx, line);"),
    ("void editor_termsend_candidates(const EditorState *editor, void (*add)(void *ctx, int value), void *ctx)",
     "for (int id : editor->TermsendCandidates()) add(ctx, id);"),
    ("void editor_pane_buffers_in_active_tab(const EditorState *editor, void (*add)(void *ctx, int value), void *ctx)",
     "for (int id : editor->PaneBuffersInActiveTab()) add(ctx, id);"),
    F("void", "editor_active_todo_clear", "", "ClearActiveTodo()"),
    F("void", "editor_active_todo_set", "StrView text, long long start", "SetActiveTodo(mepc::to_std(text), start)"),
    F("int", "editor_svg_toggle_view", "", "SvgToggleView()"),
    ("void editor_completion_keyword_triggers_set(EditorState *editor, const char *filetype, const StrList *words)",
     "editor->SetCompletionKeywordTriggers(filetype, mepc::to_std(*words));"),
    F("void", "editor_lua_set_buffer_lines", "int buffer_id, StrList *lines, bool reset_undo",
      "SetBufferLinesForLua(buffer_id, *lines, reset_undo)"),
    # *kind = Editor::FilePreviewKind(path); returns the file's size (0 for "dir"/"missing" or when unreadable).
    ("long long editor_lua_file_preview_kind(const char *path, Str *kind)",
     "const std::string k = Editor::FilePreviewKind(path);\n"
     "    str_set(kind, mepc::sv(k));\n"
     "    std::error_code ec;\n"
     "    const std::uintmax_t size = k == \"dir\" || k == \"missing\" ? 0 : std::filesystem::file_size(path, ec);\n"
     "    return ec ? 0 : static_cast<long long>(size);"),
    ("bool editor_read_lines_for_path(const EditorState *editor, const char *path, int max_lines, StrList *out)",
     "std::vector<std::string> lines;\n"
     "    if (!editor->ReadLinesForPath(path, max_lines, &lines)) return false;\n"
     "    for (const std::string &line : lines) strlist_push(out, mepc::sv(line));\n"
     "    return true;"),
    ("bool editor_read_disk_lines(const EditorState *editor, const char *path, StrList *out)",
     "std::vector<std::string> lines;\n"
     "    if (!editor->ReadDiskLines(path, &lines)) return false;\n"
     "    for (const std::string &line : lines) strlist_push(out, mepc::sv(line));\n"
     "    return true;"),
    ("void editor_buffer_label_for_lua(const EditorState *editor, int id, Str *out)",
     "str_set(out, mepc::sv(editor->BufferLabelForLua(id)));"),
    ("bool editor_buffer_in_active_workspace(const EditorState *editor, int id)",
     "return editor->BufferInActiveWorkspace(id);"),
    ("void editor_lua_command_names(const EditorState *editor, StrList *out)",
     "for (const std::string &name : editor->LuaCommandNames()) strlist_push(out, mepc::sv(name));"),
    ("void editor_list_projects(const EditorState *editor, StrList *out)",
     "for (const std::string &path : editor->ListProjects()) strlist_push(out, mepc::sv(path));"),
    # Calls add(ctx, ...) per row of Editor::BuildFileTreeRows, in order.
    ("void editor_file_tree_rows(const EditorState *editor, const char *root, const StrList *expanded, bool show_hidden, "
     "const StrList *ignored, void (*add)(void *ctx, StrView path, StrView name, bool is_dir, int depth, bool expanded), "
     "void *ctx)",
     "for (const Editor::FileTreeRow &row :\n"
     "         editor->BuildFileTreeRows(root, mepc::to_std(*expanded), show_hidden, mepc::to_std(*ignored)))\n"
     "        add(ctx, mepc::sv(row.full_path), mepc::sv(row.name), row.is_dir, row.depth, row.expanded);"),
    ("void editor_project_readme_path(const EditorState *editor, const char *dir, Str *out)",
     "str_set(out, mepc::sv(editor->ProjectReadmePath(dir)));"),
    ("void editor_url_under_cursor(const EditorState *editor, Str *out)",
     "str_set(out, mepc::sv(editor->UrlUnderCursor()));"),
    ("void editor_list_urls(const EditorState *editor, StrList *out)",
     "for (const std::string &url : editor->ListUrls()) strlist_push(out, mepc::sv(url));"),
    ("bool editor_lsp_word_at_cursor(const EditorState *editor, Str *out)",
     "const std::pair<bool, std::string> r = editor->LspWordAtCursor();\n"
     "    if (!r.first) return false;\n"
     "    str_set(out, mepc::sv(r.second));\n"
     "    return true;"),
    F("void", "editor_lsp_apply_text_edit", "int start_line, int start_char, int end_line, int end_char, "
      "const char *new_text", "LspApplyTextEdit(start_line, start_char, end_line, end_char, new_text)"),
    # Edit i: ranges[4i..4i+3] its start line/char and end line/char, texts->items[i] its new text.
    ("void editor_lsp_apply_edits_current_buffer(EditorState *editor, const int *ranges, const StrList *texts)",
     "std::vector<Editor::LspTextEdit> edits(texts->len);\n"
     "    for (size_t i = 0; i < texts->len; i++) {\n"
     "        edits[i].start_line = ranges[4 * i];\n"
     "        edits[i].start_char = ranges[4 * i + 1];\n"
     "        edits[i].end_line = ranges[4 * i + 2];\n"
     "        edits[i].end_char = ranges[4 * i + 3];\n"
     "        edits[i].new_text = mepc::to_std(texts->items[i]);\n"
     "    }\n"
     "    editor->LspApplyEditsCurrentBuffer(std::move(edits));"),
    ("void editor_lsp_diag_wrap(const char *text, int width, StrList *out)",
     "for (const std::string &line : LspDiagWrap(text, width)) strlist_push(out, mepc::sv(line));"),
    ("void editor_lsp_filetype(const char *name, Str *out)", "str_set(out, mepc::sv(LspFiletype(name)));"),
    ("void editor_lsp_abspath(const char *name, Str *out)", "str_set(out, mepc::sv(LspAbspath(name)));"),
    ("void editor_icon_for_filename(const char *name, Str *out)", "str_set(out, mepc::sv(IconForFilename(name)));"),
    # mep's Settings panel on `rows` (taken, left empty) -- Editor::BeginSettingsPanel.
    ("void editor_settings_begin_panel(EditorState *editor, EditorSettingRowList *rows, StrView title, int on_change_ref)",
     "editor_org_settings_begin_panel(editor, Editor::OrgSettingsHost(), rows, title, on_change_ref);"),
    F("void", "editor_inline_suggestion_set", "StrView text, int row, int col",
      "SetInlineSuggestion(mepc::to_std(text), row, col)"),
    ("StrView editor_inline_suggestion_text(const EditorState *editor)",
     "return mepc::sv(editor->InlineSuggestionText());"),
    ("bool editor_inline_suggestion_visible(const EditorState *editor)", "return editor->InlineSuggestionVisible();"),
    F("int", "editor_inline_suggestion_accept_partial", "bool whole_line", "AcceptInlineSuggestionPartial(whole_line)"),
    F("bool", "editor_inline_suggestion_accept", "", "AcceptInlineSuggestion()"),
    ("void editor_unsaved_buffers(const EditorState *editor, void (*add)(void *ctx, int id, StrView name), void *ctx)",
     "for (const std::pair<int, std::string> &b : editor->UnsavedBufferList()) add(ctx, b.first, mepc::sv(b.second));"),
    ("int editor_reload_changed_buffers_under(EditorState *editor, const char *root, StrList *conflicts)",
     "std::vector<std::string> list;\n"
     "    const int reloaded = editor->ReloadChangedBuffersUnder(root, &list);\n"
     "    for (const std::string &name : list) strlist_push(conflicts, mepc::sv(name));\n"
     "    return reloaded;"),
    # False when quick jump is not active; else calls add(ctx, ...) per match, in order.
    ("bool editor_quick_jump_matches(const EditorState *editor, void (*add)(void *ctx, int pane_id, int row, int col, "
     "const char *label), void *ctx)",
     "if (!editor->IsQuickJumpActive()) return false;\n"
     "    for (const QuickJumpMatch &m : editor->QuickJumpMatches()) add(ctx, m.pane_id, m.row, m.col, m.label.c_str());\n"
     "    return true;"),
    # ms[4] = work, hooks, draw, swap.
    ("void editor_last_frame_stats(const EditorState *editor, double *ms, unsigned long *frames)",
     "const Editor::FrameStats &s = editor->LastFrameStats();\n"
     "    ms[0] = s.work_ms;\n"
     "    ms[1] = s.hooks_ms;\n"
     "    ms[2] = s.draw_ms;\n"
     "    ms[3] = s.swap_ms;\n"
     "    *frames = s.frames;"),
    ("float editor_font_size_px(void)", "return GetFontSizePx();"),
    ("void editor_set_font_size_px(float px)", "SetFontSizePx(px);"),
    ("bool editor_math_render_fast_png(const char *body, float px, const char *path)",
     "return MathRenderFastPng(body, px, path);"),
    # ui_popups.c: the completion detail panel's resolve hook, the hover popup's text (views, valid
    # until the hover changes), per-row spans, focused-row budget and Lua reflow.
    ("bool editor_completion_resolve_info(const EditorState *editor, StrView text, Str *detail, Str *doc)",
     "std::string d, o;\n"
     "    if (!editor->CompletionResolveInfo(mepc::to_std(text), &d, &o)) return false;\n"
     "    str_set(detail, mepc::sv(d));\n"
     "    str_set(doc, mepc::sv(o));\n"
     "    return true;"),
    ("void editor_hover_texts(const EditorState *editor, StrView *title, StrView *text)",
     "*title = mepc::sv(editor->HoverTitle());\n"
     "    *text = mepc::sv(editor->HoverText());"),
    ("const PickerHlSpan *editor_hover_line_spans(const EditorState *editor, int row, size_t *count)",
     "const std::vector<PickerHlSpan> &spans = editor->HoverLineSpans(row);\n"
     "    *count = spans.size();\n"
     "    return spans.data();"),
    F("void", "editor_hover_set_visible_rows", "int rows", "SetHoverVisibleRows(rows)"),
    ("void editor_hover_reflow(EditorState *editor, int columns)",
     "if (editor->Lua()) editor->Lua()->CallRefWithInt(editor->HoverReflowRef(), columns);"),
)

NOTICE = "// Generated by tools/gen_editor_bridge.py.\n"


def header():
    declarations = "\n".join(signature + ";" for signature, _ in FUNCTIONS)
    return NOTICE + """#ifndef MEP_EDITOR_BRIDGE_H
#define MEP_EDITOR_BRIDGE_H

#include "editor_callbacks.h"
#include "editor_decoration.h"
#include "editor_imgedit.h"
#include "editor_normal.h"
#include "editor_notebook.h"
#include "editor_org.h"
#include "editor_orgview.h"
#include "editor_picker.h"
#include "editor_register.h"
#include "editor_sidebar.h"
#include "editor_state.h"

#ifdef __cplusplus
extern "C" {
#endif

// editor_new owns the full editor and returns its C base.
// Pass the returned pointer to editor_free when finished.
""" + declarations + """

#ifdef __cplusplus
}
#endif

#endif
"""


def implementation():
    preamble = """#include "editor_bridge.h"
#include "editor.h"

#include <filesystem>
#include <type_traits>

static_assert(std::is_standard_layout_v<EditorState>);
static_assert(sizeof(EditorMode) == sizeof(int));

float GetCharWidthPx();  // ui_text.cpp (the tests define their own)
float GetFontSizePx();  // main.cpp (likewise)
void SetFontSizePx(float px);
bool MathRenderFastPng(const std::string &body, float px, const std::string &path);

static std::vector<PickerHlSpan> SpansFromC(const PickerHlSpanList *list) {
    std::vector<PickerHlSpan> spans;
    if (!list) return spans;
    spans.reserve(list->len);
    for (size_t i = 0; i < list->len; i++) spans.push_back(list->items[i]);
    return spans;
}

static std::vector<PickerItem> ItemsFromC(const PickerItemRecordList *list) {
    std::vector<PickerItem> items;
    items.reserve(list->len);
    for (size_t i = 0; i < list->len; i++) {
        const PickerItemRecord &record = list->items[i];
        PickerItem item;
        item.display = mepc::to_std(record.display);
        item.data = mepc::to_std(record.data);
        item.key = mepc::to_std(record.key);
        item.spans = SpansFromC(&record.spans);
        items.push_back(std::move(item));
    }
    return items;
}
"""
    definitions = []
    for signature, body in FUNCTIONS:
        if "editor->" in body:
            editor_type = "const Editor" if "const EditorState *" in signature else "Editor"
            body = body.replace("editor->", f"static_cast<{editor_type} *>(editor)->")
        definitions.append(f'{signature} {{\n    {body}\n}}')
    return NOTICE + preamble + "\n" + "\n\n".join(definitions) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    source = Path(__file__).resolve().parents[1] / "src"
    for name, text in (("editor_bridge.h", header()), ("editor_bridge.cpp", implementation())):
        path = source / name
        if args.check:
            if not path.is_file() or path.read_text() != text:
                parser.exit(1, f"{path} needs regeneration\n")
        else:
            path.write_text(text)


if __name__ == "__main__":
    main()
