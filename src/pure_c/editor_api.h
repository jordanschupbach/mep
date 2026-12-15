#ifndef MEP_PURE_C_EDITOR_API_H
#define MEP_PURE_C_EDITOR_API_H

// The pure-C core's editor API (plans/PURE_C_SPRINT_PLAN.md S3): one C
// function per method of the C++ `class Editor` (src/editor.h), generated
// by a one-off script and then owned by hand. Each prototype is preceded by
// the C++ declaration it replaces and, in brackets, where that method's body
// lives in the C++ core.
//
// Mapping rules (apply them the same way when adding a function):
//   - Editor::FooBar(...)  ->  ed_foo_bar(EditorState *e, ...); static
//     methods take no `e`. Constness of `this` is dropped.
//   - std::string / std::string_view / const std::string & parameter -> StrView
//   - std::string * or non-const std::string & parameter              -> Str *
//   - returns: std::string -> Str (caller owns, str_free), const std::string &
//     -> StrView (borrowed), std::string_view -> StrView
//   - std::vector<T> parameter -> const TList * (TList: EdIntList, StrList,
//     PickerHlSpanList, PickerItemRecordList, ...); std::vector<T> * or
//     non-const & -> TList *; returned by value -> TList (caller owns);
//     returned by const & -> const TList * (borrowed)
//   - T & -> T *, const T & -> const T *; Buffer -> BufferCore; Mode -> EditorMode
//   - C++ default arguments are listed after the prototype as `defaults:`;
//     C callers pass them explicitly.
//   - Types the rules above did not cover were settled by hand (W1a):
//     std::optional<T> param -> bool has_x, T x; returned -> bool return +
//     T *out; std::pair<bool, std::string> returned -> bool + Str *out;
//     std::pair<A, B> otherwise -> EdIntPair / EdSizePair / EdStrPair /
//     EdIntStrPair (lists: ...List), or two out-params; std::span<const T>
//     -> const TList * of the backing list; std::function -> the matching
//     C callback struct (ownership of its ctx transfers) or fn + ctx;
//     std::unique_ptr<T> returned -> T * (caller owns);
//     mep_cxx::OwnedPtr<T> & -> T **; std::map<std::string, int> -> StrMap
//     of int; std::set<int> -> sorted unique EdIntList; nested C++ types ->
//     their C names (editor_core_types.h's table). A parameter named `e`
//     in C++ is `e_` here (`e` is the editor).
//   - A by-value C struct parameter that owned memory in C++ (Model3DScene,
//     NotifyOptions, ...) is taken over by the callee unless noted.

#ifdef __cplusplus
#error "pure_c/editor_api.h is C only"
#endif

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
// The C types of the signatures: editor_core_types.h (through
// editor_state.h) defines the editor's own (EdIntList, PickerItemList,
// SidebarInstanceList, ...) and lists the C++ -> C type names; the rest
// come from these headers (pure_c/ versions of editor_types.h and
// editor_sessions.h).
#include "editor_state.h"
#include "editor_types.h"
#include "editor_sessions.h"
#include "editor_callbacks.h"
#include "editor_complete.h"
#include "editor_insert.h"
#include "editor_mepml_present.h"
#include "editor_mepml_runs.h"
#include "editor_normal.h"
#include "editor_rows.h"
#include "editor_view.h"
#include "editor_workspace.h"
#include "cad_exchange.h"
#include "cad_step.h"
#include "mail_ui.h"
#include "pdf_annots.h"
#include "spell.h"

// Editor::Editor()  [src/editor.cpp:1181]
//   editor_state_init(e); ed_core_fields_init(e); then the constructor body.
void ed_init(EditorState *e);
// Editor::~Editor()  [src/editor.cpp:1280]
//   ~Editor's body; ed_core_fields_free(e); then ~EditorState's body [src/editor.cpp:1163].
void ed_free(EditorState *e);
// void ShutdownMedia()  [src/editor.cpp:1249]
void ed_shutdown_media(EditorState *e);
// void SetLuaEnv(LuaEnv *lua)  [editor.h:78 (inline)]
void ed_set_lua_env(EditorState *e, LuaEnvState *lua);
// LuaEnv * Lua() const  [editor.h:84 (inline)]
LuaEnvState *ed_lua(EditorState *e);
// void HandleInput()  [src/editor.cpp:1324]
void ed_handle_input(EditorState *e);
// void UpdateScrollForPane(int pane_id, int visible_lines, int wrap_cols = 0)  [src/editor.cpp:1377]
//   defaults: wrap_cols = 0
void ed_update_scroll_for_pane(EditorState *e, int pane_id, int visible_lines, int wrap_cols);
// bool ScrollFigureStep(bool down)  [src/editor.cpp:1375]
bool ed_scroll_figure_step(EditorState *e, bool down);
// int VirtualLineStep(bool down)  [src/editor.cpp:1371]
int ed_virtual_line_step(EditorState *e, bool down);
// bool MepmlTabStep(bool down)  [src/editor_mepml.cpp:504]
bool ed_mepml_tab_step(EditorState *e, bool down);
// static int VirtualLineOf(const Pane &pane, int lines)  [editor.h:151 (inline)]
int ed_virtual_line_of(const Pane *pane, int lines);
// bool VirtualLineActivate()  [src/editor.cpp:1373]
bool ed_virtual_line_activate(EditorState *e);
// int PaneFigureSlots(const Pane &pane, const Buffer &buf, int row) const  [src/editor.cpp:1345]
int ed_pane_figure_slots(EditorState *e, const Pane *pane, const BufferCore *buf, int row);
// int PaneRowSlots(const Pane &pane, const Buffer &buf, int row, int wrap_cols) const  [src/editor.cpp:1341]
int ed_pane_row_slots(EditorState *e, const Pane *pane, const BufferCore *buf, int row, int wrap_cols);
// int PaneNextDrawnRow(const Pane &pane, const Buffer &buf, int row) const  [src/editor.cpp:1349]
int ed_pane_next_drawn_row(EditorState *e, const Pane *pane, const BufferCore *buf, int row);
// int PaneSlotsBetween(const Pane &pane, const Buffer &buf, int from, int to, int wrap_cols) const  [editor.h:192 (inline)]
int ed_pane_slots_between(EditorState *e, const Pane *pane, const BufferCore *buf, int from, int to, int wrap_cols);
// Mode CurrentMode() const  [editor.h:204 (inline)]
EditorMode ed_current_mode(EditorState *e);
// bool IsReplaceMode() const  [editor.h:210 (inline)]
bool ed_is_replace_mode(EditorState *e);
// bool ShowLineNumbers() const  [editor.h:218 (inline)]
bool ed_show_line_numbers(EditorState *e);
// bool ShowRelativeNumbers() const  [editor.h:225 (inline)]
bool ed_show_relative_numbers(EditorState *e);
// bool ShowCursorLine() const  [editor.h:239 (inline)]
bool ed_show_cursor_line(EditorState *e);
// bool Wrap() const  [editor.h:246 (inline)]
bool ed_wrap(EditorState *e);
// int TextWidth() const  [editor.h:255 (inline)]
int ed_text_width(EditorState *e);
// int MaxFps() const  [editor.h:265 (inline)]
int ed_max_fps(EditorState *e);
// int IdleFps() const  [editor.h:270 (inline)]
int ed_idle_fps(EditorState *e);
// const FrameStats & LastFrameStats() const  [editor.h:286 (inline)]
const FrameStats *ed_last_frame_stats(EditorState *e);
// void SetLastFrameStats(const FrameStats &s)  [editor.h:287 (inline)]
void ed_set_last_frame_stats(EditorState *e, const FrameStats *s);
// bool WantsFullFrameRate() const  [src/editor.cpp:2468]
bool ed_wants_full_frame_rate(EditorState *e);
// bool OrgImagesVisible() const  [editor.h:291 (inline)]
bool ed_org_images_visible(EditorState *e);
// bool OrgLatexVisible() const  [editor.h:299 (inline)]
bool ed_org_latex_visible(EditorState *e);
// bool OrgBlockCardsVisible() const  [editor.h:311 (inline)]
bool ed_org_block_cards_visible(EditorState *e);
// bool OrgConcealVisible() const  [editor.h:321 (inline)]
bool ed_org_conceal_visible(EditorState *e);
// bool OrgHeadingScaleVisible() const  [editor.h:338 (inline)]
bool ed_org_heading_scale_visible(EditorState *e);
// bool OrgPlainCursorLineVisible() const  [editor.h:349 (inline)]
bool ed_org_plain_cursor_line_visible(EditorState *e);
// bool OrgLatexPopupVisible() const  [editor.h:376 (inline)]
bool ed_org_latex_popup_visible(EditorState *e);
// bool MepmlAltPopupVisible() const  [editor.h:385 (inline)]
bool ed_mepml_alt_popup_visible(EditorState *e);
// bool OrgTableWrapVisible() const  [editor.h:403 (inline)]
bool ed_org_table_wrap_visible(EditorState *e);
// const Buffer::OrgTableWrapRow * TableWrapRowFor(const Buffer &buf, int row) const  [editor.h:418 (inline)]
const OrgTableWrapRow *ed_table_wrap_row_for(EditorState *e, const BufferCore *buf, int row);
// const Buffer & CurrentBuffer() const  [editor.h:427 (inline)]
const BufferCore *ed_current_buffer(EditorState *e);
// int CurrentBufferId() const  [editor.h:434 (inline)]
int ed_current_buffer_id(EditorState *e);
// std::vector<int> PaneBuffersInActiveTab() const  [src/editor.cpp:1789]
EdIntList ed_pane_buffers_in_active_tab(EditorState *e);
// bool FocusPaneShowingBuffer(int buffer_id)  [src/editor.cpp:1799]
bool ed_focus_pane_showing_buffer(EditorState *e, int buffer_id);
// bool JumpToBuffer(int buffer_id)  [src/editor.cpp:1838]
bool ed_jump_to_buffer(EditorState *e, int buffer_id);
// bool RevealBuffer(int buffer_id, bool to_top = false)  [src/editor.cpp:1874]
//   defaults: to_top = false
bool ed_reveal_buffer(EditorState *e, int buffer_id, bool to_top);
// int BufferWorkspaceId(int buffer_id) const  [editor.h:498 (inline)]
int ed_buffer_workspace_id(EditorState *e, int buffer_id);
// bool BufferIsLive(int buffer_id) const  [editor.h:507 (inline)]
bool ed_buffer_is_live(EditorState *e, int buffer_id);
// int CursorRowForBuffer(int buffer_id) const  [src/editor.cpp:1903]
int ed_cursor_row_for_buffer(EditorState *e, int buffer_id);
// int TextColsForBuffer(int buffer_id) const  [src/editor.cpp:1911]
int ed_text_cols_for_buffer(EditorState *e, int buffer_id);
// void SetPaneTextCols(int pane_id, int cols)  [src/editor.cpp:1919]
void ed_set_pane_text_cols(EditorState *e, int pane_id, int cols);
// bool IsBufferOnScreen(int buffer_id) const  [src/editor.cpp:1925]
bool ed_is_buffer_on_screen(EditorState *e, int buffer_id);
// bool HideBufferInActiveTab(int buffer_id)  [src/editor.cpp:1929]
bool ed_hide_buffer_in_active_tab(EditorState *e, int buffer_id);
// void FocusTopLeftPane()  [src/editor.cpp:1988]
void ed_focus_top_left_pane(EditorState *e);
// CursorPos Cursor() const  [editor.h:559 (inline)]
CursorPos ed_cursor(EditorState *e);
// int ScrollRow() const  [editor.h:564 (inline)]
int ed_scroll_row(EditorState *e);
// std::string_view CommandLine() const  [editor.h:569 (inline)]
StrView ed_command_line(EditorState *e);
// const std::string & SearchQuery() const  [editor.h:574 (inline)]
StrView ed_search_query(EditorState *e);
// const std::string & LastSearch() const  [editor.h:582 (inline)]
StrView ed_last_search(EditorState *e);
// CursorPos SearchAnchor() const  [editor.h:585 (inline)]
CursorPos ed_search_anchor(EditorState *e);
// const std::vector<std::string> & SearchHistory() const  [editor.h:586 (inline)]
const StrList *ed_search_history(EditorState *e);
// const std::unordered_map<char, Register> & Registers() const  [editor.h:587 (inline)]
//   returns: (unsigned char)register name -> Register * (see editor_core_fields.h registers_)
const IntMap *ed_registers(EditorState *e);
// const mep_cxx::StrField & StatusMessage() const  [editor.h:588 (inline)]
StrView ed_status_message(EditorState *e);
// void Notify(const std::string &msg, NotifyLevel level = NotifyLevel::Info)  [src/editor_notify.cpp:33;src/editor_notify.cpp:35]
//   defaults: level = NotifyLevel::Info
void ed_notify(EditorState *e, StrView msg, EditorNotifyLevel level);
// void Notify(const std::string &msg, NotifyLevel level, NotifyOptions opts)  [src/editor_notify.cpp:33;src/editor_notify.cpp:35]
//   opts: by value; the callee takes over opts.subtitle
void ed_notify_2(EditorState *e, StrView msg, EditorNotifyLevel level, NotifyOptions opts);
// void SetNotifyToastMinLevel(std::optional<NotifyLevel> level)  [editor.h:626 (inline)]
//   std::optional<NotifyLevel> -> has_level + level (has_level false: std::nullopt)
void ed_set_notify_toast_min_level(EditorState *e, bool has_level, EditorNotifyLevel level);
// std::optional<NotifyLevel> NotifyToastMinLevel() const  [editor.h:634 (inline)]
//   returns has_value(); *out gets the level when true
bool ed_notify_toast_min_level(EditorState *e, EditorNotifyLevel *out);
// int UnreadNotifyCount() const  [src/editor_notify.cpp:40]
int ed_unread_notify_count(EditorState *e);
// NotifyLevel UnreadNotifyMaxLevel() const  [src/editor_notify.cpp:42]
EditorNotifyLevel ed_unread_notify_max_level(EditorState *e);
// void MarkNotificationsRead()  [src/editor_notify.cpp:44]
void ed_mark_notifications_read(EditorState *e);
// bool IsNotifyPanelVisible() const  [src/editor_notify.cpp:46]
bool ed_is_notify_panel_visible(EditorState *e);
// void PruneExpiredToasts(double now)  [src/editor_notify.cpp:54]
void ed_prune_expired_toasts(EditorState *e, double now);
// void DismissToast(int id)  [src/editor_notify.cpp:59]
void ed_dismiss_toast(EditorState *e, int id);
// void DismissAllToasts()  [src/editor_notify.cpp:61]
void ed_dismiss_all_toasts(EditorState *e);
// void ClearNotifyHistory()  [src/editor_notify.cpp:63]
void ed_clear_notify_history(EditorState *e);
// std::span<const NotifyEntry> Toasts() const  [editor.h:678 (inline)]
const EditorNotifyList *ed_toasts(EditorState *e);
// std::span<const NotifyEntry> NotifyHistory() const  [editor.h:683 (inline)]
const EditorNotifyList *ed_notify_history(EditorState *e);
// void ToggleNotifyHistoryPanel()  [src/editor_notify.cpp:65]
void ed_toggle_notify_history_panel(EditorState *e);
// int NotifySidebarId()  [src/editor_notify.cpp:67]
int ed_notify_sidebar_id(EditorState *e);
// void RefreshNotifyPane()  [src/editor_notify.cpp:69]
void ed_refresh_notify_pane(EditorState *e);
// bool ShouldQuit() const  [editor.h:706 (inline)]
bool ed_should_quit(EditorState *e);
// int ChangeEpoch() const  [editor.h:712 (inline)]
int ed_change_epoch(EditorState *e);
// int SaveEpoch() const  [editor.h:723 (inline)]
int ed_save_epoch(EditorState *e);
// void SetNow(double t)  [editor.h:728 (inline)]
void ed_set_now(EditorState *e, double t);
// double Now() const  [editor.h:740 (inline)]
double ed_now(EditorState *e);
// int PendingCount() const  [editor.h:745 (inline)]
int ed_pending_count(EditorState *e);
// char PendingRegister() const  [editor.h:752 (inline)]
char ed_pending_register(EditorState *e);
// bool HasVisualSelection() const  [editor.h:759 (inline)]
bool ed_has_visual_selection(EditorState *e);
// bool IsVisualBlock() const  [editor.h:767 (inline)]
bool ed_is_visual_block(EditorState *e);
// void VisualRange(CursorPos &start, CursorPos &end) const  [src/editor.cpp:1507]
void ed_visual_range(EditorState *e, CursorPos *start, CursorPos *end);
// void VisualBlockRange(int &top, int &bottom, int &left, int &right) const  [src/editor.cpp:1511]
void ed_visual_block_range(EditorState *e, int *top, int *bottom, int *left, int *right);
// int BlockCursorCol() const  [src/editor.cpp:1521]
int ed_block_cursor_col(EditorState *e);
// std::string CurrentVisualSelectionText() const  [src/editor.cpp:1525]
Str ed_current_visual_selection_text(EditorState *e);
// int TabCount() const  [editor.h:808 (inline)]
int ed_tab_count(EditorState *e);
// int ActiveTabIndex() const  [editor.h:815 (inline)]
int ed_active_tab_index(EditorState *e);
// const SplitNode * ActiveTabRoot() const  [editor.h:820 (inline)]
const SplitNode *ed_active_tab_root(EditorState *e);
// SplitNode * MutableActiveTabRoot()  [editor.h:825 (inline)]
SplitNode *ed_mutable_active_tab_root(EditorState *e);
// int ActivePaneId() const  [editor.h:835 (inline)]
int ed_active_pane_id(EditorState *e);
// void SetWheelHoverTarget(int pane_id, int sidebar_id)  [editor.h:840 (inline)]
void ed_set_wheel_hover_target(EditorState *e, int pane_id, int sidebar_id);
// int ActiveTabId() const  [editor.h:867 (inline)]
int ed_active_tab_id(EditorState *e);
// const SplitNode * TabRoot(int index) const  [editor.h:872 (inline)]
const SplitNode *ed_tab_root(EditorState *e, int index);
// int TabActivePaneId(int index) const  [editor.h:883 (inline)]
int ed_tab_active_pane_id(EditorState *e, int index);
// int WorkspaceNew(const std::string &name, const std::string &root, const std::string &branch)  [src/editor.cpp:3213]
int ed_workspace_new(EditorState *e, StrView name, StrView root, StrView branch);
// bool WorkspaceSwitch(int id)  [src/editor.cpp:3242]
bool ed_workspace_switch(EditorState *e, int id);
// void WorkspaceNext()  [src/editor.cpp:3262]
void ed_workspace_next(EditorState *e);
// void WorkspacePrevious()  [src/editor.cpp:3267]
void ed_workspace_previous(EditorState *e);
// bool WorkspaceDelete(int id, bool force)  [src/editor.cpp:3373]
bool ed_workspace_delete(EditorState *e, int id, bool force);
// bool WorkspaceReset(int id, bool force)  [src/editor.cpp:3383]
bool ed_workspace_reset(EditorState *e, int id, bool force);
// bool WorkspaceRename(int id, const std::string &name)  [src/editor.cpp:3431]
bool ed_workspace_rename(EditorState *e, int id, StrView name);
// void WorkspaceCreate(const std::string &name, bool attach_existing)  [src/editor.cpp:3481]
void ed_workspace_create(EditorState *e, StrView name, bool attach_existing);
// void WorkspaceRemove(const std::string &arg, bool force)  [src/editor.cpp:3547]
void ed_workspace_remove(EditorState *e, StrView arg, bool force);
// int ResolveWorkspaceArg(const std::string &arg) const  [src/editor.cpp:3452]
int ed_resolve_workspace_arg(EditorState *e, StrView arg);
// void ProjectDetectGit(int project_id)  [src/editor.cpp:3600]
void ed_project_detect_git(EditorState *e, int project_id);
// void WorkspaceAdopt(const std::string &path_or_branch)  [src/editor.cpp:3658]
void ed_workspace_adopt(EditorState *e, StrView path_or_branch);
// void WorkspacePrune()  [src/editor.cpp:3711]
void ed_workspace_prune(EditorState *e);
// void SetWorktreeDirOverride(const std::string &dir)  [editor.h:938 (inline)]
void ed_set_worktree_dir_override(EditorState *e, StrView dir);
// void SetRestoreWorkspaces(bool on)  [editor.h:941 (inline)]
void ed_set_restore_workspaces(EditorState *e, bool on);
// bool RestoreWorkspaces() const  [editor.h:943 (inline)]
bool ed_restore_workspaces(EditorState *e);
// void SetRestoreLayouts(bool on)  [editor.h:944 (inline)]
void ed_set_restore_layouts(EditorState *e, bool on);
// bool RestoreLayouts() const  [editor.h:948 (inline)]
bool ed_restore_layouts(EditorState *e);
// void SetSessionPersistence(bool on)  [editor.h:949 (inline)]
void ed_set_session_persistence(EditorState *e, bool on);
// bool SessionPersistence() const  [editor.h:952 (inline)]
bool ed_session_persistence(EditorState *e);
// const std::string & WorktreeDirOverride() const  [editor.h:953 (inline)]
StrView ed_worktree_dir_override(EditorState *e);
// Project * ProjectOfWorkspace(int workspace_id)  [src/editor.cpp:3217;src/editor.cpp:3221]
Project *ed_project_of_workspace(EditorState *e, int workspace_id);
// const Project * ProjectOfWorkspace(int workspace_id) const  [src/editor.cpp:3217;src/editor.cpp:3221]
const Project *ed_project_of_workspace_2(EditorState *e, int workspace_id);
// int ProjectLoad(const std::string &root, bool *restored = nullptr)  [src/editor.cpp:3753]
//   defaults: restored = nullptr
int ed_project_load(EditorState *e, StrView root, bool *restored);
// bool ProjectSwitch(int id)  [src/editor.cpp:3782]
bool ed_project_switch(EditorState *e, int id);
// bool ProjectClose(int id, bool force)  [src/editor.cpp:3795]
bool ed_project_close(EditorState *e, int id, bool force);
// void ProjectNext()  [src/editor.cpp:3827]
void ed_project_next(EditorState *e);
// void ProjectPrevious()  [src/editor.cpp:3832]
void ed_project_previous(EditorState *e);
// int ResolveProjectArg(const std::string &arg) const  [src/editor.cpp:3837]
int ed_resolve_project_arg(EditorState *e, StrView arg);
// bool RerootInitialProject(const std::string &root)  [src/editor.cpp:3856]
bool ed_reroot_initial_project(EditorState *e, StrView root);
// bool SaveWorkspaceState(int project_id)  [src/editor.cpp:4061]
bool ed_save_workspace_state(EditorState *e, int project_id);
// void SaveAllWorkspaceState()  [src/editor.cpp:4081]
void ed_save_all_workspace_state(EditorState *e);
// bool RestoreWorkspaceState(int project_id, bool keep_primary_tabs, bool restore_layouts = true)  [src/editor.cpp:4525]
//   defaults: restore_layouts = true
bool ed_restore_workspace_state(EditorState *e, int project_id, bool keep_primary_tabs, bool restore_layouts);
// bool RestoreFoldsOnly(int project_id)  [src/editor.cpp:4494]
bool ed_restore_folds_only(EditorState *e, int project_id);
// bool RestoreWorkspaceLayout(int workspace_id, const Json &wj, int *missing_files)  [src/editor.cpp:4289]
bool ed_restore_workspace_layout(EditorState *e, int workspace_id, const JsonValue *wj, int *missing_files);
// void TickWorkspacePersistence(double now)  [src/editor.cpp:4588]
void ed_tick_workspace_persistence(EditorState *e, double now);
// std::string WorkspaceStateFile(const Project &project) const  [src/editor.cpp:3887]
Str ed_workspace_state_file(EditorState *e, const Project *project);
// bool WorkspaceHasModifiedBuffers(int id) const  [src/editor.cpp:3314]
bool ed_workspace_has_modified_buffers(EditorState *e, int id);
// bool BufferUnsavable(int buffer_id) const  [src/editor.cpp:3294]
bool ed_buffer_unsavable(EditorState *e, int buffer_id);
// std::string WorkspaceModifiedBufferNames(int id) const  [src/editor.cpp:3328]
Str ed_workspace_modified_buffer_names(EditorState *e, int id);
// std::string ResolveBufferPath(const Buffer &buf, const std::string &path) const  [src/editor.cpp:3272]
Str ed_resolve_buffer_path(EditorState *e, const BufferCore *buf, StrView path);
// int WorkspaceChangeEpoch() const  [editor.h:1041 (inline)]
int ed_workspace_change_epoch(EditorState *e);
// const Project & ActiveProject() const  [editor.h:1045 (inline)]
const Project *ed_active_project(EditorState *e);
// Project & MutableActiveProject()  [editor.h:1049 (inline)]
Project *ed_mutable_active_project(EditorState *e);
// const Workspace & ActiveWorkspace() const  [editor.h:1050 (inline)]
const Workspace *ed_active_workspace(EditorState *e);
// Workspace & MutableActiveWorkspace()  [editor.h:1055 (inline)]
Workspace *ed_mutable_active_workspace(EditorState *e);
// const Workspace * FindWorkspace(int id) const  [src/editor.cpp:1226;src/editor.cpp:1232]
const Workspace *ed_find_workspace(EditorState *e, int id);
// Workspace * FindWorkspace(int id)  [src/editor.cpp:1226;src/editor.cpp:1232]
Workspace *ed_find_workspace_2(EditorState *e, int id);
// const Workspace * FindWorkspaceByName(const std::string &name) const  [src/editor.cpp:1236]
const Workspace *ed_find_workspace_by_name(EditorState *e, StrView name);
// int WorkspaceCount() const  [editor.h:1064 (inline)]
int ed_workspace_count(EditorState *e);
// int ActiveWorkspaceIndex() const  [editor.h:1065 (inline)]
int ed_active_workspace_index(EditorState *e);
// int ProjectCount() const  [editor.h:1066 (inline)]
int ed_project_count(EditorState *e);
// int ActiveProjectIndex() const  [editor.h:1067 (inline)]
int ed_active_project_index(EditorState *e);
// const Project & ProjectAt(int index) const  [editor.h:1068 (inline)]
const Project *ed_project_at(EditorState *e, int index);
// const Project * FindProject(int id) const  [src/editor.cpp:1240;src/editor.cpp:1245]
const Project *ed_find_project(EditorState *e, int id);
// Project * FindProject(int id)  [src/editor.cpp:1240;src/editor.cpp:1245]
Project *ed_find_project_2(EditorState *e, int id);
// std::string ActiveRoot() const  [editor.h:1071 (inline)]
Str ed_active_root(EditorState *e);
// bool BufferInActiveWorkspace(int buffer_id) const  [editor.h:1073 (inline)]
bool ed_buffer_in_active_workspace(EditorState *e, int buffer_id);
// const Buffer & GetBuffer(int buffer_id) const  [editor.h:1082 (inline)]
const BufferCore *ed_get_buffer(EditorState *e, int buffer_id);
// bool IsTerminalBuffer(int buffer_id) const  [src/editor_term.cpp:96]
bool ed_is_terminal_buffer(EditorState *e, int buffer_id);
// const EditorTerminalSession * GetTerminal(int buffer_id) const  [src/editor_term.cpp:100]
const EditorTerminalSession *ed_get_terminal(EditorState *e, int buffer_id);
// bool WriteToTerminalBuffer(int buffer_id, const std::string &text)  [src/editor_term.cpp:104]
bool ed_write_to_terminal_buffer(EditorState *e, int buffer_id, StrView text);
// int PasteToTerminalBuffer(int buffer_id, const std::string &text)  [src/editor_term.cpp:111]
int ed_paste_to_terminal_buffer(EditorState *e, int buffer_id, StrView text);
// bool TerminalRunTimerStart(int buffer_id, const std::string &label)  [src/editor_term.cpp:58]
bool ed_terminal_run_timer_start(EditorState *e, int buffer_id, StrView label);
// void TerminalRunTimerClear(int buffer_id)  [src/editor_term.cpp:62]
void ed_terminal_run_timer_clear(EditorState *e, int buffer_id);
// std::string TerminalRunTimerText(int buffer_id, bool *running) const  [src/editor_term.cpp:66]
Str ed_terminal_run_timer_text(EditorState *e, int buffer_id, bool *running);
// bool TerminalRunTimerActive() const  [src/editor_term.cpp:76]
bool ed_terminal_run_timer_active(EditorState *e);
// double TerminalRunTimerElapsed(int buffer_id) const  [src/editor_term.cpp:72]
double ed_terminal_run_timer_elapsed(EditorState *e, int buffer_id);
// void ResizeTerminal(int buffer_id, int rows, int cols)  [src/editor_term.cpp:115]
void ed_resize_terminal(EditorState *e, int buffer_id, int rows, int cols);
// void PollTerminals()  [src/editor_term.cpp:56]
void ed_poll_terminals(EditorState *e);
// void ReapExitedTerminals()  [src/editor_term.cpp:80]
void ed_reap_exited_terminals(EditorState *e);
// bool IsImageBuffer(int buffer_id) const  [src/editor_image.cpp:9]
bool ed_is_image_buffer(EditorState *e, int buffer_id);
// const ImageSession * GetImage(int buffer_id) const  [src/editor_image.cpp:11]
const ImageSession *ed_get_image(EditorState *e, int buffer_id);
// void ResizeImageViewport(int buffer_id, int w, int h)  [src/editor_image.cpp:13]
void ed_resize_image_viewport(EditorState *e, int buffer_id, int w, int h);
// void CallLuaRef(int ref)  [src/editor.cpp:2282]
void ed_call_lua_ref(EditorState *e, int ref);
// bool IsImageEditorActive(int buffer_id) const  [src/editor_imgedit.cpp:5]
bool ed_is_image_editor_active(EditorState *e, int buffer_id);
// const ImageEditorSession * GetImageEditor(int buffer_id) const  [src/editor_imgedit.cpp:10]
const ImageEditorSession *ed_get_image_editor(EditorState *e, int buffer_id);
// ImageEditorSession * GetImageEditorMutable(int buffer_id)  [src/editor_imgedit.cpp:14]
ImageEditorSession *ed_get_image_editor_mutable(EditorState *e, int buffer_id);
// void EnterImageEditor()  [src/editor_imgedit.cpp:18]
void ed_enter_image_editor(EditorState *e);
// void ExitImageEditor()  [src/editor_imgedit.cpp:40]
void ed_exit_image_editor(EditorState *e);
// void ResizeImageEditorViewport(int buffer_id, int w, int h)  [src/editor_imgedit.cpp:49]
void ed_resize_image_editor_viewport(EditorState *e, int buffer_id, int w, int h);
// void ApplyImageEditorZoom(ImageEditorSession &sess, float new_zoom)  [src/editor_imgedit.cpp:53]
void ed_apply_image_editor_zoom(EditorState *e, ImageEditorSession *sess, float new_zoom);
// void PushUndoImageEditor(int buffer_id)  [src/editor_imgedit.cpp:61]
void ed_push_undo_image_editor(EditorState *e, int buffer_id);
// void ImageEditorMarkModified(ImageEditorSession &sess)  [src/editor_imgedit.cpp:67]
void ed_image_editor_mark_modified(EditorState *e, ImageEditorSession *sess);
// void UndoImageEditor(int buffer_id)  [src/editor_imgedit.cpp:72]
void ed_undo_image_editor(EditorState *e, int buffer_id);
// void RedoImageEditor(int buffer_id)  [src/editor_imgedit.cpp:82]
void ed_redo_image_editor(EditorState *e, int buffer_id);
// void ImageEditorPushRecentColor(ImageEditorSession &sess, RgbaColor color)  [src/editor_imgedit.cpp:92]
void ed_image_editor_push_recent_color(EditorState *e, ImageEditorSession *sess, RgbaColor color);
// void HandleImageEditorPointer(ImageEditorSession &sess, ImageEditorPointer pointer)  [src/editor_imgedit.cpp:221]
void ed_handle_image_editor_pointer(EditorState *e, ImageEditorSession *sess, ImageEditorPointer pointer);
// void ImageEditorComposite(ImageEditorSession &sess)  [src/editor_imgedit.cpp:101]
void ed_image_editor_composite(EditorState *e, ImageEditorSession *sess);
// void ImageEditorAddLayer(int buffer_id)  [src/editor_imgedit.cpp:105]
void ed_image_editor_add_layer(EditorState *e, int buffer_id);
// void ImageEditorDeleteLayer(int buffer_id)  [src/editor_imgedit.cpp:112]
void ed_image_editor_delete_layer(EditorState *e, int buffer_id);
// void ImageEditorDuplicateLayer(int buffer_id)  [src/editor_imgedit.cpp:122]
void ed_image_editor_duplicate_layer(EditorState *e, int buffer_id);
// void ImageEditorMoveLayer(int buffer_id, int delta)  [src/editor_imgedit.cpp:127]
void ed_image_editor_move_layer(EditorState *e, int buffer_id, int delta);
// bool SaveImageEditorPng(ImageEditorSession &sess, const std::string &path)  [src/editor_imgedit.cpp:132]
bool ed_save_image_editor_png(EditorState *e, ImageEditorSession *sess, StrView path);
// int NewImageEditorBuffer(int width, int height, RgbaColor fill)  [src/editor_imgedit.cpp:150]
int ed_new_image_editor_buffer(EditorState *e, int width, int height, RgbaColor fill);
// bool ImageEditorSetActiveLayer(int buffer_id, int layer_index)  [src/editor_imgedit.cpp:167]
bool ed_image_editor_set_active_layer(EditorState *e, int buffer_id, int layer_index);
// bool ImageEditorRenameLayer(int buffer_id, int layer_index, const std::string &name)  [src/editor_imgedit.cpp:172]
bool ed_image_editor_rename_layer(EditorState *e, int buffer_id, int layer_index, StrView name);
// bool ImageEditorApplyPixels(int buffer_id, int layer_index, const std::vector<unsigned char> &pixels)  [src/editor_imgedit.cpp:177]
bool ed_image_editor_apply_pixels(EditorState *e, int buffer_id, int layer_index, const EdByteList *pixels);
// bool ImageEditorBlurLayer(int buffer_id, int layer_index, int radius)  [src/editor_imgedit.cpp:184]
bool ed_image_editor_blur_layer(EditorState *e, int buffer_id, int layer_index, int radius);
// bool ImageEditorExportPng(int buffer_id, const std::string &path)  [src/editor_imgedit.cpp:191]
bool ed_image_editor_export_png(EditorState *e, int buffer_id, StrView path);
// bool IsModel3DBuffer(int buffer_id) const  [src/editor_model3d.cpp:60]
bool ed_is_model3_d_buffer(EditorState *e, int buffer_id);
// bool IsCadSketchBuffer(int buffer_id) const  [src/editor_cad.cpp:72]
bool ed_is_cad_sketch_buffer(EditorState *e, int buffer_id);
// bool IsCadBuffer(int buffer_id) const  [src/editor_cad.cpp:150]
bool ed_is_cad_buffer(EditorState *e, int buffer_id);
// bool IsViewerBuffer(int buffer_id) const  [src/editor_cad.cpp:196]
bool ed_is_viewer_buffer(EditorState *e, int buffer_id);
// const Model3DSession * GetModel3D(int buffer_id) const  [src/editor_model3d.cpp:63]
const Model3DSession *ed_get_model3_d(EditorState *e, int buffer_id);
// Model3DSession * GetModel3DMutable(int buffer_id)  [src/editor_model3d.cpp:64]
Model3DSession *ed_get_model3_d_mutable(EditorState *e, int buffer_id);
// int NewModel3DScene()  [src/editor_model3d.cpp:65]
int ed_new_model3_d_scene(EditorState *e);
// void HandleCadInput()  [src/editor_cad.cpp:151]
void ed_handle_cad_input(EditorState *e);
// void HandleViewerInput()  [src/editor_cad.cpp:197]
void ed_handle_viewer_input(EditorState *e);
// int NewCad()  [src/editor_cad.cpp:152]
int ed_new_cad(EditorState *e);
// const CadSession * GetCad(int buffer_id) const  [src/editor_cad.cpp:153]
const CadSession *ed_get_cad(EditorState *e, int buffer_id);
// CadSession * GetCadMutable(int buffer_id)  [src/editor_cad.cpp:154]
CadSession *ed_get_cad_mutable(EditorState *e, int buffer_id);
// void ResizeCadViewport(int buffer_id, int w, int h)  [src/editor_cad.cpp:155]
void ed_resize_cad_viewport(EditorState *e, int buffer_id, int w, int h);
// std::string ViewerScriptArgument(const std::string &args) const  [src/editor_cad.cpp:198]
Str ed_viewer_script_argument(EditorState *e, StrView args);
// int NewViewer()  [src/editor_cad.cpp:203]
int ed_new_viewer(EditorState *e);
// const ViewerSession * GetViewer(int buffer_id) const  [src/editor_cad.cpp:204]
const ViewerSession *ed_get_viewer(EditorState *e, int buffer_id);
// ViewerSession * GetViewerMutable(int buffer_id)  [src/editor_cad.cpp:205]
ViewerSession *ed_get_viewer_mutable(EditorState *e, int buffer_id);
// void ResizeViewerViewport(int buffer_id, int w, int h)  [src/editor_cad.cpp:206]
void ed_resize_viewer_viewport(EditorState *e, int buffer_id, int w, int h);
// void ViewerOrbit(int buffer_id, float yaw_delta, float pitch_delta)  [src/editor_cad.cpp:207]
void ed_viewer_orbit(EditorState *e, int buffer_id, float yaw_delta, float pitch_delta);
// void ViewerZoom(int buffer_id, float factor)  [src/editor_cad.cpp:210]
void ed_viewer_zoom(EditorState *e, int buffer_id, float factor);
// void ViewerPan(int buffer_id, float dx, float dy)  [src/editor_cad.cpp:211]
void ed_viewer_pan(EditorState *e, int buffer_id, float dx, float dy);
// void ViewerFrameAll(int buffer_id)  [src/editor_cad.cpp:212]
void ed_viewer_frame_all(EditorState *e, int buffer_id);
// void ViewerSetTimeRange(int buffer_id, double from, double to)  [src/editor_cad.cpp:213]
void ed_viewer_set_time_range(EditorState *e, int buffer_id, double from, double to);
// void ViewerSetTime(int buffer_id, double time)  [src/editor_cad.cpp:216]
void ed_viewer_set_time(EditorState *e, int buffer_id, double time);
// void ViewerPlay(int buffer_id, bool playing)  [src/editor_cad.cpp:217]
void ed_viewer_play(EditorState *e, int buffer_id, bool playing);
// void ViewerTick(int buffer_id, double seconds)  [src/editor_cad.cpp:218]
void ed_viewer_tick(EditorState *e, int buffer_id, double seconds);
// void ViewerBindScript(int buffer_id, const std::string &path)  [src/editor_cad.cpp:219]
void ed_viewer_bind_script(EditorState *e, int buffer_id, StrView path);
// bool ViewerRunScript(int buffer_id)  [src/editor_cad.cpp:222]
bool ed_viewer_run_script(EditorState *e, int buffer_id);
// int ViewerScriptSaved(const std::string &path)  [src/editor_cad.cpp:223]
int ed_viewer_script_saved(EditorState *e, StrView path);
// void ViewerClear(int buffer_id)  [src/editor_cad.cpp:224]
void ed_viewer_clear(EditorState *e, int buffer_id);
// view::Scene * ViewerScene(int buffer_id)  [src/editor_cad.cpp:225]
ViewScene *ed_viewer_scene(EditorState *e, int buffer_id);
// void ViewerSceneChanged(int buffer_id)  [src/editor_cad.cpp:226]
void ed_viewer_scene_changed(EditorState *e, int buffer_id);
// std::string ViewerSummary(int buffer_id) const  [src/editor_cad.cpp:227]
Str ed_viewer_summary(EditorState *e, int buffer_id);
// int ViewerRunningBuffer() const  [editor.h:1488 (inline)]
int ed_viewer_running_buffer(EditorState *e);
// bool OpenCadInPlace(const std::string &path)  [src/editor_cad.cpp:156]
bool ed_open_cad_in_place(EditorState *e, StrView path);
// bool SaveCad(int buffer_id, const std::string &path)  [src/editor_cad.cpp:157]
bool ed_save_cad(EditorState *e, int buffer_id, StrView path);
// bool CadRebuild(int buffer_id)  [src/editor_cad.cpp:158]
bool ed_cad_rebuild(EditorState *e, int buffer_id);
// int CadAddSketchFrom(int buffer_id, int sketch_buffer_id, const std::string &name)  [src/editor_cad.cpp:159]
int ed_cad_add_sketch_from(EditorState *e, int buffer_id, int sketch_buffer_id, StrView name);
// int CadAddExtrude(int buffer_id, int sketch_feature, double distance, const std::string &combine, const std::string &name)  [src/editor_cad.cpp:162]
int ed_cad_add_extrude(EditorState *e, int buffer_id, int sketch_feature, double distance, StrView combine, StrView name);
// int CadAddRevolve(int buffer_id, int sketch_feature, int axis_entity, double angle, const std::string &combine, const std::string &name)  [src/editor_cad.cpp:166]
int ed_cad_add_revolve(EditorState *e, int buffer_id, int sketch_feature, int axis_entity, double angle, StrView combine, StrView name);
// bool CadSetFeatureNumber(int buffer_id, int feature, const std::string &field, double value)  [src/editor_cad.cpp:170]
bool ed_cad_set_feature_number(EditorState *e, int buffer_id, int feature, StrView field, double value);
// bool CadSuppressFeature(int buffer_id, int feature, bool suppressed)  [src/editor_cad.cpp:173]
bool ed_cad_suppress_feature(EditorState *e, int buffer_id, int feature, bool suppressed);
// bool CadRemoveFeature(int buffer_id, int feature)  [src/editor_cad.cpp:176]
bool ed_cad_remove_feature(EditorState *e, int buffer_id, int feature);
// bool CadSelectFeature(int buffer_id, int feature)  [src/editor_cad.cpp:177]
bool ed_cad_select_feature(EditorState *e, int buffer_id, int feature);
// bool CadExport(int buffer_id, const std::string &format, const std::string &path)  [src/editor_cad.cpp:178]
bool ed_cad_export(EditorState *e, int buffer_id, StrView format, StrView path);
// void CadSetView(int buffer_id, const std::string &view)  [src/editor_cad.cpp:181]
void ed_cad_set_view(EditorState *e, int buffer_id, StrView view);
// void CadOrbit(int buffer_id, float yaw_delta, float pitch_delta)  [src/editor_cad.cpp:182]
void ed_cad_orbit(EditorState *e, int buffer_id, float yaw_delta, float pitch_delta);
// void CadZoom(int buffer_id, float factor)  [src/editor_cad.cpp:185]
void ed_cad_zoom(EditorState *e, int buffer_id, float factor);
// void CadPan(int buffer_id, float dx, float dy)  [src/editor_cad.cpp:186]
void ed_cad_pan(EditorState *e, int buffer_id, float dx, float dy);
// void CadFrameAll(int buffer_id)  [src/editor_cad.cpp:187]
void ed_cad_frame_all(EditorState *e, int buffer_id);
// std::string CadSummary(int buffer_id) const  [src/editor_cad.cpp:188]
Str ed_cad_summary(EditorState *e, int buffer_id);
// int NewCadSketch()  [src/editor_cad.cpp:74]
int ed_new_cad_sketch(EditorState *e);
// const CadSketchSession * GetCadSketch(int buffer_id) const  [src/editor_cad.cpp:75]
const CadSketchSession *ed_get_cad_sketch(EditorState *e, int buffer_id);
// CadSketchSession * GetCadSketchMutable(int buffer_id)  [src/editor_cad.cpp:76]
CadSketchSession *ed_get_cad_sketch_mutable(EditorState *e, int buffer_id);
// void ResizeCadSketchViewport(int buffer_id, int w, int h)  [src/editor_cad.cpp:77]
void ed_resize_cad_sketch_viewport(EditorState *e, int buffer_id, int w, int h);
// int CadSketchAddPoint(int buffer_id, double x, double y, bool fixed)  [src/editor_cad.cpp:78]
int ed_cad_sketch_add_point(EditorState *e, int buffer_id, double x, double y, bool fixed);
// int CadSketchAddLine(int buffer_id, double x0, double y0, double x1, double y1, bool construction)  [src/editor_cad.cpp:81]
int ed_cad_sketch_add_line(EditorState *e, int buffer_id, double x0, double y0, double x1, double y1, bool construction);
// int CadSketchAddLineFromPoints(int buffer_id, int start_point, int end_point, bool construction)  [src/editor_cad.cpp:84]
int ed_cad_sketch_add_line_from_points(EditorState *e, int buffer_id, int start_point, int end_point, bool construction);
// int CadSketchAddArc(int buffer_id, double cx, double cy, double sx, double sy, double ex, double ey, bool ccw, bool construction)  [src/editor_cad.cpp:87]
int ed_cad_sketch_add_arc(EditorState *e, int buffer_id, double cx, double cy, double sx, double sy, double ex, double ey, bool ccw, bool construction);
// int CadSketchAddCircle(int buffer_id, double cx, double cy, double radius, bool construction)  [src/editor_cad.cpp:91]
int ed_cad_sketch_add_circle(EditorState *e, int buffer_id, double cx, double cy, double radius, bool construction);
// int CadSketchAddEllipse(int buffer_id, double cx, double cy, double major, double minor, double rotation, bool construction)  [src/editor_cad.cpp:94]
int ed_cad_sketch_add_ellipse(EditorState *e, int buffer_id, double cx, double cy, double major, double minor, double rotation, bool construction);
// std::vector<int> CadSketchAddRectangle(int buffer_id, double x0, double y0, double x1, double y1, bool construction)  [src/editor_cad.cpp:98]
EdIntList ed_cad_sketch_add_rectangle(EditorState *e, int buffer_id, double x0, double y0, double x1, double y1, bool construction);
// int CadSketchConstrain(int buffer_id, const std::string &kind, const std::vector<int> &points, const std::vector<int> &entities, double value)  [src/editor_cad.cpp:104]
int ed_cad_sketch_constrain(EditorState *e, int buffer_id, StrView kind, const EdIntList *points, const EdIntList *entities, double value);
// bool CadSketchRemoveConstraint(int buffer_id, int constraint_id)  [src/editor_cad.cpp:109]
bool ed_cad_sketch_remove_constraint(EditorState *e, int buffer_id, int constraint_id);
// bool CadSketchDeleteEntity(int buffer_id, int entity_id)  [src/editor_cad.cpp:112]
bool ed_cad_sketch_delete_entity(EditorState *e, int buffer_id, int entity_id);
// bool CadSketchSetPoint(int buffer_id, int point_id, double x, double y)  [src/editor_cad.cpp:115]
bool ed_cad_sketch_set_point(EditorState *e, int buffer_id, int point_id, double x, double y);
// bool CadSketchSetPointFixed(int buffer_id, int point_id, bool fixed)  [src/editor_cad.cpp:118]
bool ed_cad_sketch_set_point_fixed(EditorState *e, int buffer_id, int point_id, bool fixed);
// bool CadSketchSetConstruction(int buffer_id, int entity_id, bool construction)  [src/editor_cad.cpp:121]
bool ed_cad_sketch_set_construction(EditorState *e, int buffer_id, int entity_id, bool construction);
// bool CadSketchSetConstraintValue(int buffer_id, int constraint_id, double value)  [src/editor_cad.cpp:124]
bool ed_cad_sketch_set_constraint_value(EditorState *e, int buffer_id, int constraint_id, double value);
// bool CadSketchSolve(int buffer_id)  [src/editor_cad.cpp:127]
bool ed_cad_sketch_solve(EditorState *e, int buffer_id);
// bool CadSketchDragPoint(int buffer_id, int point_id, double x, double y)  [src/editor_cad.cpp:128]
bool ed_cad_sketch_drag_point(EditorState *e, int buffer_id, int point_id, double x, double y);
// bool CadSketchSelect(int buffer_id, const std::vector<int> &points, const std::vector<int> &entities)  [src/editor_cad.cpp:131]
bool ed_cad_sketch_select(EditorState *e, int buffer_id, const EdIntList *points, const EdIntList *entities);
// void CadSketchGetSelection(int buffer_id, std::vector<int> *points, std::vector<int> *entities) const  [src/editor_cad.cpp:134]
void ed_cad_sketch_get_selection(EditorState *e, int buffer_id, EdIntList *points, EdIntList *entities);
// int CadSketchPick(int buffer_id, double x, double y, double radius, bool *is_point) const  [src/editor_cad.cpp:143]
int ed_cad_sketch_pick(EditorState *e, int buffer_id, double x, double y, double radius, bool *is_point);
// void CadSketchFitView(int buffer_id)  [src/editor_cad.cpp:146]
void ed_cad_sketch_fit_view(EditorState *e, int buffer_id);
// void ResizeModel3DViewport(int buffer_id, int w, int h)  [src/editor_model3d.cpp:66]
void ed_resize_model3_d_viewport(EditorState *e, int buffer_id, int w, int h);
// void PushUndoModel3D(int buffer_id)  [src/editor_model3d.cpp:75]
void ed_push_undo_model3_d(EditorState *e, int buffer_id);
// void UndoModel3D(int buffer_id)  [src/editor_model3d.cpp:76]
void ed_undo_model3_d(EditorState *e, int buffer_id);
// void RedoModel3D(int buffer_id)  [src/editor_model3d.cpp:77]
void ed_redo_model3_d(EditorState *e, int buffer_id);
// int Model3DAddPrimitive(int buffer_id, PrimitiveKind kind)  [src/editor_model3d.cpp:79]
int ed_model3_d_add_primitive(EditorState *e, int buffer_id, Model3DPrimitiveKind kind);
// int Model3DAddLathe(int buffer_id, const std::vector<Vec2f> &profile, int segments, bool cap_top, bool cap_bottom)  [src/editor_model3d.cpp:82]
int ed_model3_d_add_lathe(EditorState *e, int buffer_id, const Model3DVec2List *profile, int segments, bool cap_top, bool cap_bottom);
// int Model3DAddCustomMesh(int buffer_id, const std::vector<Vec3f> &positions, const std::vector<unsigned int> &indices, const std::string &name, const std::vector<float> &texcoords = {})  [src/editor_model3d.cpp:85]
//   defaults: texcoords = {} (an empty list)
int ed_model3_d_add_custom_mesh(EditorState *e, int buffer_id, const Model3DVec3List *positions, const EdUintList *indices, StrView name, const EdFloatList *texcoords);
// bool Model3DDeleteObject(int buffer_id, int object_id, bool cascade = false)  [src/editor_model3d.cpp:90]
//   defaults: cascade = false
bool ed_model3_d_delete_object(EditorState *e, int buffer_id, int object_id, bool cascade);
// int Model3DDuplicateObject(int buffer_id, int object_id, bool cascade = false)  [src/editor_model3d.cpp:93]
//   defaults: cascade = false
int ed_model3_d_duplicate_object(EditorState *e, int buffer_id, int object_id, bool cascade);
// bool Model3DSetTransform(int buffer_id, int object_id, bool has_position, Vec3f position, bool has_rotation, Vec3f rotation_deg, bool has_scale, Vec3f scale)  [src/editor_model3d.cpp:96]
bool ed_model3_d_set_transform(EditorState *e, int buffer_id, int object_id, bool has_position, Model3DVec3 position, bool has_rotation, Model3DVec3 rotation_deg, bool has_scale, Model3DVec3 scale);
// bool Model3DSetMaterial(int buffer_id, int object_id, RgbaColorF color, bool has_roughness = false, float roughness = 0.0f, bool has_metallic = false, float metallic = 0.0f)  [src/editor_model3d.cpp:101]
//   defaults: has_roughness = false, roughness = 0.0f, has_metallic = false, metallic = 0.0f
bool ed_model3_d_set_material(EditorState *e, int buffer_id, int object_id, Model3DColor color, bool has_roughness, float roughness, bool has_metallic, float metallic);
// int Model3DAddLight(int buffer_id, LightType type)  [src/editor_model3d.cpp:105]
int ed_model3_d_add_light(EditorState *e, int buffer_id, Model3DLightType type);
// bool Model3DSetLight(int buffer_id, int light_id, const Model3DLightParams &params)  [src/editor_model3d.cpp:108]
bool ed_model3_d_set_light(EditorState *e, int buffer_id, int light_id, const Model3DLightParams *params);
// bool Model3DDeleteLight(int buffer_id, int light_id)  [src/editor_model3d.cpp:111]
bool ed_model3_d_delete_light(EditorState *e, int buffer_id, int light_id);
// bool Model3DSetTexture(int buffer_id, int object_id, const std::string &path, TextureMapKind kind = TextureMapKind::Albedo)  [src/editor_model3d.cpp:112]
//   defaults: kind = TextureMapKind::Albedo
bool ed_model3_d_set_texture(EditorState *e, int buffer_id, int object_id, StrView path, int kind);
// bool Model3DRenameObject(int buffer_id, int object_id, const std::string &name)  [src/editor_model3d.cpp:115]
bool ed_model3_d_rename_object(EditorState *e, int buffer_id, int object_id, StrView name);
// bool Model3DSetVisible(int buffer_id, int object_id, bool visible)  [src/editor_model3d.cpp:118]
bool ed_model3_d_set_visible(EditorState *e, int buffer_id, int object_id, bool visible);
// void Model3DSetSelection(int buffer_id, const std::vector<int> &object_ids)  [src/editor_model3d.cpp:121]
void ed_model3_d_set_selection(EditorState *e, int buffer_id, const EdIntList *object_ids);
// void Model3DSetCamera(int buffer_id, const Model3DCameraParams &params)  [src/editor_model3d.cpp:124]
void ed_model3_d_set_camera(EditorState *e, int buffer_id, const Model3DCameraParams *params);
// void Model3DAnimAddCameraKeyframe(int buffer_id, const Model3DSession::CameraKeyframe &kf)  [src/editor_model3d.cpp:125]
void ed_model3_d_anim_add_camera_keyframe(EditorState *e, int buffer_id, const Model3DCameraKeyframe *kf);
// void Model3DAnimClearCamera(int buffer_id)  [src/editor_model3d.cpp:128]
void ed_model3_d_anim_clear_camera(EditorState *e, int buffer_id);
// void Model3DAnimOrbitCamera(int buffer_id, Vec3f target, float distance, float pitch, float fov, float duration, float start_yaw = 0.0f, float revolutions = 1.0f)  [src/editor_model3d.cpp:129]
//   defaults: start_yaw = 0.0f, revolutions = 1.0f
void ed_model3_d_anim_orbit_camera(EditorState *e, int buffer_id, Model3DVec3 target, float distance, float pitch, float fov, float duration, float start_yaw, float revolutions);
// void Model3DAnimSetCameraTime(int buffer_id, float time)  [src/editor_model3d.cpp:133]
void ed_model3_d_anim_set_camera_time(EditorState *e, int buffer_id, float time);
// void Model3DAnimAddObjectKeyframe(int buffer_id, int object_id, const Model3DSession::ObjectKeyframe &kf)  [src/editor_model3d.cpp:134]
void ed_model3_d_anim_add_object_keyframe(EditorState *e, int buffer_id, int object_id, const Model3DObjectKeyframe *kf);
// void Model3DAnimClearObjectKeyframes(int buffer_id, int object_id)  [src/editor_model3d.cpp:137]
void ed_model3_d_anim_clear_object_keyframes(EditorState *e, int buffer_id, int object_id);
// void Model3DAnimSetObjectTime(int buffer_id, int object_id, float time)  [src/editor_model3d.cpp:140]
void ed_model3_d_anim_set_object_time(EditorState *e, int buffer_id, int object_id, float time);
// void Model3DAnimMoveObject(int buffer_id, int object_id, Vec3f from, Vec3f to, float duration)  [src/editor_model3d.cpp:143]
void ed_model3_d_anim_move_object(EditorState *e, int buffer_id, int object_id, Model3DVec3 from, Model3DVec3 to, float duration);
// bool SaveModel3DFile(Model3DSession &sess, const std::string &path)  [src/editor_model3d.cpp:146]
bool ed_save_model3_d_file(EditorState *e, Model3DSession *sess, StrView path);
// void Model3DSetView(int buffer_id, bool has_show_grid, bool show_grid, bool has_wireframe, bool wireframe, bool has_snap, bool snap, bool has_show_textures, bool show_textures, bool has_unlit, bool unlit)  [src/editor_model3d.cpp:147]
void ed_model3_d_set_view(EditorState *e, int buffer_id, bool has_show_grid, bool show_grid, bool has_wireframe, bool wireframe, bool has_snap, bool snap, bool has_show_textures, bool show_textures, bool has_unlit, bool unlit);
// void Model3DFrameAll(int buffer_id)  [src/editor_model3d.cpp:152]
void ed_model3_d_frame_all(EditorState *e, int buffer_id);
// int Model3DSetTransformsBatch(int buffer_id, const std::vector<Model3DTransformUpdate> &updates)  [src/editor_model3d.cpp:153]
int ed_model3_d_set_transforms_batch(EditorState *e, int buffer_id, const Model3DTransformUpdateList *updates);
// int Model3DSetMaterialsBatch(int buffer_id, const std::vector<Model3DMaterialUpdate> &updates)  [src/editor_model3d.cpp:156]
int ed_model3_d_set_materials_batch(EditorState *e, int buffer_id, const Model3DMaterialUpdateList *updates);
// int Model3DDeleteObjectsBatch(int buffer_id, const std::vector<int> &object_ids, bool cascade = false)  [src/editor_model3d.cpp:159]
//   defaults: cascade = false
int ed_model3_d_delete_objects_batch(EditorState *e, int buffer_id, const EdIntList *object_ids, bool cascade);
// int Model3DDuplicateMirrored(int buffer_id, int object_id, char axis)  [src/editor_model3d.cpp:162]
int ed_model3_d_duplicate_mirrored(EditorState *e, int buffer_id, int object_id, char axis);
// std::vector<int> Model3DRadialArray(int buffer_id, int object_id, int count, char axis)  [src/editor_model3d.cpp:165]
EdIntList ed_model3_d_radial_array(EditorState *e, int buffer_id, int object_id, int count, char axis);
// int Model3DGroupObjects(int buffer_id, const std::vector<int> &object_ids)  [src/editor_model3d.cpp:170]
int ed_model3_d_group_objects(EditorState *e, int buffer_id, const EdIntList *object_ids);
// bool Model3DSetParent(int buffer_id, int object_id, int parent_id)  [src/editor_model3d.cpp:173]
bool ed_model3_d_set_parent(EditorState *e, int buffer_id, int object_id, int parent_id);
// bool Model3DSetVertexPosition(int buffer_id, int object_id, int vertex_index, Vec3f local_position)  [src/editor_model3d.cpp:176]
bool ed_model3_d_set_vertex_position(EditorState *e, int buffer_id, int object_id, int vertex_index, Model3DVec3 local_position);
// bool Model3DDeleteVertices(int buffer_id, int object_id, const std::vector<int> &vertex_indices)  [src/editor_model3d.cpp:179]
bool ed_model3_d_delete_vertices(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices);
// bool Model3DMergeVertices(int buffer_id, int object_id, const std::vector<int> &vertex_indices)  [src/editor_model3d.cpp:182]
bool ed_model3_d_merge_vertices(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices);
// bool Model3DRecalculateNormals(int buffer_id, int object_id)  [src/editor_model3d.cpp:185]
bool ed_model3_d_recalculate_normals(EditorState *e, int buffer_id, int object_id);
// std::vector<int> Model3DSubdivideFaces(int buffer_id, int object_id, const std::vector<int> &vertex_indices)  [src/editor_model3d.cpp:188]
EdIntList ed_model3_d_subdivide_faces(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices);
// std::vector<int> Model3DExtrudeFaces(int buffer_id, int object_id, const std::vector<int> &vertex_indices, float distance)  [src/editor_model3d.cpp:193]
EdIntList ed_model3_d_extrude_faces(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices, float distance);
// bool Model3DDissolveVertex(int buffer_id, int object_id, int vertex_index)  [src/editor_model3d.cpp:199]
bool ed_model3_d_dissolve_vertex(EditorState *e, int buffer_id, int object_id, int vertex_index);
// std::vector<int> Model3DInsetFaces(int buffer_id, int object_id, const std::vector<int> &vertex_indices, float amount)  [src/editor_model3d.cpp:202]
EdIntList ed_model3_d_inset_faces(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices, float amount);
// int Model3DAddVertex(int buffer_id, int object_id, Vec3f local_position)  [src/editor_model3d.cpp:207]
int ed_model3_d_add_vertex(EditorState *e, int buffer_id, int object_id, Model3DVec3 local_position);
// bool Model3DMakeFace(int buffer_id, int object_id, const std::vector<int> &vertex_indices)  [src/editor_model3d.cpp:210]
bool ed_model3_d_make_face(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices);
// int Model3DMergeByDistance(int buffer_id, int object_id, float threshold)  [src/editor_model3d.cpp:213]
int ed_model3_d_merge_by_distance(EditorState *e, int buffer_id, int object_id, float threshold);
// bool Model3DFlipNormals(int buffer_id, int object_id)  [src/editor_model3d.cpp:216]
bool ed_model3_d_flip_normals(EditorState *e, int buffer_id, int object_id);
// void Model3DBumpSceneGeneration(int buffer_id)  [src/editor_model3d.cpp:217]
void ed_model3_d_bump_scene_generation(EditorState *e, int buffer_id);
// bool IsPdfBuffer(int buffer_id) const  [src/editor_pdf.cpp:72]
bool ed_is_pdf_buffer(EditorState *e, int buffer_id);
// const PdfSession * GetPdf(int pane_id) const  [src/editor_pdf.cpp:73]
const PdfSession *ed_get_pdf(EditorState *e, int pane_id);
// PdfSession * GetPdfMutable(int pane_id)  [src/editor_pdf.cpp:74]
PdfSession *ed_get_pdf_mutable(EditorState *e, int pane_id);
// std::string PdfSelectionText(const PdfSession &sess) const  [src/editor_pdf.cpp:145]
Str ed_pdf_selection_text(EditorState *e, const PdfSession *sess);
// int PdfSelectionPage(const PdfSession &sess) const  [src/editor_pdf.cpp:150]
int ed_pdf_selection_page(EditorState *e, const PdfSession *sess);
// bool PdfYankCurrentSelection()  [src/editor_pdf.cpp:152]
bool ed_pdf_yank_current_selection(EditorState *e);
// bool PdfAskPassage(PdfSession &sess, std::string *text, int *page, std::string *source = nullptr)  [src/editor_pdf.cpp:164]
//   defaults: source = nullptr
bool ed_pdf_ask_passage(EditorState *e, PdfSession *sess, Str *text, int *page, Str *source);
// PdfSession * EnsurePdfSession(int pane_id, int buffer_id)  [src/editor_pdf.cpp:77]
PdfSession *ed_ensure_pdf_session(EditorState *e, int pane_id, int buffer_id);
// PdfBufferState * PdfBufferFor(int buffer_id)  [src/editor_pdf.cpp:75;src/editor_pdf.cpp:76]
PdfBufferState *ed_pdf_buffer_for(EditorState *e, int buffer_id);
// const PdfBufferState * PdfBufferFor(int buffer_id) const  [src/editor_pdf.cpp:75;src/editor_pdf.cpp:76]
const PdfBufferState *ed_pdf_buffer_for_2(EditorState *e, int buffer_id);
// PdfSession * AnyPdfSessionForBuffer(int buffer_id)  [src/editor_pdf.cpp:78]
PdfSession *ed_any_pdf_session_for_buffer(EditorState *e, int buffer_id);
// void PdfCaretPlaceAtDevice(int pane_id, int page, double dx, double dy)  [src/editor_pdf.cpp:176]
void ed_pdf_caret_place_at_device(EditorState *e, int pane_id, int page, double dx, double dy);
// int PdfHighlightColorCount() const  [src/editor_pdf.cpp:99]
int ed_pdf_highlight_color_count(EditorState *e);
// const char * PdfHighlightColorName(int index) const  [src/editor_pdf.cpp:100]
const char *ed_pdf_highlight_color_name(EditorState *e, int index);
// void SetPdfHighlightColor(int index)  [src/editor_pdf.cpp:101]
void ed_set_pdf_highlight_color(EditorState *e, int index);
// bool SetPdfHighlightColorByName(const std::string &name)  [src/editor_pdf.cpp:102]
bool ed_set_pdf_highlight_color_by_name(EditorState *e, StrView name);
// void SetPdfNoteLatexPng(const std::string &key, const std::string &png)  [src/editor_pdf.cpp:109]
void ed_set_pdf_note_latex_png(EditorState *e, StrView key, StrView png);
// bool PdfNoteLatexRequested(const std::string &key) const  [src/editor_pdf.cpp:111]
bool ed_pdf_note_latex_requested(EditorState *e, StrView key);
// std::string PdfNoteLatexPng(const std::string &key) const  [src/editor_pdf.cpp:115]
Str ed_pdf_note_latex_png(EditorState *e, StrView key);
// void GotoPdfPage(int buffer_id, int page)  [src/editor_pdf.cpp:80]
void ed_goto_pdf_page(EditorState *e, int buffer_id, int page);
// const mep_cxx::ListField<PdfTextMatch> * PdfFind(int buffer_id, const std::string &query)  [src/editor_pdf.cpp:81]
const PdfTextHitList *ed_pdf_find(EditorState *e, int buffer_id, StrView query);
// void PdfGotoMatch(int buffer_id, int index)  [src/editor_pdf.cpp:84]
void ed_pdf_goto_match(EditorState *e, int buffer_id, int index);
// void ClearPdfSearch(PdfSession &sess)  [src/editor_pdf.cpp:85]
void ed_clear_pdf_search(EditorState *e, PdfSession *sess);
// void GotoPdfPagePane(int pane_id, int page)  [src/editor_pdf.cpp:79]
void ed_goto_pdf_page_pane(EditorState *e, int pane_id, int page);
// void ResizePdfViewport(int pane_id, int w, int h)  [src/editor_pdf.cpp:94]
void ed_resize_pdf_viewport(EditorState *e, int pane_id, int w, int h);
// void FitPdfPage(PdfSession &sess)  [src/editor_pdf.cpp:92]
void ed_fit_pdf_page(EditorState *e, PdfSession *sess);
// void RequestPdfFitPage(int buffer_id)  [src/editor_pdf.cpp:93]
void ed_request_pdf_fit_page(EditorState *e, int buffer_id);
// void EnsurePdfPagesRastered(int pane_id)  [src/editor_pdf.cpp:95]
void ed_ensure_pdf_pages_rastered(EditorState *e, int pane_id);
// bool IsVideoBuffer(int buffer_id) const  [src/editor.cpp:2408]
bool ed_is_video_buffer(EditorState *e, int buffer_id);
// VideoSession * GetVideoMutable(int buffer_id)  [src/editor.cpp:2410]
VideoSession *ed_get_video_mutable(EditorState *e, int buffer_id);
// void OpenVideoInPlace(const std::string &path)  [src/editor.cpp:2420]
void ed_open_video_in_place(EditorState *e, StrView path);
// void EnsureVideoFramesDecoded(int buffer_id)  [src/editor.cpp:2449]
void ed_ensure_video_frames_decoded(EditorState *e, int buffer_id);
// void HandleVideoInput()  [src/editor.cpp:2453]
void ed_handle_video_input(EditorState *e);
// bool IsMusicBuffer(int buffer_id) const  [src/editor_music.cpp:18]
bool ed_is_music_buffer(EditorState *e, int buffer_id);
// MusicSession * GetMusicMutable(int buffer_id)  [src/editor_music.cpp:20]
MusicSession *ed_get_music_mutable(EditorState *e, int buffer_id);
// void OpenMusicInPlace(const std::string &root)  [src/editor_music.cpp:26]
void ed_open_music_in_place(EditorState *e, StrView root);
// void HandleMusicInput()  [src/editor_music.cpp:55]
void ed_handle_music_input(EditorState *e);
// void MusicActivate(MusicSession &sess)  [src/editor_music.cpp:41]
void ed_music_activate(EditorState *e, MusicSession *sess);
// void MusicTogglePlay(MusicSession &sess)  [src/editor_music.cpp:43]
void ed_music_toggle_play(EditorState *e, MusicSession *sess);
// void MusicNext(MusicSession &sess)  [src/editor_music.cpp:45]
void ed_music_next(EditorState *e, MusicSession *sess);
// void MusicPrev(MusicSession &sess)  [src/editor_music.cpp:47]
void ed_music_prev(EditorState *e, MusicSession *sess);
// void MusicSetVolume(MusicSession &sess, float volume)  [src/editor_music.cpp:49]
void ed_music_set_volume(EditorState *e, MusicSession *sess, float volume);
// void MusicPollPlayback(int buffer_id)  [src/editor_music.cpp:51]
void ed_music_poll_playback(EditorState *e, int buffer_id);
// bool IsYoutubeBuffer(int buffer_id) const  [src/editor_youtube.cpp:41]
bool ed_is_youtube_buffer(EditorState *e, int buffer_id);
// std::string SpecialBufferName(int buffer_id) const  [src/editor.cpp:2412]
Str ed_special_buffer_name(EditorState *e, int buffer_id);
// YoutubeSession * GetYoutubeMutable(int buffer_id)  [src/editor_youtube.cpp:43]
YoutubeSession *ed_get_youtube_mutable(EditorState *e, int buffer_id);
// int YoutubeBufferId() const  [src/editor_youtube.cpp:45]
int ed_youtube_buffer_id(EditorState *e);
// void OpenYoutubeInPlace(const std::string &arg)  [src/editor_youtube.cpp:58]
void ed_open_youtube_in_place(EditorState *e, StrView arg);
// void ToggleYoutube()  [src/editor_youtube.cpp:110]
void ed_toggle_youtube(EditorState *e);
// void HandleYoutubeInput()  [src/editor_youtube.cpp:235]
void ed_handle_youtube_input(EditorState *e);
// void YoutubeSearch(YoutubeSession &sess, const std::string &query)  [src/editor_youtube.cpp:140]
void ed_youtube_search(EditorState *e, YoutubeSession *sess, StrView query);
// void YoutubePlayUrl(YoutubeSession &sess, const std::string &url, int result_index)  [src/editor_youtube.cpp:144]
void ed_youtube_play_url(EditorState *e, YoutubeSession *sess, StrView url, int result_index);
// void YoutubePlayResult(YoutubeSession &sess, int index)  [src/editor_youtube.cpp:148]
void ed_youtube_play_result(EditorState *e, YoutubeSession *sess, int index);
// void YoutubeNext(YoutubeSession &sess)  [src/editor_youtube.cpp:176]
void ed_youtube_next(EditorState *e, YoutubeSession *sess);
// void YoutubePrev(YoutubeSession &sess)  [src/editor_youtube.cpp:178]
void ed_youtube_prev(EditorState *e, YoutubeSession *sess);
// void YoutubeNotifyTrack(const YoutubeSession &sess, bool toast = false)  [src/editor_youtube.cpp:150]
//   defaults: toast = false
void ed_youtube_notify_track(EditorState *e, const YoutubeSession *sess, bool toast);
// void YoutubeTogglePause(YoutubeSession &sess)  [src/editor_youtube.cpp:194]
void ed_youtube_toggle_pause(EditorState *e, YoutubeSession *sess);
// void YoutubeSeekTo(YoutubeSession &sess, double sec)  [src/editor_youtube.cpp:196]
void ed_youtube_seek_to(EditorState *e, YoutubeSession *sess, double sec);
// void YoutubeSeekBy(YoutubeSession &sess, double delta)  [src/editor_youtube.cpp:198]
void ed_youtube_seek_by(EditorState *e, YoutubeSession *sess, double delta);
// void YoutubeSetVolume(YoutubeSession &sess, float volume)  [src/editor_youtube.cpp:200]
void ed_youtube_set_volume(EditorState *e, YoutubeSession *sess, float volume);
// void YoutubeToggleMute(YoutubeSession &sess)  [src/editor_youtube.cpp:204]
void ed_youtube_toggle_mute(EditorState *e, YoutubeSession *sess);
// void YoutubeStop(YoutubeSession &sess)  [src/editor_youtube.cpp:138]
void ed_youtube_stop(EditorState *e, YoutubeSession *sess);
// void YoutubePromptSearch(YoutubeSession &sess)  [src/editor_youtube.cpp:208]
void ed_youtube_prompt_search(EditorState *e, YoutubeSession *sess);
// void YoutubePromptOpen(YoutubeSession &sess)  [src/editor_youtube.cpp:223]
void ed_youtube_prompt_open(EditorState *e, YoutubeSession *sess);
// void YoutubePoll(int buffer_id)  [src/editor_youtube.cpp:180]
void ed_youtube_poll(EditorState *e, int buffer_id);
// void YoutubePollOffscreen()  [src/editor_youtube.cpp:182]
void ed_youtube_poll_offscreen(EditorState *e);
// InlineVideo * InlineVideoFor(const std::string &path)  [src/editor_org_render.cpp:27]
InlineVideo *ed_inline_video_for(EditorState *e, StrView path);
// void InlineVideoToggle(InlineVideo &v)  [src/editor_org_render.cpp:31]
void ed_inline_video_toggle(EditorState *e, InlineVideo *v);
// void InlineVideoSeek(InlineVideo &v, double sec)  [src/editor_org_render.cpp:35]
void ed_inline_video_seek(EditorState *e, InlineVideo *v, double sec);
// void InlineVideosTick()  [src/editor_org_render.cpp:39]
void ed_inline_videos_tick(EditorState *e);
// void InlineVideoInvalidate(const std::string &path)  [src/editor_org_render.cpp:43]
void ed_inline_video_invalidate(EditorState *e, StrView path);
// bool MepmlVideoToggleAtCursor()  [src/editor_org_render.cpp:47]
bool ed_mepml_video_toggle_at_cursor(EditorState *e);
// void MepmlVideoRevealTick()  [src/editor_org_render.cpp:51]
void ed_mepml_video_reveal_tick(EditorState *e);
// double YoutubeDuration(const YoutubeSession &sess) const  [src/editor_youtube.cpp:56]
double ed_youtube_duration(EditorState *e, const YoutubeSession *sess);
// void YoutubeCloseSession(YoutubeSession &session)  [src/editor_youtube.cpp:136]
void ed_youtube_close_session(EditorState *e, YoutubeSession *session);
// bool IsMailBuffer(int buffer_id) const  [src/editor_mail.cpp:1595]
bool ed_is_mail_buffer(EditorState *e, int buffer_id);
// bool RunMailCommand(std::string_view name, const std::string &args)  [src/editor_mail.cpp:1620]
bool ed_run_mail_command(EditorState *e, StrView name, StrView args);
// void OpenMailInPlace(const std::string &args)  [src/editor_mail.cpp:1640]
void ed_open_mail_in_place(EditorState *e, StrView args);
// void OpenMailNow(const std::string &args)  [src/editor_mail.cpp:1650]
void ed_open_mail_now(EditorState *e, StrView args);
// void MailShowLog()  [src/editor_mail.cpp:1891]
void ed_mail_show_log(EditorState *e);
// void MailLock()  [src/editor_mail.cpp:1901]
void ed_mail_lock(EditorState *e);
// void MailSetup(const std::string &args = "")  [src/editor_mail.cpp:1689]
//   defaults: args = ""
void ed_mail_setup(EditorState *e, StrView args);
// void MailSignIn(const std::string &args)  [src/editor_mail.cpp:1736]
void ed_mail_sign_in(EditorState *e, StrView args);
// void MailComposeCommand(const std::string &args)  [src/editor_mail.cpp:1772]
void ed_mail_compose_command(EditorState *e, StrView args);
// void MailSendCurrent(bool no_confirm = false)  [src/editor_mail.cpp:1827]
//   defaults: no_confirm = false
void ed_mail_send_current(EditorState *e, bool no_confirm);
// void MailAttach(const std::string &path)  [src/editor_mail.cpp:1784]
void ed_mail_attach(EditorState *e, StrView path);
// void MailDiscard()  [src/editor_mail.cpp:1809]
void ed_mail_discard(EditorState *e);
// void MailTick()  [src/editor_mail.cpp:1907]
void ed_mail_tick(EditorState *e);
// void MailTeardown(int buffer_id)  [src/editor_mail.cpp:1922]
void ed_mail_teardown(EditorState *e, int buffer_id);
// std::string MailPaneTitle(int buffer_id) const  [src/editor_mail.cpp:1603]
Str ed_mail_pane_title(EditorState *e, int buffer_id);
// std::string MailDisplayTitle(int buffer_id, bool short_title) const  [src/editor_mail.cpp:1597]
Str ed_mail_display_title(EditorState *e, int buffer_id, bool short_title);
// bool MailActivate()  [src/editor_mail.cpp:1614]
bool ed_mail_activate(EditorState *e);
// bool MailHandleKey(int cp, int count)  [src/editor_mail.cpp:1605]
bool ed_mail_handle_key(EditorState *e, int cp, int count);
// bool MailHtmlKey(int cp)  [src/editor_mail.cpp:1607]
bool ed_mail_html_key(EditorState *e, int cp);
// bool MailFollowLink(int buffer_id, const std::string &href)  [src/editor_mail.cpp:1609]
bool ed_mail_follow_link(EditorState *e, int buffer_id, StrView href);
// static bool IsMusicFile(const std::string &name)  [src/editor_music.cpp:22]
bool ed_is_music_file(StrView name);
// bool IsHtmlBuffer(int buffer_id) const  [src/editor_html.cpp:112]
bool ed_is_html_buffer(EditorState *e, int buffer_id);
// const HtmlSession * GetHtml(int buffer_id) const  [src/editor_html.cpp:113]
const HtmlSession *ed_get_html(EditorState *e, int buffer_id);
// void RestyleHtmlForViewport(int buffer_id, float viewport_w, float viewport_h, bool dark)  [src/editor_html.cpp:115]
void ed_restyle_html_for_viewport(EditorState *e, int buffer_id, float viewport_w, float viewport_h, bool dark);
// void SyncHtmlViewportState(int buffer_id, float scroll_y, float view_w, float view_h)  [src/editor_html.cpp:118]
void ed_sync_html_viewport_state(EditorState *e, int buffer_id, float scroll_y, float view_w, float view_h);
// void AdvanceHtmlScrollAnimation(int buffer_id, float max_scroll, float dt)  [src/editor_html.cpp:121]
void ed_advance_html_scroll_animation(EditorState *e, int buffer_id, float max_scroll, float dt);
// void ClearHtmlFixedPanels(int buffer_id)  [src/editor_html.cpp:124]
void ed_clear_html_fixed_panels(EditorState *e, int buffer_id);
// void AddHtmlFixedPanel(int buffer_id, DomNode *node, float x, float y, float w, float h, float max_scroll)  [src/editor_html.cpp:125]
void ed_add_html_fixed_panel(EditorState *e, int buffer_id, DomNode *node, float x, float y, float w, float h, float max_scroll);
// bool ScrollHtmlFixedPanelAt(float mouse_x, float mouse_y, float dy)  [src/editor_html.cpp:128]
bool ed_scroll_html_fixed_panel_at(EditorState *e, float mouse_x, float mouse_y, float dy);
// void RequestLinkHints()  [editor.h:2556 (inline)]
void ed_request_link_hints(EditorState *e);
// bool TakeLinkHintRequest()  [editor.h:2568 (inline)]
bool ed_take_link_hint_request(EditorState *e);
// void RequestPanePick(const std::string &path)  [editor.h:2573 (inline)]
void ed_request_pane_pick(EditorState *e, StrView path);
// bool TakePanePickRequest(std::string *out)  [editor.h:2586 (inline)]
bool ed_take_pane_pick_request(EditorState *e, Str *out);
// std::vector<int> HtmlBufferIds() const  [src/editor_html.cpp:131]
EdIntList ed_html_buffer_ids(EditorState *e);
// void ResizeHtmlViewport(int buffer_id, int w, int h)  [src/editor_html.cpp:138]
void ed_resize_html_viewport(EditorState *e, int buffer_id, int w, int h);
// void ClampHtmlScroll(int buffer_id, float max_scroll)  [src/editor_html.cpp:139]
void ed_clamp_html_scroll(EditorState *e, int buffer_id, float max_scroll);
// void AdvanceHtmlMedia(int buffer_id, double seconds)  [src/editor_html.cpp:140]
void ed_advance_html_media(EditorState *e, int buffer_id, double seconds);
// bool PumpHtmlScripts(int buffer_id)  [src/editor_html.cpp:141]
bool ed_pump_html_scripts(EditorState *e, int buffer_id);
// bool SettleHtmlScripts(int buffer_id, int budget_ms)  [src/editor_html.cpp:142]
bool ed_settle_html_scripts(EditorState *e, int buffer_id, int budget_ms);
// bool ClickHtmlNode(int buffer_id, DomNode *node)  [src/editor_html.cpp:144]
bool ed_click_html_node(EditorState *e, int buffer_id, DomNode *node);
// bool HoverHtmlNode(int buffer_id, DomNode *node)  [src/editor_html.cpp:145]
bool ed_hover_html_node(EditorState *e, int buffer_id, DomNode *node);
// const DomNode * HtmlFocusedField(int buffer_id) const  [src/editor_html.cpp:143]
const DomNode *ed_html_focused_field(EditorState *e, int buffer_id);
// void OpenHtmlInPlace(const std::string &origin, const std::string &source, const unsigned char *bytes, size_t len)  [src/editor_html.cpp:147]
void ed_open_html_in_place(EditorState *e, StrView origin, StrView source, const unsigned char *bytes, size_t len);
// void ReloadHtmlBuffer(int buffer_id, const std::string &origin, const std::string &source, const unsigned char *bytes, size_t len)  [src/editor_html.cpp:150]
void ed_reload_html_buffer(EditorState *e, int buffer_id, StrView origin, StrView source, const unsigned char *bytes, size_t len);
// void NavigateHtmlBuffer(int buffer_id, const std::string &origin, const std::string &source, const unsigned char *bytes, size_t len)  [src/editor_html.cpp:154]
void ed_navigate_html_buffer(EditorState *e, int buffer_id, StrView origin, StrView source, const unsigned char *bytes, size_t len);
// bool NavigateHtmlHistory(int buffer_id, int direction)  [src/editor_html.cpp:199]
bool ed_navigate_html_history(EditorState *e, int buffer_id, int direction);
// void BeginHtmlOmnibarEdit(int buffer_id)  [src/editor_html.cpp:158]
void ed_begin_html_omnibar_edit(EditorState *e, int buffer_id);
// std::string HtmlTitle(int buffer_id) const  [src/editor_html.cpp:159]
Str ed_html_title(EditorState *e, int buffer_id);
// std::vector<HtmlSourceLine> HtmlSourceLines(int buffer_id) const  [src/editor_html.cpp:161]
HtmlSourceLineList ed_html_source_lines(EditorState *e, int buffer_id);
// void ScrollHtmlTo(int buffer_id, float y)  [src/editor_html.cpp:178]
void ed_scroll_html_to(EditorState *e, int buffer_id, float y);
// void RequestHtmlLines(int buffer_id)  [src/editor_html.cpp:179]
void ed_request_html_lines(EditorState *e, int buffer_id);
// bool TakeHtmlLinesRequest(int buffer_id)  [src/editor_html.cpp:180]
bool ed_take_html_lines_request(EditorState *e, int buffer_id);
// bool HtmlLinesStale(int buffer_id, float total_h) const  [src/editor_html.cpp:181]
bool ed_html_lines_stale(EditorState *e, int buffer_id, float total_h);
// void SetHtmlLines(int buffer_id, std::vector<HtmlTextLine> lines, float total_h, bool open_picker)  [src/editor_html.cpp:183]
void ed_set_html_lines(EditorState *e, int buffer_id, const HtmlTextLineList *lines, float total_h, bool open_picker);
// const mep_cxx::ListField<HtmlMatch> * HtmlFind(int buffer_id, const std::string &query)  [src/editor_html.cpp:193]
const HtmlMatchList *ed_html_find(EditorState *e, int buffer_id, StrView query);
// void HtmlGotoMatch(int buffer_id, int index)  [src/editor_html.cpp:197]
void ed_html_goto_match(EditorState *e, int buffer_id, int index);
// void HtmlStepMatch(HtmlSession &sess, int delta)  [src/editor_html.cpp:196]
void ed_html_step_match(EditorState *e, HtmlSession *sess, int delta);
// void ClearHtmlSearch(HtmlSession &sess)  [src/editor_html.cpp:198]
void ed_clear_html_search(EditorState *e, HtmlSession *sess);
// void ReloadPdfBuffer(int buffer_id, const unsigned char *bytes, size_t len, bool keep_view = false)  [src/editor_pdf.cpp:218]
//   defaults: keep_view = false
void ed_reload_pdf_buffer(EditorState *e, int buffer_id, const unsigned char *bytes, size_t len, bool keep_view);
// void ReloadOfficeBuffer(int buffer_id, const std::string &path, const unsigned char *bytes, size_t len)  [src/editor_office.cpp:83]
void ed_reload_office_buffer(EditorState *e, int buffer_id, StrView path, const unsigned char *bytes, size_t len);
// void ConvertHtmlBufferToText(int buffer_id)  [src/editor_html.cpp:200]
void ed_convert_html_buffer_to_text(EditorState *e, int buffer_id);
// void ConvertSvgBufferToText(int buffer_id)  [src/editor_image.cpp:90]
void ed_convert_svg_buffer_to_text(EditorState *e, int buffer_id);
// bool ConvertTextBufferToSvg(int buffer_id)  [src/editor_image.cpp:115]
bool ed_convert_text_buffer_to_svg(EditorState *e, int buffer_id);
// int SvgToggleView()  [src/editor_image.cpp:141]
int ed_svg_toggle_view(EditorState *e);
// void SetSvgFont(const unsigned char *ttf, size_t len)  [editor.h:2804 (inline)]
void ed_set_svg_font(EditorState *e, const unsigned char *ttf, size_t len);
// void ConvertTextBufferToHtml(int buffer_id)  [src/editor_html.cpp:201]
void ed_convert_text_buffer_to_html(EditorState *e, int buffer_id);
// bool IsOfficeBuffer(int buffer_id) const  [src/editor_office.cpp:37]
bool ed_is_office_buffer(EditorState *e, int buffer_id);
// int OfficeHostCurrentBuffer() const  [src/editor_office.cpp:27]
int ed_office_host_current_buffer(EditorState *e);
// void OfficeHostEnterCommand()  [src/editor_office.cpp:28]
void ed_office_host_enter_command(EditorState *e);
// bool OfficeHostLeader()  [src/editor_office.cpp:29]
bool ed_office_host_leader(EditorState *e);
// int PdfHostCurrentPane() const  [src/editor_pdf.cpp:44]
int ed_pdf_host_current_pane(EditorState *e);
// int PdfHostCurrentBuffer() const  [src/editor_pdf.cpp:45]
int ed_pdf_host_current_buffer(EditorState *e);
// std::string PdfHostBufferPath(int buffer_id) const  [src/editor_pdf.cpp:46]
Str ed_pdf_host_buffer_path(EditorState *e, int buffer_id);
// void PdfHostEnterCommand()  [src/editor_pdf.cpp:47]
void ed_pdf_host_enter_command(EditorState *e);
// bool PdfHostLeader()  [src/editor_pdf.cpp:48]
bool ed_pdf_host_leader(EditorState *e);
// void PdfHostYank(const std::string &text)  [src/editor_pdf.cpp:55]
void ed_pdf_host_yank(EditorState *e, StrView text);
// bool PdfHostLuaHas(const char *fn) const  [src/editor_pdf.cpp:63]
bool ed_pdf_host_lua_has(EditorState *e, const char *fn);
// void PdfHostLuaCall(const char *fn, int nargs, const std::string &a, const std::string &b, const std::string &c)  [src/editor_pdf.cpp:64]
void ed_pdf_host_lua_call(EditorState *e, const char *fn, int nargs, StrView a, StrView b, StrView c);
// int Model3DHostFindBuffer(const std::string &path) const  [src/editor_model3d.cpp:34]
int ed_model3_d_host_find_buffer(EditorState *e, StrView path);
// int Model3DHostCreateBuffer(const std::string &path)  [src/editor_model3d.cpp:41]
int ed_model3_d_host_create_buffer(EditorState *e, StrView path);
// void Model3DHostShowBuffer(int buffer_id)  [src/editor_model3d.cpp:46]
void ed_model3_d_host_show_buffer(EditorState *e, int buffer_id);
// void Model3DHostEnterCommand()  [src/editor_model3d.cpp:51]
void ed_model3_d_host_enter_command(EditorState *e);
// bool Model3DHostLeader()  [src/editor_model3d.cpp:52]
bool ed_model3_d_host_leader(EditorState *e);
// const OfficeSession * GetOffice(int buffer_id) const  [src/editor_office.cpp:38]
const OfficeSession *ed_get_office(EditorState *e, int buffer_id);
// OfficeSession * GetOfficeMutable(int buffer_id)  [src/editor_office.cpp:39]
OfficeSession *ed_get_office_mutable(EditorState *e, int buffer_id);
// void ResizeOfficeViewport(int buffer_id, int w, int h)  [src/editor_office.cpp:41]
void ed_resize_office_viewport(EditorState *e, int buffer_id, int w, int h);
// void ToggleOfficeFormat(char which)  [src/editor_office.cpp:93]
void ed_toggle_office_format(EditorState *e, char which);
// bool OfficeFormatActive(char which) const  [src/editor_office.cpp:94]
bool ed_office_format_active(EditorState *e, char which);
// void SetOfficeFontFamily(OfficeFontFamily family)  [src/editor_office.cpp:98]
void ed_set_office_font_family(EditorState *e, DocFontFamily family);
// void SetOfficeFontSizePt(float pt)  [src/editor_office.cpp:99]
void ed_set_office_font_size_pt(EditorState *e, float pt);
// void SetOfficeColor(unsigned char r, unsigned char g, unsigned char b)  [src/editor_office.cpp:100]
void ed_set_office_color(EditorState *e, unsigned char r, unsigned char g, unsigned char b);
// void ClearOfficeColor()  [src/editor_office.cpp:101]
void ed_clear_office_color(EditorState *e);
// void SetOfficeHighlight(unsigned char r, unsigned char g, unsigned char b)  [src/editor_office.cpp:102]
void ed_set_office_highlight(EditorState *e, unsigned char r, unsigned char g, unsigned char b);
// void ClearOfficeHighlight()  [src/editor_office.cpp:103]
void ed_clear_office_highlight(EditorState *e);
// void ToggleOfficeSuperscript()  [src/editor_office.cpp:104]
void ed_toggle_office_superscript(EditorState *e);
// void ToggleOfficeSubscript()  [src/editor_office.cpp:105]
void ed_toggle_office_subscript(EditorState *e);
// void SetOfficeAlignment(DocParagraph::Align align)  [src/editor_office.cpp:107]
void ed_set_office_alignment(EditorState *e, DocAlign align);
// bool OfficeAlignmentActive(DocParagraph::Align align) const  [src/editor_office.cpp:108]
bool ed_office_alignment_active(EditorState *e, DocAlign align);
// void SetOfficeListKind(DocParagraph::ListKind kind)  [src/editor_office.cpp:111]
void ed_set_office_list_kind(EditorState *e, DocListKind kind);
// bool OfficeListKindActive(DocParagraph::ListKind kind) const  [src/editor_office.cpp:112]
bool ed_office_list_kind_active(EditorState *e, DocListKind kind);
// void InsertOfficeText(const std::string &utf8)  [src/editor_office.cpp:115]
void ed_insert_office_text(EditorState *e, StrView utf8);
// void InsertOfficeMath()  [src/editor_office.cpp:117]
void ed_insert_office_math(EditorState *e);
// void InsertOfficeTablePrompt()  [src/editor_office.cpp:126]
void ed_insert_office_table_prompt(EditorState *e);
// void InsertOfficeImagePrompt()  [src/editor_office.cpp:140]
void ed_insert_office_image_prompt(EditorState *e);
// void EnterOfficeTable(int table_ref)  [src/editor_office.cpp:161]
void ed_enter_office_table(EditorState *e, int table_ref);
// void ExitOfficeTable()  [src/editor_office.cpp:162]
void ed_exit_office_table(EditorState *e);
// void MoveOfficeTableCell(int dr, int dc)  [src/editor_office.cpp:163]
void ed_move_office_table_cell(EditorState *e, int dr, int dc);
// void SetOfficeScroll(int buffer_id, int scroll_para, int scroll_line_in_para)  [src/editor_office.cpp:42]
void ed_set_office_scroll(EditorState *e, int buffer_id, int scroll_para, int scroll_line_in_para);
// void SetOfficeScrollFollowCursorPara(int buffer_id, int cursor_para)  [src/editor_office.cpp:45]
void ed_set_office_scroll_follow_cursor_para(EditorState *e, int buffer_id, int cursor_para);
// void SetOfficeCursorPara(int buffer_id, int para)  [src/editor_office.cpp:46]
void ed_set_office_cursor_para(EditorState *e, int buffer_id, int para);
// void SetOfficeCursorWrapLines(int buffer_id, int cursor_para, std::vector<std::pair<int, int>> lines)  [src/editor_office.cpp:47]
void ed_set_office_cursor_wrap_lines(EditorState *e, int buffer_id, int cursor_para, const EdIntPairList *lines);
// void SetOfficeZoom(float factor)  [src/editor_office.cpp:164]
void ed_set_office_zoom(EditorState *e, float factor);
// void UndoOffice()  [src/editor_office.cpp:91]
void ed_undo_office(EditorState *e);
// void RedoOffice()  [src/editor_office.cpp:92]
void ed_redo_office(EditorState *e);
// bool IsPresBuffer(int buffer_id) const  [src/editor_pres.cpp:38]
bool ed_is_pres_buffer(EditorState *e, int buffer_id);
// void PresHostEnterCommand()  [src/editor_pres.cpp:27]
void ed_pres_host_enter_command(EditorState *e);
// void PresHostBeginCommand(const char *text)  [src/editor_pres.cpp:28]
void ed_pres_host_begin_command(EditorState *e, const char *text);
// bool PresHostLeader()  [src/editor_pres.cpp:29]
bool ed_pres_host_leader(EditorState *e);
// int PresHostCurrentBuffer() const  [src/editor_pres.cpp:34]
int ed_pres_host_current_buffer(EditorState *e);
// const PresSession * GetPres(int buffer_id) const  [src/editor_pres.cpp:40]
const PresSession *ed_get_pres(EditorState *e, int buffer_id);
// PresSession * GetPresMutable(int buffer_id)  [src/editor_pres.cpp:42]
PresSession *ed_get_pres_mutable(EditorState *e, int buffer_id);
// int NewPresentationBuffer(const std::string &path)  [src/editor_pres.cpp:44]
int ed_new_presentation_buffer(EditorState *e, StrView path);
// pres::Shape * PresSelectedShape(PresSession &sess)  [src/editor_pres.cpp:94]
PresShape *ed_pres_selected_shape(EditorState *e, PresSession *sess);
// pres::Slide * PresCurrentSlide(PresSession &sess)  [src/editor_pres.cpp:93]
PresSlide *ed_pres_current_slide(EditorState *e, PresSession *sess);
// void PresPushUndo(PresSession &sess)  [src/editor_pres.cpp:95]
void ed_pres_push_undo(EditorState *e, PresSession *sess);
// void PresMarkModified(PresSession &sess)  [src/editor_pres.cpp:96]
void ed_pres_mark_modified(EditorState *e, PresSession *sess);
// void PresUndo(PresSession &sess)  [src/editor_pres.cpp:97]
void ed_pres_undo(EditorState *e, PresSession *sess);
// void PresRedo(PresSession &sess)  [src/editor_pres.cpp:98]
void ed_pres_redo(EditorState *e, PresSession *sess);
// void PresGotoSlide(PresSession &sess, int slide)  [src/editor_pres.cpp:99]
void ed_pres_goto_slide(EditorState *e, PresSession *sess, int slide);
// void PresSelect(PresSession &sess, int shape)  [src/editor_pres.cpp:100]
void ed_pres_select(EditorState *e, PresSession *sess, int shape);
// int PresShapeAt(const PresSession &sess, double x, double y) const  [src/editor_pres.cpp:101]
int ed_pres_shape_at(EditorState *e, const PresSession *sess, double x, double y);
// void PresAddSlide(PresSession &sess, bool duplicate)  [src/editor_pres.cpp:102]
void ed_pres_add_slide(EditorState *e, PresSession *sess, bool duplicate);
// void PresDeleteSlide(PresSession &sess)  [src/editor_pres.cpp:103]
void ed_pres_delete_slide(EditorState *e, PresSession *sess);
// void PresMoveSlide(PresSession &sess, int delta)  [src/editor_pres.cpp:104]
void ed_pres_move_slide(EditorState *e, PresSession *sess, int delta);
// void PresAddShape(PresSession &sess, pres::ShapeKind kind)  [src/editor_pres.cpp:105]
void ed_pres_add_shape(EditorState *e, PresSession *sess, PresShapeKind kind);
// bool PresInsertImage(PresSession &sess, const std::string &path)  [src/editor_pres.cpp:106]
bool ed_pres_insert_image(EditorState *e, PresSession *sess, StrView path);
// void PresDeleteShape(PresSession &sess)  [src/editor_pres.cpp:107]
void ed_pres_delete_shape(EditorState *e, PresSession *sess);
// void PresDuplicateShape(PresSession &sess)  [src/editor_pres.cpp:108]
void ed_pres_duplicate_shape(EditorState *e, PresSession *sess);
// void PresCopyShape(PresSession &sess)  [src/editor_pres.cpp:109]
void ed_pres_copy_shape(EditorState *e, PresSession *sess);
// void PresPasteShape(PresSession &sess)  [src/editor_pres.cpp:110]
void ed_pres_paste_shape(EditorState *e, PresSession *sess);
// void PresRestack(PresSession &sess, int delta)  [src/editor_pres.cpp:111]
void ed_pres_restack(EditorState *e, PresSession *sess, int delta);
// void PresToggleStyle(PresSession &sess, char which)  [src/editor_pres.cpp:112]
void ed_pres_toggle_style(EditorState *e, PresSession *sess, char which);
// void PresStepFontSize(PresSession &sess, double factor)  [src/editor_pres.cpp:113]
void ed_pres_step_font_size(EditorState *e, PresSession *sess, double factor);
// void PresSetAlign(PresSession &sess, pres::Align align)  [src/editor_pres.cpp:114]
void ed_pres_set_align(EditorState *e, PresSession *sess, PresAlign align);
// void PresToggleBullets(PresSession &sess)  [src/editor_pres.cpp:115]
void ed_pres_toggle_bullets(EditorState *e, PresSession *sess);
// void PresSetColor(PresSession &sess, int which, const std::string &rgb)  [src/editor_pres.cpp:116]
void ed_pres_set_color(EditorState *e, PresSession *sess, int which, StrView rgb);
// void PresSetBackground(PresSession &sess, const std::string &rgb)  [src/editor_pres.cpp:117]
void ed_pres_set_background(EditorState *e, PresSession *sess, StrView rgb);
// void PresBeginText(PresSession &sess, int para = -1, int off = -1)  [src/editor_pres.cpp:118]
//   defaults: para = -1, off = -1
void ed_pres_begin_text(EditorState *e, PresSession *sess, int para, int off);
// void PresMath(PresSession &sess, const std::string &tex)  [src/editor_pres.cpp:119]
void ed_pres_math(EditorState *e, PresSession *sess, StrView tex);
// void PresEditEquation(PresSession &sess)  [src/editor_pres.cpp:120]
void ed_pres_edit_equation(EditorState *e, PresSession *sess);
// void PresEndText(PresSession &sess)  [src/editor_pres.cpp:121]
void ed_pres_end_text(EditorState *e, PresSession *sess);
// void PresSetShapeText(PresSession &sess, const std::string &text)  [src/editor_pres.cpp:122]
void ed_pres_set_shape_text(EditorState *e, PresSession *sess, StrView text);
// bool PresExport(PresSession &sess, const std::string &path, std::string *error)  [src/editor_pres.cpp:126]
bool ed_pres_export(EditorState *e, PresSession *sess, StrView path, Str *error);
// void PresTogglePresenting(PresSession &sess)  [src/editor_pres.cpp:134]
void ed_pres_toggle_presenting(EditorState *e, PresSession *sess);
// bool IsSheetBuffer(int buffer_id) const  [src/editor_sheet.cpp:19]
bool ed_is_sheet_buffer(EditorState *e, int buffer_id);
// const SheetSession * GetSheet(int buffer_id) const  [src/editor_sheet.cpp:21]
const SheetSession *ed_get_sheet(EditorState *e, int buffer_id);
// SheetSession * GetSheetMutable(int buffer_id)  [src/editor_sheet.cpp:366]
SheetSession *ed_get_sheet_mutable(EditorState *e, int buffer_id);
// SheetView * SheetViewMutable(int buffer_id)  [src/editor_sheet.cpp:370]
SheetView *ed_sheet_view_mutable(EditorState *e, int buffer_id);
// const SheetView * SheetViewFor(int buffer_id)  [src/editor_sheet.cpp:374]
const SheetView *ed_sheet_view_for(EditorState *e, int buffer_id);
// void SetSheetFontMetrics(int buffer_id, float line_height, float char_width = 0.0f)  [src/editor_sheet.cpp:362]
//   defaults: char_width = 0.0f
void ed_set_sheet_font_metrics(EditorState *e, int buffer_id, float line_height, float char_width);
// void SheetSortColumn(int buffer_id, int col, SheetSortKind kind, bool descending)  [src/editor_sheet.cpp:127]
void ed_sheet_sort_column(EditorState *e, int buffer_id, int col, SheetSortMode kind, bool descending);
// void SheetSortClear(int buffer_id)  [src/editor_sheet.cpp:135]
void ed_sheet_sort_clear(EditorState *e, int buffer_id);
// void SheetAddFilter(int buffer_id, const SheetFilter &filter)  [src/editor_sheet.cpp:144]
void ed_sheet_add_filter(EditorState *e, int buffer_id, const SheetFilter *filter);
// void SheetClearFilters(int buffer_id, int col)  [src/editor_sheet.cpp:153]
void ed_sheet_clear_filters(EditorState *e, int buffer_id, int col);
// void SheetFreeze(int buffer_id, int rows, int cols)  [src/editor_sheet.cpp:163]
void ed_sheet_freeze(EditorState *e, int buffer_id, int rows, int cols);
// void SheetSetColumnWidth(int buffer_id, int col, int px)  [src/editor_sheet.cpp:173]
void ed_sheet_set_column_width(EditorState *e, int buffer_id, int col, int px);
// void SheetSetRowHeightPx(int buffer_id, int row, int px)  [src/editor_sheet.cpp:185]
void ed_sheet_set_row_height_px(EditorState *e, int buffer_id, int row, int px);
// void SheetRequestAutofit(int buffer_id, int col)  [src/editor_sheet.cpp:202]
void ed_sheet_request_autofit(EditorState *e, int buffer_id, int col);
// void SheetRequestRowFit(int buffer_id, int row)  [src/editor_sheet.cpp:209]
void ed_sheet_request_row_fit(EditorState *e, int buffer_id, int row);
// void SheetToggleWrap(int buffer_id)  [src/editor_sheet.cpp:216]
void ed_sheet_toggle_wrap(EditorState *e, int buffer_id);
// bool SheetShowAsText(int buffer_id)  [src/editor_sheet.cpp:220]
bool ed_sheet_show_as_text(EditorState *e, int buffer_id);
// bool SheetShowAsGrid(int buffer_id)  [src/editor_sheet.cpp:270]
bool ed_sheet_show_as_grid(EditorState *e, int buffer_id);
// void SheetToggleText(int buffer_id)  [src/editor_sheet.cpp:310]
void ed_sheet_toggle_text(EditorState *e, int buffer_id);
// bool SheetResizeStep(const std::string &direction)  [src/editor_sheet.cpp:75]
bool ed_sheet_resize_step(EditorState *e, StrView direction);
// void SheetYank(int buffer_id, char what)  [src/editor_sheet.cpp:55]
void ed_sheet_yank(EditorState *e, int buffer_id, char what);
// void SheetPaste(int buffer_id)  [src/editor_sheet.cpp:67]
void ed_sheet_paste(EditorState *e, int buffer_id);
// void SheetBeginEdit(int buffer_id, SheetEditStart how)  [src/editor_sheet.cpp:466]
void ed_sheet_begin_edit(EditorState *e, int buffer_id, EditorSheetEditStart how);
// void SheetCommitEdit(int buffer_id)  [src/editor_sheet.cpp:472]
void ed_sheet_commit_edit(EditorState *e, int buffer_id);
// void SheetSetEditCaret(int buffer_id, int byte_offset)  [src/editor_sheet.cpp:477]
void ed_sheet_set_edit_caret(EditorState *e, int buffer_id, int byte_offset);
// void SheetReportStats(int buffer_id, int col)  [src/editor_sheet.cpp:320]
void ed_sheet_report_stats(EditorState *e, int buffer_id, int col);
// bool SheetFind(int buffer_id, const std::string &query, bool forward)  [src/editor_sheet.cpp:331]
bool ed_sheet_find(EditorState *e, int buffer_id, StrView query, bool forward);
// bool SheetApplyViewOrder(int buffer_id, bool force)  [src/editor_sheet.cpp:341]
bool ed_sheet_apply_view_order(EditorState *e, int buffer_id, bool force);
// void SheetSetCursorFromMouse(int buffer_id, int row, int col, bool extend)  [src/editor_sheet.cpp:352]
void ed_sheet_set_cursor_from_mouse(EditorState *e, int buffer_id, int row, int col, bool extend);
// void SheetZoomBy(int buffer_id, float factor)  [src/editor_sheet.cpp:96]
void ed_sheet_zoom_by(EditorState *e, int buffer_id, float factor);
// void SheetZoomReset(int buffer_id)  [src/editor_sheet.cpp:104]
void ed_sheet_zoom_reset(EditorState *e, int buffer_id);
// bool IsNotebookBuffer(int buffer_id) const  [src/editor_notebook.cpp:29]
bool ed_is_notebook_buffer(EditorState *e, int buffer_id);
// const NotebookSession * GetNotebook(int buffer_id) const  [src/editor_notebook.cpp:31]
const NotebookSession *ed_get_notebook(EditorState *e, int buffer_id);
// void NotebookHostKernels(bool configured, NbKernelSpecArray *out) const  [src/editor_notebook.cpp:522]
void ed_notebook_host_kernels(EditorState *e, bool configured, NbKernelSpecArray *out);
// const char * NotebookHostPython() const  [src/editor_notebook.cpp:525]
const char *ed_notebook_host_python(EditorState *e);
// std::string NotebookHostCwd(int buffer_id)  [editor.h:3398 (inline)]
Str ed_notebook_host_cwd(EditorState *e, int buffer_id);
// int NotebookHostCurrentBuffer() const  [editor.h:3399 (inline)]
int ed_notebook_host_current_buffer(EditorState *e);
// CursorPos NotebookHostCursor() const  [editor.h:3400 (inline)]
CursorPos ed_notebook_host_cursor(EditorState *e);
// void NotebookHostReplaceLines(int start, int end, const StrList *lines)  [src/editor_notebook.cpp:593]
void ed_notebook_host_replace_lines(EditorState *e, int start, int end, const StrList *lines);
// void NotebookHostSetCursor(int row, int col, bool clamp)  [src/editor_notebook.cpp:594]
void ed_notebook_host_set_cursor(EditorState *e, int row, int col, bool clamp);
// std::string NotebookHostFigureBase(int buffer_id, int cell_index)  [editor.h:3403 (inline)]
Str ed_notebook_host_figure_base(EditorState *e, int buffer_id, int cell_index);
// std::string NotebookHostCachePath(int buffer_id) const  [editor.h:3404 (inline)]
Str ed_notebook_host_cache_path(EditorState *e, int buffer_id);
// const NotebookSession * NotebookRefresh(int buffer_id)  [src/editor_notebook.cpp:479]
const NotebookSession *ed_notebook_refresh(EditorState *e, int buffer_id);
// int NotebookTrailingSlots(int buffer_id, int row) const  [src/editor_notebook.cpp:45]
int ed_notebook_trailing_slots(EditorState *e, int buffer_id, int row);
// void OpenNotebookInPlace(const std::string &path, const std::string &json_text)  [src/editor_notebook.cpp:47]
void ed_open_notebook_in_place(EditorState *e, StrView path, StrView json_text);
// bool SaveNotebook(int buffer_id, const std::string &io_path, std::string *error)  [src/editor_notebook.cpp:556]
bool ed_save_notebook(EditorState *e, int buffer_id, StrView io_path, Str *error);
// int NotebookCellAtCursor()  [src/editor_notebook.cpp:244]
int ed_notebook_cell_at_cursor(EditorState *e);
// bool NotebookRunCell(int buffer_id, int cell_index)  [src/editor_notebook.cpp:487]
bool ed_notebook_run_cell(EditorState *e, int buffer_id, int cell_index);
// void NotebookRunAll(int buffer_id)  [src/editor_notebook.cpp:495]
void ed_notebook_run_all(EditorState *e, int buffer_id);
// void NotebookRunCellAtCursor(bool advance, bool insert_below)  [src/editor_notebook.cpp:280]
void ed_notebook_run_cell_at_cursor(EditorState *e, bool advance, bool insert_below);
// void NotebookInterrupt(int buffer_id)  [src/editor_notebook.cpp:496]
void ed_notebook_interrupt(EditorState *e, int buffer_id);
// void NotebookRestartKernel(int buffer_id)  [src/editor_notebook.cpp:497]
void ed_notebook_restart_kernel(EditorState *e, int buffer_id);
// void NotebookClearOutputs(int buffer_id, int cell_index)  [src/editor_notebook.cpp:499]
void ed_notebook_clear_outputs(EditorState *e, int buffer_id, int cell_index);
// int NotebookInsertCell(int cell_index, bool below, NotebookCellType type)  [src/editor_notebook.cpp:582]
int ed_notebook_insert_cell(EditorState *e, int cell_index, bool below, NbCellType type);
// void NotebookDeleteCell(int cell_index)  [src/editor_notebook.cpp:586]
void ed_notebook_delete_cell(EditorState *e, int cell_index);
// void NotebookSetCellType(int cell_index, NotebookCellType type)  [src/editor_notebook.cpp:587]
void ed_notebook_set_cell_type(EditorState *e, int cell_index, NbCellType type);
// void NotebookMoveCell(int cell_index, int delta)  [src/editor_notebook.cpp:590]
void ed_notebook_move_cell(EditorState *e, int cell_index, int delta);
// bool NotebookGotoCell(int cell_index)  [src/editor_notebook.cpp:591]
bool ed_notebook_goto_cell(EditorState *e, int cell_index);
// void SetNotebookPython(const std::string &command)  [editor.h:3520 (inline)]
void ed_set_notebook_python(EditorState *e, StrView command);
// void SetNotebookFigPath(const std::string &prefix)  [editor.h:3525 (inline)]
void ed_set_notebook_fig_path(EditorState *e, StrView prefix);
// std::string NotebookFigurePath(int buffer_id, int cell_index, int out_index)  [src/editor_notebook.cpp:193]
Str ed_notebook_figure_path(EditorState *e, int buffer_id, int cell_index, int out_index);
// void NotebookOpenFigure(int buffer_id, int cell_index, int out_index)  [src/editor_notebook.cpp:206]
void ed_notebook_open_figure(EditorState *e, int buffer_id, int cell_index, int out_index);
// void SetNotebookKernels(std::vector<NotebookKernelSpec> specs)  [src/editor_notebook.cpp:337]
void ed_set_notebook_kernels(EditorState *e, const NbKernelSpecArray *specs);
// const std::vector<NotebookKernelSpec> & NotebookKernels() const  [editor.h:3547 (inline)]
const NbKernelSpecArray *ed_notebook_kernels(EditorState *e);
// std::string NotebookDefaultKernelName(int buffer_id) const  [src/editor_notebook.cpp:390]
Str ed_notebook_default_kernel_name(EditorState *e, int buffer_id);
// std::string NotebookCellKernelName(int buffer_id, int cell_index)  [src/editor_notebook.cpp:396]
Str ed_notebook_cell_kernel_name(EditorState *e, int buffer_id, int cell_index);
// bool NotebookSetCellKernel(int buffer_id, int cell_index, const std::string &name)  [src/editor_notebook.cpp:406]
bool ed_notebook_set_cell_kernel(EditorState *e, int buffer_id, int cell_index, StrView name);
// const NotebookSession::KernelProc * NotebookKernelState(int buffer_id, const std::string &name) const  [src/editor_notebook.cpp:433]
const NotebookKernelProc *ed_notebook_kernel_state(EditorState *e, int buffer_id, StrView name);
// std::string NotebookCellLanguageAtRow(int buffer_id, int row)  [src/editor_notebook.cpp:438]
Str ed_notebook_cell_language_at_row(EditorState *e, int buffer_id, int row);
// bool NotebookCellLspContext(int buffer_id, int row, int *first_row, int *end_row, std::string *language)  [src/editor_notebook.cpp:454]
bool ed_notebook_cell_lsp_context(EditorState *e, int buffer_id, int row, int *first_row, int *end_row, Str *language);
// void SetRenderCharMetrics(double char_width, double line_height)  [editor.h:3572 (inline)]
void ed_set_render_char_metrics(EditorState *e, double char_width, double line_height);
// double RenderCharAspect() const  [editor.h:3585 (inline)]
double ed_render_char_aspect(EditorState *e);
// void NotebookCloseSession(int buffer_id)  [src/editor_notebook.cpp:500]
void ed_notebook_close_session(EditorState *e, int buffer_id);
// void OpenRmdSession(int buffer_id)  [src/editor_notebook.cpp:95]
void ed_open_rmd_session(EditorState *e, int buffer_id);
// bool IsRmdNotebook(int buffer_id) const  [src/editor_notebook.cpp:90]
bool ed_is_rmd_notebook(EditorState *e, int buffer_id);
// int NotebookRmdChunkAtCursor()  [src/editor_notebook.cpp:233]
int ed_notebook_rmd_chunk_at_cursor(EditorState *e);
// void NotebookWriteOutputCache(int buffer_id)  [src/editor_notebook.cpp:554]
void ed_notebook_write_output_cache(EditorState *e, int buffer_id);
// void ResizeSheetViewport(int buffer_id, int w, int h)  [src/editor_sheet.cpp:358]
void ed_resize_sheet_viewport(EditorState *e, int buffer_id, int w, int h);
// CellValue EvaluateSheetCell(int buffer_id, int row, int col)  [src/editor_sheet.cpp:378]
//   returns: caller owns (sheet_value_free)
SheetValue ed_evaluate_sheet_cell(EditorState *e, int buffer_id, int row, int col);
// bool IsKanbanViewActive(int buffer_id) const  [src/editor_orgview.cpp:48]
bool ed_is_kanban_view_active(EditorState *e, int buffer_id);
// EditorOrgHost OrgViewHost()  [src/editor_orgview.cpp:9]
EditorOrgHost ed_org_view_host(EditorState *e);
// bool IsGanttViewActive(int buffer_id) const  [src/editor_orgview.cpp:50]
bool ed_is_gantt_view_active(EditorState *e, int buffer_id);
// const KanbanSession * GetKanban(int buffer_id) const  [src/editor_orgview.cpp:52]
const KanbanSession *ed_get_kanban(EditorState *e, int buffer_id);
// KanbanSession * GetKanbanMutable(int buffer_id)  [src/editor_orgview.cpp:54]
KanbanSession *ed_get_kanban_mutable(EditorState *e, int buffer_id);
// bool TerminalChildWantsMouse(int buffer_id)  [src/editor_term.cpp:172]
bool ed_terminal_child_wants_mouse(EditorState *e, int buffer_id);
// bool TerminalChildAnyMotion(int buffer_id)  [src/editor_term.cpp:176]
bool ed_terminal_child_any_motion(EditorState *e, int buffer_id);
// void SendTerminalMouseAt(int buffer_id, int button, int col, int row, bool pressed, bool motion)  [src/editor_term.cpp:181]
void ed_send_terminal_mouse_at(EditorState *e, int buffer_id, int button, int col, int row, bool pressed, bool motion);
// void SetTerminalGridGeometry(int buffer_id, float grid_x, float grid_y, float cell_w, float cell_h, int cols, int rows)  [src/editor_term.cpp:186]
void ed_set_terminal_grid_geometry(EditorState *e, int buffer_id, float grid_x, float grid_y, float cell_w, float cell_h, int cols, int rows);
// void TerminalSelectionPress(int buffer_id, int grid_col, int grid_row)  [src/editor_term.cpp:198]
void ed_terminal_selection_press(EditorState *e, int buffer_id, int grid_col, int grid_row);
// void TerminalSelectionDrag(int buffer_id, int grid_col, int grid_row)  [src/editor_term.cpp:203]
void ed_terminal_selection_drag(EditorState *e, int buffer_id, int grid_col, int grid_row);
// bool TerminalSelectionRelease(int buffer_id)  [src/editor_term.cpp:208]
bool ed_terminal_selection_release(EditorState *e, int buffer_id);
// void TerminalScrollToLive(int buffer_id)  [src/editor_term.cpp:193]
void ed_terminal_scroll_to_live(EditorState *e, int buffer_id);
// void TerminalPasteById(int buffer_id)  [src/editor_term.cpp:230]
void ed_terminal_paste_by_id(EditorState *e, int buffer_id);
// const GanttSession * GetGantt(int buffer_id) const  [src/editor_orgview.cpp:56]
const GanttSession *ed_get_gantt(EditorState *e, int buffer_id);
// GanttSession * GetGanttMutable(int buffer_id)  [src/editor_orgview.cpp:58]
GanttSession *ed_get_gantt_mutable(EditorState *e, int buffer_id);
// std::vector<std::string> KanbanColumns(int buffer_id) const  [src/editor_orgview.cpp:60]
StrList ed_kanban_columns(EditorState *e, int buffer_id);
// std::vector<int> KanbanCardsInColumn(int buffer_id, int column_index) const  [src/editor_orgview.cpp:74]
EdIntList ed_kanban_cards_in_column(EditorState *e, int buffer_id, int column_index);
// std::vector<int> GanttRows(int buffer_id) const  [src/editor_orgview.cpp:80]
EdIntList ed_gantt_rows(EditorState *e, int buffer_id);
// void OpenKanbanView()  [src/editor_orgview.cpp:86]
void ed_open_kanban_view(EditorState *e);
// void OpenGanttView()  [src/editor_orgview.cpp:91]
void ed_open_gantt_view(EditorState *e);
// void CloseOrgView()  [src/editor_orgview.cpp:96]
void ed_close_org_view(EditorState *e);
// void KanbanSetCardColumn(int headline_index, const std::string &new_keyword)  [src/editor_orgview.cpp:101]
void ed_kanban_set_card_column(EditorState *e, int headline_index, StrView new_keyword);
// void KanbanMoveCardBefore(int headline_index, int before_headline_index)  [src/editor_orgview.cpp:106]
void ed_kanban_move_card_before(EditorState *e, int headline_index, int before_headline_index);
// void KanbanRenameCard(int headline_index, const std::string &new_title)  [src/editor_orgview.cpp:111]
void ed_kanban_rename_card(EditorState *e, int headline_index, StrView new_title);
// int KanbanNewCard(const std::string &column_keyword, const std::string &title)  [src/editor_orgview.cpp:116]
int ed_kanban_new_card(EditorState *e, StrView column_keyword, StrView title);
// void KanbanDeleteCard(int headline_index)  [src/editor_orgview.cpp:126]
void ed_kanban_delete_card(EditorState *e, int headline_index);
// void KanbanBeginRenameNewCard(int headline_index)  [src/editor_orgview.cpp:121]
void ed_kanban_begin_rename_new_card(EditorState *e, int headline_index);
// int KanbanAddColumn(const std::string &name)  [src/editor_orgview.cpp:136]
int ed_kanban_add_column(EditorState *e, StrView name);
// void KanbanRenameColumn(int column_index, const std::string &new_name)  [src/editor_orgview.cpp:141]
void ed_kanban_rename_column(EditorState *e, int column_index, StrView new_name);
// void KanbanMoveColumn(int column_index, int before_column)  [src/editor_orgview.cpp:146]
void ed_kanban_move_column(EditorState *e, int column_index, int before_column);
// void KanbanDeleteColumn(int column_index)  [src/editor_orgview.cpp:151]
void ed_kanban_delete_column(EditorState *e, int column_index);
// void GanttShiftHeadline(int headline_index, int delta_days)  [src/editor_orgview.cpp:156]
void ed_gantt_shift_headline(EditorState *e, int headline_index, int delta_days);
// void GanttSetHeadlineDate(int headline_index, bool is_deadline, long long new_day)  [src/editor_orgview.cpp:161]
void ed_gantt_set_headline_date(EditorState *e, int headline_index, bool is_deadline, long long new_day);
// void GanttSetHeadlineProgress(int headline_index, int progress)  [src/editor_orgview.cpp:166]
void ed_gantt_set_headline_progress(EditorState *e, int headline_index, int progress);
// void GanttBeginRename(int headline_index)  [src/editor_orgview.cpp:186]
void ed_gantt_begin_rename(EditorState *e, int headline_index);
// void GanttRenameHeadline(int headline_index, const std::string &new_title)  [src/editor_orgview.cpp:191]
void ed_gantt_rename_headline(EditorState *e, int headline_index, StrView new_title);
// std::string GetLineForLua(int row) const  [src/editor.cpp:10753]
Str ed_get_line_for_lua(EditorState *e, int row);
// void SetLineForLua(int row, const std::string &text)  [src/editor.cpp:10758]
void ed_set_line_for_lua(EditorState *e, int row, StrView text);
// int LineCountForLua() const  [src/editor.cpp:10765]
int ed_line_count_for_lua(EditorState *e);
// std::vector<TodoMatch> TodoScanMatches() const  [src/editor.cpp:10767]
TodoMatchList ed_todo_scan_matches(EditorState *e);
// void DapToggleBreakpoint()  [src/editor.cpp:10780]
void ed_dap_toggle_breakpoint(EditorState *e);
// std::vector<int> DapBreakpointLines(const std::string &filename) const  [src/editor.cpp:10812]
EdIntList ed_dap_breakpoint_lines(EditorState *e, StrView filename);
// bool TermsendRegister(int source, int target)  [src/editor.cpp:10818]
bool ed_termsend_register(EditorState *e, int source, int target);
// int TermsendTarget(int source) const  [src/editor.cpp:10827]
int ed_termsend_target(EditorState *e, int source);
// void TermsendUnregister(int source)  [src/editor.cpp:10835]
void ed_termsend_unregister(EditorState *e, int source);
// std::vector<int> TermsendCandidates() const  [src/editor.cpp:10837]
EdIntList ed_termsend_candidates(EditorState *e);
// bool WriteLinesForPath(const std::string &path, const std::vector<std::string> &updated)  [src/editor_activity.cpp:4]
bool ed_write_lines_for_path(EditorState *e, StrView path, const StrList *updated);
// void SyntaxHighlightFallback(int ns, const std::vector<std::string> &keywords, const std::string &comment_prefix)  [src/editor.cpp:11104]
void ed_syntax_highlight_fallback(EditorState *e, int ns, const StrList *keywords, StrView comment_prefix);
// void SyntaxHighlightCsv(int ns)  [src/editor.cpp:11102]
void ed_syntax_highlight_csv(EditorState *e, int ns);
// bool OrgHighlightEmphasis(int ns, const std::vector<int> *only_rows = nullptr)  [src/editor.cpp:11331]
//   defaults: only_rows = nullptr
bool ed_org_highlight_emphasis(EditorState *e, int ns, EdIntList *only_rows);
// void MdToggleCheckbox()  [src/editor.cpp:11531]
void ed_md_toggle_checkbox(EditorState *e);
// void MdComputeFolds()  [src/editor.cpp:11560]
void ed_md_compute_folds(EditorState *e);
// void MdTableAlign()  [src/editor.cpp:11690]
void ed_md_table_align(EditorState *e);
// void MdTableInsertRow()  [src/editor.cpp:11750]
void ed_md_table_insert_row(EditorState *e);
// void MdTableInsertCol()  [src/editor.cpp:11766]
void ed_md_table_insert_col(EditorState *e);
// void MdConceal(int ns)  [src/editor.cpp:12047]
void ed_md_conceal(EditorState *e, int ns);
// std::vector<std::string> CompletionScanBufferWords(const std::string &prefix) const  [src/editor.cpp:12186]
StrList ed_completion_scan_buffer_words(EditorState *e, StrView prefix);
// CompletionPathPrefix CompletionPathPrefixFor(const std::string &prefix, int col, const std::string &line) const  [src/editor.cpp:12251]
CompletionPathPrefix ed_completion_path_prefix_for(EditorState *e, StrView prefix, int col, StrView line);
// void SnippetSplice(int row, const std::string &before, const std::string &after, const std::vector<std::string> &body)  [src/editor.cpp:12554]
void ed_snippet_splice(EditorState *e, int row, StrView before, StrView after, const StrList *body);
// void SnippetJump(int delta)  [src/editor.cpp:12602]
void ed_snippet_jump(EditorState *e, int delta);
// bool SnippetActive()  [src/editor.cpp:12622]
bool ed_snippet_active(EditorState *e);
// bool SnippetTabJump(bool back)  [src/editor.cpp:12636]
bool ed_snippet_tab_jump(EditorState *e, bool back);
// bool SnippetChoiceCycle(int dir)  [src/editor.cpp:12649]
bool ed_snippet_choice_cycle(EditorState *e, int dir);
// bool SnippetChoiceActive()  [src/editor.cpp:12642]
bool ed_snippet_choice_active(EditorState *e);
// void SnippetSync()  [src/editor.cpp:12370]
void ed_snippet_sync(EditorState *e);
// void SnippetClear()  [src/editor.cpp:12361]
void ed_snippet_clear(EditorState *e);
// static SnipPos SnippetMapPos(SnipPos p, const SnipEdit &ed, bool right_gravity)  [src/editor.cpp:12323]
SnipPos ed_snippet_map_pos(SnipPos p, const SnipEdit *ed, bool right_gravity);
// static void SnippetParse(const std::vector<std::string> &body, std::vector<std::string> *lines_out, std::vector<SnippetStop> *stops_out, std::vector<SnippetMirror> *mirrors_out)  [src/editor.cpp:12303]
void ed_snippet_parse(const StrList *body, StrList *lines_out, SnippetStopList *stops_out, SnippetMirrorList *mirrors_out);
// bool SnippetBeforeInsertKey(int key)  [src/editor.cpp:12678]
bool ed_snippet_before_insert_key(EditorState *e, int key);
// long long InsertTypedCount() const  [editor.h:4254 (inline)]
long long ed_insert_typed_count(EditorState *e);
// SnippetInfo SnippetInfoNow()  [src/editor.cpp:12663]
SnippetInfo ed_snippet_info_now(EditorState *e);
// void PreviewFile(const std::string &path, int max_lines, bool visual = false)  [src/editor.cpp:12705]
//   defaults: visual = false
void ed_preview_file(EditorState *e, StrView path, int max_lines, bool visual);
// std::vector<FileTreeRow> BuildFileTreeRows(const std::string &root, const std::vector<std::string> &expanded_paths, bool show_hidden, const std::vector<std::string> &ignored_relpaths) const  [src/editor.cpp:12791]
FileTreeRowList ed_build_file_tree_rows(EditorState *e, StrView root, const StrList *expanded_paths, bool show_hidden, const StrList *ignored_relpaths);
// std::string ProjectReadmePath(const std::string &dir) const  [src/editor.cpp:12802]
Str ed_project_readme_path(EditorState *e, StrView dir);
// void Colorize()  [src/editor.cpp:12922]
void ed_colorize(EditorState *e);
// std::string UrlUnderCursor() const  [src/editor.cpp:13102]
Str ed_url_under_cursor(EditorState *e);
// std::vector<std::string> ListUrls() const  [src/editor.cpp:13113]
StrList ed_list_urls(EditorState *e);
// void GitGutterRefresh(const std::string &base)  [src/editor_git.cpp:31]
void ed_git_gutter_refresh(EditorState *e, StrView base);
// void GitGutterRefreshBuffer(int buffer_id, const std::string &base)  [src/editor_git.cpp:33]
void ed_git_gutter_refresh_buffer(EditorState *e, int buffer_id, StrView base);
// bool BufferHasFileText(int buffer_id) const  [src/editor.cpp:14023]
bool ed_buffer_has_file_text(EditorState *e, int buffer_id);
// void GitGutterTick(const std::string &base, bool line_hl)  [src/editor_git.cpp:37]
void ed_git_gutter_tick(EditorState *e, StrView base, bool line_hl);
// void GitGutterInvalidate()  [src/editor_git.cpp:41]
void ed_git_gutter_invalidate(EditorState *e);
// void GitGutterClear()  [src/editor_git.cpp:43]
void ed_git_gutter_clear(EditorState *e);
// std::string GitGutterSummary() const  [src/editor_git.cpp:45]
Str ed_git_gutter_summary(EditorState *e);
// int GitNextHunkRow() const  [src/editor_git.cpp:50]
int ed_git_next_hunk_row(EditorState *e);
// int GitPrevHunkRow() const  [src/editor_git.cpp:54]
int ed_git_prev_hunk_row(EditorState *e);
// std::pair<bool, std::string> GitPreviewHunkText() const  [src/editor_git.cpp:58]
//   std::pair<bool, std::string> -> returns .first, *text gets .second (appended to after clearing)
bool ed_git_preview_hunk_text(EditorState *e, Str *text);
// void GitResetHunk(const std::string &base)  [src/editor_git.cpp:65]
void ed_git_reset_hunk(EditorState *e, StrView base);
// void GitStageHunk()  [src/editor_git.cpp:69]
void ed_git_stage_hunk(EditorState *e);
// std::string BufferAbsolutePath(const Buffer &buf) const  [src/editor.cpp:1025]
Str ed_buffer_absolute_path(EditorState *e, const BufferCore *buf);
// std::string OrgDocumentDir() const  [src/editor.cpp:1046]
Str ed_org_document_dir(EditorState *e);
// std::string OrgDocumentBase() const  [src/editor.cpp:1054]
Str ed_org_document_base(EditorState *e);
// std::string OrgResolvePath(const std::string &path) const  [src/editor.cpp:1061]
Str ed_org_resolve_path(EditorState *e, StrView path);
// void OrgImageScan()  [src/editor.cpp:1068]
void ed_org_image_scan(EditorState *e);
// bool OrgLinkScan(int ns, const std::vector<int> *only_rows = nullptr)  [src/editor.cpp:13138]
//   defaults: only_rows = nullptr
bool ed_org_link_scan(EditorState *e, int ns, EdIntList *only_rows);
// const OrgLinkSpanList * OrgLinkSpansForRow(int buffer_id, int row) const  [src/editor.cpp:13263]
const OrgLinkSpanList *ed_org_link_spans_for_row(EditorState *e, int buffer_id, int row);
// bool OrgFollowLinkAt(int row, int col)  [src/editor.cpp:13271]
bool ed_org_follow_link_at(EditorState *e, int row, int col);
// bool OrgFollowLinkTargetOn(int row, const std::string &target)  [src/editor.cpp:13254]
bool ed_org_follow_link_target_on(EditorState *e, int row, StrView target);
// const std::vector<OrgTableGrid> & OrgTables(int buffer_id)  [src/editor.cpp:13301]
const OrgTableGridList *ed_org_tables(EditorState *e, int buffer_id);
// const std::vector<OrgTableGrid> & ScanOrgTables(int buffer_id)  [src/editor.cpp:13327]
const OrgTableGridList *ed_scan_org_tables(EditorState *e, int buffer_id);
// BufferContentKey ContentKeyOf(const Buffer &buf) const  [src/editor_org_cards.cpp:16]
BufferContentKey ed_content_key_of(EditorState *e, const BufferCore *buf);
// void RefreshDocSheets() const  [src/editor_mepml.cpp:171]
void ed_refresh_doc_sheets(EditorState *e);
// std::string_view DocSheetsSignature() const  [src/editor_mepml.cpp:173]
StrView ed_doc_sheets_signature(EditorState *e);
// MepmlParseCache & MepmlCacheEntry(bool with_imports) const  [src/editor_mepml.cpp:326]
MepmlParseCache *ed_mepml_cache_entry(EditorState *e, bool with_imports);
// MepmlParseCache & MepmlCacheView(const EditorMepmlParse *c) const  [src/editor_mepml.cpp:316]
MepmlParseCache *ed_mepml_cache_view(EditorState *e, const EditorMepmlParse *c);
// const mepml::style::Computed & MepmlStyleView(const MepmlComputed *st) const  [src/editor_mepml.cpp:444]
const MepmlComputed *ed_mepml_style_view(EditorState *e, const MepmlComputed *st);
// bool OrgTableAlignAt(int row)  [src/editor.cpp:13513]
bool ed_org_table_align_at(EditorState *e, int row);
// void OrgTableAutoAlign()  [src/editor.cpp:13563]
void ed_org_table_auto_align(EditorState *e);
// static int OrgHeadlineLevelOf(const std::string &line)  [src/editor.cpp:13129]
int ed_org_headline_level_of(StrView line);
// static int OrgHeadingExtraSlotsFor(const std::string &line)  [src/editor.cpp:13131]
int ed_org_heading_extra_slots_for(StrView line);
// OrgLatexFragments OrgLatexScanFragments() const  [src/editor.cpp:1105]
//   returns: caller owns (org_latex_fragments_free)
OrgDocLatexFragments ed_org_latex_scan_fragments(EditorState *e);
// OrgSrcBlock OrgSrcBlockAt(int row) const  [src/editor.cpp:915]
OrgSrcBlock ed_org_src_block_at(EditorState *e, int row);
// std::pair<bool, std::string> LspWordAtCursor() const  [src/editor.cpp:952]
//   std::pair<bool, std::string> -> returns .first, *word gets .second (cleared first)
bool ed_lsp_word_at_cursor(EditorState *e, Str *word);
// void LspApplyTextEdit(int start_line, int start_char, int end_line, int end_char, const std::string &new_text)  [src/editor.cpp:978]
void ed_lsp_apply_text_edit(EditorState *e, int start_line, int start_char, int end_line, int end_char, StrView new_text);
// void LspApplyEditsCurrentBuffer(std::vector<LspTextEdit> edits)  [src/editor.cpp:1005]
void ed_lsp_apply_edits_current_buffer(EditorState *e, const LspTextEditList *edits);
// void ReplaceLinesForLua(int start_row, int end_row, const std::vector<std::string> &lines)  [src/editor.cpp:14037]
void ed_replace_lines_for_lua(EditorState *e, int start_row, int end_row, const StrList *lines);
// void SetBufferLinesForLua(int buffer_id, const std::vector<std::string> &lines, bool reset_undo = false)  [src/editor.cpp:14062;src/editor.cpp:14068]
//   defaults: reset_undo = false
void ed_set_buffer_lines_for_lua(EditorState *e, int buffer_id, const StrList *lines, bool reset_undo);
// void SetBufferLinesForLua(int buffer_id, StrList &lines, bool reset_undo = false)  [src/editor.cpp:14062;src/editor.cpp:14068]
//   defaults: reset_undo = false
void ed_set_buffer_lines_for_lua_2(EditorState *e, int buffer_id, StrList *lines, bool reset_undo);
// CursorPos InsertTextAt(int buffer_id, CursorPos at, const std::string &text)  [src/editor.cpp:14157]
CursorPos ed_insert_text_at(EditorState *e, int buffer_id, CursorPos at, StrView text);
// void SetLineAt(int buffer_id, int row, const std::string &text)  [src/editor.cpp:14116]
void ed_set_line_at(EditorState *e, int buffer_id, int row, StrView text);
// void ReplaceLinesAt(int buffer_id, int start_row, int end_row, const std::vector<std::string> &lines)  [src/editor.cpp:14125]
void ed_replace_lines_at(EditorState *e, int buffer_id, int start_row, int end_row, const StrList *lines);
// CursorPos ClampPositionInBuffer(int buffer_id, CursorPos pos) const  [src/editor.cpp:14108]
CursorPos ed_clamp_position_in_buffer(EditorState *e, int buffer_id, CursorPos pos);
// void PushUndoForBuffer(int buffer_id)  [src/editor.cpp:14103]
void ed_push_undo_for_buffer(EditorState *e, int buffer_id);
// int CreateBufferForLua()  [editor.h:4904 (inline)]
int ed_create_buffer_for_lua(EditorState *e);
// int FindOrCreateBufferForLua(const std::string &path)  [editor.h:4914 (inline)]
int ed_find_or_create_buffer_for_lua(EditorState *e, StrView path);
// void BufferDeleteForLua(int buffer_id, bool force)  [editor.h:4926 (inline)]
void ed_buffer_delete_for_lua(EditorState *e, int buffer_id, bool force);
// void CloseBuffersForRemovedPath(const std::string &path)  [src/editor.cpp:10914]
void ed_close_buffers_for_removed_path(EditorState *e, StrView path);
// void RetargetBuffersForRenamedPath(const std::string &from, const std::string &to)  [src/editor.cpp:10926]
void ed_retarget_buffers_for_renamed_path(EditorState *e, StrView from, StrView to);
// int BufferCountForLua() const  [editor.h:4938 (inline)]
int ed_buffer_count_for_lua(EditorState *e);
// std::string BufferLabelForLua(int buffer_id) const  [src/editor.cpp:14193]
Str ed_buffer_label_for_lua(EditorState *e, int buffer_id);
// std::string DisplayPathForBuffer(const Buffer &buf) const  [src/editor.cpp:14263]
Str ed_display_path_for_buffer(EditorState *e, const BufferCore *buf);
// std::string BufferFilenameForLua(int buffer_id) const  [src/editor.cpp:14283]
Str ed_buffer_filename_for_lua(EditorState *e, int buffer_id);
// void SetBufferFilenameForLua(int buffer_id, const std::string &name)  [src/editor.cpp:14289]
void ed_set_buffer_filename_for_lua(EditorState *e, int buffer_id, StrView name);
// void SetBufferHideLineNumbers(int buffer_id, bool hide)  [src/editor.cpp:14294]
void ed_set_buffer_hide_line_numbers(EditorState *e, int buffer_id, bool hide);
// void SetBufferNoWrap(int buffer_id, bool no_wrap)  [src/editor.cpp:14305]
void ed_set_buffer_no_wrap(EditorState *e, int buffer_id, bool no_wrap);
// void SetBufferUnlisted(int buffer_id, bool unlisted)  [src/editor.cpp:14315]
void ed_set_buffer_unlisted(EditorState *e, int buffer_id, bool unlisted);
// void SetBufferRowCursor(int buffer_id, bool row_cursor)  [src/editor.cpp:14310]
void ed_set_buffer_row_cursor(EditorState *e, int buffer_id, bool row_cursor);
// void SetBufferFooter(int buffer_id, const std::string &text, const std::string &hl)  [src/editor.cpp:14299]
void ed_set_buffer_footer(EditorState *e, int buffer_id, StrView text, StrView hl);
// bool BufferModifiedForLua(int buffer_id) const  [src/editor.cpp:14320]
bool ed_buffer_modified_for_lua(EditorState *e, int buffer_id);
// void SwitchToBufferForLua(int buffer_id)  [src/editor.cpp:14325]
void ed_switch_to_buffer_for_lua(EditorState *e, int buffer_id);
// std::vector<std::string> LuaCommandNames() const  [src/editor.cpp:14332]
StrList ed_lua_command_names(EditorState *e);
// void GetCursorForLua(int *row, int *col) const  [src/editor.cpp:14339]
void ed_get_cursor_for_lua(EditorState *e, int *row, int *col);
// void SetCursorForLua(int row, int col)  [src/editor.cpp:14344]
void ed_set_cursor_for_lua(EditorState *e, int row, int col);
// void InsertTextForLua(const std::string &text)  [src/editor.cpp:14349]
void ed_insert_text_for_lua(EditorState *e, StrView text);
// void ChangeVisualSelectionForLua()  [src/editor.cpp:14397]
void ed_change_visual_selection_for_lua(EditorState *e);
// void EnterNormalForLua()  [src/editor.cpp:14399]
void ed_enter_normal_for_lua(EditorState *e);
// void EnterInsertForLua()  [src/editor.cpp:14401]
void ed_enter_insert_for_lua(EditorState *e);
// bool IsInsertModeForLua() const  [editor.h:5067 (inline)]
bool ed_is_insert_mode_for_lua(EditorState *e);
// void SetStatusMessage(const std::string &msg)  [src/editor_notify.cpp:31]
void ed_set_status_message(EditorState *e, StrView msg);
// void RequestQuit()  [editor.h:5077 (inline)]
void ed_request_quit(EditorState *e);
// void RegisterLuaCommand(const std::string &name, int lua_ref)  [src/editor.cpp:14406]
void ed_register_lua_command(EditorState *e, StrView name, int lua_ref);
// void RegisterLuaMapping(Mode mode, const std::string &key, int lua_ref, const std::string &description = "")  [src/editor.cpp:14410]
//   defaults: description = ""
void ed_register_lua_mapping(EditorState *e, EditorMode mode, StrView key, int lua_ref, StrView description);
// std::vector<MappingDescription> AllMappingDescriptions() const  [src/editor.cpp:14423]
MappingDescriptionList ed_all_mapping_descriptions(EditorState *e);
// void RegisterMod1Mapping(const std::string &key, int lua_ref, bool repeat = false, bool normal_only = false)  [src/editor.cpp:5245]
//   defaults: repeat = false, normal_only = false
void ed_register_mod1_mapping(EditorState *e, StrView key, int lua_ref, bool repeat, bool normal_only);
// void RegisterGMapping(const std::string &key, int lua_ref)  [src/editor.cpp:5249]
void ed_register_g_mapping(EditorState *e, StrView key, int lua_ref);
// void RegisterVisualGMapping(const std::string &key, int lua_ref)  [src/editor.cpp:5250]
void ed_register_visual_g_mapping(EditorState *e, StrView key, int lua_ref);
// void RegisterBracketPrevMapping(const std::string &key, int lua_ref)  [src/editor.cpp:5254]
void ed_register_bracket_prev_mapping(EditorState *e, StrView key, int lua_ref);
// void RegisterBracketNextMapping(const std::string &key, int lua_ref)  [src/editor.cpp:5258]
void ed_register_bracket_next_mapping(EditorState *e, StrView key, int lua_ref);
// void SetMod1(const std::string &name)  [src/editor.cpp:5243]
void ed_set_mod1(EditorState *e, StrView name);
// void NavigatePaneDirection(const std::string &direction)  [src/editor.cpp:4611]
void ed_navigate_pane_direction(EditorState *e, StrView direction);
// void ResizeActivePane(const std::string &direction, float step = 0.0f)  [src/editor.cpp:4690]
//   defaults: step = 0.0f
void ed_resize_active_pane(EditorState *e, StrView direction, float step);
// void SetActivePaneShare(float fraction)  [src/editor.cpp:4969]
void ed_set_active_pane_share(EditorState *e, float fraction);
// void SplitTabBottom(int buffer_id, float share)  [src/editor.cpp:2257]
void ed_split_tab_bottom(EditorState *e, int buffer_id, float share);
// void SplitTabLeft(int buffer_id, float share)  [src/editor.cpp:2261]
void ed_split_tab_left(EditorState *e, int buffer_id, float share);
// void SplitTabRight(int buffer_id, float share)  [src/editor.cpp:2265]
void ed_split_tab_right(EditorState *e, int buffer_id, float share);
// void SplitPaneRight(const std::string &file_arg)  [editor.h:5275 (inline)]
void ed_split_pane_right(EditorState *e, StrView file_arg);
// void SplitPaneBelow(const std::string &file_arg)  [editor.h:5287 (inline)]
void ed_split_pane_below(EditorState *e, StrView file_arg);
// bool FocusPaneByIdForLua(int pane_id)  [src/editor.cpp:5007]
bool ed_focus_pane_by_id_for_lua(EditorState *e, int pane_id);
// void FocusPaneById(int pane_id)  [src/editor.cpp:4982]
void ed_focus_pane_by_id(EditorState *e, int pane_id);
// void MoveBufferTabToPane(int source_pane_id, int buffer_id, int dest_pane_id)  [src/editor.cpp:5051]
void ed_move_buffer_tab_to_pane(EditorState *e, int source_pane_id, int buffer_id, int dest_pane_id);
// void SplitPaneWithBufferTab(int source_pane_id, int buffer_id, int dest_pane_id, SplitDir dir, bool before)  [src/editor.cpp:5070]
void ed_split_pane_with_buffer_tab(EditorState *e, int source_pane_id, int buffer_id, int dest_pane_id, SplitDir dir, bool before);
// void OpenFileInPane(int dest_pane_id, const std::string &path, bool split, SplitDir dir, bool before)  [src/editor.cpp:5095]
void ed_open_file_in_pane(EditorState *e, int dest_pane_id, StrView path, bool split, SplitDir dir, bool before);
// void OpenFileToRight(const std::string &path, int keep_buffer = -1)  [src/editor.cpp:5127]
//   defaults: keep_buffer = -1
void ed_open_file_to_right(EditorState *e, StrView path, int keep_buffer);
// bool CanInsertAtTextCursor() const  [src/editor.cpp:7989]
bool ed_can_insert_at_text_cursor(EditorState *e);
// void OpenBufferInPane(int dest_pane_id, int buffer_id, bool split, SplitDir dir, bool before)  [src/editor.cpp:5138]
void ed_open_buffer_in_pane(EditorState *e, int dest_pane_id, int buffer_id, bool split, SplitDir dir, bool before);
// int OpenBufferBeside(int buffer_id, const std::string &direction)  [src/editor.cpp:5175]
int ed_open_buffer_beside(EditorState *e, int buffer_id, StrView direction);
// bool IsNavigatorPaneBuffer(int buffer_id) const  [src/editor.cpp:5123]
bool ed_is_navigator_pane_buffer(EditorState *e, int buffer_id);
// void SetPaneBorderShare(SplitNode *node, int child_index, float new_share)  [src/editor.cpp:5209]
void ed_set_pane_border_share(EditorState *e, SplitNode *node, int child_index, float new_share);
// float PaneBorderPairTotal(SplitNode *node, int child_index)  [src/editor.cpp:5218]
float ed_pane_border_pair_total(EditorState *e, SplitNode *node, int child_index);
// void OpenTerminalInPlace(const std::string &args)  [src/editor_term.cpp:24]
void ed_open_terminal_in_place(EditorState *e, StrView args);
// void OpenTerminalInPlaceArgv(const char *const *argv, size_t argc, StrView program, StrView title)  [src/editor_term.cpp:28]
void ed_open_terminal_in_place_argv(EditorState *e, const char*const *argv, size_t argc, StrView program, StrView title);
// void LoadFile(const std::string &path, bool force_text = false)  [src/editor.cpp:15129]
//   defaults: force_text = false
void ed_load_file(EditorState *e, StrView path, bool force_text);
// void ReloadCurrentBuffer(bool force)  [src/editor.cpp:15100]
void ed_reload_current_buffer(EditorState *e, bool force);
// void DropUnusedInitialBuffer()  [src/editor.cpp:15396]
void ed_drop_unused_initial_buffer(EditorState *e);
// bool SaveFile(const std::string &path, bool force = false)  [src/editor.cpp:14858]
//   defaults: force = false
bool ed_save_file(EditorState *e, StrView path, bool force);
// std::vector<DirEntry> ListDirectory(const std::string &path) const  [src/editor.cpp:14860]
DirEntryList ed_list_directory(EditorState *e, StrView path);
// std::vector<std::string> ListProjects() const  [src/editor.cpp:14897]
StrList ed_list_projects(EditorState *e);
// bool AddProject(const std::string &path)  [src/editor.cpp:14925]
bool ed_add_project(EditorState *e, StrView path);
// void RemoveProject(const std::string &path)  [src/editor.cpp:14958]
void ed_remove_project(EditorState *e, StrView path);
// void Undo()  [src/editor.cpp:9750]
void ed_undo(EditorState *e);
// void Redo()  [src/editor.cpp:9752]
void ed_redo(EditorState *e);
// void Copy()  [src/editor.cpp:15415]
void ed_copy(EditorState *e);
// void Cut()  [src/editor.cpp:15416]
void ed_cut(EditorState *e);
// void Paste()  [src/editor.cpp:15417]
void ed_paste(EditorState *e);
// std::string SystemClipboardRead()  [src/editor.cpp:5312]
Str ed_system_clipboard_read(EditorState *e);
// void SystemClipboardWrite(const std::string &text)  [src/editor.cpp:5337]
void ed_system_clipboard_write(EditorState *e, StrView text);
// void NewBuffer()  [src/editor.cpp:15419]
void ed_new_buffer(EditorState *e);
// void BeginCommand(const std::string &prefix)  [src/editor.cpp:15431]
void ed_begin_command(EditorState *e, StrView prefix);
// void RunCommand(const std::string &cmd)  [src/editor.cpp:15436]
void ed_run_command(EditorState *e, StrView cmd);
// bool CollaborationActive() const  [src/editor_collab.cpp:23]
bool ed_collaboration_active(EditorState *e);
// std::vector<CollaborationPeerInfo> CollaborationPeers() const  [src/editor_collab.cpp:25]
CollaborationPeerInfoList ed_collaboration_peers(EditorState *e);
// int CollaborationBufferId() const  [editor.h:5635 (inline)]
int ed_collaboration_buffer_id(EditorState *e);
// std::vector<ParticipantInfo> Participants() const  [src/editor_collab.cpp:48]
ParticipantInfoList ed_participants(EditorState *e);
// bool JumpToParticipant(const std::string &id)  [src/editor_collab.cpp:65]
bool ed_jump_to_participant(EditorState *e, StrView id);
// void FocusParticipantPosition(int buffer_id, int row, int col)  [src/editor_collab.cpp:71]
void ed_focus_participant_position(EditorState *e, int buffer_id, int row, int col);
// void BeginPrompt(const std::string &title, const std::string &default_text, int on_done_ref, bool masked = false)  [src/editor.cpp:6142]
//   defaults: masked = false
void ed_begin_prompt(EditorState *e, StrView title, StrView default_text, int on_done_ref, bool masked);
// void BeginPromptNative(const std::string &title, const std::string &default_text, std::function<void(const std::string &)> on_done, bool masked = false)  [src/editor.cpp:6149;src/editor.cpp:6160]
//   defaults: masked = false
//   std::function -> EditorPromptCallback; ownership of on_done.ctx (ctx_free) transfers
void ed_begin_prompt_native(EditorState *e, StrView title, StrView default_text, EditorPromptCallback on_done, bool masked);
// void BeginPromptNative(const std::string &title, const std::string &default_text, EditorPromptCallback on_done, bool masked = false)  [src/editor.cpp:6149;src/editor.cpp:6160]
//   defaults: masked = false
void ed_begin_prompt_native_2(EditorState *e, StrView title, StrView default_text, EditorPromptCallback on_done, bool masked);
// void BeginConfirm(const std::string &message, bool default_yes, int on_done_ref)  [src/editor.cpp:6169]
void ed_begin_confirm(EditorState *e, StrView message, bool default_yes, int on_done_ref);
// void BeginConfirmNative(const std::string &message, bool default_yes, std::function<void(bool)> on_done, bool danger = false)  [src/editor.cpp:6175;src/editor.cpp:6186]
//   defaults: danger = false
//   std::function -> EditorConfirmCallback; ownership of on_done.ctx (ctx_free) transfers
void ed_begin_confirm_native(EditorState *e, StrView message, bool default_yes, EditorConfirmCallback on_done, bool danger);
// void BeginConfirmNative(const std::string &message, bool default_yes, EditorConfirmCallback on_done, bool danger = false)  [src/editor.cpp:6175;src/editor.cpp:6186]
//   defaults: danger = false
void ed_begin_confirm_native_2(EditorState *e, StrView message, bool default_yes, EditorConfirmCallback on_done, bool danger);
// void BeginSelect(const std::string &title, std::vector<std::string> items, int on_done_ref, int on_key_ref = 0)  [src/editor.cpp:6195]
//   defaults: on_key_ref = 0
void ed_begin_select(EditorState *e, StrView title, const StrList *items, int on_done_ref, int on_key_ref);
// void BeginPreview(const std::string &title, const std::string &text)  [src/editor.cpp:6202]
void ed_begin_preview(EditorState *e, StrView title, StrView text);
// void UpdatePreview(const std::string &text)  [src/editor.cpp:6489]
void ed_update_preview(EditorState *e, StrView text);
// void SetPreviewAction(int key_cp, const std::string &hint, int on_action_ref)  [src/editor.cpp:6494]
void ed_set_preview_action(EditorState *e, int key_cp, StrView hint, int on_action_ref);
// const std::string & PreviewActionHint() const  [editor.h:5789 (inline)]
StrView ed_preview_action_hint(EditorState *e);
// int PreviewActionKey() const  [editor.h:5793 (inline)]
int ed_preview_action_key(EditorState *e);
// const std::string & PromptTitle() const  [editor.h:5797 (inline)]
StrView ed_prompt_title(EditorState *e);
// std::string_view PromptInput() const  [editor.h:5804 (inline)]
StrView ed_prompt_input(EditorState *e);
// size_t PromptCursor() const  [editor.h:5809 (inline)]
size_t ed_prompt_cursor(EditorState *e);
// bool PromptMasked() const  [editor.h:5814 (inline)]
bool ed_prompt_masked(EditorState *e);
// const std::string & ConfirmMessage() const  [editor.h:5819 (inline)]
StrView ed_confirm_message(EditorState *e);
// bool ConfirmDefaultYes() const  [editor.h:5824 (inline)]
bool ed_confirm_default_yes(EditorState *e);
// bool ConfirmDanger() const  [editor.h:5829 (inline)]
bool ed_confirm_danger(EditorState *e);
// const std::string & SelectTitle() const  [editor.h:5834 (inline)]
StrView ed_select_title(EditorState *e);
// const std::vector<std::string> & SelectItems() const  [editor.h:5839 (inline)]
const StrList *ed_select_items(EditorState *e);
// int SelectIndex() const  [editor.h:5844 (inline)]
int ed_select_index(EditorState *e);
// const std::string & PreviewTitle() const  [editor.h:5849 (inline)]
StrView ed_preview_title(EditorState *e);
// bool IsPreviewOpen() const  [editor.h:5854 (inline)]
bool ed_is_preview_open(EditorState *e);
// void ClosePreview()  [src/editor.cpp:6501]
void ed_close_preview(EditorState *e);
// const std::string & PreviewClosedByLeader() const  [editor.h:5862 (inline)]
StrView ed_preview_closed_by_leader(EditorState *e);
// const std::string & PreviewText() const  [editor.h:5872 (inline)]
StrView ed_preview_text(EditorState *e);
// bool ApplyTheme(const std::string &name)  [src/editor_theme.cpp:3]
bool ed_apply_theme(EditorState *e, StrView name);
// const char * CurrentThemeName() const  [editor.h:5894 (inline)]
const char *ed_current_theme_name(EditorState *e);
// std::vector<std::string> ThemeNames() const  [src/editor_theme.cpp:7]
StrList ed_theme_names(EditorState *e);
// int ThemeEpoch() const  [editor.h:5904 (inline)]
int ed_theme_epoch(EditorState *e);
// bool ResolveHighlight(const std::string &name, ThemeColor *out) const  [src/editor_theme.cpp:14]
bool ed_resolve_highlight(EditorState *e, StrView name, ThemeColor *out);
// bool ThemePalette(const std::string &name, Palette *out) const  [src/editor_theme.cpp:18]
bool ed_theme_palette(EditorState *e, StrView name, Palette *out);
// ThemeColor ResolveVTermColor(const VTermColor &c, bool is_fg) const  [src/editor_term.cpp:139]
ThemeColor ed_resolve_v_term_color(EditorState *e, const VTermColor *c, bool is_fg);
// int CreateNamespace(const std::string &name)  [src/editor.cpp:6631]
int ed_create_namespace(EditorState *e, StrView name);
// void ClearNamespace(int ns)  [src/editor.cpp:6639]
void ed_clear_namespace(EditorState *e, int ns);
// int AddDecoration(int ns, Decoration deco)  [src/editor.cpp:6641]
int ed_add_decoration(EditorState *e, int ns, Decoration deco);
// void ReserveDecorations(int ns, size_t extra)  [editor.h:5979 (inline)]
void ed_reserve_decorations(EditorState *e, int ns, size_t extra);
// bool SpellLoad(const std::string &dict_path, const std::string &good_path, const std::string &wrong_path)  [src/editor.cpp:1742]
bool ed_spell_load(EditorState *e, StrView dict_path, StrView good_path, StrView wrong_path);
// bool SpellReady() const  [editor.h:5996 (inline)]
bool ed_spell_ready(EditorState *e);
// bool SpellIsBad(const std::string &word) const  [editor.h:5997 (inline)]
bool ed_spell_is_bad(EditorState *e, StrView word);
// std::vector<std::string> SpellSuggest(const std::string &word) const  [editor.h:5998 (inline)]
StrList ed_spell_suggest(EditorState *e, StrView word);
// void SpellAddGood(const std::string &word)  [editor.h:5999 (inline)]
void ed_spell_add_good(EditorState *e, StrView word);
// void SpellAddWrong(const std::string &word)  [editor.h:6000 (inline)]
void ed_spell_add_wrong(EditorState *e, StrView word);
// bool SpellEnabled() const  [editor.h:6001 (inline)]
bool ed_spell_enabled(EditorState *e);
// void SetSpellEnabled(bool on)  [editor.h:6002 (inline)]
void ed_set_spell_enabled(EditorState *e, bool on);
// int FixSpellingInVisualSelection()  [src/editor.cpp:1683]
int ed_fix_spelling_in_visual_selection(EditorState *e);
// std::vector<OrgLiteralSpan> BufferLiteralSpans() const  [src/editor.cpp:1639]
OrgLiteralSpanList ed_buffer_literal_spans(EditorState *e);
// int FixSpellingWordUnderCursor()  [src/editor.cpp:1713]
int ed_fix_spelling_word_under_cursor(EditorState *e);
// const DecorationNamespaces & CurrentBufferDecorations() const  [src/editor.cpp:6645]
const IntMap *ed_current_buffer_decorations(EditorState *e);
// void ClearNamespaceInBuffer(int buffer_id, int ns)  [src/editor.cpp:6654]
void ed_clear_namespace_in_buffer(EditorState *e, int buffer_id, int ns);
// int AddDecorationToBuffer(int buffer_id, int ns, Decoration deco)  [src/editor.cpp:6659]
int ed_add_decoration_to_buffer(EditorState *e, int buffer_id, int ns, Decoration deco);
// void ToggleFoldAtCursor()  [src/editor_fold.cpp:10]
void ed_toggle_fold_at_cursor(EditorState *e);
// void ToggleFoldAtRow(int row)  [src/editor_fold.cpp:16]
void ed_toggle_fold_at_row(EditorState *e, int row);
// void ToggleFoldStartingAt(int row)  [src/editor_fold.cpp:20]
void ed_toggle_fold_starting_at(EditorState *e, int row);
// void CreateFold(int start_row, int end_row, bool closed, const std::string &provider = "manual")  [src/editor_fold.cpp:27]
//   defaults: provider = "manual"
void ed_create_fold(EditorState *e, int start_row, int end_row, bool closed, StrView provider);
// static void NormalizeFolds(Buffer &buf)  [src/editor_fold.cpp:34]
void ed_normalize_folds(BufferCore *buf);
// static void NormalizeFoldsIfStale(Buffer &buf)  [src/editor_fold.cpp:38]
void ed_normalize_folds_if_stale(BufferCore *buf);
// void ClearFoldsFromProvider(const std::string &provider)  [src/editor_fold.cpp:42]
void ed_clear_folds_from_provider(EditorState *e, StrView provider);
// void OpenFoldsAtRow(int row, bool recursive)  [src/editor_fold.cpp:46]
void ed_open_folds_at_row(EditorState *e, int row, bool recursive);
// void CloseFoldsAtRow(int row, bool recursive)  [src/editor_fold.cpp:50]
void ed_close_folds_at_row(EditorState *e, int row, bool recursive);
// void ToggleFoldsAtRowRecursive(int row)  [src/editor_fold.cpp:55]
void ed_toggle_folds_at_row_recursive(EditorState *e, int row);
// void DeleteFoldAtRow(int row, bool recursive)  [src/editor_fold.cpp:60]
void ed_delete_fold_at_row(EditorState *e, int row, bool recursive);
// void DeleteAllFolds()  [src/editor_fold.cpp:64]
void ed_delete_all_folds(EditorState *e);
// void OpenFoldsToRevealRow(int row)  [src/editor_fold.cpp:68]
void ed_open_folds_to_reveal_row(EditorState *e, int row);
// int NextFoldStartRow(int row) const  [src/editor_fold.cpp:72]
int ed_next_fold_start_row(EditorState *e, int row);
// int PrevFoldEndRow(int row) const  [src/editor_fold.cpp:76]
int ed_prev_fold_end_row(EditorState *e, int row);
// void SetFoldsEnabled(bool enabled)  [src/editor_fold.cpp:80]
void ed_set_folds_enabled(EditorState *e, bool enabled);
// bool FoldsEnabled() const  [editor.h:6174 (inline)]
bool ed_folds_enabled(EditorState *e);
// void RecomputeLazyFoldProviders()  [src/editor_fold.cpp:84]
void ed_recompute_lazy_fold_providers(EditorState *e);
// void UpdateFolds()  [src/editor_fold.cpp:99]
void ed_update_folds(EditorState *e);
// void SnapCursorOutOfClosedFold()  [src/editor_fold.cpp:109]
void ed_snap_cursor_out_of_closed_fold(EditorState *e);
// void ResolveCaretRepeat(double *delay_sec, double *interval_sec) const  [src/editor.cpp:5275]
void ed_resolve_caret_repeat(EditorState *e, double *delay_sec, double *interval_sec);
// int FoldAwareOpenRow(int row, bool below) const  [src/editor_fold.cpp:105]
int ed_fold_aware_open_row(EditorState *e, int row, bool below);
// bool FoldPrefixPending() const  [editor.h:6224 (inline)]
bool ed_fold_prefix_pending(EditorState *e);
// double FoldPrefixPendingSince() const  [editor.h:6232 (inline)]
double ed_fold_prefix_pending_since(EditorState *e);
// bool IsRowHiddenByFold(int row, int *fold_start_row) const  [src/editor_fold.cpp:116]
bool ed_is_row_hidden_by_fold(EditorState *e, int row, int *fold_start_row);
// void SnapPaneCursorsOutOfClosedFolds(int buffer_id)  [src/editor_fold.cpp:122]
void ed_snap_pane_cursors_out_of_closed_folds(EditorState *e, int buffer_id);
// std::span<const Fold> CurrentBufferFolds() const  [editor.h:6260 (inline)]
const FoldList *ed_current_buffer_folds(EditorState *e);
// int StepVisibleRow(int row, int dir) const  [src/editor_fold.cpp:135]
int ed_step_visible_row(EditorState *e, int row, int dir);
// void RecomputeOrgFolds()  [src/editor_fold.cpp:166]
void ed_recompute_org_folds(EditorState *e);
// bool IsOrgBuffer() const  [src/editor_fold.cpp:139]
bool ed_is_org_buffer(EditorState *e);
// bool IsMepmlBuffer() const  [src/editor_mepml.cpp:129]
bool ed_is_mepml_buffer(EditorState *e);
// static int HeadingLevelForRow(const Buffer &buf, int row)  [src/editor_fold_test.cpp:815;src/editor_mepml.cpp:140]
int ed_heading_level_for_row(const BufferCore *buf, int row);
// static int HeadingExtraSlotsForLevel(int level)  [src/editor_mepml.cpp:142]
int ed_heading_extra_slots_for_level(int level);
// static OrgHeadingStyle HeadingStyleForRow(const Buffer &buf, int row)  [src/editor_fold_test.cpp:822;src/editor_mepml.cpp:144;src/ui_pane.cpp:6579]
OrgHeadingStyle ed_heading_style_for_row(const BufferCore *buf, int row);
// static int HeadingExtraSlotsForRow(const Buffer &buf, int row)  [src/editor_mepml.cpp:150]
int ed_heading_extra_slots_for_row(const BufferCore *buf, int row);
// static int HeadingHideLenForRow(const Buffer &buf, int row)  [src/editor_mepml.cpp:152]
int ed_heading_hide_len_for_row(const BufferCore *buf, int row);
// static int HeadingIndentColsForRow(const Buffer &buf, int row)  [src/editor_mepml.cpp:162;src/ui_pane.cpp:4812]
int ed_heading_indent_cols_for_row(const BufferCore *buf, int row);
// int RowTopPadSlots(const Buffer &buf, int row, int text_cols) const  [src/editor_mepml.cpp:213]
int ed_row_top_pad_slots(EditorState *e, const BufferCore *buf, int row, int text_cols);
// int RowHeadroomSlots(const Buffer &buf, int row, int text_cols) const  [src/editor_mepml.cpp:231]
int ed_row_headroom_slots(EditorState *e, const BufferCore *buf, int row, int text_cols);
// static std::vector<int> MepmlTabStripLines(const Buffer::MepmlTabRow &row, int cols)  [src/editor_mepml.cpp:215;src/ui_pane.cpp:9166]
EdIntList ed_mepml_tab_strip_lines(const MepmlTabRow *row, int cols);
// static std::vector<std::pair<int, int>> MepmlTabPins(const Buffer &buf, int top_row)  [src/editor_mepml.cpp:221]
EdIntPairList ed_mepml_tab_pins(const BufferCore *buf, int top_row);
// void MepmlColumnsPlace(const Pane &pane, const Buffer &buf, int wrap_cols) const  [src/editor_mepml.cpp:193]
void ed_mepml_columns_place(EditorState *e, const Pane *pane, const BufferCore *buf, int wrap_cols);
// int MepmlRowCols(const Buffer &buf, int row, int cols) const  [editor.h:6372 (inline)]
int ed_mepml_row_cols(EditorState *e, const BufferCore *buf, int row, int cols);
// InlineMathPad InlineMathPadFor(const Buffer &buf, int row) const  [src/editor_mepml.cpp:235]
InlineMathPad ed_inline_math_pad_for(EditorState *e, const BufferCore *buf, int row);
// int RowMathExtraSlots(const Buffer &buf, int row, int sublines, int wrap_cols, int cursor_row) const  [src/editor_mepml.cpp:241]
int ed_row_math_extra_slots(EditorState *e, const BufferCore *buf, int row, int sublines, int wrap_cols, int cursor_row);
// int RowLinePitchSlots(const Buffer &buf, int row) const  [src/editor_mepml.cpp:249]
int ed_row_line_pitch_slots(EditorState *e, const BufferCore *buf, int row);
// float InlineMathTopOffset(const Buffer::OrgLatexInlineSpan &span) const  [src/editor_mepml.cpp:233]
float ed_inline_math_top_offset(EditorState *e, const OrgLatexInlineSpan *span);
// int MepmlTableImageBoxes(const Buffer &buf, int row, std::vector<MepmlCellImageBox> *out) const  [src/editor_mepml.cpp:251]
int ed_mepml_table_image_boxes(EditorState *e, const BufferCore *buf, int row, MepmlCellImageBoxList *out);
// const Buffer::MepmlVirtualBlock * MepmlVirtualBlockForRow(const Buffer &buf, int row, int cursor_row) const  [src/editor_mepml.cpp:270]
const MepmlVirtualBlock *ed_mepml_virtual_block_for_row(EditorState *e, const BufferCore *buf, int row, int cursor_row);
// void MepmlScan(int ns, bool own_diagnostics = true)  [src/editor_mepml.cpp:491]
//   defaults: own_diagnostics = true
void ed_mepml_scan(EditorState *e, int ns, bool own_diagnostics);
// bool MepmlTerminalStop(int run_id)  [src/editor_mepml.cpp:700]
bool ed_mepml_terminal_stop(EditorState *e, int run_id);
// int MepmlTerminalRunAt(int row) const  [src/editor_mepml.cpp:702]
int ed_mepml_terminal_run_at(EditorState *e, int row);
// bool MepmlTerminalFocus(int run_id)  [src/editor_mepml.cpp:704]
bool ed_mepml_terminal_focus(EditorState *e, int run_id);
// const EditorTerminalSession * MepmlTerminalSession(int run_id) const  [src/editor_mepml.cpp:706]
const EditorTerminalSession *ed_mepml_terminal_session(EditorState *e, int run_id);
// int MepmlTerminalFocused() const  [editor.h:6474 (inline)]
int ed_mepml_terminal_focused(EditorState *e);
// void MepmlTerminalsTick()  [src/editor_mepml.cpp:711]
void ed_mepml_terminals_tick(EditorState *e);
// void MepmlPresentStop()  [src/editor_mepml.cpp:793]
void ed_mepml_present_stop(EditorState *e);
// bool MepmlPresentActive() const  [editor.h:6499 (inline)]
bool ed_mepml_present_active(EditorState *e);
// int MepmlPresentViewBuffer() const  [editor.h:6500 (inline)]
int ed_mepml_present_view_buffer(EditorState *e);
// bool MepmlPresentFullscreen() const  [editor.h:6502 (inline)]
bool ed_mepml_present_fullscreen(EditorState *e);
// bool IsMepmlPresentPane(int pane_id, int buffer_id) const  [editor.h:6506 (inline)]
bool ed_is_mepml_present_pane(EditorState *e, int pane_id, int buffer_id);
// bool MepmlPresentCaret() const  [editor.h:6513 (inline)]
bool ed_mepml_present_caret(EditorState *e);
// bool MepmlPresentShowing() const  [editor.h:6514 (inline)]
bool ed_mepml_present_showing(EditorState *e);
// void MepmlPresentGoto(int page)  [src/editor_mepml.cpp:783]
void ed_mepml_present_goto(EditorState *e, int page);
// int MepmlPresentPage() const  [editor.h:6525 (inline)]
int ed_mepml_present_page(EditorState *e);
// int MepmlPresentPageCount() const  [editor.h:6526 (inline)]
int ed_mepml_present_page_count(EditorState *e);
// void MepmlPresentSetFullscreen(bool on)  [src/editor_mepml.cpp:784]
void ed_mepml_present_set_fullscreen(EditorState *e, bool on);
// void MepmlPresentSetCaret(bool on)  [src/editor_mepml.cpp:785]
void ed_mepml_present_set_caret(EditorState *e, bool on);
// bool MepmlPresentScroll(int slots)  [src/editor_mepml.cpp:786]
bool ed_mepml_present_scroll(EditorState *e, int slots);
// bool MepmlPresentOverflow(int *top, int *visible, int *total) const  [editor.h:6542 (inline)]
bool ed_mepml_present_overflow(EditorState *e, int *top, int *visible, int *total);
// void MepmlPresentRebuild()  [src/editor_mepml.cpp:792]
void ed_mepml_present_rebuild(EditorState *e);
// bool HandleMepmlPresentInput()  [src/editor_mepml.cpp:795]
bool ed_handle_mepml_present_input(EditorState *e);
// void MepmlPresentTick()  [src/editor_mepml.cpp:794]
void ed_mepml_present_tick(EditorState *e);
// bool MepmlPresentRunBlocks(int view_row)  [src/editor_mepml.cpp:798]
bool ed_mepml_present_run_blocks(EditorState *e, int view_row);
// int MepmlPresentSourceFence(int run_id) const  [src/editor_mepml.cpp:796]
int ed_mepml_present_source_fence(EditorState *e, int run_id);
// int MepmlPresentRunningAt(int fence) const  [src/editor_mepml.cpp:797]
int ed_mepml_present_running_at(EditorState *e, int fence);
// void SetNativeWindowHandle(void *handle)  [editor.h:6579 (inline)]
void ed_set_native_window_handle(EditorState *e, void *handle);
// bool MepmlIsGuiRun(int run_id) const  [editor.h:6589 (inline)]
bool ed_mepml_is_gui_run(EditorState *e, int run_id);
// bool MepmlGuiViewOf(int run_id, MepmlGuiView *out) const  [src/editor_mepml.cpp:736]
bool ed_mepml_gui_view_of(EditorState *e, int run_id, MepmlGuiView *out);
// void MepmlGuiPlace(int run_id, const mep::gui_embed::Rect &full, const mep::gui_embed::Rect &clip)  [src/editor_mepml.cpp:745]
void ed_mepml_gui_place(EditorState *e, int run_id, const GuiEmbedRect *full, const GuiEmbedRect *clip);
// void MepmlGuisEndFrame()  [src/editor_mepml.cpp:751]
void ed_mepml_guis_end_frame(EditorState *e);
// void MepmlGuisTick()  [src/editor_mepml.cpp:753]
void ed_mepml_guis_tick(EditorState *e);
// void OpenExecInPlace(const std::string &args)  [src/editor_exec.cpp:35]
void ed_open_exec_in_place(EditorState *e, StrView args);
// bool OpenBrowserInPlace(const std::string &target, std::string *error = nullptr)  [src/editor_exec.cpp:54]
//   defaults: error = nullptr
bool ed_open_browser_in_place(EditorState *e, StrView target, Str *error);
// bool BrowserAction(const std::string &action, const std::string &arg = "")  [src/editor_exec.cpp:109]
//   defaults: arg = ""
bool ed_browser_action(EditorState *e, StrView action, StrView arg);
// bool BrowserUrl(std::string *url)  [src/editor_exec.cpp:121]
bool ed_browser_url(EditorState *e, Str *url);
// bool IsExecAppBuffer(int buffer_id) const  [src/editor_exec.cpp:21]
bool ed_is_exec_app_buffer(EditorState *e, int buffer_id);
// bool ExecAppViewOf(int buffer_id, ExecAppView *out) const  [src/editor_exec.cpp:129]
bool ed_exec_app_view_of(EditorState *e, int buffer_id, ExecAppView *out);
// void ExecAppPlace(int buffer_id, const mep::gui_embed::Rect &full, const mep::gui_embed::Rect &clip)  [src/editor_exec.cpp:144]
void ed_exec_app_place(EditorState *e, int buffer_id, const GuiEmbedRect *full, const GuiEmbedRect *clip);
// void ExecAppFocus(int buffer_id)  [src/editor_exec.cpp:153]
void ed_exec_app_focus(EditorState *e, int buffer_id);
// void ExecAppRestart(int buffer_id)  [src/editor_exec.cpp:157]
void ed_exec_app_restart(EditorState *e, int buffer_id);
// void ExecAppClose(int buffer_id)  [src/editor_exec.cpp:166]
void ed_exec_app_close(EditorState *e, int buffer_id);
// GuiEmbedApp * ExecAppOf(int buffer_id)  [src/editor_exec.cpp:148]
GuiEmbedApp *ed_exec_app_of(EditorState *e, int buffer_id);
// GuiEmbedApp * MepmlGuiAppOf(int run_id)  [src/editor_mepml.cpp:749]
GuiEmbedApp *ed_mepml_gui_app_of(EditorState *e, int run_id);
// bool HandleEmbeddedPointer(gfx::Vector2 wheel)  [src/editor_exec.cpp:215]
bool ed_handle_embedded_pointer(EditorState *e, GfxVector2 wheel);
// bool HandleEmbeddedKeys()  [src/editor_exec.cpp:247]
bool ed_handle_embedded_keys(EditorState *e);
// void HandleExecAppInput()  [src/editor_exec.cpp:191]
void ed_handle_exec_app_input(EditorState *e);
// void ExecAppsTick(bool allow_unowned)  [src/editor_exec.cpp:174]
void ed_exec_apps_tick(EditorState *e, bool allow_unowned);
// void ExecAppsEndFrame()  [src/editor_exec.cpp:187]
void ed_exec_apps_end_frame(EditorState *e);
// int ExecAppsWaiting() const  [src/editor_exec.cpp:170]
int ed_exec_apps_waiting(EditorState *e);
// void RecomputeMepmlFolds()  [src/editor_mepml.cpp:506]
void ed_recompute_mepml_folds(EditorState *e);
// void RecomputeMepmlTabFolds()  [src/editor_mepml.cpp:494]
void ed_recompute_mepml_tab_folds(EditorState *e);
// bool MepmlSelectTab(int set, int tab)  [src/editor_mepml.cpp:496]
bool ed_mepml_select_tab(EditorState *e, int set, int tab);
// std::string MepmlCycleTab(int delta)  [src/editor_mepml.cpp:498]
Str ed_mepml_cycle_tab(EditorState *e, int delta);
// const mepml::Document & MepmlParseCurrent(bool with_imports) const  [src/editor_mepml.cpp:331]
//   borrowed from the parse cache (EditorMepmlParse::doc)
const MepmlDocument *ed_mepml_parse_current(EditorState *e, bool with_imports);
// mepml::Document MepmlParseBuffer(const Buffer &buf) const  [src/editor_mepml.cpp:333]
//   caller owns (mepml_document_free)
MepmlDocument ed_mepml_parse_buffer(EditorState *e, const BufferCore *buf);
// bool MepmlFillIncludes(Buffer &buf, const std::string &path)  [src/editor_mepml.cpp:824]
bool ed_mepml_fill_includes(EditorState *e, BufferCore *buf, StrView path);
// bool MepmlSyncIncludesIn(int buffer_id)  [src/editor_mepml.cpp:832]
bool ed_mepml_sync_includes_in(EditorState *e, int buffer_id);
// bool MepmlSyncIncludesOut(int buffer_id, std::vector<std::string> *notes)  [src/editor_mepml.cpp:834]
bool ed_mepml_sync_includes_out(EditorState *e, int buffer_id, StrList *notes);
// std::vector<StrView> MepmlLinesForDisk(const Buffer &buf) const  [src/editor_mepml.cpp:842]
//   views borrow from buf
EdStrViewList ed_mepml_lines_for_disk(EditorState *e, const BufferCore *buf);
// void MepmlResyncIncludersOf(int saved_buffer_id)  [src/editor_mepml.cpp:850]
void ed_mepml_resync_includers_of(EditorState *e, int saved_buffer_id);
// void MepmlReplaceRows(int buffer_id, int row, int row_end, const std::vector<std::string> &lines)  [src/editor_mepml.cpp:826]
void ed_mepml_replace_rows(EditorState *e, int buffer_id, int row, int row_end, const StrList *lines);
// const std::vector<mepml::Span> & MepmlSpansCurrent(bool with_imports) const  [src/editor_mepml.cpp:342]
const MepmlSpans *ed_mepml_spans_current(EditorState *e, bool with_imports);
// const MepmlNodeStyles & MepmlStylesCurrent(bool with_imports) const  [src/editor_mepml.cpp:421]
const MepmlNodeStyles *ed_mepml_styles_current(EditorState *e, bool with_imports);
// const std::vector<int> & MepmlBlockNodesCurrent(bool with_imports) const  [src/editor_mepml.cpp:367]
const MepmlInts *ed_mepml_block_nodes_current(EditorState *e, bool with_imports);
// bool MepmlPresentContext(mepml::HighlightContext *out) const  [src/editor_mepml.cpp:354]
bool ed_mepml_present_context(EditorState *e, MepmlHighlightContext *out);
// void MepmlPresentOutputs(MepmlInts *out) const  [src/editor_mepml.cpp:691]
void ed_mepml_present_outputs(EditorState *e, MepmlInts *out);
// int MepmlRunAtFence(int buffer_id, int fence_row, const std::string &code) const  [src/editor_mepml.cpp:693]
int ed_mepml_run_at_fence(EditorState *e, int buffer_id, int fence_row, StrView code);
// Buffer & MepmlHostBuf()  [editor.h:6806 (inline)]
BufferCore *ed_mepml_host_buf(EditorState *e);
// void MepmlHostPaneCursor(int *buffer_id, int *row) const  [editor.h:6808 (inline)]
void ed_mepml_host_pane_cursor(EditorState *e, int *buffer_id, int *row);
// void MepmlHostSetCursorRow(int row)  [editor.h:6812 (inline)]
void ed_mepml_host_set_cursor_row(EditorState *e, int row);
// void MepmlHostClampCursor()  [editor.h:6813 (inline)]
void ed_mepml_host_clamp_cursor(EditorState *e);
// uint64_t MepmlTabsSigCurrent() const  [src/editor_mepml.cpp:645]
uint64_t ed_mepml_tabs_sig_current(EditorState *e);
// std::set<int> MepmlGlyphs() const  [editor.h:6816 (inline)]
//   std::set<int> -> sorted, unique EdIntList (caller owns)
EdIntList ed_mepml_glyphs(EditorState *e);
// unsigned long MepmlGlyphGeneration() const  [editor.h:6826 (inline)]
unsigned long ed_mepml_glyph_generation(EditorState *e);
// const mepml::style::Computed & MepmlPartStyle(int node, const std::string &part) const  [src/editor_mepml.cpp:477]
const MepmlComputed *ed_mepml_part_style(EditorState *e, int node, StrView part);
// const mepml::style::Computed & MepmlChainStyle(int node, const std::vector<mepml::Element> &chain) const  [src/editor_mepml.cpp:452]
const MepmlComputed *ed_mepml_chain_style(EditorState *e, int node, const MepmlElements *chain);
// mepml::style::Computed MepmlStateStyle(int node, const char *state) const  [src/editor_mepml.cpp:468]
//   caller owns (mepml_computed_free)
MepmlComputed ed_mepml_state_style(EditorState *e, int node, const char *state);
// MepmlSheetSet MepmlSheets(std::string *signature = nullptr) const  [src/editor_mepml.cpp:372]
//   defaults: signature = nullptr
//   returns: caller owns (editor_mepml_sheet_list_free)
EditorMepmlSheetList ed_mepml_sheets(EditorState *e, Str *signature);
// void MepmlHostSheetSources(StrList *paths, StrList *inline_texts) const  [src/editor_mepml.cpp:380]
void ed_mepml_host_sheet_sources(EditorState *e, StrList *paths, StrList *inline_texts);
// bool MepmlStylesStale()  [src/editor_mepml.cpp:406]
bool ed_mepml_styles_stale(EditorState *e);
// bool MepmlParseReady()  [src/editor_mepml.cpp:485]
bool ed_mepml_parse_ready(EditorState *e);
// std::string MepmlCurrentFile() const  [src/editor_mepml.cpp:309]
Str ed_mepml_current_file(EditorState *e);
// const Buffer::MepmlFoldSummary * MepmlFoldSummaryForRow(const Buffer &buf, int row, int cursor_row) const  [src/editor_mepml.cpp:275]
const MepmlFoldSummary *ed_mepml_fold_summary_for_row(EditorState *e, const BufferCore *buf, int row, int cursor_row);
// bool MepmlToggleRaw()  [src/editor_mepml.cpp:279]
bool ed_mepml_toggle_raw(EditorState *e);
// bool MepmlRaw(int buffer_id) const  [src/editor_mepml.cpp:299]
bool ed_mepml_raw(EditorState *e, int buffer_id);
// bool MepmlToggleView()  [src/editor_mepml.cpp:285]
bool ed_mepml_toggle_view(EditorState *e);
// bool MepmlView(int buffer_id) const  [src/editor_mepml.cpp:294]
bool ed_mepml_view(EditorState *e, int buffer_id);
// const mepml::style::Computed & DocSheetStyle(const std::vector<mepml::Element> &chain, const std::string &media) const  [src/editor_mepml.cpp:178]
const MepmlComputed *ed_doc_sheet_style(EditorState *e, const MepmlElements *chain, StrView media);
// void DocListMarkerDecorations(int ns, int row, const std::string &line, const DocListMarkerArgs &a)  [src/editor.cpp:11242]
void ed_doc_list_marker_decorations(EditorState *e, int ns, int row, StrView line, const DocListMarkerArgs *a);
// void DocRuleDecorations(int ns, int row, int col_start, int col_end, bool conceal, const std::string &media)  [src/editor.cpp:11289]
void ed_doc_rule_decorations(EditorState *e, int ns, int row, int col_start, int col_end, bool conceal, StrView media);
// void DocHeadingStyle(Buffer &buf, int row, int level, const std::string &media)  [src/editor.cpp:11315]
void ed_doc_heading_style(EditorState *e, BufferCore *buf, int row, int level, StrView media);
// OrgCardLook DocCardLook(const mepml::Element &element, const std::string &media) const  [src/editor_mepml.cpp:116]
OrgCardLook ed_doc_card_look(EditorState *e, const MepmlElement *element, StrView media);
// void DocTableLook(OrgTableGrid *grid, const std::string &media) const  [src/editor_mepml.cpp:125]
void ed_doc_table_look(EditorState *e, OrgTableGrid *grid, StrView media);
// void DocConcealRunsRebuild()  [src/editor.cpp:12145]
void ed_doc_conceal_runs_rebuild(EditorState *e);
// void DocConcealRunsRebuildRows(const std::vector<int> &rows)  [src/editor.cpp:12164]
void ed_doc_conceal_runs_rebuild_rows(EditorState *e, const EdIntList *rows);
// int HtmlToggleView()  [src/editor_html.cpp:202]
int ed_html_toggle_view(EditorState *e);
// bool MepmlIsPresentation(int buffer_id) const  [src/editor_mepml.cpp:304]
bool ed_mepml_is_presentation(EditorState *e, int buffer_id);
// OrgLatexFragments MepmlLatexFragments() const  [src/editor_mepml.cpp:656]
//   returns: caller owns (org_latex_fragments_free)
OrgDocLatexFragments ed_mepml_latex_fragments(EditorState *e);
// std::vector<OrgLiteralSpan> MepmlLiteralSpans() const  [src/editor_mepml.cpp:674]
OrgLiteralSpanList ed_mepml_literal_spans(EditorState *e);
// void RecomputeMarkerFolds()  [src/editor_fold.cpp:181]
void ed_recompute_marker_folds(EditorState *e);
// void SetAllFoldsClosed(bool closed)  [src/editor_fold.cpp:185]
void ed_set_all_folds_closed(EditorState *e, bool closed);
// void AdjustFoldLevel(int delta)  [src/editor_fold.cpp:189]
void ed_adjust_fold_level(EditorState *e, int delta);
// void SetOrgImageRow(int row, const std::string &path)  [src/editor_org_render.cpp:15]
void ed_set_org_image_row(EditorState *e, int row, StrView path);
// void SetOrgVideoRow(int row, const std::string &path, int reveal_first = -1, int reveal_last = -1)  [src/editor_org_render.cpp:61]
//   defaults: reveal_first = -1, reveal_last = -1
void ed_set_org_video_row(EditorState *e, int row, StrView path, int reveal_first, int reveal_last);
// void SetOrgImageRowSize(int buffer_id, int row, int px_w, int px_h)  [src/editor_org_render.cpp:17]
void ed_set_org_image_row_size(EditorState *e, int buffer_id, int row, int px_w, int px_h);
// OrgImageLayout OrgImageLayoutForRow(const Buffer::OrgImageRender &img, int avail_cols) const  [editor.h:7028 (inline)]
OrgImageLayout ed_org_image_layout_for_row(EditorState *e, const OrgImageRender *img, int avail_cols);
// void ClearOrgImageRows()  [src/editor_org_render.cpp:22]
void ed_clear_org_image_rows(EditorState *e);
// const std::vector<OrgBlockCard> & OrgBlockCards(int buffer_id)  [src/editor_org_cards.cpp:25]
const OrgBlockCardList *ed_org_block_cards(EditorState *e, int buffer_id);
// const std::vector<OrgBlockCard> & ScanOrgBlockCards(int buffer_id)  [src/editor_org_cards.cpp:51]
const OrgBlockCardList *ed_scan_org_block_cards(EditorState *e, int buffer_id);
// void BeginOrgBlockSettings(int begin_row)  [src/editor.cpp:832]
void ed_begin_org_block_settings(EditorState *e, int begin_row);
// static const EditorOrgSettingsHost * OrgSettingsHost()  [src/editor.cpp:821]
const EditorOrgSettingsHost *ed_org_settings_host(void);
// void BeginSettingsPanel(std::vector<SettingRow> rows, const std::string &title, int on_change_ref)  [src/editor.cpp:6537]
void ed_begin_settings_panel(EditorState *e, const EditorSettingRowList *rows, StrView title, int on_change_ref);
// bool InSettingsPanel() const  [editor.h:7091 (inline)]
bool ed_in_settings_panel(EditorState *e);
// void EndSettingsPanelSession()  [src/editor.cpp:6507]
void ed_end_settings_panel_session(EditorState *e);
// bool OpenOrgBlockSettingsAtCursor()  [src/editor.cpp:836]
bool ed_open_org_block_settings_at_cursor(EditorState *e);
// std::vector<OrgBlockSettingRow> OrgSettingsRows() const  [src/editor.cpp:6521]
EditorSettingRowList ed_org_settings_rows(EditorState *e);
// void SetOrgSettingsRows(std::vector<OrgBlockSettingRow> rows)  [src/editor.cpp:6532]
void ed_set_org_settings_rows(EditorState *e, const EditorSettingRowList *rows);
// std::string OrgSettingsTitle() const  [editor.h:7117 (inline)]
Str ed_org_settings_title(EditorState *e);
// int OrgSettingsIndex() const  [editor.h:7122 (inline)]
int ed_org_settings_index(EditorState *e);
// bool OrgSettingsEditing() const  [editor.h:7127 (inline)]
bool ed_org_settings_editing(EditorState *e);
// std::string OrgSettingsPending() const  [editor.h:7132 (inline)]
Str ed_org_settings_pending(EditorState *e);
// size_t OrgSettingsPendingCursor() const  [editor.h:7137 (inline)]
size_t ed_org_settings_pending_cursor(EditorState *e);
// void SetOrgSettingsWideLines(std::vector<std::pair<size_t, size_t>> lines)  [editor.h:7142 (inline)]
void ed_set_org_settings_wide_lines(EditorState *e, const EdSizePairList *lines);
// int OrgSettingsListIndex() const  [editor.h:7152 (inline)]
int ed_org_settings_list_index(EditorState *e);
// std::string OrgSettingsListFilter() const  [editor.h:7158 (inline)]
Str ed_org_settings_list_filter(EditorState *e);
// bool OrgSettingsListOpen() const  [editor.h:7163 (inline)]
bool ed_org_settings_list_open(EditorState *e);
// void OrgSettingsSelect(int index, bool begin_edit)  [src/editor.cpp:901]
void ed_org_settings_select(EditorState *e, int index, bool begin_edit);
// void OrgSettingsListChoose(int choice_index)  [src/editor.cpp:897]
void ed_org_settings_list_choose(EditorState *e, int choice_index);
// void CloseOrgBlockSettings()  [src/editor.cpp:6505]
void ed_close_org_block_settings(EditorState *e);
// void RunOrgBabelBlockAt(int begin_row)  [src/editor_org_cards.cpp:73]
void ed_run_org_babel_block_at(EditorState *e, int begin_row);
// void SetOrgLspStatusRow(int row, const OrgLspStatus &status)  [src/editor.cpp:907]
void ed_set_org_lsp_status_row(EditorState *e, int row, const OrgLspStatus *status);
// void ClearOrgLspStatusRows()  [src/editor.cpp:909]
void ed_clear_org_lsp_status_rows(EditorState *e);
// const OrgLspStatus * OrgLspStatusForRow(const Buffer &buf, int row) const  [src/editor.cpp:911]
const OrgLspStatus *ed_org_lsp_status_for_row(EditorState *e, const BufferCore *buf, int row);
// const Buffer::OrgLatexRender * OrgLatexRenderForRow(const Buffer &buf, int row, int cursor_row, bool pane_plain) const  [src/editor_org_render.cpp:65]
const OrgLatexRender *ed_org_latex_render_for_row(EditorState *e, const BufferCore *buf, int row, int cursor_row, bool pane_plain);
// const Buffer::OrgLatexRender * RenderContaining(const Pane &pane, const Buffer &buf, int row, int *start) const  [src/editor.cpp:1357]
const OrgLatexRender *ed_render_containing(EditorState *e, const Pane *pane, const BufferCore *buf, int row, int *start);
// void SetHtmlMeasureHook(std::function<int(const std::string &, const std::string &, int)> fn)  [src/editor.cpp:6124;src/editor.cpp:6136]
//   std::function -> EditorHtmlMeasureCallback; ownership of fn.ctx (ctx_free) transfers
void ed_set_html_measure_hook(EditorState *e, EditorHtmlMeasureCallback fn);
// void SetHtmlMeasureHook(EditorHtmlMeasureCallback fn)  [src/editor.cpp:6124;src/editor.cpp:6136]
void ed_set_html_measure_hook_2(EditorState *e, EditorHtmlMeasureCallback fn);
// bool ToggleOrgConceal()  [src/editor.cpp:13616]
bool ed_toggle_org_conceal(EditorState *e);
// bool ToggleOrgPlainPane()  [src/editor.cpp:13631]
bool ed_toggle_org_plain_pane(EditorState *e);
// bool OrgPlainActivePane() const  [src/editor.cpp:13637]
bool ed_org_plain_active_pane(EditorState *e);
// bool PaneOrgPlain(const Pane &pane) const  [src/editor.cpp:13641]
bool ed_pane_org_plain(EditorState *e, const Pane *pane);
// bool ToggleOrgTableWrap()  [src/editor.cpp:13643]
bool ed_toggle_org_table_wrap(EditorState *e);
// void OrgTableWrapScan(bool force = false)  [src/editor.cpp:13740]
//   defaults: force = false
void ed_org_table_wrap_scan(EditorState *e, bool force);
// bool OrgTableWrapStale()  [src/editor.cpp:13728]
bool ed_org_table_wrap_stale(EditorState *e);
// size_t OrgTableMathSignature() const  [src/editor.cpp:13717]
size_t ed_org_table_math_signature(EditorState *e);
// int LatexInlineDrawCols(const std::string &path) const  [src/editor_org_render.cpp:70]
int ed_latex_inline_draw_cols(EditorState *e, StrView path);
// int WrapLenForRow(const Buffer &buf, int row, int cursor_row) const  [src/editor_mepml.cpp:247]
int ed_wrap_len_for_row(EditorState *e, const BufferCore *buf, int row, int cursor_row);
// void AddOrgLatexInlineSpan(int row, int col_start, int col_end, const std::string &path, int first_row = -1, int last_row = -1, size_t identity = 0)  [src/editor_org_render.cpp:74]
//   defaults: first_row = -1, last_row = -1, identity = 0
void ed_add_org_latex_inline_span(EditorState *e, int row, int col_start, int col_end, StrView path, int first_row, int last_row, size_t identity);
// OrgLatexFragments OrgLatexScanDelta(int cursor_row, const std::string &variant)  [src/editor.cpp:1113]
//   returns: caller owns (org_latex_fragments_free)
OrgDocLatexFragments ed_org_latex_scan_delta(EditorState *e, int cursor_row, StrView variant);
// bool OrgLatexInlineRevealed(const Buffer &buf, const Buffer::OrgLatexInlineSpan &span, int row, int cursor_row) const  [src/editor_org_render.cpp:80]
bool ed_org_latex_inline_revealed(EditorState *e, const BufferCore *buf, const OrgLatexInlineSpan *span, int row, int cursor_row);
// void ClearOrgLatexInlineSpans()  [src/editor_org_render.cpp:86]
void ed_clear_org_latex_inline_spans(EditorState *e);
// int CreateSidebar(const std::string &title, const std::string &position, int size, const std::string &tab_group = "")  [src/editor.cpp:7105]
//   defaults: tab_group = ""
int ed_create_sidebar(EditorState *e, StrView title, StrView position, int size, StrView tab_group);
// void SetSidebarPayload(int id, SidebarPayload *next)  [src/editor.cpp:7119]
void ed_set_sidebar_payload(EditorState *e, int id, SidebarPayload *next);
// void OpenSidebar(int id, bool focus)  [src/editor.cpp:7132]
void ed_open_sidebar(EditorState *e, int id, bool focus);
// void CloseSidebar(int id)  [src/editor.cpp:7140]
void ed_close_sidebar(EditorState *e, int id);
// void ToggleSidebar(int id, bool focus)  [src/editor.cpp:7153]
void ed_toggle_sidebar(EditorState *e, int id, bool focus);
// bool IsSidebarOpen(int id) const  [src/editor.cpp:7161]
bool ed_is_sidebar_open(EditorState *e, int id);
// std::vector<int> OpenSidebarIdsOn(const std::string &position) const  [src/editor.cpp:7049]
EdIntList ed_open_sidebar_ids_on(EditorState *e, StrView position);
// int DockSize(const std::string &position) const  [src/editor.cpp:7073]
int ed_dock_size(EditorState *e, StrView position);
// std::vector<int> OpenSidebarIdsInGroup(const std::string &group, const std::string &position) const  [src/editor.cpp:7056]
EdIntList ed_open_sidebar_ids_in_group(EditorState *e, StrView group, StrView position);
// int TabGroupActiveId(const std::string &group, const std::string &position) const  [src/editor.cpp:7063]
int ed_tab_group_active_id(EditorState *e, StrView group, StrView position);
// void SetTabGroupActive(const std::string &group, int id)  [src/editor.cpp:7068]
void ed_set_tab_group_active(EditorState *e, StrView group, int id);
// void SetSidebarStackShares(int upper_id, int lower_id, float upper_fraction)  [src/editor.cpp:7078]
void ed_set_sidebar_stack_shares(EditorState *e, int upper_id, int lower_id, float upper_fraction);
// bool SwapSidebarInStack(int id, const std::string &direction)  [src/editor.cpp:7085]
bool ed_swap_sidebar_in_stack(EditorState *e, int id, StrView direction);
// const std::vector<SidebarInstance> & Sidebars() const  [editor.h:7533 (inline)]
const SidebarInstanceList *ed_sidebars(EditorState *e);
// int FocusedSidebarId() const  [editor.h:7538 (inline)]
int ed_focused_sidebar_id(EditorState *e);
// int SidebarCursor() const  [editor.h:7543 (inline)]
int ed_sidebar_cursor(EditorState *e);
// int SidebarPaneCursor() const  [editor.h:7548 (inline)]
int ed_sidebar_pane_cursor(EditorState *e);
// std::vector<SidebarLine> FlattenSidebar(int id) const  [src/editor.cpp:7253]
SidebarLineList ed_flatten_sidebar(EditorState *e, int id);
// const SidebarInstance * FindSidebar(int id) const  [src/editor.cpp:6673]
const SidebarInstance *ed_find_sidebar(EditorState *e, int id);
// void SetSidebarOnKey(int id, int lua_ref)  [src/editor.cpp:6680]
void ed_set_sidebar_on_key(EditorState *e, int id, int lua_ref);
// void SetSidebarHelp(int id, std::vector<std::pair<std::string, std::string>> keys)  [src/editor.cpp:6684]
void ed_set_sidebar_help(EditorState *e, int id, const EdStrPairList *keys);
// void ToggleSidebarHelp(int id)  [src/editor.cpp:6688]
void ed_toggle_sidebar_help(EditorState *e, int id);
// bool SidebarHelpOpen(int id) const  [editor.h:7581 (inline)]
bool ed_sidebar_help_open(EditorState *e, int id);
// void SetSidebarOnPreview(int id, int lua_ref)  [src/editor.cpp:6711]
void ed_set_sidebar_on_preview(EditorState *e, int id, int lua_ref);
// void SetSidebarTabs(int id, std::vector<std::string> tabs, int active)  [src/editor.cpp:6715]
void ed_set_sidebar_tabs(EditorState *e, int id, const StrList *tabs, int active);
// void SetSidebarOnTab(int id, int lua_ref)  [src/editor.cpp:6722]
void ed_set_sidebar_on_tab(EditorState *e, int id, int lua_ref);
// void SelectSidebarTab(int id, int index)  [src/editor.cpp:6726]
void ed_select_sidebar_tab(EditorState *e, int id, int index);
// int SidebarActiveTab(int id) const  [src/editor.cpp:6736]
int ed_sidebar_active_tab(EditorState *e, int id);
// bool OpenFloatPane(const std::string &path, int row, bool save_on_close, int on_close_ref = 0, bool escape_dismiss = true)  [src/editor.cpp:2517]
//   defaults: on_close_ref = 0, escape_dismiss = true
bool ed_open_float_pane(EditorState *e, StrView path, int row, bool save_on_close, int on_close_ref, bool escape_dismiss);
// void CloseFloatPane(bool force_write = false)  [src/editor.cpp:2558]
//   defaults: force_write = false
void ed_close_float_pane(EditorState *e, bool force_write);
// bool IsFloatPaneOpen() const  [editor.h:7634 (inline)]
bool ed_is_float_pane_open(EditorState *e);
// const Pane & FloatPane() const  [editor.h:7635 (inline)]
const Pane *ed_float_pane(EditorState *e);
// int FloatPaneId() const  [editor.h:7636 (inline)]
int ed_float_pane_id(EditorState *e);
// void ValidateFloatPane()  [src/editor.cpp:2599]
void ed_validate_float_pane(EditorState *e);
// void ToggleSidebarPopout(int id = 0)  [src/editor.cpp:6783]
//   defaults: id = 0
void ed_toggle_sidebar_popout(EditorState *e, int id);
// void OpenSidebarPopout(int id)  [src/editor.cpp:6743]
void ed_open_sidebar_popout(EditorState *e, int id);
// void CloseSidebarPopout()  [src/editor.cpp:6763]
void ed_close_sidebar_popout(EditorState *e);
// void OpenSidebarPopoutOnly(int id)  [src/editor.cpp:6774]
void ed_open_sidebar_popout_only(EditorState *e, int id);
// bool SidebarPopoutActive() const  [editor.h:7672 (inline)]
bool ed_sidebar_popout_active(EditorState *e);
// int SidebarPopoutId() const  [editor.h:7685 (inline)]
int ed_sidebar_popout_id(EditorState *e);
// void RefreshSidebarPopoutPreview()  [src/editor.cpp:6792]
void ed_refresh_sidebar_popout_preview(EditorState *e);
// void SetSidebarPopoutPreview(const std::string &text, std::vector<PickerHlSpan> spans = {}, const std::string &title = "", int current_row = -1)  [editor.h:7709 (inline)]
//   defaults: spans = {} (an empty list), title = "", current_row = -1
void ed_set_sidebar_popout_preview(EditorState *e, StrView text, const PickerHlSpanList *spans, StrView title, int current_row);
// void SetSidebarParentColumn(int id, bool on, const std::string &text, std::vector<PickerHlSpan> spans, const std::string &title, int current_row)  [editor.h:7716 (inline)]
void ed_set_sidebar_parent_column(EditorState *e, int id, bool on, StrView text, const PickerHlSpanList *spans, StrView title, int current_row);
// const std::string & SidebarPopoutPreview() const  [editor.h:7735 (inline)]
StrView ed_sidebar_popout_preview(EditorState *e);
// const std::vector<PickerHlSpan> & SidebarPopoutPreviewSpans() const  [editor.h:7736 (inline)]
const PickerHlSpanList *ed_sidebar_popout_preview_spans(EditorState *e);
// const std::string & SidebarPopoutPreviewTitle() const  [editor.h:7737 (inline)]
StrView ed_sidebar_popout_preview_title(EditorState *e);
// int SidebarPopoutPreviewCurrentRow() const  [editor.h:7738 (inline)]
int ed_sidebar_popout_preview_current_row(EditorState *e);
// int SidebarPopoutPreviewScroll() const  [editor.h:7739 (inline)]
int ed_sidebar_popout_preview_scroll(EditorState *e);
// void ScrollSidebarPopoutPreview(int delta)  [src/editor.cpp:6823]
void ed_scroll_sidebar_popout_preview(EditorState *e, int delta);
// bool ReadLinesForPath(const std::string &path, int max_lines, std::vector<std::string> *out) const  [src/editor.cpp:10866]
bool ed_read_lines_for_path(EditorState *e, StrView path, int max_lines, StrList *out);
// std::string SidebarCursorWidgetId(int id) const  [src/editor.cpp:6830]
Str ed_sidebar_cursor_widget_id(EditorState *e, int id);
// void FocusSidebarRow(int id, int line_index)  [src/editor.cpp:6854]
void ed_focus_sidebar_row(EditorState *e, int id, int line_index);
// std::string SidebarLineWidgetId(int id, int line_index) const  [src/editor.cpp:6862]
Str ed_sidebar_line_widget_id(EditorState *e, int id, int line_index);
// int SidebarLineDragBufferId(int id, int line_index) const  [src/editor.cpp:6877]
int ed_sidebar_line_drag_buffer_id(EditorState *e, int id, int line_index);
// void SetSidebarDoubleClickActivate(int id, bool enabled)  [src/editor.cpp:6892]
void ed_set_sidebar_double_click_activate(EditorState *e, int id, bool enabled);
// bool SidebarActivatesOnDoubleClick(int id) const  [src/editor.cpp:6897]
bool ed_sidebar_activates_on_double_click(EditorState *e, int id);
// void SetBufferDragResolver(int buffer_id, int lua_ref)  [src/editor.cpp:6902]
void ed_set_buffer_drag_resolver(EditorState *e, int buffer_id, int lua_ref);
// bool BufferHasDragResolver(int buffer_id) const  [src/editor.cpp:6910]
bool ed_buffer_has_drag_resolver(EditorState *e, int buffer_id);
// std::string BufferDragPathForRow(int buffer_id, int row)  [src/editor.cpp:6912]
Str ed_buffer_drag_path_for_row(EditorState *e, int buffer_id, int row);
// void ActivateSidebarLine(int id, int line_index)  [src/editor.cpp:6920]
void ed_activate_sidebar_line(EditorState *e, int id, int line_index);
// void ActivateSidebarLineTrailing(int id, int line_index)  [src/editor.cpp:6947]
void ed_activate_sidebar_line_trailing(EditorState *e, int id, int line_index);
// void SidebarOpenPane(int sidebar_id = 0)  [src/editor.cpp:6958]
//   defaults: sidebar_id = 0
void ed_sidebar_open_pane(EditorState *e, int sidebar_id);
// bool IsSidebarPaneBuffer(int buffer_id) const  [src/editor.cpp:6994]
bool ed_is_sidebar_pane_buffer(EditorState *e, int buffer_id);
// int SidebarIdForPaneBuffer(int buffer_id) const  [src/editor.cpp:6996]
int ed_sidebar_id_for_pane_buffer(EditorState *e, int buffer_id);
// void FocusSidebarPaneRow(int sidebar_id, int line_index)  [src/editor.cpp:7001]
void ed_focus_sidebar_pane_row(EditorState *e, int sidebar_id, int line_index);
// void HandleSidebarPaneInput()  [src/editor.cpp:7314]
void ed_handle_sidebar_pane_input(EditorState *e);
// void UpdateScrollForSidebar(int id, int visible_lines)  [src/editor.cpp:7298]
void ed_update_scroll_for_sidebar(EditorState *e, int id, int visible_lines);
// void SetSidebarSize(int id, int size)  [src/editor.cpp:7006]
void ed_set_sidebar_size(EditorState *e, int id, int size);
// void SetSidebarWrapCols(int id, int cols)  [src/editor.cpp:7022]
void ed_set_sidebar_wrap_cols(EditorState *e, int id, int cols);
// void OpenPicker(const std::string &title, std::vector<PickerItem> items, int on_select_ref, int on_query_change_ref, int on_key_ref = 0, int on_select_change_ref = 0, bool raw_results = false)  [src/editor.cpp:7515]
//   defaults: on_key_ref = 0, on_select_change_ref = 0, raw_results = false
void ed_open_picker(EditorState *e, StrView title, const PickerItemRecordList *items, int on_select_ref, int on_query_change_ref, int on_key_ref, int on_select_change_ref, bool raw_results);
// void ClosePicker()  [src/editor.cpp:7549]
void ed_close_picker(EditorState *e);
// void ClosePickerDiscardingCallbacks()  [src/editor.cpp:7555]
void ed_close_picker_discarding_callbacks(EditorState *e);
// void SetPickerItems(std::vector<PickerItem> items)  [src/editor.cpp:7568]
void ed_set_picker_items(EditorState *e, const PickerItemRecordList *items);
// bool IsPickerOpen() const  [editor.h:7952 (inline)]
bool ed_is_picker_open(EditorState *e);
// const std::string & PickerTitle() const  [editor.h:7957 (inline)]
StrView ed_picker_title(EditorState *e);
// const std::string & PickerHint() const  [editor.h:7962 (inline)]
StrView ed_picker_hint(EditorState *e);
// void SetPickerHint(const std::string &hint, bool replace_standard = false)  [editor.h:7967 (inline)]
//   defaults: replace_standard = false
void ed_set_picker_hint(EditorState *e, StrView hint, bool replace_standard);
// bool PickerHintReplacesStandard() const  [editor.h:7975 (inline)]
bool ed_picker_hint_replaces_standard(EditorState *e);
// std::string_view PickerQuery() const  [editor.h:7979 (inline)]
StrView ed_picker_query(EditorState *e);
// int PickerSelected() const  [editor.h:7984 (inline)]
int ed_picker_selected(EditorState *e);
// void SetPickerSelected(int idx)  [editor.h:7989 (inline)]
void ed_set_picker_selected(EditorState *e, int idx);
// void SetPickerQuery(const std::string &query)  [editor.h:7997 (inline)]
void ed_set_picker_query(EditorState *e, StrView query);
// const std::vector<PickerItem> & PickerFilteredResults() const  [src/editor.cpp:7575]
const PickerItemRecordList *ed_picker_filtered_results(EditorState *e);
// void SetPickerPreview(const std::string &text, std::vector<PickerHlSpan> spans = {}, const std::string &glyph = {})  [editor.h:8039 (inline)]
//   defaults: spans = {} (an empty list), glyph = ""
void ed_set_picker_preview(EditorState *e, StrView text, const PickerHlSpanList *spans, StrView glyph);
// void SetPickerDocPreview(PickerDocPreview::Kind kind, int buffer_id, int index)  [src/editor.cpp:7538]
void ed_set_picker_doc_preview(EditorState *e, PickerDocPreviewKind kind, int buffer_id, int index);
// const PickerDocPreview & GetPickerDocPreview() const  [editor.h:8058 (inline)]
const PickerDocPreview *ed_get_picker_doc_preview(EditorState *e);
// void SetFilePreviewText(int anchor_buffer, const std::string &title, const std::string &text, std::vector<PickerHlSpan> spans)  [src/editor_file_preview.cpp:33]
void ed_set_file_preview_text(EditorState *e, int anchor_buffer, StrView title, StrView text, const PickerHlSpanList *spans);
// void SetFilePreviewVisual(int anchor_buffer, const std::string &title, const std::string &path)  [src/editor_file_preview.cpp:46]
void ed_set_file_preview_visual(EditorState *e, int anchor_buffer, StrView title, StrView path);
// void ClearFilePreview()  [src/editor_file_preview.cpp:75]
void ed_clear_file_preview(EditorState *e);
// void TickFilePreview()  [src/editor_file_preview.cpp:93]
void ed_tick_file_preview(EditorState *e);
// const FilePreview & GetFilePreview() const  [editor.h:8110 (inline)]
const FilePreview *ed_get_file_preview(EditorState *e);
// const FilePreview & GetPickerFilePreview() const  [editor.h:8115 (inline)]
const FilePreview *ed_get_picker_file_preview(EditorState *e);
// static std::string FilePreviewKind(const std::string &path)  [src/editor_file_preview.cpp:23;src/editor_bridge.cpp:1566]
Str ed_file_preview_kind(StrView path);
// const std::string & PickerPreview() const  [editor.h:8122 (inline)]
StrView ed_picker_preview(EditorState *e);
// const std::string & PickerPreviewGlyph() const  [editor.h:8127 (inline)]
StrView ed_picker_preview_glyph(EditorState *e);
// const std::vector<PickerHlSpan> & PickerPreviewSpans() const  [editor.h:8128 (inline)]
const PickerHlSpanList *ed_picker_preview_spans(EditorState *e);
// int PickerPreviewScroll() const  [editor.h:8133 (inline)]
int ed_picker_preview_scroll(EditorState *e);
// void SetPickerTabs(std::vector<std::string> tabs, int active)  [editor.h:8138 (inline)]
void ed_set_picker_tabs(EditorState *e, const StrList *tabs, int active);
// const std::vector<std::string> & PickerTabs() const  [editor.h:8158 (inline)]
const StrList *ed_picker_tabs(EditorState *e);
// int PickerActiveTab() const  [editor.h:8163 (inline)]
int ed_picker_active_tab(EditorState *e);
// void OpenRoamGraph(const std::string &title, std::vector<RoamGraphNode> nodes, std::vector<RoamGraphEdge> edges, int on_select_ref)  [src/editor.cpp:7660]
void ed_open_roam_graph(EditorState *e, StrView title, const RoamGraphNodeList *nodes, const RoamGraphEdgeList *edges, int on_select_ref);
// void CloseRoamGraphDiscardingCallback()  [src/editor.cpp:7680]
void ed_close_roam_graph_discarding_callback(EditorState *e);
// bool IsRoamGraphOpen() const  [editor.h:8195 (inline)]
bool ed_is_roam_graph_open(EditorState *e);
// const std::string & RoamGraphTitle() const  [editor.h:8200 (inline)]
StrView ed_roam_graph_title(EditorState *e);
// const std::vector<RoamGraphNode> & RoamGraphNodes() const  [editor.h:8205 (inline)]
const RoamGraphNodeList *ed_roam_graph_nodes(EditorState *e);
// const std::vector<RoamGraphEdge> & RoamGraphEdges() const  [editor.h:8210 (inline)]
const RoamGraphEdgeList *ed_roam_graph_edges(EditorState *e);
// std::string RoamGraphQuery() const  [editor.h:8215 (inline)]
Str ed_roam_graph_query(EditorState *e);
// int RoamGraphSelected() const  [editor.h:8220 (inline)]
int ed_roam_graph_selected(EditorState *e);
// std::vector<int> RoamGraphFilteredIndices() const  [src/editor.cpp:7688]
EdIntList ed_roam_graph_filtered_indices(EditorState *e);
// void SetLeaderKey(char key)  [editor.h:8241 (inline)]
void ed_set_leader_key(EditorState *e, char key);
// void RegisterWhichKey(const std::string &sequence, const std::string &description, int lua_ref, int icon = 0, const std::string &icon_hl = "")  [src/editor.cpp:7765]
//   defaults: icon = 0, icon_hl = ""
void ed_register_which_key(EditorState *e, StrView sequence, StrView description, int lua_ref, int icon, StrView icon_hl);
// void TriggerWhichKey()  [src/editor.cpp:7770]
void ed_trigger_which_key(EditorState *e);
// const std::string & WhichKeyPrefix() const  [editor.h:8264 (inline)]
StrView ed_which_key_prefix(EditorState *e);
// std::vector<std::pair<std::string, std::string>> WhichKeyMatches() const  [src/editor.cpp:7785]
EdStrPairList ed_which_key_matches(EditorState *e);
// void RegisterWhichKeyGroup(const std::string &prefix, const std::string &label, int icon = 0, const std::string &icon_hl = "")  [editor.h:8277 (inline)]
//   defaults: icon = 0, icon_hl = ""
void ed_register_which_key_group(EditorState *e, StrView prefix, StrView label, int icon, StrView icon_hl);
// static std::string NormalizeWhichKeySequence(const std::string &seq)  [src/editor.cpp:7755]
Str ed_normalize_which_key_sequence(StrView seq);
// static std::string WhichKeySequenceDisplay(const std::string &seq)  [src/editor.cpp:7760]
Str ed_which_key_sequence_display(StrView seq);
// std::vector<WhichKeyDisplayEntry> WhichKeyDisplayEntries() const  [src/editor.cpp:7796]
WhichKeyDisplayEntryList ed_which_key_display_entries(EditorState *e);
// const std::vector<WhichKeyBinding> & AllWhichKeyBindings() const  [editor.h:8321 (inline)]
const WhichKeyBindingList *ed_all_which_key_bindings(EditorState *e);
// bool ShouldShowDashboard() const  [src/editor.cpp:2028;src/ui_layout.cpp:631]
bool ed_should_show_dashboard(EditorState *e);
// int DashboardSelection() const  [editor.h:8340 (inline)]
int ed_dashboard_selection(EditorState *e);
// void MoveDashboardSelection(int delta)  [src/editor.cpp:2043]
void ed_move_dashboard_selection(EditorState *e, int delta);
// void ActivateDashboardSelection()  [src/editor.cpp:2050]
void ed_activate_dashboard_selection(EditorState *e);
// bool ActivateDashboardShortcut(char shortcut)  [src/editor.cpp:2054]
bool ed_activate_dashboard_shortcut(EditorState *e, char shortcut);
// void OpenScratchBuffer()  [src/editor.cpp:2112]
void ed_open_scratch_buffer(EditorState *e);
// void ToggleZenMode()  [editor.h:8351 (inline)]
void ed_toggle_zen_mode(EditorState *e);
// bool IsMenuBarVisible() const  [editor.h:8352 (inline)]
bool ed_is_menu_bar_visible(EditorState *e);
// bool IsTabBarVisible() const  [editor.h:8361 (inline)]
bool ed_is_tab_bar_visible(EditorState *e);
// void SetTabBarVisible(bool visible)  [editor.h:8366 (inline)]
void ed_set_tab_bar_visible(EditorState *e, bool visible);
// bool IsStatusBarVisible() const  [editor.h:8367 (inline)]
bool ed_is_status_bar_visible(EditorState *e);
// void SetStatusBarVisible(bool visible)  [editor.h:8368 (inline)]
void ed_set_status_bar_visible(EditorState *e, bool visible);
// bool IsPaneBarVisible() const  [editor.h:8369 (inline)]
bool ed_is_pane_bar_visible(EditorState *e);
// void SetPaneBarVisible(bool visible)  [editor.h:8374 (inline)]
void ed_set_pane_bar_visible(EditorState *e, bool visible);
// void ToggleMenuBar()  [editor.h:8375 (inline)]
void ed_toggle_menu_bar(EditorState *e);
// void ToggleBorder()  [editor.h:8376 (inline)]
void ed_toggle_border(EditorState *e);
// void SetMenuBarVisible(bool visible)  [src/editor.cpp:5228]
void ed_set_menu_bar_visible(EditorState *e, bool visible);
// bool MenuBarTapToggleEnabled() const  [editor.h:8386 (inline)]
bool ed_menu_bar_tap_toggle_enabled(EditorState *e);
// void SetMenuBarTapToggle(bool on)  [editor.h:8393 (inline)]
void ed_set_menu_bar_tap_toggle(EditorState *e, bool on);
// bool Mod1KeyPair(gfx::Key *left, gfx::Key *right) const  [src/editor.cpp:5231]
bool ed_mod1_key_pair(EditorState *e, GfxKey *left, GfxKey *right);
// std::string Mod1Name() const  [src/editor.cpp:5239]
Str ed_mod1_name(EditorState *e);
// bool ConsumeMod1Tap()  [src/editor.cpp:5241]
bool ed_consume_mod1_tap(EditorState *e);
// void NextSheet()  [src/editor_sheet.cpp:458]
void ed_next_sheet(EditorState *e);
// void PrevSheet()  [src/editor_sheet.cpp:462]
void ed_prev_sheet(EditorState *e);
// bool IsZenMode() const  [editor.h:8419 (inline)]
bool ed_is_zen_mode(EditorState *e);
// bool IsSttRecording() const  [editor.h:8420 (inline)]
bool ed_is_stt_recording(EditorState *e);
// void SetSttRecording(bool v)  [editor.h:8421 (inline)]
void ed_set_stt_recording(EditorState *e, bool v);
// void TogglePaneMaximize()  [src/editor.cpp:4928]
void ed_toggle_pane_maximize(EditorState *e);
// bool ToggleAllSidebars()  [src/editor.cpp:4860]
bool ed_toggle_all_sidebars(EditorState *e);
// bool SidebarsHidden() const  [editor.h:8449 (inline)]
bool ed_sidebars_hidden(EditorState *e);
// void RevealActivePaneIfHidden()  [src/editor.cpp:4921]
void ed_reveal_active_pane_if_hidden(EditorState *e);
// bool IsPaneMaximized() const  [src/editor.cpp:4836]
bool ed_is_pane_maximized(EditorState *e);
// void TogglePaneZoom()  [editor.h:8455 (inline)]
void ed_toggle_pane_zoom(EditorState *e);
// int ZoomedPaneId() const  [editor.h:8456 (inline)]
int ed_zoomed_pane_id(EditorState *e);
// void BeginHints()  [src/editor.cpp:7869]
void ed_begin_hints(EditorState *e);
// bool IsHintActive() const  [editor.h:8461 (inline)]
bool ed_is_hint_active(EditorState *e);
// const std::vector<HintMatch> & HintMatches() const  [editor.h:8462 (inline)]
const HintMatchList *ed_hint_matches(EditorState *e);
// const std::string & HintTyped() const  [editor.h:8463 (inline)]
StrView ed_hint_typed(EditorState *e);
// void BeginQuickJump()  [src/editor.cpp:7996]
void ed_begin_quick_jump(EditorState *e);
// bool IsQuickJumpActive() const  [editor.h:8471 (inline)]
bool ed_is_quick_jump_active(EditorState *e);
// const std::vector<QuickJumpMatch> & QuickJumpMatches() const  [editor.h:8472 (inline)]
const QuickJumpMatchList *ed_quick_jump_matches(EditorState *e);
// const std::string & QuickJumpQuery() const  [editor.h:8477 (inline)]
StrView ed_quick_jump_query(EditorState *e);
// void QuickJumpFeed(const std::string &text)  [src/editor.cpp:8110]
void ed_quick_jump_feed(EditorState *e, StrView text);
// bool QuickJumpPick(const std::string &label)  [src/editor.cpp:8117]
bool ed_quick_jump_pick(EditorState *e, StrView label);
// bool IsMod1Down() const  [src/editor.cpp:5226]
bool ed_is_mod1_down(EditorState *e);
// void PaneOpenBufferInTab(const std::string &path)  [src/editor.cpp:2637]
void ed_pane_open_buffer_in_tab(EditorState *e, StrView path);
// void PaneOpenBufferIdInTab(int buffer_id)  [src/editor.cpp:2643]
void ed_pane_open_buffer_id_in_tab(EditorState *e, int buffer_id);
// void PaneNextBufferTab()  [src/editor.cpp:2661]
void ed_pane_next_buffer_tab(EditorState *e);
// void PanePrevBufferTab()  [src/editor.cpp:2671]
void ed_pane_prev_buffer_tab(EditorState *e);
// void MovePaneBufferTab(int delta)  [src/editor.cpp:2687]
void ed_move_pane_buffer_tab(EditorState *e, int delta);
// void GoToPaneBufferTab(int index)  [src/editor.cpp:2705]
void ed_go_to_pane_buffer_tab(EditorState *e, int index);
// void PaneCloseBufferTab()  [src/editor.cpp:2715]
void ed_pane_close_buffer_tab(EditorState *e);
// void PaneCloseBufferTabAndDelete()  [src/editor.cpp:2731]
void ed_pane_close_buffer_tab_and_delete(EditorState *e);
// void PaneMoveBufferTabToNeighbor(const std::string &direction)  [src/editor.cpp:2890]
void ed_pane_move_buffer_tab_to_neighbor(EditorState *e, StrView direction);
// void SwapPaneDirection(const std::string &direction)  [src/editor.cpp:2868]
void ed_swap_pane_direction(EditorState *e, StrView direction);
// std::vector<int> CurrentPaneBufferTabs() const  [editor.h:8560 (inline)]
EdIntList ed_current_pane_buffer_tabs(EditorState *e);
// int CurrentPaneBufferTabIndex() const  [editor.h:8561 (inline)]
int ed_current_pane_buffer_tab_index(EditorState *e);
// void SetCompletionSourceRef(int lua_ref)  [editor.h:8562 (inline)]
void ed_set_completion_source_ref(EditorState *e, int lua_ref);
// bool IsCompletionOpen() const  [editor.h:8584 (inline)]
bool ed_is_completion_open(EditorState *e);
// const std::vector<CompletionCandidate> & CompletionItems() const  [editor.h:8585 (inline)]
const CompletionCandidateList *ed_completion_items(EditorState *e);
// int CompletionSelected() const  [editor.h:8586 (inline)]
int ed_completion_selected(EditorState *e);
// void SetCompletionAcceptHookRef(int lua_ref)  [editor.h:8587 (inline)]
void ed_set_completion_accept_hook_ref(EditorState *e, int lua_ref);
// void SetCompletionResolveHookRef(int lua_ref)  [editor.h:8600 (inline)]
void ed_set_completion_resolve_hook_ref(EditorState *e, int lua_ref);
// bool CompletionResolveInfo(const std::string &text, std::string *detail, std::string *doc) const  [src/editor.cpp:8425]
bool ed_completion_resolve_info(EditorState *e, StrView text, Str *detail, Str *doc);
// void SetInsertTabHookRef(int lua_ref)  [editor.h:8615 (inline)]
void ed_set_insert_tab_hook_ref(EditorState *e, int lua_ref);
// void SetCompletionKeywordTriggers(const std::string &filetype, std::vector<std::string> words)  [src/editor.cpp:8130]
void ed_set_completion_keyword_triggers(EditorState *e, StrView filetype, const StrList *words);
// void InvalidateCompletionQuery()  [src/editor.cpp:8149]
void ed_invalidate_completion_query(EditorState *e);
// void SetInlineSuggestion(const std::string &text, int row, int col)  [src/editor.cpp:8245]
void ed_set_inline_suggestion(EditorState *e, StrView text, int row, int col);
// void ClearInlineSuggestion()  [src/editor.cpp:8257]
void ed_clear_inline_suggestion(EditorState *e);
// const std::string & InlineSuggestionText() const  [editor.h:8675 (inline)]
StrView ed_inline_suggestion_text(EditorState *e);
// bool InlineSuggestionVisible() const  [src/editor.cpp:8265]
bool ed_inline_suggestion_visible(EditorState *e);
// bool AcceptInlineSuggestion()  [src/editor.cpp:8273]
bool ed_accept_inline_suggestion(EditorState *e);
// int AcceptInlineSuggestionPartial(bool whole_line)  [src/editor.cpp:8360]
int ed_accept_inline_suggestion_partial(EditorState *e, bool whole_line);
// void SetInlineSuggestionAcceptHookRef(int lua_ref)  [editor.h:8690 (inline)]
void ed_set_inline_suggestion_accept_hook_ref(EditorState *e, int lua_ref);
// void SetBufferOnEnter(int buffer_id, int lua_ref)  [editor.h:8697 (inline)]
void ed_set_buffer_on_enter(EditorState *e, int buffer_id, int lua_ref);
// void SetBufferOnWrite(int buffer_id, int lua_ref)  [editor.h:8712 (inline)]
void ed_set_buffer_on_write(EditorState *e, int buffer_id, int lua_ref);
// void SetBufferOnImageToggle(int buffer_id, int lua_ref)  [editor.h:8724 (inline)]
void ed_set_buffer_on_image_toggle(EditorState *e, int buffer_id, int lua_ref);
// void SetBufferOnKey(int buffer_id, int lua_ref)  [editor.h:8735 (inline)]
void ed_set_buffer_on_key(EditorState *e, int buffer_id, int lua_ref);
// void SetDirectoryOpenHookRef(int lua_ref)  [editor.h:8749 (inline)]
void ed_set_directory_open_hook_ref(EditorState *e, int lua_ref);
// void SetQuitUnsavedHookRef(int lua_ref)  [editor.h:8759 (inline)]
void ed_set_quit_unsaved_hook_ref(EditorState *e, int lua_ref);
// std::vector<std::pair<int, std::string>> UnsavedBufferList() const  [src/editor.cpp:15027]
EdIntStrPairList ed_unsaved_buffer_list(EditorState *e);
// bool SaveBufferById(int buffer_id, bool force = false)  [src/editor.cpp:15037]
//   defaults: force = false
bool ed_save_buffer_by_id(EditorState *e, int buffer_id, bool force);
// void TickPdfAutoReload(double now)  [src/editor_pdf.cpp:230]
void ed_tick_pdf_auto_reload(EditorState *e, double now);
// bool PdfAutoReload() const  [editor.h:8791 (inline)]
bool ed_pdf_auto_reload(EditorState *e);
// bool BufferChangedOnDisk(int buffer_id) const  [src/editor.cpp:11000]
bool ed_buffer_changed_on_disk(EditorState *e, int buffer_id);
// bool BufferTextIsFileBytes(int buffer_id) const  [src/editor.cpp:10974]
bool ed_buffer_text_is_file_bytes(EditorState *e, int buffer_id);
// bool ReloadBufferFromDisk(int buffer_id, bool force = false)  [src/editor.cpp:11016]
//   defaults: force = false
bool ed_reload_buffer_from_disk(EditorState *e, int buffer_id, bool force);
// int ReloadChangedBuffersUnder(const std::string &root, std::vector<std::string> *conflicts = nullptr)  [src/editor.cpp:11073]
//   defaults: conflicts = nullptr
int ed_reload_changed_buffers_under(EditorState *e, StrView root, StrList *conflicts);
// bool ReadDiskLines(const std::string &path, std::vector<std::string> *out) const  [src/editor.cpp:15049]
bool ed_read_disk_lines(EditorState *e, StrView path, StrList *out);
// bool IsCmdlineCompletionOpen() const  [editor.h:8827 (inline)]
bool ed_is_cmdline_completion_open(EditorState *e);
// const std::vector<PickerItem> & CmdlineCompletionItems() const  [editor.h:8835 (inline)]
const PickerItemRecordList *ed_cmdline_completion_items(EditorState *e);
// int CmdlineCompletionSelected() const  [editor.h:8836 (inline)]
int ed_cmdline_completion_selected(EditorState *e);
// void ApplyLayout(const std::string &kind)  [src/editor.cpp:2956]
void ed_apply_layout(EditorState *e, StrView kind);
// void SetStatuslineRef(int ref)  [editor.h:8847 (inline)]
void ed_set_statusline_ref(EditorState *e, int ref);
// int StatuslineRef() const  [editor.h:8853 (inline)]
int ed_statusline_ref(EditorState *e);
// void SetActiveTodo(const std::string &text, long long start_epoch)  [editor.h:8854 (inline)]
void ed_set_active_todo(EditorState *e, StrView text, long long start_epoch);
// void ClearActiveTodo()  [editor.h:8866 (inline)]
void ed_clear_active_todo(EditorState *e);
// bool HasActiveTodo() const  [editor.h:8871 (inline)]
bool ed_has_active_todo(EditorState *e);
// const std::string & ActiveTodoText() const  [editor.h:8872 (inline)]
StrView ed_active_todo_text(EditorState *e);
// long long ActiveTodoStartEpoch() const  [editor.h:8873 (inline)]
long long ed_active_todo_start_epoch(EditorState *e);
// void PomodoroTogglePause()  [editor.h:8881 (inline)]
void ed_pomodoro_toggle_pause(EditorState *e);
// void PomodoroCheckRollover()  [editor.h:8896 (inline)]
void ed_pomodoro_check_rollover(EditorState *e);
// PomodoroPhase PomodoroCurrentPhase() const  [editor.h:8908 (inline)]
PomodoroPhase ed_pomodoro_current_phase(EditorState *e);
// bool PomodoroRunning() const  [editor.h:8909 (inline)]
bool ed_pomodoro_running(EditorState *e);
// long long PomodoroSecondsLeft() const  [editor.h:8910 (inline)]
long long ed_pomodoro_seconds_left(EditorState *e);
// void SetDirenvActive(bool active)  [editor.h:8916 (inline)]
void ed_set_direnv_active(EditorState *e, bool active);
// bool DirenvActive() const  [editor.h:8925 (inline)]
bool ed_direnv_active(EditorState *e);
// void SetDirenvPending(bool pending)  [src/editor_notebook.cpp:366]
void ed_set_direnv_pending(EditorState *e, bool pending);
// bool DirenvPending() const  [editor.h:8933 (inline)]
bool ed_direnv_pending(EditorState *e);
// void SetWinbarClickRef(int ref)  [editor.h:8934 (inline)]
void ed_set_winbar_click_ref(EditorState *e, int ref);
// int WinbarClickRef() const  [editor.h:8945 (inline)]
int ed_winbar_click_ref(EditorState *e);
// void GoToTab(int index)  [src/editor.cpp:3165]
void ed_go_to_tab(EditorState *e, int index);
// void TabNew(const std::string &file_arg)  [src/editor.cpp:3037]
void ed_tab_new(EditorState *e, StrView file_arg);
// void TabNewWithBuffer(int buffer_id)  [src/editor.cpp:3043]
void ed_tab_new_with_buffer(EditorState *e, int buffer_id);
// void TabDelete()  [src/editor.cpp:3106]
void ed_tab_delete(EditorState *e);
// void ShowHover(const std::string &title, const std::string &text, bool sticky = false, const std::vector<PickerHlSpan> &spans = {}, int width = 0, int formatted_width = 0, int reflow_ref = 0)  [src/editor.cpp:6216]
//   defaults: sticky = false, spans = {} (an empty list), width = 0, formatted_width = 0, reflow_ref = 0
void ed_show_hover(EditorState *e, StrView title, StrView text, bool sticky, const PickerHlSpanList *spans, int width, int formatted_width, int reflow_ref);
// void CloseHover()  [src/editor.cpp:6237]
void ed_close_hover(EditorState *e);
// bool IsHoverOpen() const  [editor.h:8995 (inline)]
bool ed_is_hover_open(EditorState *e);
// bool IsHoverSticky() const  [editor.h:8996 (inline)]
bool ed_is_hover_sticky(EditorState *e);
// const std::string & HoverTitle() const  [editor.h:8997 (inline)]
StrView ed_hover_title(EditorState *e);
// const std::string & HoverText() const  [editor.h:8998 (inline)]
StrView ed_hover_text(EditorState *e);
// int HoverWidth() const  [editor.h:8999 (inline)]
int ed_hover_width(EditorState *e);
// int HoverFormattedWidth() const  [editor.h:9000 (inline)]
int ed_hover_formatted_width(EditorState *e);
// int HoverReflowRef() const  [editor.h:9001 (inline)]
int ed_hover_reflow_ref(EditorState *e);
// const std::vector<PickerHlSpan> & HoverLineSpans(int row) const  [editor.h:9002 (inline)]
const PickerHlSpanList *ed_hover_line_spans(EditorState *e, int row);
// void EnterHoverFocus()  [src/editor.cpp:6287]
void ed_enter_hover_focus(EditorState *e);
// int HoverFocusRow() const  [editor.h:9011 (inline)]
int ed_hover_focus_row(EditorState *e);
// int HoverFocusCol() const  [editor.h:9012 (inline)]
int ed_hover_focus_col(EditorState *e);
// int HoverFocusScroll() const  [editor.h:9013 (inline)]
int ed_hover_focus_scroll(EditorState *e);
// void SetHoverVisibleRows(int rows)  [src/editor.cpp:6243]
void ed_set_hover_visible_rows(EditorState *e, int rows);
// bool HoverFocusSelecting() const  [editor.h:9015 (inline)]
bool ed_hover_focus_selecting(EditorState *e);
// bool HoverFocusSelectLinewise() const  [editor.h:9016 (inline)]
bool ed_hover_focus_select_linewise(EditorState *e);
// int HoverFocusSelectAnchorRow() const  [editor.h:9017 (inline)]
int ed_hover_focus_select_anchor_row(EditorState *e);
// int HoverFocusSelectAnchorCol() const  [editor.h:9018 (inline)]
int ed_hover_focus_select_anchor_col(EditorState *e);
// void JoinCollaboration(const std::string &url, const std::string &name)  [src/editor_collab.cpp:5]
void ed_join_collaboration(EditorState *e, StrView url, StrView name);
// void LeaveCollaboration()  [src/editor_collab.cpp:9]
void ed_leave_collaboration(EditorState *e);
// void TickCollaboration()  [src/editor_collab.cpp:11]
void ed_tick_collaboration(EditorState *e);
// void MaybeDismissHover()  [src/editor.cpp:6252]
void ed_maybe_dismiss_hover(EditorState *e);
// void HandleNormalInput()  [src/editor.cpp:5279]
void ed_handle_normal_input(EditorState *e);
// void HandleNormalChar(int cp, bool no_pending_state)  [src/editor.cpp:5281]
void ed_handle_normal_char(EditorState *e, int cp, bool no_pending_state);
// void HandleInsertInput()  [src/editor.cpp:5533]
void ed_handle_insert_input(EditorState *e);
// void HandleVisualInput()  [src/editor.cpp:5761]
void ed_handle_visual_input(EditorState *e);
// void HandleCommandInput()  [src/editor.cpp:5902]
void ed_handle_command_input(EditorState *e);
// void HandleSearchInput()  [src/editor.cpp:5980]
void ed_handle_search_input(EditorState *e);
// void HandlePromptInput()  [src/editor.cpp:6321]
void ed_handle_prompt_input(EditorState *e);
// void HandleConfirmInput()  [src/editor.cpp:6385]
void ed_handle_confirm_input(EditorState *e);
// void HandleSelectInput()  [src/editor.cpp:6412]
void ed_handle_select_input(EditorState *e);
// void HandlePreviewInput()  [src/editor.cpp:6449]
void ed_handle_preview_input(EditorState *e);
// void HandleOrgBlockSettingsInput()  [src/editor.cpp:6544]
void ed_handle_org_block_settings_input(EditorState *e);
// void OrgSettingsApply(int index, const std::string &value)  [src/editor.cpp:873]
void ed_org_settings_apply(EditorState *e, int index, StrView value);
// void OrgSettingsPreview(int index, const std::string &value)  [src/editor.cpp:877]
void ed_org_settings_preview(EditorState *e, int index, StrView value);
// void OrgSettingsListOpenAtFocus()  [src/editor.cpp:889]
void ed_org_settings_list_open_at_focus(EditorState *e);
// void OrgSettingsListClose(bool commit)  [src/editor.cpp:891]
void ed_org_settings_list_close(EditorState *e, bool commit);
// void OrgSettingsListStep(int direction)  [src/editor.cpp:893]
void ed_org_settings_list_step(EditorState *e, int direction);
// void OrgSettingsListClampToFilter()  [src/editor.cpp:895]
void ed_org_settings_list_clamp_to_filter(EditorState *e);
// std::vector<int> OrgSettingsListMatches() const  [src/editor.cpp:881]
EdIntList ed_org_settings_list_matches(EditorState *e);
// void OrgSettingsReload()  [src/editor.cpp:871]
void ed_org_settings_reload(EditorState *e);
// void BeginMepmlBlockSettings(int fence_row)  [src/editor_mepml.cpp:683]
void ed_begin_mepml_block_settings(EditorState *e, int fence_row);
// void MepmlSettingsReload()  [src/editor_mepml.cpp:685]
void ed_mepml_settings_reload(EditorState *e);
// void MepmlSettingsApply(int index, const std::string &value)  [src/editor_mepml.cpp:687]
void ed_mepml_settings_apply(EditorState *e, int index, StrView value);
// void OrgSettingsCommitEdit()  [src/editor.cpp:905]
void ed_org_settings_commit_edit(EditorState *e);
// void HandleHoverFocusInput()  [src/editor.cpp:6291]
void ed_handle_hover_focus_input(EditorState *e);
// void HandleSidebarInput()  [src/editor.cpp:7310]
void ed_handle_sidebar_input(EditorState *e);
// void RouteSidebarInput(int id, bool pane)  [src/editor.cpp:7319]
void ed_route_sidebar_input(EditorState *e, int id, bool pane);
// void HandlePickerInput()  [src/editor.cpp:7592]
void ed_handle_picker_input(EditorState *e);
// void HandleRoamGraphInput()  [src/editor.cpp:7701]
void ed_handle_roam_graph_input(EditorState *e);
// void HandleWhichKeyInput()  [src/editor.cpp:7825]
void ed_handle_which_key_input(EditorState *e);
// void HandleHintCharInput()  [src/editor.cpp:7876]
void ed_handle_hint_char_input(EditorState *e);
// void HandleHintLabelInput()  [src/editor.cpp:7911]
void ed_handle_hint_label_input(EditorState *e);
// void HandleQuickJumpInput()  [src/editor.cpp:8059]
void ed_handle_quick_jump_input(EditorState *e);
// void RecomputeQuickJumpMatches()  [src/editor.cpp:8004]
void ed_recompute_quick_jump_matches(EditorState *e);
// void QuickJumpTo(const QuickJumpMatch &m)  [src/editor.cpp:8044]
void ed_quick_jump_to(EditorState *e, const QuickJumpMatch *m);
// bool IsQuickJumpTextBuffer(int buffer_id) const  [src/editor.cpp:7976]
bool ed_is_quick_jump_text_buffer(EditorState *e, int buffer_id);
// bool QuickJumpTypeChar(char c)  [src/editor.cpp:8091]
bool ed_quick_jump_type_char(EditorState *e, char c);
// void HandleTerminalInput()  [src/editor_term.cpp:119]
void ed_handle_terminal_input(EditorState *e);
// EditorTerminalSession * FindTerminal(int buffer_id)  [src/editor_term.cpp:92]
EditorTerminalSession *ed_find_terminal(EditorState *e, int buffer_id);
// void SendTerminalMouse(const EditorTerminalSession &sess, int button, int col, int row, bool pressed, bool motion)  [src/editor_term.cpp:168]
void ed_send_terminal_mouse(EditorState *e, const EditorTerminalSession *sess, int button, int col, int row, bool pressed, bool motion);
// void EnterTerminalNormalMode(EditorTerminalSession &sess)  [src/editor_term.cpp:163]
void ed_enter_terminal_normal_mode(EditorState *e, EditorTerminalSession *sess);
// static const struct EditorTermOpenOps & TerminalOpenOps()  [src/editor_term.cpp:14]
const struct EditorTermOpenOps *ed_terminal_open_ops(void);
// void TerminalSpawn(EditorTerminalSession &sess, const char *const *argv, size_t argc)  [src/editor_term.cpp:43]
void ed_terminal_spawn(EditorState *e, EditorTerminalSession *sess, const char*const *argv, size_t argc);
// void TerminalWrite(const EditorTerminalSession &sess, std::string_view bytes)  [src/editor_term.cpp:52]
void ed_terminal_write(EditorState *e, const EditorTerminalSession *sess, StrView bytes);
// void TerminalCopySelection(int buffer_id)  [src/editor_term.cpp:215]
void ed_terminal_copy_selection(EditorState *e, int buffer_id);
// void TerminalPaste(EditorTerminalSession &sess)  [src/editor_term.cpp:225]
void ed_terminal_paste(EditorState *e, EditorTerminalSession *sess);
// void HandleImageInput()  [src/editor_image.cpp:154]
void ed_handle_image_input(EditorState *e);
// void HandleImageEditorInput()  [src/editor_imgedit.cpp:201]
void ed_handle_image_editor_input(EditorState *e);
// void WheelScrollImageEditor(float dx, float dy)  [src/editor_imgedit.cpp:57]
void ed_wheel_scroll_image_editor(EditorState *e, float dx, float dy);
// void HandleModel3DInput()  [src/editor_model3d.cpp:218]
void ed_handle_model3_d_input(EditorState *e);
// void HandleCadSketchInput()  [src/editor_cad.cpp:73]
void ed_handle_cad_sketch_input(EditorState *e);
// void WheelScrollModel3D(float dx, float dy)  [src/editor_model3d.cpp:219]
void ed_wheel_scroll_model3_d(EditorState *e, float dx, float dy);
// void OpenModel3DInPlace(const std::string &path)  [src/editor_model3d.cpp:68]
void ed_open_model3_d_in_place(EditorState *e, StrView path);
// void Model3DFinishOpen(int buffer_id, Scene scene)  [src/editor_model3d.cpp:67]
//   scene: taken over (C++ moved it in)
void ed_model3_d_finish_open(EditorState *e, int buffer_id, Model3DScene scene);
// void Model3DFinishBlendImport(int buffer_id, const std::string &original_path, const std::string &script_path, const std::string &glb_path, int exit_code, const std::string &child_output)  [src/editor_model3d.cpp:69]
void ed_model3_d_finish_blend_import(EditorState *e, int buffer_id, StrView original_path, StrView script_path, StrView glb_path, int exit_code, StrView child_output);
// void OpenImageInPlace(const std::string &path, const unsigned char *bytes, size_t len)  [src/editor_image.cpp:17]
void ed_open_image_in_place(EditorState *e, StrView path, const unsigned char *bytes, size_t len);
// bool DecodeViewerImage(const std::string &path, const unsigned char *bytes, size_t len, ImageData &doc, std::string *error)  [src/editor_image.cpp:82]
bool ed_decode_viewer_image(EditorState *e, StrView path, const unsigned char *bytes, size_t len, ImageData *doc, Str *error);
// void HandleHtmlInput()  [src/editor_html.cpp:203]
void ed_handle_html_input(EditorState *e);
// void HandlePdfInput()  [src/editor_pdf.cpp:236]
void ed_handle_pdf_input(EditorState *e);
// void HandlePdfSearchInput(PdfSession &sess)  [src/editor_pdf.cpp:238]
void ed_handle_pdf_search_input(EditorState *e, PdfSession *sess);
// void HandlePdfNoteInput(PdfSession &sess)  [src/editor_pdf.cpp:237]
void ed_handle_pdf_note_input(EditorState *e, PdfSession *sess);
// void HandlePdfNavGotoInput(PdfSession &sess)  [src/editor_pdf.cpp:239]
void ed_handle_pdf_nav_goto_input(EditorState *e, PdfSession *sess);
// void RunPdfSearch(PdfSession &sess, const std::string &query)  [src/editor_pdf.cpp:181]
void ed_run_pdf_search(EditorState *e, PdfSession *sess, StrView query);
// void RecomputePdfPageHighlights(PdfSession &sess)  [src/editor_pdf.cpp:96]
void ed_recompute_pdf_page_highlights(EditorState *e, PdfSession *sess);
// void RecomputePdfPageAnnots(PdfSession &sess)  [src/editor_pdf.cpp:97]
void ed_recompute_pdf_page_annots(EditorState *e, PdfSession *sess);
// void AddPendingPdfAnnot(PdfSession &sess, int buffer_id, pdfannots::PdfAnnot a)  [src/editor_pdf.cpp:103]
void ed_add_pending_pdf_annot(EditorState *e, PdfSession *sess, int buffer_id, const PdfMarkupAnnot *a);
// void EnterPdfAnnotateMode()  [src/editor_pdf.cpp:120]
void ed_enter_pdf_annotate_mode(EditorState *e);
// void PdfNotePrompt()  [src/editor_pdf.cpp:121]
void ed_pdf_note_prompt(EditorState *e);
// void ApplyPdfNoteToTarget(PdfSession &sess, const PdfSession::AnnotTarget &t, const std::string &text)  [src/editor_pdf.cpp:134]
void ed_apply_pdf_note_to_target(EditorState *e, PdfSession *sess, const PdfAnnotTarget *t, StrView text);
// void PdfDeleteTarget()  [src/editor_pdf.cpp:137]
void ed_pdf_delete_target(EditorState *e);
// PdfSession::AnnotTarget ActiveAnnotTarget(PdfSession &sess)  [src/editor_pdf.cpp:122]
PdfAnnotTarget ed_active_annot_target(EditorState *e, PdfSession *sess);
// PdfSession::AnnotTarget ResolveAnnotTargetAtCaret(PdfSession &sess)  [src/editor_pdf.cpp:128]
PdfAnnotTarget ed_resolve_annot_target_at_caret(EditorState *e, PdfSession *sess);
// PdfSession::AnnotTarget NewestPendingHighlightOnPage(PdfSession &sess, int page) const  [src/editor_pdf.cpp:158]
PdfAnnotTarget ed_newest_pending_highlight_on_page(EditorState *e, PdfSession *sess, int page);
// void LoadCaretGlyphs(PdfSession &sess, int page)  [src/editor_pdf.cpp:142]
void ed_load_caret_glyphs(EditorState *e, PdfSession *sess, int page);
// void SyncPdfCaretGlyph(PdfSession &sess)  [src/editor_pdf.cpp:143]
void ed_sync_pdf_caret_glyph(EditorState *e, PdfSession *sess);
// void PdfCaretMove(PdfSession &sess, int cp)  [src/editor_pdf.cpp:175]
void ed_pdf_caret_move(EditorState *e, PdfSession *sess, int cp);
// void PdfCaretToggleVisual(PdfSession &sess)  [src/editor_pdf.cpp:179]
void ed_pdf_caret_toggle_visual(EditorState *e, PdfSession *sess);
// void PdfAnnotLeaderAction(PdfSession &sess, int cp)  [src/editor_pdf.cpp:180]
void ed_pdf_annot_leader_action(EditorState *e, PdfSession *sess, int cp);
// void PdfCaretUpdateVisual(PdfSession &sess)  [src/editor_pdf.cpp:144]
void ed_pdf_caret_update_visual(EditorState *e, PdfSession *sess);
// void PdfCaretEnsureVisible(PdfSession &sess)  [src/editor_pdf.cpp:174]
void ed_pdf_caret_ensure_visible(EditorState *e, PdfSession *sess);
// void PdfYankSelection(PdfSession &sess)  [src/editor_pdf.cpp:151]
void ed_pdf_yank_selection(EditorState *e, PdfSession *sess);
// std::string PdfTextUnderAnnot(PdfSession &sess, const PdfSession::AnnotTarget &t)  [src/editor_pdf.cpp:153]
Str ed_pdf_text_under_annot(EditorState *e, PdfSession *sess, const PdfAnnotTarget *t);
// void PdfAskAboutSelection(PdfSession &sess, int how)  [src/editor_pdf.cpp:173]
void ed_pdf_ask_about_selection(EditorState *e, PdfSession *sess, int how);
// void PdfSearchCommand(const std::string &query)  [src/editor_pdf.cpp:138]
void ed_pdf_search_command(EditorState *e, StrView query);
// void PdfHighlightCurrentMatch()  [src/editor_pdf.cpp:139]
void ed_pdf_highlight_current_match(EditorState *e);
// void PdfAddNote(const std::string &text)  [src/editor_pdf.cpp:140]
void ed_pdf_add_note(EditorState *e, StrView text);
// void GotoPdfMatch(PdfSession &sess, int index)  [src/editor_pdf.cpp:182]
void ed_goto_pdf_match(EditorState *e, PdfSession *sess, int index);
// void OpenPdfInPlace(const std::string &path, const unsigned char *bytes, size_t len)  [src/editor_pdf.cpp:184]
void ed_open_pdf_in_place(EditorState *e, StrView path, const unsigned char *bytes, size_t len);
// std::pair<double, double> PdfPageSizePt(PdfSession &sess, int page_index)  [src/editor_pdf.cpp:86]
//   std::pair<double, double> -> *w_pt, *h_pt (.first, .second)
void ed_pdf_page_size_pt(EditorState *e, PdfSession *sess, int page_index, double *w_pt, double *h_pt);
// float PdfPageScreenHeightPx(PdfSession &sess, int page_index)  [src/editor_pdf.cpp:91]
float ed_pdf_page_screen_height_px(EditorState *e, PdfSession *sess, int page_index);
// void RebasePdfScroll(PdfSession &sess)  [src/editor_pdf.cpp:231]
void ed_rebase_pdf_scroll(EditorState *e, PdfSession *sess);
// void ClampPdfPanX(PdfSession &sess)  [src/editor_pdf.cpp:232]
void ed_clamp_pdf_pan_x(EditorState *e, PdfSession *sess);
// void SettlePdfZoom(PdfSession &sess)  [src/editor_pdf.cpp:234]
void ed_settle_pdf_zoom(EditorState *e, PdfSession *sess);
// void ApplyPdfRescale(PdfSession &sess)  [src/editor_pdf.cpp:233]
void ed_apply_pdf_rescale(EditorState *e, PdfSession *sess);
// void ApplyPdfZoom(PdfSession &sess, float new_zoom)  [src/editor_pdf.cpp:235]
void ed_apply_pdf_zoom(EditorState *e, PdfSession *sess, float new_zoom);
// bool MoveOfficeCursorVisualLine(OfficeSession *sess, int dir)  [src/editor_office.cpp:53]
bool ed_move_office_cursor_visual_line(EditorState *e, OfficeSession *sess, int dir);
// void HandleOfficeNormalInput()  [src/editor_office.cpp:87]
void ed_handle_office_normal_input(EditorState *e);
// void HandleOfficeInsertInput()  [src/editor_office.cpp:88]
void ed_handle_office_insert_input(EditorState *e);
// void HandleOfficeVisualInput()  [src/editor_office.cpp:89]
void ed_handle_office_visual_input(EditorState *e);
// void PushUndoOffice()  [src/editor_office.cpp:90]
void ed_push_undo_office(EditorState *e);
// void ApplyOfficeFormatFieldOverSelection(const std::function<void(DocFormat &)> &apply)  [src/editor_office.cpp:95]
//   std::function<void(DocFormat &)> -> apply(ctx, fmt)
void ed_apply_office_format_field_over_selection(EditorState *e, void (*apply)(void *ctx, DocFormat *fmt), void *ctx);
// bool OfficeSuperscriptActiveInternal(bool super) const  [src/editor_office.cpp:106]
bool ed_office_superscript_active_internal(EditorState *e, bool super);
// void OpenOfficeInPlace(const std::string &path, const unsigned char *bytes, size_t len)  [src/editor_office.cpp:55]
void ed_open_office_in_place(EditorState *e, StrView path, const unsigned char *bytes, size_t len);
// void EnsureSheetViews(SheetSession &sess)  [src/editor_sheet.cpp:23]
void ed_ensure_sheet_views(EditorState *e, SheetSession *sess);
// void ReclampSheetCursor(SheetSession &sess)  [src/editor_sheet.cpp:25]
void ed_reclamp_sheet_cursor(EditorState *e, SheetSession *sess);
// void MoveSheetCursorRows(SheetSession &sess, SheetView &view, int delta)  [src/editor_sheet.cpp:27]
void ed_move_sheet_cursor_rows(EditorState *e, SheetSession *sess, SheetView *view, int delta);
// void SheetStepColWidth(int buffer_id, int delta, bool all_cols)  [src/editor_sheet.cpp:41]
void ed_sheet_step_col_width(EditorState *e, int buffer_id, int delta, bool all_cols);
// void SheetStepRowHeight(int buffer_id, int delta, bool all_rows)  [src/editor_sheet.cpp:51]
void ed_sheet_step_row_height(EditorState *e, int buffer_id, int delta, bool all_rows);
// void HandleSheetNormalInput()  [src/editor_sheet.cpp:440]
void ed_handle_sheet_normal_input(EditorState *e);
// void HandleSheetGridInput(bool visual)  [src/editor_sheet.cpp:412]
void ed_handle_sheet_grid_input(EditorState *e, bool visual);
// void HandleSheetInsertInput()  [src/editor_sheet.cpp:481]
void ed_handle_sheet_insert_input(EditorState *e);
// void HandleSheetVisualInput()  [src/editor_sheet.cpp:442]
void ed_handle_sheet_visual_input(EditorState *e);
// void PushUndoSheet()  [src/editor_sheet.cpp:444]
void ed_push_undo_sheet(EditorState *e);
// void UndoSheet()  [src/editor_sheet.cpp:448]
void ed_undo_sheet(EditorState *e);
// void RedoSheet()  [src/editor_sheet.cpp:453]
void ed_redo_sheet(EditorState *e);
// void OpenSheetInPlace(const std::string &path, const unsigned char *bytes, size_t len)  [src/editor_sheet.cpp:385]
void ed_open_sheet_in_place(EditorState *e, StrView path, const unsigned char *bytes, size_t len);
// void HandleKanbanNormalInput()  [src/editor_orgview.cpp:171]
void ed_handle_kanban_normal_input(EditorState *e);
// void HandleKanbanInsertInput()  [src/editor_orgview.cpp:176]
void ed_handle_kanban_insert_input(EditorState *e);
// void EnsureOrgTodoLine()  [src/editor_orgview.cpp:131]
void ed_ensure_org_todo_line(EditorState *e);
// void HandleGanttNormalInput()  [src/editor_orgview.cpp:181]
void ed_handle_gantt_normal_input(EditorState *e);
// void HandleGanttInsertInput()  [src/editor_orgview.cpp:196]
void ed_handle_gantt_insert_input(EditorState *e);
// void SyncModeToActivePaneBuffer()  [src/editor.cpp:2286]
void ed_sync_mode_to_active_pane_buffer(EditorState *e);
// SidebarInstance * FindSidebarMut(int id)  [src/editor.cpp:6666]
SidebarInstance *ed_find_sidebar_mut(EditorState *e, int id);
// void RestoreFromOverlay()  [src/editor.cpp:6316]
void ed_restore_from_overlay(EditorState *e);
// bool HandleMod1Shortcuts()  [src/editor.cpp:5262]
bool ed_handle_mod1_shortcuts(EditorState *e);
// void ScrollPickerPreview(int delta)  [src/editor.cpp:5264]
void ed_scroll_picker_preview(EditorState *e, int delta);
// bool HandleTabShortcuts()  [src/editor.cpp:5271]
bool ed_handle_tab_shortcuts(EditorState *e);
// void MoveActiveBufferToNewTab()  [src/editor.cpp:3065]
void ed_move_active_buffer_to_new_tab(EditorState *e);
// void TabNewWithPane(Pane pane)  [src/editor.cpp:3051]
void ed_tab_new_with_pane(EditorState *e, Pane pane);
// bool DispatchNormalKey(int codepoint)  [src/editor.cpp:5462]
bool ed_dispatch_normal_key(EditorState *e, int codepoint);
// bool TryLuaMapping(Mode mode, const std::string &key)  [src/editor.cpp:5460]
bool ed_try_lua_mapping(EditorState *e, EditorMode mode, StrView key);
// void ProcessNormalKey(int codepoint)  [src/editor.cpp:5471]
void ed_process_normal_key(EditorState *e, int codepoint);
// void ProcessInsertKey(int key)  [src/editor.cpp:5475]
void ed_process_insert_key(EditorState *e, int key);
// void ProcessVisualKey(int key)  [src/editor.cpp:5793]
void ed_process_visual_key(EditorState *e, int key);
// void DispatchVisualKey(int codepoint)  [src/editor.cpp:5829]
void ed_dispatch_visual_key(EditorState *e, int codepoint);
// bool IsMidNormalCommand() const  [src/editor.cpp:5464]
bool ed_is_mid_normal_command(EditorState *e);
// bool AwaitingNormalArgKey() const  [src/editor.cpp:5466]
bool ed_awaiting_normal_arg_key(EditorState *e);
// void CancelPendingNormalState()  [src/editor.cpp:5468]
void ed_cancel_pending_normal_state(EditorState *e);
// void RepeatLastChange(int override_count)  [src/editor.cpp:5509]
void ed_repeat_last_change(EditorState *e, int override_count);
// void StartMacroRecording(char reg)  [src/editor.cpp:5511]
void ed_start_macro_recording(EditorState *e, char reg);
// void StopMacroRecording()  [src/editor.cpp:5513]
void ed_stop_macro_recording(EditorState *e);
// void PlayMacro(char reg, int count)  [src/editor.cpp:5515]
void ed_play_macro(EditorState *e, char reg, int count);
// void ReplaceCharsAtCursor(int codepoint, int count)  [src/editor.cpp:5671]
void ed_replace_chars_at_cursor(EditorState *e, int codepoint, int count);
// void ReplaceVisualSelection(int codepoint)  [src/editor.cpp:5677]
void ed_replace_visual_selection(EditorState *e, int codepoint);
// void EnterInsert()  [src/editor.cpp:8698]
void ed_enter_insert(EditorState *e);
// void EnterNormal()  [src/editor.cpp:8703]
void ed_enter_normal(EditorState *e);
// void EnterVisual(bool linewise)  [src/editor.cpp:8764]
void ed_enter_visual(EditorState *e, bool linewise);
// void EnterVisualBlock()  [src/editor.cpp:8770]
void ed_enter_visual_block(EditorState *e);
// void ApplyVisualBlockOperator(char op)  [src/editor.cpp:5703]
void ed_apply_visual_block_operator(EditorState *e, char op);
// void EnterVisualBlockInsert(bool at_end)  [src/editor.cpp:5738]
void ed_enter_visual_block_insert(EditorState *e, bool at_end);
// void FinishVisualBlockInsert()  [src/editor.cpp:5753]
void ed_finish_visual_block_insert(EditorState *e);
// void EnterCommand()  [src/editor.cpp:8778]
void ed_enter_command(EditorState *e);
// void EnterSearch(bool forward)  [src/editor.cpp:8784]
void ed_enter_search(EditorState *e, bool forward);
// void UpdateIncSearch()  [src/editor.cpp:8807]
void ed_update_inc_search(EditorState *e);
// size_t CiFind(std::string_view hay, std::string_view needle, size_t from) const  [src/editor.cpp:8836]
size_t ed_ci_find(EditorState *e, StrView hay, StrView needle, size_t from);
// bool FindNext(const std::string &pattern, bool forward, CursorPos *result, bool *wrapped) const  [src/editor.cpp:8840]
bool ed_find_next(EditorState *e, StrView pattern, bool forward, CursorPos *result, bool *wrapped);
// void PerformSearch(bool forward)  [src/editor.cpp:8849]
void ed_perform_search(EditorState *e, bool forward);
// void SearchWordUnderCursor(bool forward)  [src/editor.cpp:8864]
void ed_search_word_under_cursor(EditorState *e, bool forward);
// bool ResolveMark(char cmd, char mark, CursorPos *target, bool *linewise) const  [src/editor.cpp:8960]
bool ed_resolve_mark(EditorState *e, char cmd, char mark, CursorPos *target, bool *linewise);
// void RecordJumpFrom(CursorPos pos)  [src/editor.cpp:9007]
void ed_record_jump_from(EditorState *e, CursorPos pos);
// void PushJump(CursorPos pos, int buffer_id)  [src/editor.cpp:9009]
void ed_push_jump(EditorState *e, CursorPos pos, int buffer_id);
// void JumpListBack()  [src/editor.cpp:9011]
void ed_jump_list_back(EditorState *e);
// void JumpListForward()  [src/editor.cpp:9015]
void ed_jump_list_forward(EditorState *e);
// void TryRunOrgBabelAtCursor()  [src/editor.cpp:9019]
void ed_try_run_org_babel_at_cursor(EditorState *e);
// void TryRunOrgExport(char format_key)  [src/editor.cpp:9038]
void ed_try_run_org_export(EditorState *e, char format_key);
// void ShiftMarksForLineEdit(int at_row, int count)  [src/editor.cpp:8973;src/editor.cpp:8975]
void ed_shift_marks_for_line_edit(EditorState *e, int at_row, int count);
// void ShiftMarksForLineEdit(Buffer &buf, int at_row, int count)  [src/editor.cpp:8973;src/editor.cpp:8975]
void ed_shift_marks_for_line_edit_2(EditorState *e, BufferCore *buf, int at_row, int count);
// void ShiftMarksForTextSwap(Buffer &buf, const StrList &before)  [src/editor.cpp:8979]
void ed_shift_marks_for_text_swap(EditorState *e, BufferCore *buf, const StrList *before);
// void ShiftFoldsForLineEdit(int at_row, int count)  [src/editor_fold.cpp:203;src/editor_fold.cpp:205]
void ed_shift_folds_for_line_edit(EditorState *e, int at_row, int count);
// void ShiftFoldsForLineEdit(Buffer &buf, int at_row, int count)  [src/editor_fold.cpp:203;src/editor_fold.cpp:205]
void ed_shift_folds_for_line_edit_2(EditorState *e, BufferCore *buf, int at_row, int count);
// void ShiftFoldsForTextSwap(Buffer &buf, const StrList &before)  [src/editor_fold.cpp:219]
void ed_shift_folds_for_text_swap(EditorState *e, BufferCore *buf, const StrList *before);
// void ShiftFoldsForReplace(Buffer &buf, const std::vector<FoldAnchor> &anchors, int at_row, int removed, int inserted)  [src/editor_fold.cpp:210]
void ed_shift_folds_for_replace(EditorState *e, BufferCore *buf, const EdFoldAnchorList *anchors, int at_row, int removed, int inserted);
// void ShiftDecorationsForLineEdit(int at_row, int count)  [src/editor.cpp:8993]
void ed_shift_decorations_for_line_edit(EditorState *e, int at_row, int count);
// int LineLen(int row) const  [src/editor.cpp:1543]
int ed_line_len(EditorState *e, int row);
// void ClampCursor()  [src/editor.cpp:1748]
void ed_clamp_cursor(EditorState *e);
// void InsertChar(int codepoint)  [src/editor.cpp:5638]
void ed_insert_char(EditorState *e, int codepoint);
// static void ShiftInsertLines(void *context, int row, int delta)  [src/editor.cpp:5631]
void ed_shift_insert_lines(void *context, int row, int delta);
// void InsertNewline(bool auto_indent = false)  [src/editor.cpp:5642]
//   defaults: auto_indent = false
void ed_insert_newline(EditorState *e, bool auto_indent);
// void ReindentDedentClause()  [src/editor.cpp:5654]
void ed_reindent_dedent_clause(EditorState *e);
// void PushUndo()  [src/editor.cpp:9744]
void ed_push_undo(EditorState *e);
// void StepBufferHistory(bool redo)  [src/editor.cpp:9754]
void ed_step_buffer_history(EditorState *e, bool redo);
// void PushUndoIn(Buffer &buf)  [src/editor.cpp:9746]
void ed_push_undo_in(EditorState *e, BufferCore *buf);
// NotebookSession * GetNotebookMutable(int buffer_id)  [src/editor_notebook.cpp:33]
NotebookSession *ed_get_notebook_mutable(EditorState *e, int buffer_id);
// std::vector<NotebookCellSpan> NotebookScan(const NotebookSession &sess) const  [src/editor_notebook.cpp:36]
NbSpanArray ed_notebook_scan(EditorState *e, const NotebookSession *sess);
// void NotebookApplyRmdKernels(NotebookSession &sess)  [src/editor_notebook.cpp:477]
void ed_notebook_apply_rmd_kernels(EditorState *e, NotebookSession *sess);
// std::string NotebookOutputCachePath(int buffer_id) const  [src/editor_notebook.cpp:120]
Str ed_notebook_output_cache_path(EditorState *e, int buffer_id);
// int NotebookInsertRmdChunk(int cell_index, bool below)  [src/editor_notebook.cpp:585]
int ed_notebook_insert_rmd_chunk(EditorState *e, int cell_index, bool below);
// void NotebookSyncFromText(NotebookSession &sess)  [src/editor_notebook.cpp:476]
void ed_notebook_sync_from_text(EditorState *e, NotebookSession *sess);
// void NotebookRebuildSlotCache(NotebookSession &sess)  [src/editor_notebook.cpp:478]
void ed_notebook_rebuild_slot_cache(EditorState *e, NotebookSession *sess);
// NotebookSession::KernelProc * NotebookEnsureKernel(NotebookSession &sess, const std::string &kernel_name)  [src/editor_notebook.cpp:480]
NotebookKernelProc *ed_notebook_ensure_kernel(EditorState *e, NotebookSession *sess, StrView kernel_name);
// void NotebookPumpQueue(NotebookSession &sess)  [src/editor_notebook.cpp:483]
void ed_notebook_pump_queue(EditorState *e, NotebookSession *sess);
// void NotebookHandleKernelLine(int buffer_id, const std::string &kernel_name, int generation, const std::string &line)  [UNDEFINED]
void ed_notebook_handle_kernel_line(EditorState *e, int buffer_id, StrView kernel_name, int generation, StrView line);
// void NotebookKernelExited(int buffer_id, const std::string &kernel_name, int generation, int code)  [UNDEFINED]
void ed_notebook_kernel_exited(EditorState *e, int buffer_id, StrView kernel_name, int generation, int code);
// void NotebookScriptOutput(int buffer_id, int uid, int request_id, const char *stream, const std::string &line)  [UNDEFINED]
void ed_notebook_script_output(EditorState *e, int buffer_id, int uid, int request_id, const char *stream, StrView line);
// void NotebookScriptExited(int buffer_id, int uid, int request_id, int code)  [UNDEFINED]
void ed_notebook_script_exited(EditorState *e, int buffer_id, int uid, int request_id, int code);
// void NotebookFinishRunning(NotebookSession &sess, NotebookCell &cell)  [src/editor_notebook.cpp:486]
void ed_notebook_finish_running(EditorState *e, NotebookSession *sess, NbCell *cell);
// void NotebookFailRunning(NotebookSession &sess, const std::string &reason)  [src/editor_notebook.cpp:485]
void ed_notebook_fail_running(EditorState *e, NotebookSession *sess, StrView reason);
// void NotebookFailRunningCell(NotebookCell &cell, const std::string &reason)  [src/editor_notebook.cpp:484]
void ed_notebook_fail_running_cell(EditorState *e, NbCell *cell, StrView reason);
// void NotebookExportFigures(NotebookSession &sess, const NotebookCell &cell)  [src/editor_notebook.cpp:553]
void ed_notebook_export_figures(EditorState *e, NotebookSession *sess, const NbCell *cell);
// std::string NotebookFigureBase(int buffer_id, int cell_index)  [src/editor_notebook.cpp:159]
Str ed_notebook_figure_base(EditorState *e, int buffer_id, int cell_index);
// void NotebookKillKernels(NotebookSession &sess)  [src/editor_notebook.cpp:498]
void ed_notebook_kill_kernels(EditorState *e, NotebookSession *sess);
// std::string NotebookKernelCwd(int buffer_id)  [src/editor_notebook.cpp:252]
Str ed_notebook_kernel_cwd(EditorState *e, int buffer_id);
// void ApplyOperatorToSelectionOrCurrentLine(char op)  [src/editor.cpp:9108]
void ed_apply_operator_to_selection_or_current_line(EditorState *e, char op);
// int TakeRawCount()  [src/editor.cpp:5285]
int ed_take_raw_count(EditorState *e);
// void TakeRegisterSpec(char *name, bool *append)  [src/editor.cpp:5287]
void ed_take_register_spec(EditorState *e, char *name, bool *append);
// Register & RegisterFor(char name)  [src/editor.cpp:5289]
Register *ed_register_for(EditorState *e, char name);
// void SyncUnnamedToSystemClipboard()  [src/editor.cpp:5346]
void ed_sync_unnamed_to_system_clipboard(EditorState *e);
// void PullSystemClipboard()  [src/editor.cpp:5356]
void ed_pull_system_clipboard(EditorState *e);
// std::string RegisterTextForPaste(int name)  [src/editor.cpp:5366]
Str ed_register_text_for_paste(EditorState *e, int name);
// void InsertTextAsTyped(const std::string &text)  [src/editor.cpp:5410]
void ed_insert_text_as_typed(EditorState *e, StrView text);
// bool ResolveMotion(char c, CursorPos from, int count, CursorPos *target, bool *linewise, bool *inclusive) const  [src/editor.cpp:8941]
bool ed_resolve_motion(EditorState *e, char c, CursorPos from, int count, CursorPos *target, bool *linewise, bool *inclusive);
// bool ResolveFind(char cmd, CursorPos from, char ch, int count, CursorPos *target) const  [src/editor.cpp:8949]
bool ed_resolve_find(EditorState *e, char cmd, CursorPos from, char ch, int count, CursorPos *target);
// bool ResolveTextObject(char scope, char obj, CursorPos cursor, CursorPos *start, CursorPos *end, bool *linewise, int count = 1) const  [src/editor.cpp:8932]
//   defaults: count = 1
bool ed_resolve_text_object(EditorState *e, char scope, char obj, CursorPos cursor, CursorPos *start, CursorPos *end, bool *linewise, int count);
// void WordObjectRange(CursorPos cursor, bool around, bool big, CursorPos *start, CursorPos *end) const  [src/editor.cpp:8917]
void ed_word_object_range(EditorState *e, CursorPos cursor, bool around, bool big, CursorPos *start, CursorPos *end);
// bool ParagraphObjectRange(CursorPos cursor, bool around, CursorPos *start, CursorPos *end, int count = 1, int direction = 1) const  [src/editor.cpp:8923]
//   defaults: count = 1, direction = 1
bool ed_paragraph_object_range(EditorState *e, CursorPos cursor, bool around, CursorPos *start, CursorPos *end, int count, int direction);
// CursorPos MoveWordForward(CursorPos from) const  [src/editor.cpp:8887]
CursorPos ed_move_word_forward(EditorState *e, CursorPos from);
// CursorPos MoveWordBackward(CursorPos from) const  [src/editor.cpp:8889]
CursorPos ed_move_word_backward(EditorState *e, CursorPos from);
// CursorPos MoveWORDForward(CursorPos from) const  [src/editor.cpp:8891]
CursorPos ed_move_word_forward_2(EditorState *e, CursorPos from);
// CursorPos MoveWORDBackward(CursorPos from) const  [src/editor.cpp:8893]
CursorPos ed_move_word_backward_2(EditorState *e, CursorPos from);
// CursorPos MoveWordEndForward(CursorPos from, bool big) const  [src/editor.cpp:8895]
CursorPos ed_move_word_end_forward(EditorState *e, CursorPos from, bool big);
// CursorPos MoveWordEndBackward(CursorPos from, bool big) const  [src/editor.cpp:8899]
CursorPos ed_move_word_end_backward(EditorState *e, CursorPos from, bool big);
// CursorPos FirstNonBlank(int row) const  [src/editor.cpp:8903]
CursorPos ed_first_non_blank(EditorState *e, int row);
// CursorPos MoveParagraphForward(CursorPos from) const  [src/editor.cpp:8905]
CursorPos ed_move_paragraph_forward(EditorState *e, CursorPos from);
// CursorPos MoveParagraphBackward(CursorPos from) const  [src/editor.cpp:8907]
CursorPos ed_move_paragraph_backward(EditorState *e, CursorPos from);
// CursorPos MoveSentenceForward(CursorPos from) const  [src/editor.cpp:8909]
CursorPos ed_move_sentence_forward(EditorState *e, CursorPos from);
// CursorPos MoveSentenceBackward(CursorPos from) const  [src/editor.cpp:8911]
CursorPos ed_move_sentence_backward(EditorState *e, CursorPos from);
// CursorPos MoveMatchingBracket(CursorPos from) const  [src/editor.cpp:8913]
CursorPos ed_move_matching_bracket(EditorState *e, CursorPos from);
// void ApplyOperator(char op, CursorPos start, CursorPos end, bool linewise)  [src/editor.cpp:9061]
void ed_apply_operator(EditorState *e, char op, CursorPos start, CursorPos end, bool linewise);
// std::string ExtractRangeText(CursorPos start, CursorPos end, bool linewise) const  [src/editor.cpp:9559]
Str ed_extract_range_text(EditorState *e, CursorPos start, CursorPos end, bool linewise);
// void ApplyCaseChange(CursorPos start, CursorPos end, bool linewise, char mode)  [src/editor.cpp:9121]
void ed_apply_case_change(EditorState *e, CursorPos start, CursorPos end, bool linewise, char mode);
// void IndentLines(int start_row, int end_row, int levels)  [src/editor.cpp:9272]
void ed_indent_lines(EditorState *e, int start_row, int end_row, int levels);
// void ToggleCommentLines(int start_row, int end_row)  [src/editor.cpp:9209]
void ed_toggle_comment_lines(EditorState *e, int start_row, int end_row);
// void FormatLines(int start_row, int end_row)  [src/editor.cpp:9408]
void ed_format_lines(EditorState *e, int start_row, int end_row);
// void JoinLines(int count, bool with_space)  [src/editor.cpp:9487]
void ed_join_lines(EditorState *e, int count, bool with_space);
// int MoveLines(int first, int last, int delta)  [src/editor.cpp:9517]
int ed_move_lines(EditorState *e, int first, int last, int delta);
// void MoveLinesAtCursor(int delta)  [src/editor.cpp:9544]
void ed_move_lines_at_cursor(EditorState *e, int delta);
// CursorPos InsertCharwiseTextAt(CursorPos pos, const std::string &text)  [src/editor.cpp:9618]
CursorPos ed_insert_charwise_text_at(EditorState *e, CursorPos pos, StrView text);
// void PasteAfter(int count = 1, char reg_name = 0)  [src/editor.cpp:9659]
//   defaults: count = 1, reg_name = 0
void ed_paste_after(EditorState *e, int count, char reg_name);
// void PasteBefore(int count = 1, char reg_name = 0)  [src/editor.cpp:9704]
//   defaults: count = 1, reg_name = 0
void ed_paste_before(EditorState *e, int count, char reg_name);
// std::string PasteTargetIndent(int row) const  [src/editor.cpp:9648]
Str ed_paste_target_indent(EditorState *e, int row);
// std::string ReindentedForPaste(const std::string &text, const std::string &target_indent, bool indent_first_line) const  [src/editor.cpp:9653]
Str ed_reindented_for_paste(EditorState *e, StrView text, StrView target_indent, bool indent_first_line);
// void ScrollHalfPage(bool down)  [src/editor.cpp:1385]
void ed_scroll_half_page(EditorState *e, bool down);
// void ScrollFullPage(bool down)  [src/editor.cpp:1387]
void ed_scroll_full_page(EditorState *e, bool down);
// void ScrollCursorTo(char where)  [src/editor.cpp:1389]
void ed_scroll_cursor_to(EditorState *e, char where);
// void HandleMouseWheel(float dx, float dy)  [src/editor.cpp:1453]
void ed_handle_mouse_wheel(EditorState *e, float dx, float dy);
// void DispatchMouseWheel(float dx, float dy)  [src/editor.cpp:1471]
void ed_dispatch_mouse_wheel(EditorState *e, float dx, float dy);
// Mode WheelModeForBuffer(int buffer_id) const  [src/editor.cpp:1429]
EditorMode ed_wheel_mode_for_buffer(EditorState *e, int buffer_id);
// bool WheelHoverRetargetAllowed() const  [src/editor.cpp:1425]
bool ed_wheel_hover_retarget_allowed(EditorState *e);
// int PaneSlotOffsetOfRow(const Pane &pane, const Buffer &buf, int row, int wrap_cols, int cap) const  [src/editor.cpp:1361]
int ed_pane_slot_offset_of_row(EditorState *e, const Pane *pane, const BufferCore *buf, int row, int wrap_cols, int cap);
// int PanePrevDrawnRow(const Pane &pane, const Buffer &buf, int row) const  [src/editor.cpp:1353]
int ed_pane_prev_drawn_row(EditorState *e, const Pane *pane, const BufferCore *buf, int row);
// bool ScrollPaneBySlots(Pane &pane, const Buffer &buf, int slots, int wrap_cols)  [src/editor.cpp:1367]
bool ed_scroll_pane_by_slots(EditorState *e, Pane *pane, const BufferCore *buf, int slots, int wrap_cols);
// void SetPaneScrollTop(Pane &pane, int row, int sub)  [src/editor.cpp:1365]
void ed_set_pane_scroll_top(EditorState *e, Pane *pane, int row, int sub);
// int WheelSteps(float &accum, float delta, float units_per_notch)  [src/editor.cpp:1404]
int ed_wheel_steps(EditorState *e, float *accum, float delta, float units_per_notch);
// void WheelScrollTextBuffer(float dx, float dy)  [src/editor.cpp:1408]
void ed_wheel_scroll_text_buffer(EditorState *e, float dx, float dy);
// void WheelScrollOffice(float dx, float dy)  [src/editor_office.cpp:165]
void ed_wheel_scroll_office(EditorState *e, float dx, float dy);
// void WheelScrollSheet(float dx, float dy)  [src/editor_sheet.cpp:490]
void ed_wheel_scroll_sheet(EditorState *e, float dx, float dy);
// void WheelScrollPdf(float dx, float dy)  [src/editor_pdf.cpp:240]
void ed_wheel_scroll_pdf(EditorState *e, float dx, float dy);
// void WheelScrollImage(float dx, float dy)  [src/editor_image.cpp:173]
void ed_wheel_scroll_image(EditorState *e, float dx, float dy);
// void WheelScrollHtml(float dx, float dy)  [src/editor_html.cpp:204]
void ed_wheel_scroll_html(EditorState *e, float dx, float dy);
// void WheelScrollTerminal(float dy)  [src/editor_term.cpp:235]
void ed_wheel_scroll_terminal(EditorState *e, float dy);
// void WheelScrollSidebar(float dy)  [src/editor.cpp:1419]
void ed_wheel_scroll_sidebar(EditorState *e, float dy);
// void WheelScrollSidebarById(int sidebar_id, float dy)  [src/editor.cpp:1410]
void ed_wheel_scroll_sidebar_by_id(EditorState *e, int sidebar_id, float dy);
// void WheelScrollSidebarPane(float dy)  [src/editor.cpp:1421]
void ed_wheel_scroll_sidebar_pane(EditorState *e, float dy);
// void IncrementNumberAtCursor(long long delta)  [src/editor.cpp:1473]
void ed_increment_number_at_cursor(EditorState *e, long long delta);
// void ExecuteCommandLine(const std::string &cmd)  [src/editor.cpp:9965]
void ed_execute_command_line(EditorState *e, StrView cmd);
// void RunNormalKeys(const std::string &keys)  [src/editor.cpp:10728]
void ed_run_normal_keys(EditorState *e, StrView keys);
// bool ParseExAddress(const std::string &cmd, size_t &pos, int *row) const  [src/editor.cpp:9766]
bool ed_parse_ex_address(EditorState *e, StrView cmd, size_t *pos, int *row);
// bool ParseExRange(const std::string &cmd, size_t &pos, int *start_row, int *end_row) const  [src/editor.cpp:9804]
bool ed_parse_ex_range(EditorState *e, StrView cmd, size_t *pos, int *start_row, int *end_row);
// void ExSubstitute(int start_row, int end_row, const std::string &pattern, const std::string &replacement, bool global_flag)  [src/editor.cpp:9829]
void ed_ex_substitute(EditorState *e, int start_row, int end_row, StrView pattern, StrView replacement, bool global_flag);
// void ExGlobal(int start_row, int end_row, bool invert, const std::string &pattern, const std::string &subcmd)  [src/editor.cpp:9908]
void ed_ex_global(EditorState *e, int start_row, int end_row, bool invert, StrView pattern, StrView subcmd);
// void ExMoveOrCopy(int start_row, int end_row, int dest_row, bool is_copy)  [src/editor.cpp:9935]
void ed_ex_move_or_copy(EditorState *e, int start_row, int end_row, int dest_row, bool is_copy);
// void QuitCurrent(bool force)  [src/editor.cpp:15058]
void ed_quit_current(EditorState *e, bool force);
// void QuitAll(bool force)  [src/editor.cpp:15084]
void ed_quit_all(EditorState *e, bool force);
// bool IsOnlyPaneOverall() const  [src/editor.cpp:15004]
bool ed_is_only_pane_overall(EditorState *e);
// bool AnyBufferModified() const  [src/editor.cpp:15025]
bool ed_any_buffer_modified(EditorState *e);
// int FirstModifiedBufferId() const  [src/editor.cpp:15018]
int ed_first_modified_buffer_id(EditorState *e);
// bool IsUnsavedForQuit(int buffer_id) const  [src/editor.cpp:15006]
bool ed_is_unsaved_for_quit(EditorState *e, int buffer_id);
// bool WriteAllModified()  [src/editor.cpp:14973]
bool ed_write_all_modified(EditorState *e);
// bool SaveBuffer(int buffer_id, const std::string &path, bool force = false)  [src/editor.cpp:14489]
//   defaults: force = false
bool ed_save_buffer(EditorState *e, int buffer_id, StrView path, bool force);
// bool WriteBufferToPath(int buffer_id, const std::string &path)  [src/editor.cpp:14553]
bool ed_write_buffer_to_path(EditorState *e, int buffer_id, StrView path);
// bool RealignPythonIndent(int buffer_id)  [src/editor.cpp:14436]
bool ed_realign_python_indent(EditorState *e, int buffer_id);
// Buffer & Buf()  [editor.h:10454 (inline)]
BufferCore *ed_buf(EditorState *e);
// const Buffer & Buf() const  [editor.h:10457 (inline)]
const BufferCore *ed_buf_2(EditorState *e);
// Pane & CurPane()  [src/editor.cpp:1755;src/editor.cpp:1762]
Pane *ed_cur_pane(EditorState *e);
// const Pane & CurPane() const  [src/editor.cpp:1755;src/editor.cpp:1762]
const Pane *ed_cur_pane_2(EditorState *e);
// SplitNode * FindNode(SplitNode *node, int pane_id) const  [src/editor.cpp:1769]
SplitNode *ed_find_node(EditorState *e, SplitNode *node, int pane_id);
// std::unique_ptr<SplitNode> BuildSplitFromState(const JsonValue &node, int workspace_id, const std::string &root, const std::map<std::string, int> &tree_buffers, std::vector<PendingPaneRestore> *pending)  [src/editor.cpp:4097]
//   returns an owned tree (NULL on failure); tree_buffers: std::map<std::string, int> as a StrMap of int
//   (path -> buffer id; key order via strmap_sorted_order if it matters)
SplitNode *ed_build_split_from_state(EditorState *e, const JsonValue *node, int workspace_id, StrView root, const StrMap *tree_buffers, PendingPaneRestoreList *pending);
// void ApplyPaneRestore(const PendingPaneRestore &pending, const std::string &root, const std::map<std::string, int> &tree_buffers, int *missing_files)  [src/editor.cpp:4169]
void ed_apply_pane_restore(EditorState *e, const PendingPaneRestore *pending, StrView root, const StrMap *tree_buffers, int *missing_files);
// int DirectoryPaneBuffer(const std::string &dir)  [src/editor.cpp:4141]
int ed_directory_pane_buffer(EditorState *e, StrView dir);
// void ReleaseDiscardedPaneResources(int workspace_id)  [src/editor.cpp:4252]
void ed_release_discarded_pane_resources(EditorState *e, int workspace_id);
// void CollectLeaves(const SplitNode *node, std::vector<int> &ids) const  [src/editor.cpp:1773]
void ed_collect_leaves(EditorState *e, const SplitNode *node, EdIntList *ids);
// void CollectLeafBuffers(const SplitNode *node, std::vector<int> &ids) const  [src/editor.cpp:1781]
void ed_collect_leaf_buffers(EditorState *e, const SplitNode *node, EdIntList *ids);
// int FindPaneIdForBuffer(const SplitNode *node, int buffer_id) const  [src/editor.cpp:1795]
int ed_find_pane_id_for_buffer(EditorState *e, const SplitNode *node, int buffer_id);
// int FindNeighborPaneId(int from_pane_id, const std::string &direction) const  [src/editor.cpp:4607]
int ed_find_neighbor_pane_id(EditorState *e, int from_pane_id, StrView direction);
// bool FindPathToPane(SplitNode *node, int pane_id, std::vector<std::pair<SplitNode *, int>> &path) const  [src/editor.cpp:4674]
bool ed_find_path_to_pane(EditorState *e, SplitNode *node, int pane_id, EdSplitPath *path);
// static void EnsureShares(SplitNode *node)  [src/editor.cpp:4685]
void ed_ensure_shares(SplitNode *node);
// void EnsureBufferTabSeeded(Pane &p) const  [src/editor.cpp:2629]
void ed_ensure_buffer_tab_seeded(EditorState *e, Pane *p);
// bool RemoveBufferTabFromPane(int source_pane_id, int buffer_id)  [src/editor.cpp:5021]
bool ed_remove_buffer_tab_from_pane(EditorState *e, int source_pane_id, int buffer_id);
// std::unique_ptr<SplitNode> BuildSpiralLayout(const std::vector<Pane> &panes, bool horizontal_next) const  [src/editor.cpp:2939]
//   returns an owned tree
SplitNode *ed_build_spiral_layout(EditorState *e, const EdPaneList *panes, bool horizontal_next);
// void UpdateCompletionPopup()  [src/editor.cpp:8153]
void ed_update_completion_popup(EditorState *e);
// void CompletionNext()  [src/editor.cpp:8178]
void ed_completion_next(EditorState *e);
// void DismissCompletionPopup()  [src/editor.cpp:8186]
void ed_dismiss_completion_popup(EditorState *e);
// void ForceCompletionPopup()  [src/editor.cpp:8192]
void ed_force_completion_popup(EditorState *e);
// bool IsNoteBuffer() const  [src/editor.cpp:8199]
bool ed_is_note_buffer(EditorState *e);
// void CompletionPrev()  [src/editor.cpp:8182]
void ed_completion_prev(EditorState *e);
// void AcceptCompletion()  [src/editor.cpp:8204]
void ed_accept_completion(EditorState *e);
// void UpdateCmdlineCompletion()  [src/editor.cpp:8597]
void ed_update_cmdline_completion(EditorState *e);
// void CmdlineCompletionNext()  [src/editor.cpp:8675]
void ed_cmdline_completion_next(EditorState *e);
// void CmdlineCompletionPrev()  [src/editor.cpp:8681]
void ed_cmdline_completion_prev(EditorState *e);
// void AcceptCmdlineCompletion()  [src/editor.cpp:8685]
void ed_accept_cmdline_completion(EditorState *e);
// bool RemovePaneNode(mep_cxx::OwnedPtr<SplitNode> &node_ptr, int pane_id)  [src/editor.cpp:2006]
bool ed_remove_pane_node(EditorState *e, SplitNode **node_ptr, int pane_id);
// int CreateEmptyBuffer()  [src/editor.cpp:2013]
int ed_create_empty_buffer(EditorState *e);
// int FindOrCreateBuffer(const std::string &path, bool *existed = nullptr)  [src/editor.cpp:2127]
//   defaults: existed = nullptr
int ed_find_or_create_buffer(EditorState *e, StrView path, bool *existed);
// int FindOpenBufferForPath(const std::string &path) const  [src/editor.cpp:10889]
int ed_find_open_buffer_for_path(EditorState *e, StrView path);
// void SplitCurrentPane(SplitDir dir, const std::string &file_arg, bool new_pane_first = true)  [src/editor.cpp:2226]
//   defaults: new_pane_first = true
void ed_split_current_pane(EditorState *e, SplitDir dir, StrView file_arg, bool new_pane_first);
// void ClosePane()  [src/editor.cpp:2477]
void ed_close_pane(EditorState *e);
// void CyclePane(int delta)  [src/editor.cpp:2613]
void ed_cycle_pane(EditorState *e, int delta);
// void TabNext()  [src/editor.cpp:3117]
void ed_tab_next(EditorState *e);
// void TabPrevious()  [src/editor.cpp:3124]
void ed_tab_previous(EditorState *e);
// void BufferNext()  [src/editor.cpp:3132]
void ed_buffer_next(EditorState *e);
// void BufferPrevious()  [src/editor.cpp:3147]
void ed_buffer_previous(EditorState *e);
// void BufferDelete(bool force)  [src/editor.cpp:2755]
void ed_buffer_delete(EditorState *e, bool force);
// void BufferDeleteById(int target, bool force)  [src/editor.cpp:2757]
void ed_buffer_delete_by_id(EditorState *e, int target, bool force);
// void SplitTabEdge(SplitDir dir, int buffer_id, float share, bool new_pane_first)  [src/editor.cpp:2269]
void ed_split_tab_edge(EditorState *e, SplitDir dir, int buffer_id, float share, bool new_pane_first);
// void ComputeRects(const SplitNode *node, float x0, float y0, float x1, float y1, std::vector<PaneRect> &out) const  [src/editor.cpp:4599]
void ed_compute_rects(EditorState *e, const SplitNode *node, float x0, float y0, float x1, float y1, PaneRectList *out);
// Buffer & BufferAt(size_t index)  [editor.h:10614 (inline)]
BufferCore *ed_buffer_at(EditorState *e, size_t index);
// const Buffer & BufferAt(size_t index) const  [editor.h:10618 (inline)]
const BufferCore *ed_buffer_at_2(EditorState *e, size_t index);
// void MepmlPresentPlaceScroll(Pane &pane, const Buffer &buf, int wrap_cols, int move)  [src/editor_mepml.cpp:788]
void ed_mepml_present_place_scroll(EditorState *e, Pane *pane, const BufferCore *buf, int wrap_cols, int move);
// void ReleaseDrawnAppKeyboard()  [src/editor_exec.cpp:236]
void ed_release_drawn_app_keyboard(EditorState *e);
// void EnsureGuiBackend()  [src/editor_exec.cpp:283]
void ed_ensure_gui_backend(EditorState *e);
// bool IsReservedChord(const std::string &key, unsigned mods) const  [src/editor_exec.cpp:309]
bool ed_is_reserved_chord(EditorState *e, StrView key, unsigned mods);
// void RunReservedChord(const std::string &key, unsigned mods)  [src/editor_exec.cpp:316]
void ed_run_reserved_chord(EditorState *e, StrView key, unsigned mods);
// unsigned Mod1Bit() const  [src/editor_exec.cpp:299]
unsigned ed_mod1_bit(EditorState *e);
// void AttachExecSession(ExecAppSession *session)  [src/editor_exec.cpp:27]
void ed_attach_exec_session(EditorState *e, ExecAppSession *session);
// static bool ReservedEmbedChord(void *context, const char *key, unsigned mods)  [src/editor_exec.cpp:50]
bool ed_reserved_embed_chord(void *context, const char *key, unsigned mods);
// mep::gui_embed::WebView::Theme BrowserTheme(bool recolor)  [src/editor_exec.cpp:81]
GuiEmbedTheme ed_browser_theme(EditorState *e, bool recolor);
// void SyncBrowserTheme(ExecAppSession &sess, GuiEmbedWindow *view)  [src/editor_exec.cpp:72]
void ed_sync_browser_theme(EditorState *e, ExecAppSession *sess, GuiEmbedWindow *view);
// ExecAppSession * FindExecAppSession(int buffer_id) const  [src/editor_exec.cpp:17]
ExecAppSession *ed_find_exec_app_session(EditorState *e, int buffer_id);
// void FreeExecAppSessions()  [src/editor_exec.cpp:23]
void ed_free_exec_app_sessions(EditorState *e);
// void StampPdfBuffer(PdfBufferState &bs)  [src/editor_pdf.cpp:229]
void ed_stamp_pdf_buffer(EditorState *e, PdfBufferState *bs);
// std::string PdfBufferPath(int buffer_id) const  [src/editor_pdf.cpp:222]
Str ed_pdf_buffer_path(EditorState *e, int buffer_id);
// void HandlePresNormalInput()  [src/editor_pres.cpp:136]
void ed_handle_pres_normal_input(EditorState *e);
// void HandlePresInsertInput()  [src/editor_pres.cpp:137]
void ed_handle_pres_insert_input(EditorState *e);
// void OpenPresInPlace(const std::string &path)  [src/editor_pres.cpp:57]
void ed_open_pres_in_place(EditorState *e, StrView path);
// void PresInsertText(PresSession &sess, const std::string &text)  [src/editor_pres.cpp:123]
void ed_pres_insert_text(EditorState *e, PresSession *sess, StrView text);
// void PresBackspace(PresSession &sess, bool forward)  [src/editor_pres.cpp:124]
void ed_pres_backspace(EditorState *e, PresSession *sess, bool forward);
// void PresSplitParagraph(PresSession &sess)  [src/editor_pres.cpp:125]
void ed_pres_split_paragraph(EditorState *e, PresSession *sess);
// void WheelPres(float dy)  [src/editor_pres.cpp:135]
void ed_wheel_pres(EditorState *e, float dy);
// mep_cxx::ListField<Tab> & Tabs()  [editor.h:10696 (inline)]
LayoutTabs *ed_tabs(EditorState *e);
// const mep_cxx::ListField<Tab> & Tabs() const  [editor.h:10704 (inline)]
const LayoutTabs *ed_tabs_2(EditorState *e);
// Tab & ActiveTab()  [editor.h:10705 (inline)]
Tab *ed_active_tab(EditorState *e);
// const Tab & ActiveTab() const  [editor.h:10706 (inline)]
const Tab *ed_active_tab_2(EditorState *e);
// void BootstrapInitialProject()  [src/editor.cpp:1193]
void ed_bootstrap_initial_project(EditorState *e);
// Workspace MakeWorkspace(const std::string &name, const std::string &root, const std::string &branch)  [src/editor.cpp:3173]
Workspace ed_make_workspace(EditorState *e, StrView name, StrView root, StrView branch);
// int WorkspaceNewIn(Project &project, const std::string &name, const std::string &root, const std::string &branch)  [src/editor.cpp:3196]
int ed_workspace_new_in(EditorState *e, Project *project, StrView name, StrView root, StrView branch);
// static const Workspace * FindWorkspaceByNameIn(const Project &project, const std::string &name)  [src/editor.cpp:3192]
const Workspace *ed_find_workspace_by_name_in(const Project *project, StrView name);
// static WorkspaceDiscoveryOps WorkspaceDiscoveryCallbacks()  [src/editor.cpp:3627]
WorkspaceDiscoveryOps ed_workspace_discovery_callbacks(void);
// void AdoptWorktrees(int project_id, const std::string &text)  [src/editor.cpp:3651]
void ed_adopt_worktrees(EditorState *e, int project_id, StrView text);
// Workspace * CheckWorkspaceMutation(int id, bool deleting, bool force)  [src/editor.cpp:3345]
Workspace *ed_check_workspace_mutation(EditorState *e, int id, bool deleting, bool force);
// void ReleaseWorkspaceResources(int workspace_id)  [src/editor.cpp:3400]
void ed_release_workspace_resources(EditorState *e, int workspace_id);
// bool ProjectIsPristine(const Project &project) const  [src/editor.cpp:2102]
bool ed_project_is_pristine(EditorState *e, const Project *project);
// bool BufferIsPristine(int buffer_id) const  [src/editor.cpp:2073]
bool ed_buffer_is_pristine(EditorState *e, int buffer_id);
// bool WorkspaceIsPristine(const Workspace &ws) const  [src/editor.cpp:2095]
bool ed_workspace_is_pristine(EditorState *e, const Workspace *ws);
// Json WorkspaceStateJson(const Project &project) const  [src/editor.cpp:4045]
//   returns: caller owns (json_free)
JsonValue ed_workspace_state_json(EditorState *e, const Project *project);
// void PaneStateJson(const Workspace &ws, const Pane &pane, JsonValue *out) const  [src/editor.cpp:3893]
void ed_pane_state_json(EditorState *e, const Workspace *ws, const Pane *pane, JsonValue *out);
// void WorkspaceFoldsJson(const Workspace &ws, JsonValue *out) const  [src/editor.cpp:3977]
void ed_workspace_folds_json(EditorState *e, const Workspace *ws, JsonValue *out);
// void RestoreWorkspaceFolds(const Json &wj, const std::string &root)  [src/editor.cpp:4404]
void ed_restore_workspace_folds(EditorState *e, const JsonValue *wj, StrView root);
// void ApplySavedFolds(Buffer &buf)  [src/editor.cpp:4438]
void ed_apply_saved_folds(EditorState *e, BufferCore *buf);
// void RefreshSavedFoldsFromBuffers(const Project &project)  [src/editor.cpp:4451]
void ed_refresh_saved_folds_from_buffers(EditorState *e, const Project *project);
// void ChdirToActiveRoot()  [src/editor.cpp:3226]
void ed_chdir_to_active_root(EditorState *e);
// void AfterWorkspaceActivated()  [src/editor.cpp:3233]
void ed_after_workspace_activated(EditorState *e);
// int FixSpellingInLineSpan(int row, int a, int b, const std::vector<OrgLiteralSpan> &literal)  [src/editor.cpp:1667]
int ed_fix_spelling_in_line_span(EditorState *e, int row, int a, int b, const OrgLiteralSpanList *literal);
// void ClearPickerFilePreview()  [src/editor_file_preview.cpp:86]
void ed_clear_picker_file_preview(EditorState *e);
// void RequestFilePreview(FilePreview &preview, const std::string &path)  [src/editor_file_preview.cpp:52]
void ed_request_file_preview(EditorState *e, FilePreview *preview, StrView path);
// void DecodeFilePreview(FilePreview &preview)  [src/editor_file_preview.cpp:98]
void ed_decode_file_preview(EditorState *e, FilePreview *preview);
// void ReanchorInlineSuggestionAfterEdit()  [src/editor.cpp:8323]
void ed_reanchor_inline_suggestion_after_edit(EditorState *e);
// static void SetBufferHookRef(EditorState *editor, EditorBufferHook hook, int buffer_id, int lua_ref)  [editor.h:10915 (inline)]
void ed_set_buffer_hook_ref(EditorState *editor, EditorBufferHook hook, int buffer_id, int lua_ref);
// int BufferHookRef(EditorBufferHook hook, int buffer_id) const  [editor.h:10921 (inline)]
int ed_buffer_hook_ref(EditorState *e, EditorBufferHook hook, int buffer_id);
// bool IsKeyFilteredBuffer(int buffer_id) const  [editor.h:10922 (inline)]
bool ed_is_key_filtered_buffer(EditorState *e, int buffer_id);
// bool TryBufferKeyHook(int cp)  [src/editor.cpp:5283]
bool ed_try_buffer_key_hook(EditorState *e, int cp);
// bool CompletionKeywordTriggerActive(const std::string &line) const  [src/editor.cpp:8139]
bool ed_completion_keyword_trigger_active(EditorState *e, StrView line);
// void SnippetApplyEdit(const SnipEdit &ed)  [src/editor.cpp:12355]
void ed_snippet_apply_edit(EditorState *e, const SnipEdit *ed);
// void SnippetReplaceRange(SnipPos s, SnipPos e, const std::string &text, SnippetSessionStop *target, SnippetSessionMirror *mirror_target)  [src/editor.cpp:12446]
void ed_snippet_replace_range(EditorState *e, SnipPos s, SnipPos e_, StrView text, SnippetSessionStop *target, SnippetSessionMirror *mirror_target);
// std::string SnippetRangeText(SnipPos s, SnipPos e) const  [src/editor.cpp:12433]
Str ed_snippet_range_text(EditorState *e, SnipPos s, SnipPos e_);
// void SnippetGoToStop(int index)  [src/editor.cpp:12531]
void ed_snippet_go_to_stop(EditorState *e, int index);
// void SnippetUpdateMirrors()  [src/editor.cpp:12479]
void ed_snippet_update_mirrors(EditorState *e);
// void SnippetRefreshDecorations()  [src/editor.cpp:12496]
void ed_snippet_refresh_decorations(EditorState *e);
// void SnippetTakeSnapshot()  [src/editor.cpp:12340]
void ed_snippet_take_snapshot(EditorState *e);
// bool SnippetPosValid(SnipPos p) const  [src/editor.cpp:12331]
bool ed_snippet_pos_valid(EditorState *e, SnipPos p);

#endif
