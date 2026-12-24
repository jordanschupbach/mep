// Pure-C core, slice EI: the Editor methods whose bodies were inline in
// the former C++ src/editor.h (the editor_api.h prototypes tagged `[editor.h:NNN
// (inline)]`) -- mostly accessors and one-line forwards to the C cores.
// plans/PURE_C_SPRINT_PLAN.md S3, plans/pure_c_translation_brief.md.
// Order follows editor_api.h (i.e. editor.h's declaration order).
//
// The nested helper types editor.h defined inline (BufferContentKey's
// operator==, MepmlScanMemo, ...) are in editor_core_types.c/.h.

#include "editor.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/mem.h"
#include "base/sort.h"
#include "editor_buffer_core.h"
#include "editor_decoration.h"
#include "editor_mepml.h"
#include "editor_mepml_present.h"
#include "editor_mepml_runs.h"
#include "editor_normal.h"
#include "editor_org_render.h"
#include "editor_rows.h"
#include "editor_view.h"
#include "lua_env.h"
#include "spell.h"

// ---------------------------------------------------------------------------
// Lua, view geometry, mode and display options
// ---------------------------------------------------------------------------

void ed_set_lua_env(EditorState *e, LuaEnvState *lua) { e->lua_ = lua; }

LuaEnvState *ed_lua(EditorState *e) { return e->lua_; }

int ed_virtual_line_of(const Pane *pane, int lines) { return editor_view_virtual_line_of(pane, lines); }

int ed_pane_slots_between(EditorState *e, const Pane *pane, const BufferCore *buf, int from, int to, int wrap_cols) {
    return editor_view_slots_between(e, pane, buf, from, to, wrap_cols);
}

EditorMode ed_current_mode(EditorState *e) { return e->mode_; }

bool ed_is_replace_mode(EditorState *e) { return e->replace_mode_; }

bool ed_show_line_numbers(EditorState *e) { return e->show_line_numbers_; }

bool ed_show_relative_numbers(EditorState *e) { return e->show_relative_numbers_; }

bool ed_show_cursor_line(EditorState *e) { return e->show_cursorline_; }

bool ed_wrap(EditorState *e) { return e->wrap_; }

int ed_text_width(EditorState *e) { return editor_text_width_effective(e); }

int ed_max_fps(EditorState *e) { return e->max_fps_; }

// Frames a second while idle (`:set idlefps`): after a moment with no
// input or activity mep draws this often instead of at the display's
// refresh rate, and any input wakes it at once. 0 = never throttle.
int ed_idle_fps(EditorState *e) { return e->idle_fps_; }

const FrameStats *ed_last_frame_stats(EditorState *e) { return &e->frame_stats_; }

void ed_set_last_frame_stats(EditorState *e, const FrameStats *s) { e->frame_stats_ = *s; }

bool ed_org_images_visible(EditorState *e) { return e->org_images_visible_; }

bool ed_org_latex_visible(EditorState *e) { return e->org_latex_visible_; }

bool ed_org_block_cards_visible(EditorState *e) { return e->org_block_cards_visible_; }

bool ed_org_conceal_visible(EditorState *e) { return e->org_conceal_visible_; }

bool ed_org_heading_scale_visible(EditorState *e) { return e->org_heading_scale_visible_; }

bool ed_org_plain_cursor_line_visible(EditorState *e) { return e->org_plain_cursor_line_; }

bool ed_org_latex_popup_visible(EditorState *e) { return e->org_latex_popup_; }

bool ed_mepml_alt_popup_visible(EditorState *e) { return e->mepml_alt_popup_; }

bool ed_org_table_wrap_visible(EditorState *e) { return e->org_table_wrap_visible_; }

const OrgTableWrapRow *ed_table_wrap_row_for(EditorState *e, const BufferCore *buf, int row) {
    return editor_org_table_wrap_row_for(e, buf, row);
}

// ---------------------------------------------------------------------------
// Buffers, cursor, search, registers, notifications
// ---------------------------------------------------------------------------

// Active pane/buffer -- what most of the UI (statusline, blinking
// cursor, Visual highlight) cares about.
const BufferCore *ed_current_buffer(EditorState *e) { return ed_buf_2(e); }

int ed_current_buffer_id(EditorState *e) { return ed_cur_pane_2(e)->buffer_id; }

int ed_buffer_workspace_id(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return -1;
    return ed_buffer_at_2(e, (size_t)buffer_id)->workspace_id;
}

// Whether `buffer_id` names a buffer that is still open: in range and
// not soft-deleted (Buffer::deleted -- `:bd`, or its workspace being
// closed or cleared). mep.buffer_valid.
bool ed_buffer_is_live(EditorState *e, int buffer_id) {
    return buffer_id >= 0 && buffer_id < (int)e->buffers_.len && !ed_buffer_at_2(e, (size_t)buffer_id)->deleted;
}

CursorPos ed_cursor(EditorState *e) { return ed_cur_pane_2(e)->cursor; }

int ed_scroll_row(EditorState *e) { return ed_cur_pane_2(e)->scroll_row; }

StrView ed_command_line(EditorState *e) { return str_view(&e->command_line_); }

StrView ed_search_query(EditorState *e) { return str_view(&e->search_query_); }

// The rest of the search state and the registers, for state.dump
// (agent_rpc_dump.c, through editor_bridge.h).
StrView ed_last_search(EditorState *e) { return str_view(&e->last_search_); }

CursorPos ed_search_anchor(EditorState *e) { return e->search_anchor_; }

const StrList *ed_search_history(EditorState *e) { return &e->search_history_; }

// ORDER: the C++ unordered_map's iteration order was libstdc++'s bucket
// order; this IntMap iterates in insertion order.
const IntMap *ed_registers(EditorState *e) { return &e->registers_; }

StrView ed_status_message(EditorState *e) { return str_view(&e->status_message_); }

void ed_set_notify_toast_min_level(EditorState *e, bool has_level, EditorNotifyLevel level) {
    e->notify_toasts_enabled_ = has_level;
    if (has_level) e->notify_toast_min_level_ = level;
}

// The lowest level that pops a toast, or false (std::nullopt) when toasts are off.
bool ed_notify_toast_min_level(EditorState *e, EditorNotifyLevel *out) {
    if (!e->notify_toasts_enabled_) return false;
    if (out) *out = e->notify_toast_min_level_;
    return true;
}

const EditorNotifyList *ed_toasts(EditorState *e) { return &e->toasts_; }

const EditorNotifyList *ed_notify_history(EditorState *e) { return &e->notify_history_; }

bool ed_should_quit(EditorState *e) { return e->should_quit_; }

int ed_change_epoch(EditorState *e) { return e->change_epoch_; }

int ed_save_epoch(EditorState *e) { return e->save_epoch_; }

void ed_set_now(EditorState *e, double t) { e->now_ = t; }

double ed_now(EditorState *e) { return e->now_; }

int ed_pending_count(EditorState *e) { return e->pending_count_; }

char ed_pending_register(EditorState *e) { return e->pending_register_; }

bool ed_has_visual_selection(EditorState *e) {
    return e->mode_ == EDITOR_MODE_VISUAL || e->mode_ == EDITOR_MODE_VISUAL_LINE || e->mode_ == EDITOR_MODE_VISUAL_BLOCK;
}

bool ed_is_visual_block(EditorState *e) { return e->mode_ == EDITOR_MODE_VISUAL_BLOCK; }

// ---------------------------------------------------------------------------
// Tabs, panes, workspaces, projects
// ---------------------------------------------------------------------------

int ed_tab_count(EditorState *e) { return (int)ed_tabs_2(e)->len; }

int ed_active_tab_index(EditorState *e) { return ed_active_workspace(e)->active_tab; }

const SplitNode *ed_active_tab_root(EditorState *e) { return ed_active_tab_2(e)->root; }

SplitNode *ed_mutable_active_tab_root(EditorState *e) { return ed_active_tab(e)->root; }

int ed_active_pane_id(EditorState *e) { return ed_active_tab_2(e)->active_pane_id; }

void ed_set_wheel_hover_target(EditorState *e, int pane_id, int sidebar_id) {
    e->wheel_hover_pane_id_ = pane_id;
    e->wheel_hover_sidebar_id_ = sidebar_id;
}

// The stable id of the active tab (Tab::id), exposed to Lua as mep.current_tab_id().
int ed_active_tab_id(EditorState *e) { return ed_active_tab_2(e)->id; }

const SplitNode *ed_tab_root(EditorState *e, int index) { return ed_tabs_2(e)->items[(size_t)index].root; }

int ed_tab_active_pane_id(EditorState *e, int index) { return ed_tabs_2(e)->items[(size_t)index].active_pane_id; }

// mep.opt.worktree_dir: where new worktrees go instead of
// `<parent>/<repo>.worktrees` (see DeriveWorktreeDir).
void ed_set_worktree_dir_override(EditorState *e, StrView dir) { str_set(&e->worktree_dir_override_, dir); }

// mep.opt.restore_workspaces / --no-session (Phase 10).
void ed_set_restore_workspaces(EditorState *e, bool on) { e->restore_workspaces_ = on; }

bool ed_restore_workspaces(EditorState *e) { return e->restore_workspaces_ && e->session_enabled_; }

// mep.opt.restore_layouts: whether opening a project rebuilds each
// workspace's saved panes (true) or lays it out fresh with the default
// readme/tree/terminal layout (false, the default).
void ed_set_restore_layouts(EditorState *e, bool on) { e->restore_layouts_ = on; }

bool ed_restore_layouts(EditorState *e) { return e->restore_layouts_; }

// `--no-session`: neither restore nor write the per-project session
// file (tests and throwaway runs must never touch the real data dir).
void ed_set_session_persistence(EditorState *e, bool on) { e->session_enabled_ = on; }

bool ed_session_persistence(EditorState *e) { return e->session_enabled_; }

StrView ed_worktree_dir_override(EditorState *e) { return str_view(&e->worktree_dir_override_); }

// Bumped on every switch/create/delete/rename so Lua's
// mep.on_workspace_changed can poll it (same idiom as
// BufferChangeEpoch/mep.on_buffer_changed).
int ed_workspace_change_epoch(EditorState *e) { return e->workspace_change_epoch_; }

const Project *ed_active_project(EditorState *e) { return &e->projects_.items[(size_t)e->active_project_]; }

Project *ed_mutable_active_project(EditorState *e) { return &e->projects_.items[(size_t)e->active_project_]; }

const Workspace *ed_active_workspace(EditorState *e) {
    const Project *p = ed_active_project(e);
    return &p->workspaces.items[(size_t)p->active_workspace];
}

Workspace *ed_mutable_active_workspace(EditorState *e) {
    Project *p = ed_mutable_active_project(e);
    return &p->workspaces.items[(size_t)p->active_workspace];
}

int ed_workspace_count(EditorState *e) { return (int)ed_active_project(e)->workspaces.len; }

int ed_active_workspace_index(EditorState *e) { return ed_active_project(e)->active_workspace; }

int ed_project_count(EditorState *e) { return (int)e->projects_.len; }

int ed_active_project_index(EditorState *e) { return e->active_project_; }

const Project *ed_project_at(EditorState *e, int index) { return &e->projects_.items[(size_t)index]; }

Str ed_active_root(EditorState *e) { return str_from(str_view(&ed_active_workspace(e)->root)); }

// Decision 3: a buffer is visible from the active workspace when it is
// scoped to it or unscoped (-1: dashboard, scratch). The workspace-
// scoped readers (:bnext, :ls, the picker, agent buffer.list) filter
// on this; global ones (:wa, :qa guard) deliberately don't.
bool ed_buffer_in_active_workspace(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    const int ws = ed_buffer_at_2(e, (size_t)buffer_id)->workspace_id;
    return ws == -1 || ws == ed_active_workspace(e)->id;
}

const BufferCore *ed_get_buffer(EditorState *e, int buffer_id) { return ed_buffer_at_2(e, (size_t)buffer_id); }

int ed_viewer_running_buffer(EditorState *e) { return e->viewer_running_; }

// ---------------------------------------------------------------------------
// One-shot requests to the UI frame loop, SVG font, notebook host
// ---------------------------------------------------------------------------

// One-shot flag set by HandleHtmlInput's plain 'f' and drained once
// per frame by ui_frame.c's UpdateDrawFrame right after HandleInput():
// the hint system's whole state (g_hint_mode_active/g_hint_targets/
// g_link_hint_rects, HINT_SYSTEM.md) is UI-local, so the
// html-mode key handler can only *ask* for hints, not open them.
// Unlike the global mod1+f trigger, the UI answers this with
// CollectLinkHintTargets(ActivePaneId()) -- the requesting pane's
// visible links get labels, plus visible Help-sidebar rows when that
// pane is a local help/ HTML page, not every widget on screen.
// Reading it clears it. RequestLinkHints is the same ask from
// outside the key handler (ui_agent.c's own "ui.hints" agent RPC).
void ed_request_link_hints(EditorState *e) { e->link_hint_request_ = true; }

bool ed_take_link_hint_request(EditorState *e) {
    bool requested = e->link_hint_request_;
    e->link_hint_request_ = false;
    return requested;
}

// Pane picker (mep.pick_pane_open): the file tree's Enter-on-a-file
// asks to open `path`, but leaves *which* pane it lands in up to the
// user when the active tab has more than one candidate window. Like
// TakeLinkHintRequest above, the picker's whole state
// (g_pane_pick_active/g_pane_pick_targets) is UI-local
// per-frame pane geometry (g_pane_screen_rects), so lua_env can only
// *ask* to open the picker, not build it; ui_frame.c answers this right
// after HandleInput() (the same spot it answers TakeLinkHintRequest).
// Reading it clears it and hands back the pending path.
void ed_request_pane_pick(EditorState *e, StrView path) {
    e->pane_pick_request_ = true;
    str_set(&e->pane_pick_path_, path);
}

bool ed_take_pane_pick_request(EditorState *e, Str *out) {
    if (!e->pane_pick_request_) return false;
    e->pane_pick_request_ = false;
    if (out) str_set(out, str_view(&e->pane_pick_path_));
    str_clear(&e->pane_pick_path_);
    return true;
}

// The TrueType font SVG text is drawn in (main.c hands over the
// office pane's Liberation Sans at startup); without one, text is left out.
void ed_set_svg_font(EditorState *e, const unsigned char *ttf, size_t len) {
    e->svg_font_ = ttf;
    e->svg_font_len_ = len;
}

Str ed_notebook_host_cwd(EditorState *e, int buffer_id) { return ed_notebook_kernel_cwd(e, buffer_id); }

int ed_notebook_host_current_buffer(EditorState *e) { return ed_cur_pane_2(e)->buffer_id; }

CursorPos ed_notebook_host_cursor(EditorState *e) { return ed_cur_pane_2(e)->cursor; }

Str ed_notebook_host_figure_base(EditorState *e, int buffer_id, int cell_index) {
    return ed_notebook_figure_base(e, buffer_id, cell_index);
}

Str ed_notebook_host_cache_path(EditorState *e, int buffer_id) { return ed_notebook_output_cache_path(e, buffer_id); }

void ed_set_notebook_python(EditorState *e, StrView command) { str_set(&e->notebook_python_, command); }

// Where an .Rmd chunk's plots are written as it finishes, as knitr's
// fig.path: a prefix relative to the document ("figures/" -> the
// document's figures/<label>-<n>.png, knitr's own names). "" stops it.
// mep.opt.notebook_fig_path.
void ed_set_notebook_fig_path(EditorState *e, StrView prefix) { str_set(&e->notebook_fig_path_, prefix); }

const NbKernelSpecArray *ed_notebook_kernels(EditorState *e) { return &e->notebook_kernels_; }

void ed_set_render_char_metrics(EditorState *e, double char_width, double line_height) {
    if (char_width > 0.0) e->render_char_width_ = char_width;
    if (line_height > 0.0) e->render_line_height_ = line_height;
}

double ed_render_char_aspect(EditorState *e) { return e->render_char_width_ / e->render_line_height_; }

long long ed_insert_typed_count(EditorState *e) { return e->insert_typed_count_; }

// ---------------------------------------------------------------------------
// Lua buffer forwards, quit, splits
// ---------------------------------------------------------------------------

int ed_create_buffer_for_lua(EditorState *e) { return ed_create_empty_buffer(e); }

int ed_find_or_create_buffer_for_lua(EditorState *e, StrView path) { return ed_find_or_create_buffer(e, path, NULL); }

void ed_buffer_delete_for_lua(EditorState *e, int buffer_id, bool force) { ed_buffer_delete_by_id(e, buffer_id, force); }

int ed_buffer_count_for_lua(EditorState *e) { return (int)e->buffers_.len; }

bool ed_is_insert_mode_for_lua(EditorState *e) { return e->mode_ == EDITOR_MODE_INSERT; }

void ed_request_quit(EditorState *e) { e->should_quit_ = true; }

void ed_split_pane_right(EditorState *e, StrView file_arg) { ed_split_current_pane(e, SPLIT_VERTICAL, file_arg, false); }

void ed_split_pane_below(EditorState *e, StrView file_arg) {
    ed_split_current_pane(e, SPLIT_HORIZONTAL, file_arg, false);
}

int ed_collaboration_buffer_id(EditorState *e) { return e->collaboration_buffer_id_; }

// ---------------------------------------------------------------------------
// Overlays: preview / prompt / confirm / select; theme
// ---------------------------------------------------------------------------

StrView ed_preview_action_hint(EditorState *e) { return str_view(&e->preview_action_hint_); }

int ed_preview_action_key(EditorState *e) { return e->preview_action_key_; }

StrView ed_prompt_title(EditorState *e) { return str_view(&e->prompt_title_); }

StrView ed_prompt_input(EditorState *e) { return str_view(&e->prompt_input_); }

size_t ed_prompt_cursor(EditorState *e) { return e->prompt_cursor_; }

bool ed_prompt_masked(EditorState *e) { return e->prompt_masked_; }

StrView ed_confirm_message(EditorState *e) { return str_view(&e->confirm_message_); }

bool ed_confirm_default_yes(EditorState *e) { return e->confirm_default_yes_; }

bool ed_confirm_danger(EditorState *e) { return e->confirm_danger_; }

StrView ed_select_title(EditorState *e) { return str_view(&e->select_title_); }

const StrList *ed_select_items(EditorState *e) { return &e->select_items_; }

int ed_select_index(EditorState *e) { return e->select_index_; }

StrView ed_preview_title(EditorState *e) { return str_view(&e->preview_title_); }

bool ed_is_preview_open(EditorState *e) { return e->mode_ == EDITOR_MODE_PREVIEW; }

StrView ed_preview_closed_by_leader(EditorState *e) { return str_view(&e->preview_closed_by_leader_); }

StrView ed_preview_text(EditorState *e) { return str_view(&e->preview_text_); }

const char *ed_current_theme_name(EditorState *e) { return e->current_theme_name_ ? e->current_theme_name_ : ""; }

int ed_theme_epoch(EditorState *e) { return e->theme_epoch_; }

// ---------------------------------------------------------------------------
// Decorations, spell, folds
// ---------------------------------------------------------------------------

void ed_reserve_decorations(EditorState *e, int ns, size_t extra) {
    // `Buf().decorations[ns]` creates the namespace's list if it is new.
    DecorationList *v = editor_decorations_get(&ed_buf(e)->decorations, ns);
    array_reserve(v, v->len + extra);
}

bool ed_spell_ready(EditorState *e) { return spell_ready(&e->spell_); }

bool ed_spell_is_bad(EditorState *e, StrView word) { return spell_is_misspelled(&e->spell_, word); }

// spell::SpellChecker::Suggest's default max is 9.
StrList ed_spell_suggest(EditorState *e, StrView word) {
    StrList out = STRLIST_INIT;
    spell_suggest(&e->spell_, word, 9, &out);
    return out;
}

void ed_spell_add_good(EditorState *e, StrView word) { spell_add_good(&e->spell_, word); }

void ed_spell_add_wrong(EditorState *e, StrView word) { spell_add_wrong(&e->spell_, word); }

bool ed_spell_enabled(EditorState *e) { return e->spell_enabled_; }

void ed_set_spell_enabled(EditorState *e, bool on) { e->spell_enabled_ = on; }

bool ed_folds_enabled(EditorState *e) { return ed_buf_2(e)->fold_enabled; }

bool ed_fold_prefix_pending(EditorState *e) { return e->pending_z_; }

double ed_fold_prefix_pending_since(EditorState *e) { return e->pending_z_since_; }

const FoldList *ed_current_buffer_folds(EditorState *e) { return &ed_buf_2(e)->folds; }

// ---------------------------------------------------------------------------
// Mepml: rows, presentation, GUI runs, host hooks, glyphs; org images
// ---------------------------------------------------------------------------

int ed_mepml_row_cols(EditorState *e, const BufferCore *buf, int row, int cols) {
    (void)e;
    return editor_row_cols(buf, row, cols);
}

int ed_mepml_terminal_focused(EditorState *e) { return e->mode_ == EDITOR_MODE_TERMINAL ? e->mepml_term_focus_ : -1; }

bool ed_mepml_present_active(EditorState *e) { return editor_mepml_present(e)->active; }

// The buffer the presentation shows its page in (-1 none).
int ed_mepml_present_view_buffer(EditorState *e) { return editor_mepml_present(e)->view_buffer; }

bool ed_mepml_present_fullscreen(EditorState *e) {
    return editor_mepml_present(e)->active && editor_mepml_present(e)->fullscreen;
}

bool ed_is_mepml_present_pane(EditorState *e, int pane_id, int buffer_id) {
    const EditorMepmlPresent *p = editor_mepml_present(e);
    return p->active && pane_id == p->pane_id && buffer_id == p->view_buffer;
}

bool ed_mepml_present_caret(EditorState *e) { return editor_mepml_present(e)->active && editor_mepml_present(e)->caret; }

bool ed_mepml_present_showing(EditorState *e) {
    const EditorMepmlPresent *p = editor_mepml_present(e);
    return !p->active || p->caret || p->revealed;
}

int ed_mepml_present_page(EditorState *e) { return editor_mepml_present(e)->page; }

int ed_mepml_present_page_count(EditorState *e) { return (int)editor_mepml_present(e)->pages.len; }

bool ed_mepml_present_overflow(EditorState *e, int *top, int *visible, int *total) {
    const EditorMepmlPresent *p = editor_mepml_present(e);
    if (top) *top = p->scroll_top;
    if (visible) *visible = p->scroll_visible;
    if (total) *total = p->scroll_total;
    return p->active && !p->caret && p->scroll_total > p->scroll_visible;
}

void ed_set_native_window_handle(EditorState *e, void *handle) { e->native_window_handle_ = handle; }

bool ed_mepml_is_gui_run(EditorState *e, int run_id) { return editor_mepml_gui_run(e, run_id) != NULL; }

// For editor_mepml's C host: the current buffer, the current pane's buffer
// and cursor row, and setting that row.
BufferCore *ed_mepml_host_buf(EditorState *e) { return ed_buf(e); }

void ed_mepml_host_pane_cursor(EditorState *e, int *buffer_id, int *row) {
    *buffer_id = ed_cur_pane_2(e)->buffer_id;
    *row = ed_cur_pane_2(e)->cursor.row;
}

void ed_mepml_host_set_cursor_row(EditorState *e, int row) { ed_cur_pane(e)->cursor.row = row; }

void ed_mepml_host_clamp_cursor(EditorState *e) { ed_clamp_cursor(e); }

static int ei_int_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

// std::set<int> -> a sorted, de-duplicated EdIntList (caller frees).
EdIntList ed_mepml_glyphs(EditorState *e) {
    MepmlInts cps = {NULL, 0, 0};
    editor_mepml_glyphs(e, &cps);
    EdIntList out = {NULL, 0, 0};
    if (cps.len > 0) {
        sort_like_std(cps.items, cps.len, sizeof(int), ei_int_cmp, NULL);
        for (size_t i = 0; i < cps.len; i++) {
            if (out.len > 0 && out.items[out.len - 1] == cps.items[i]) continue;
            array_push(&out, cps.items[i]);
        }
    }
    free(cps.items);
    return out;
}

unsigned long ed_mepml_glyph_generation(EditorState *e) {
    return e->mepml_styles_ ? e->mepml_styles_->glyph_generation : 0;
}

OrgImageLayout ed_org_image_layout_for_row(EditorState *e, const OrgImageRender *img, int avail_cols) {
    // C++ `OrgImageLayout lay;` took the member defaults (slots = 1).
    OrgImageLayout lay = {0.0f, 0.0f, 0.0f, 1};
    editor_row_image_layout(e, img, avail_cols, &lay);
    return lay;
}

// ---------------------------------------------------------------------------
// Settings panel
// ---------------------------------------------------------------------------

bool ed_in_settings_panel(EditorState *e) { return e->settings_source_ == EDITOR_SETTINGS_MEP_SETTINGS; }

Str ed_org_settings_title(EditorState *e) { return str_from(str_view(&e->org_settings_title_)); }

int ed_org_settings_index(EditorState *e) { return e->org_settings_index_; }

bool ed_org_settings_editing(EditorState *e) { return e->org_settings_editing_; }

Str ed_org_settings_pending(EditorState *e) { return str_from(str_view(&e->org_settings_pending_)); }

size_t ed_org_settings_pending_cursor(EditorState *e) { return e->org_settings_pending_cursor_; }

// C++ took the vector by value and moved it in: here the list is copied
// (EdSizePair is plain data) and the caller keeps `lines`.
void ed_set_org_settings_wide_lines(EditorState *e, const EdSizePairList *lines) {
    if (lines == &e->org_settings_wide_lines_) return;
    e->org_settings_wide_lines_.len = 0;
    for (size_t i = 0; lines && i < lines->len; i++) array_push(&e->org_settings_wide_lines_, lines->items[i]);
}

int ed_org_settings_list_index(EditorState *e) { return e->org_settings_list_index_; }

Str ed_org_settings_list_filter(EditorState *e) { return str_from(str_view(&e->org_settings_list_filter_)); }

bool ed_org_settings_list_open(EditorState *e) { return e->org_settings_list_open_; }

// ---------------------------------------------------------------------------
// Sidebars, float pane, sidebar popout
// ---------------------------------------------------------------------------

const SidebarInstanceList *ed_sidebars(EditorState *e) { return &e->sidebars_; }

int ed_focused_sidebar_id(EditorState *e) { return e->focused_sidebar_id_; }

int ed_sidebar_cursor(EditorState *e) { return e->sidebar_cursor_; }

int ed_sidebar_pane_cursor(EditorState *e) { return e->sidebar_pane_cursor_; }

bool ed_sidebar_help_open(EditorState *e, int id) {
    const SidebarInstance *sb = ed_find_sidebar(e, id);
    return sb && sb->help_open;
}

bool ed_is_float_pane_open(EditorState *e) { return e->float_node_ != NULL; }

const Pane *ed_float_pane(EditorState *e) { return &e->float_node_->pane; }

int ed_float_pane_id(EditorState *e) { return e->float_node_ ? e->float_node_->pane.id : -1; }

bool ed_sidebar_popout_active(EditorState *e) {
    if (e->sidebar_popout_id_ == 0 || e->focused_sidebar_id_ != e->sidebar_popout_id_) return false;
    if (e->mode_ == EDITOR_MODE_SIDEBAR) return true;
    // A prompt/confirm opened from the popout (mep.ui_input/ui_confirm
    // from its on_key: a file explorer asking for a name or a yes) is
    // drawn over it and hands focus back when done -- the popout stays
    // up underneath instead of being taken as abandoned and closed.
    return (e->mode_ == EDITOR_MODE_PROMPT || e->mode_ == EDITOR_MODE_CONFIRM) &&
           e->overlay_previous_mode_ == EDITOR_MODE_SIDEBAR;
}

int ed_sidebar_popout_id(EditorState *e) { return e->sidebar_popout_id_; }

// `spans` is copied (C++ moved its by-value vector in); NULL = {} (the
// C++ default). Defaults: spans = {}, title = "", current_row = -1.
void ed_set_sidebar_popout_preview(EditorState *e, StrView text, const PickerHlSpanList *spans, StrView title,
                                   int current_row) {
    str_set(&e->sidebar_popout_preview_text_, text);
    if (spans) {
        if (spans != &e->sidebar_popout_preview_spans_) ed_picker_span_list_copy(&e->sidebar_popout_preview_spans_, spans);
    } else {
        editor_picker_span_list_free(&e->sidebar_popout_preview_spans_);
    }
    str_set(&e->sidebar_popout_preview_title_, title);
    e->sidebar_popout_preview_current_row_ = current_row;
    e->sidebar_popout_preview_scroll_ = 0;
}

// Sets (or, with `on` false, removes) a popped-out sidebar's left parent
// column (SidebarInstance::parent_column). `spans` is copied; NULL = {}.
void ed_set_sidebar_parent_column(EditorState *e, int id, bool on, StrView text, const PickerHlSpanList *spans,
                                  StrView title, int current_row) {
    SidebarInstance *sb = ed_find_sidebar_mut(e, id);
    if (!sb) return;
    sb->parent_column = on;
    str_set(&sb->parent_text, on ? text : SV_LIT(""));
    if (on && spans) {
        if (spans != &sb->parent_spans) ed_picker_span_list_copy(&sb->parent_spans, spans);
    } else {
        editor_picker_span_list_free(&sb->parent_spans);
    }
    str_set(&sb->parent_title, on ? title : SV_LIT(""));
    sb->parent_current_row = on ? current_row : -1;
}

StrView ed_sidebar_popout_preview(EditorState *e) { return str_view(&e->sidebar_popout_preview_text_); }

const PickerHlSpanList *ed_sidebar_popout_preview_spans(EditorState *e) { return &e->sidebar_popout_preview_spans_; }

StrView ed_sidebar_popout_preview_title(EditorState *e) { return str_view(&e->sidebar_popout_preview_title_); }

int ed_sidebar_popout_preview_current_row(EditorState *e) { return e->sidebar_popout_preview_current_row_; }

int ed_sidebar_popout_preview_scroll(EditorState *e) { return e->sidebar_popout_preview_scroll_; }

// ---------------------------------------------------------------------------
// Picker, roam graph
// ---------------------------------------------------------------------------

bool ed_is_picker_open(EditorState *e) { return e->picker_open_; }

StrView ed_picker_title(EditorState *e) { return str_view(&e->picker_title_); }

StrView ed_picker_hint(EditorState *e) { return str_view(&e->picker_hint_); }

// Defaults: replace_standard = false.
void ed_set_picker_hint(EditorState *e, StrView hint, bool replace_standard) {
    str_set(&e->picker_hint_, hint);
    e->picker_hint_replaces_standard_ = replace_standard;
}

bool ed_picker_hint_replaces_standard(EditorState *e) { return e->picker_hint_replaces_standard_; }

StrView ed_picker_query(EditorState *e) { return str_view(&e->picker_query_); }

int ed_picker_selected(EditorState *e) { return e->picker_selected_; }

void ed_set_picker_selected(EditorState *e, int idx) {
    int max_idx = (int)ed_picker_filtered_results(e)->len - 1;
    int v = idx < max_idx ? idx : max_idx;  // std::min(idx, max_idx)
    e->picker_selected_ = 0 > v ? 0 : v;    // std::max(0, ...)
}

void ed_set_picker_query(EditorState *e, StrView query) {
    str_set(&e->picker_query_, query);
    e->picker_selected_ = 0;
}

// `spans` is copied (C++ moved its by-value vector in); NULL = {}.
// Defaults: spans = {}, glyph = "".
void ed_set_picker_preview(EditorState *e, StrView text, const PickerHlSpanList *spans, StrView glyph) {
    ed_clear_picker_file_preview(e);
    str_set(&e->picker_preview_text_, text);
    str_set(&e->picker_preview_glyph_, glyph);
    if (spans) {
        if (spans != &e->picker_preview_spans_) ed_picker_span_list_copy(&e->picker_preview_spans_, spans);
    } else {
        editor_picker_span_list_free(&e->picker_preview_spans_);
    }
    e->picker_preview_scroll_ = 0;
}

const PickerDocPreview *ed_get_picker_doc_preview(EditorState *e) { return &e->picker_doc_preview_; }

const FilePreview *ed_get_file_preview(EditorState *e) { return &e->file_preview_; }

const FilePreview *ed_get_picker_file_preview(EditorState *e) { return &e->picker_file_preview_; }

StrView ed_picker_preview(EditorState *e) { return str_view(&e->picker_preview_text_); }

StrView ed_picker_preview_glyph(EditorState *e) { return str_view(&e->picker_preview_glyph_); }

const PickerHlSpanList *ed_picker_preview_spans(EditorState *e) { return &e->picker_preview_spans_; }

int ed_picker_preview_scroll(EditorState *e) { return e->picker_preview_scroll_; }

// `tabs` is copied (C++ moved its by-value vector in).
void ed_set_picker_tabs(EditorState *e, const StrList *tabs, int active) {
    if (active != e->picker_active_tab_) {
        str_clear(&e->picker_query_);
        e->picker_selected_ = 0;
    }
    if (tabs != &e->picker_tabs_) ed_strlist_copy(&e->picker_tabs_, tabs);
    e->picker_active_tab_ = active;
}

const StrList *ed_picker_tabs(EditorState *e) { return &e->picker_tabs_; }

int ed_picker_active_tab(EditorState *e) { return e->picker_active_tab_; }

bool ed_is_roam_graph_open(EditorState *e) { return e->roam_graph_open_; }

StrView ed_roam_graph_title(EditorState *e) { return str_view(&e->roam_graph_title_); }

const RoamGraphNodeList *ed_roam_graph_nodes(EditorState *e) { return &e->roam_graph_nodes_; }

const RoamGraphEdgeList *ed_roam_graph_edges(EditorState *e) { return &e->roam_graph_edges_; }

Str ed_roam_graph_query(EditorState *e) { return str_from(str_view(&e->roam_graph_query_)); }

int ed_roam_graph_selected(EditorState *e) { return e->roam_graph_selected_; }

// ---------------------------------------------------------------------------
// Leader / which-key, dashboard, chrome visibility, zoom, hints
// ---------------------------------------------------------------------------

void ed_set_leader_key(EditorState *e, char key) { e->leader_key_ = key; }

StrView ed_which_key_prefix(EditorState *e) { return str_view(&e->whichkey_prefix_); }

// Defaults: icon = 0, icon_hl = "".
void ed_register_which_key_group(EditorState *e, StrView prefix, StrView label, int icon, StrView icon_hl) {
    Str key = ed_normalize_which_key_sequence(prefix);
    WhichKeyGroup **slot = (WhichKeyGroup **)strmap_put(&e->whichkey_groups_, str_view(&key), NULL);
    str_free(&key);
    if (!*slot) {
        *slot = (WhichKeyGroup *)xmalloc(sizeof(WhichKeyGroup));
        which_key_group_init(*slot);
    }
    str_set(&(*slot)->label, label);
    (*slot)->icon = icon;
    str_set(&(*slot)->icon_hl, icon_hl);
}

const WhichKeyBindingList *ed_all_which_key_bindings(EditorState *e) { return &e->whichkey_bindings_; }

// The dashboard is still Normal mode, but its two action lines use a
// virtual cursor so j/k cannot leave the actionable part of the view.
int ed_dashboard_selection(EditorState *e) { return e->dashboard_selection_; }

void ed_toggle_zen_mode(EditorState *e) { e->zen_mode_ = !e->zen_mode_; }

// The top File/Edit/Window/Help bar, hidden by default and summoned
// by tapping mod1 (Alt) on its own -- the same gesture Windows/GTK
// apps use for a hidden menu bar. Unlike zen mode this is only that
// one row: the tab bar, sidebars and status line stay put, and the
// pane area simply grows into the freed pixels (ui_layout.c's
// menu_bar_height). Also reachable from Lua as mep.menubar_toggle()/
// mep.menubar_visible()/mep.menubar_set_visible(on), so a config that
// wants the bar up all the time can just say so in init.lua.
bool ed_is_menu_bar_visible(EditorState *e) { return e->menu_bar_visible_; }

// The tab bar under it and the status line at the foot, each shown by
// default and hidden on request (<leader>ub / <leader>us,
// mep.tabbar_toggle() / mep.statusbar_toggle()); zen mode hides both
// whatever these say. The pane area grows into what they free.
bool ed_is_tab_bar_visible(EditorState *e) { return e->tab_bar_visible_; }

void ed_set_tab_bar_visible(EditorState *e, bool visible) { e->tab_bar_visible_ = visible; }

bool ed_is_status_bar_visible(EditorState *e) { return e->status_bar_visible_; }

void ed_set_status_bar_visible(EditorState *e, bool visible) { e->status_bar_visible_ = visible; }

// The per-pane header strip above every pane's buffer (filename /
// breadcrumb / buffer tabs / split+close buttons, DrawPane),
// shown by default; mod1+t / :MepPaneBar / mep.panebar_toggle() hide it
// for all panes at once and each pane's content grows into the space.
bool ed_is_pane_bar_visible(EditorState *e) { return e->pane_bar_visible_; }

void ed_set_pane_bar_visible(EditorState *e, bool visible) { e->pane_bar_visible_ = visible; }

void ed_toggle_menu_bar(EditorState *e) { ed_set_menu_bar_visible(e, !e->menu_bar_visible_); }

// The whole "border" at once -- menu bar, tab bar and status line
// (mod1+b in Normal mode, mep.border_toggle()). Hides all three if any
// is showing, otherwise shows all three.
void ed_toggle_border(EditorState *e) {
    bool show = !e->menu_bar_visible_ && !e->tab_bar_visible_ && !e->status_bar_visible_;
    ed_set_menu_bar_visible(e, show);
    ed_set_tab_bar_visible(e, show);
    ed_set_status_bar_visible(e, show);
}

// Whether a *bare* mod1 tap (ConsumeMod1Tap) toggles the menu bar. Off
// by default: a stray Alt press flipping the bar is more annoying than
// the gesture is useful, so the toggle lives on an explicit binding
// instead (<leader>m / :Menu, kBuiltinMenubarBindings in builtin_lua.c).
// Call mep.menubar_tap_toggle_set(true) from Lua to restore the old
// GTK/Windows-style gesture; mep.menubar_tap_toggle_enabled() reads it.
bool ed_menu_bar_tap_toggle_enabled(EditorState *e) { return e->menu_bar_tap_toggle_; }

void ed_set_menu_bar_tap_toggle(EditorState *e, bool on) { e->menu_bar_tap_toggle_ = on; }

bool ed_is_zen_mode(EditorState *e) { return e->zen_mode_; }

bool ed_is_stt_recording(EditorState *e) { return e->stt_recording_; }

void ed_set_stt_recording(EditorState *e, bool v) { e->stt_recording_ = v; }

bool ed_sidebars_hidden(EditorState *e) { return e->sidebars_hidden_; }

void ed_toggle_pane_zoom(EditorState *e) {
    e->zoomed_pane_id_ = (e->zoomed_pane_id_ == ed_active_pane_id(e)) ? -1 : ed_active_pane_id(e);
}

int ed_zoomed_pane_id(EditorState *e) { return e->zoomed_pane_id_; }

bool ed_is_hint_active(EditorState *e) { return e->mode_ == EDITOR_MODE_HINT_CHAR || e->mode_ == EDITOR_MODE_HINT_LABEL; }

const HintMatchList *ed_hint_matches(EditorState *e) { return &e->hint_matches_; }

StrView ed_hint_typed(EditorState *e) { return str_view(&e->hint_typed_); }

bool ed_is_quick_jump_active(EditorState *e) { return e->mode_ == EDITOR_MODE_QUICK_JUMP; }

// The current matches across every visible text pane (active pane
// first, nearest-to-cursor within it; `label` is empty for
// a match that didn't get one) and the query typed so far, for
// DrawPane's dim/highlight/label pass and the command line's prompt.
const QuickJumpMatchList *ed_quick_jump_matches(EditorState *e) { return &e->quickjump_matches_; }

StrView ed_quick_jump_query(EditorState *e) { return str_view(&e->quickjump_query_); }

// ---------------------------------------------------------------------------
// Pane buffer tabs, completion and Lua hook refs
// ---------------------------------------------------------------------------

// A copy of the current pane's buffer tabs (caller frees).
EdIntList ed_current_pane_buffer_tabs(EditorState *e) {
    const PaneBufferTabs *tabs = &ed_cur_pane_2(e)->buffer_tabs;
    EdIntList out = {NULL, 0, 0};
    for (size_t i = 0; i < tabs->len; i++) array_push(&out, tabs->items[i]);
    return out;
}

int ed_current_pane_buffer_tab_index(EditorState *e) { return ed_cur_pane_2(e)->buffer_tab_index; }

// --- Completion engine (NVIM_PARITY_PLAN.md Part V Phase 22) ---
// Genuinely new UI (mep had no completion infra to plug sources into):
// a passive popup that coexists with Insert mode rather than stealing
// it -- HandleInsertInput intercepts only Ctrl-N/Ctrl-P/Tab/Enter/
// Escape while it's open; every other key (including ordinary typing)
// still reaches normal insert handling, and re-triggers
// UpdateCompletionPopup() afterward so the list stays live as you type.
// mep.set_completion_source(fn): fn(prefix) -> array of candidate
// items, called after each insert-mode edit with the word prefix
// immediately before the cursor (empty string closes the popup unless
// it's a dot-trigger, see UpdateCompletionPopup). Each item is either
// a plain string or a table {text=, kind=, detail=, doc=}.
void ed_set_completion_source_ref(EditorState *e, int lua_ref) { e->completion_source_ref_ = lua_ref; }

bool ed_is_completion_open(EditorState *e) { return e->completion_open_; }

const CompletionCandidateList *ed_completion_items(EditorState *e) { return &e->completion_items_; }

int ed_completion_selected(EditorState *e) { return e->completion_selected_; }

// mep.set_completion_accept_hook(fn): fn(text) called right after
// AcceptCompletion splices `text` into the buffer verbatim, with the
// cursor already left at the end of it (so an LSP snippet item can be
// re-expanded through mep.snippet_expand).
void ed_set_completion_accept_hook_ref(EditorState *e, int lua_ref) { e->completion_accept_hook_ref_ = lua_ref; }

// mep.set_completion_resolve_hook(fn): fn(text) -> {detail=, doc=} or
// nil, polled once per frame by DrawCompletionDetailPanel for the
// selected item when it had no detail/doc (completionItem/resolve).
void ed_set_completion_resolve_hook_ref(EditorState *e, int lua_ref) { e->completion_resolve_hook_ref_ = lua_ref; }

// mep.set_insert_tab_hook(fn): fn(shift) -> bool, asked on every
// Insert-mode Tab/Shift-Tab press that the completion popup doesn't
// already claim (see HandleInsertInput). Returning true tells
// HandleInsertInput the key was consumed; false leaves Tab a no-op.
void ed_set_insert_tab_hook_ref(EditorState *e, int lua_ref) { e->insert_tab_hook_ref_ = lua_ref; }

StrView ed_inline_suggestion_text(EditorState *e) { return str_view(&e->inline_suggestion_); }

// mep.set_inline_suggestion_accept_hook(fn): fn(accepted_length) once
// per accept, after the text has landed. accepted_length is 0 for a
// full accept and the UTF-16 prefix length for a partial one, which
// is exactly the split kBuiltinCopilot needs to pick between the
// server's didAcceptCompletionItem command and its
// didPartiallyAcceptCompletion notification.
void ed_set_inline_suggestion_accept_hook_ref(EditorState *e, int lua_ref) {
    e->inline_suggestion_accept_hook_ref_ = lua_ref;
}

// mep.buffer_set_on_enter(buffer_id, fn): fn() called instead of
// whatever bare Enter/KP_Enter already does in Normal mode whenever the
// active pane's buffer is `buffer_id`. One callback per buffer (a
// re-registration replaces it).
void ed_set_buffer_on_enter(EditorState *e, int buffer_id, int lua_ref) {
    ed_set_buffer_hook_ref(e, EDITOR_HOOK_ENTER, buffer_id, lua_ref);
}

// mep.buffer_set_on_write(buffer_id, fn): fn() called by SaveBuffer
// instead of writing `buffer_id`'s lines to disk. Returning false rejects
// the save and keeps the buffer modified. A successful hook clears the
// modified flag and advances the save epoch. One callback per buffer.
void ed_set_buffer_on_write(EditorState *e, int buffer_id, int lua_ref) {
    ed_set_buffer_hook_ref(e, EDITOR_HOOK_WRITE, buffer_id, lua_ref);
}

// mep.buffer_set_on_image_toggle(buffer_id, fn): fn() called instead of
// Normal mode's builtin 'I' whenever the active pane's buffer is
// `buffer_id`. One callback per buffer.
void ed_set_buffer_on_image_toggle(EditorState *e, int buffer_id, int lua_ref) {
    ed_set_buffer_hook_ref(e, EDITOR_HOOK_IMAGE_TOGGLE, buffer_id, lua_ref);
}

// mep.buffer_set_on_key(buffer_id, fn): fn(key) is offered each plain
// Normal-mode keypress while the active pane's buffer is `buffer_id` and
// nothing is pending; a truthy return swallows the key. A bare
// Normal-mode Escape is offered too, as "\x1b". lua_ref 0 clears it.
void ed_set_buffer_on_key(EditorState *e, int buffer_id, int lua_ref) {
    ed_set_buffer_hook_ref(e, EDITOR_HOOK_KEY, buffer_id, lua_ref);
}

// mep.set_on_directory_open(fn): fn(path) called by LoadFile whenever
// the path it was asked to open turns out to be a directory, instead of
// the usual "file doesn't exist yet" empty-buffer fallback. A single
// global slot.
void ed_set_directory_open_hook_ref(EditorState *e, int lua_ref) { e->directory_open_hook_ref_ = lua_ref; }

// mep.set_on_quit_unsaved(fn): fn(scope) where scope is "all" (:qa) or
// "current" (:q). QuitAll/QuitCurrent hand off to it when they hit
// unsaved buffers, so the save/discard popup replaces the bare E37.
void ed_set_quit_unsaved_hook_ref(EditorState *e, int lua_ref) { e->quit_unsaved_hook_ref_ = lua_ref; }

bool ed_pdf_auto_reload(EditorState *e) { return e->pdf_auto_reload_; }

// --- Command-line completion (`:` command bar) ---
bool ed_is_cmdline_completion_open(EditorState *e) { return e->cmdline_completion_open_; }

const PickerItemRecordList *ed_cmdline_completion_items(EditorState *e) { return &e->cmdline_completion_items_; }

int ed_cmdline_completion_selected(EditorState *e) { return e->cmdline_completion_selected_; }

// --- Statusline widget hook (Part II Phase 11) ---
// `ref` is called with no args each frame and expected to return an
// array of {text=, hl=} segments; the UI falls back to its built-in
// status line format when this is 0/unset.
void ed_set_statusline_ref(EditorState *e, int ref) { e->statusline_ref_ = ref; }

int ed_statusline_ref(EditorState *e) { return e->statusline_ref_; }

// ---------------------------------------------------------------------------
// Status-bar widgets: active todo, pomodoro, direnv, winbar
// ---------------------------------------------------------------------------

// --- Active-todo status-bar widget (kBuiltinActivityBar) ---
// What the bottom bar's todo chip shows: the clocked-in todo's title
// and a live elapsed timer (the UI computes it from `start_epoch`
// each frame), or "[No active TODO]" when nothing is set.
void ed_set_active_todo(EditorState *e, StrView text, long long start_epoch) {
    e->active_todo_ = true;
    str_set(&e->active_todo_text_, text);
    e->active_todo_start_epoch_ = start_epoch;
}

void ed_clear_active_todo(EditorState *e) {
    e->active_todo_ = false;
    str_clear(&e->active_todo_text_);
    e->active_todo_start_epoch_ = 0;
}

bool ed_has_active_todo(EditorState *e) { return e->active_todo_; }

StrView ed_active_todo_text(EditorState *e) { return str_view(&e->active_todo_text_); }

long long ed_active_todo_start_epoch(EditorState *e) { return e->active_todo_start_epoch_; }

void ed_pomodoro_toggle_pause(EditorState *e) {
    long long now = (long long)time(NULL);
    if (e->pomodoro_phase_ == POMODORO_PHASE_IDLE) {
        e->pomodoro_phase_ = POMODORO_PHASE_WORK;
        e->pomodoro_running_ = true;
        e->pomodoro_end_epoch_ = now + e->pomodoro_work_secs_;
    } else if (e->pomodoro_running_) {
        long long left = e->pomodoro_end_epoch_ - now;
        e->pomodoro_remaining_secs_ = left > 0 ? left : 0;
        e->pomodoro_running_ = false;
    } else {
        e->pomodoro_end_epoch_ = now + e->pomodoro_remaining_secs_;
        e->pomodoro_running_ = true;
    }
}

// Advances Work<->Break once the current phase's countdown reaches
// zero. Called once per frame from DrawEditor, right before the chip
// reads phase/seconds-left, so there's no separate ticking callback.
void ed_pomodoro_check_rollover(EditorState *e) {
    if (!e->pomodoro_running_) return;
    long long now = (long long)time(NULL);
    if (now < e->pomodoro_end_epoch_) return;
    bool was_work = e->pomodoro_phase_ == POMODORO_PHASE_WORK;
    e->pomodoro_phase_ = was_work ? POMODORO_PHASE_BREAK : POMODORO_PHASE_WORK;
    e->pomodoro_end_epoch_ = now + (was_work ? e->pomodoro_break_secs_ : e->pomodoro_work_secs_);
    ed_notify(e, was_work ? SV_LIT("Pomodoro: break time") : SV_LIT("Pomodoro: back to work"), EDITOR_NOTIFY_INFO);
}

PomodoroPhase ed_pomodoro_current_phase(EditorState *e) { return e->pomodoro_phase_; }

bool ed_pomodoro_running(EditorState *e) { return e->pomodoro_running_; }

long long ed_pomodoro_seconds_left(EditorState *e) {
    if (e->pomodoro_phase_ == POMODORO_PHASE_IDLE) return e->pomodoro_work_secs_;
    if (!e->pomodoro_running_) return e->pomodoro_remaining_secs_;
    long long now = (long long)time(NULL);
    long long left = e->pomodoro_end_epoch_ - now;
    return left > 0 ? left : 0;
}

// --- Direnv status-bar widget (kBuiltinDirenv) ---
// Whether the active project's direnv-exported environment is
// currently applied to this process. Lua owns all the real logic; this
// is just the flag its bottom-bar chip reads.
void ed_set_direnv_active(EditorState *e, bool active) { e->direnv_active_ = active; }

bool ed_direnv_active(EditorState *e) { return e->direnv_active_; }

bool ed_direnv_pending(EditorState *e) { return e->direnv_pending_; }

// --- Winbar breadcrumb click hook (Part II Phase 11 click-dispatch gap) ---
// `ref`, if set, is called with the clicked directory segment's path
// (e.g. "src" or "src/lua") on click; 0/unset means breadcrumb segments
// render but clicks on them do nothing.
void ed_set_winbar_click_ref(EditorState *e, int ref) { e->winbar_click_ref_ = ref; }

int ed_winbar_click_ref(EditorState *e) { return e->winbar_click_ref_; }

// ---------------------------------------------------------------------------
// Hover
// ---------------------------------------------------------------------------

bool ed_is_hover_open(EditorState *e) { return e->hover_open_; }

bool ed_is_hover_sticky(EditorState *e) { return e->hover_open_ && e->hover_sticky_; }

StrView ed_hover_title(EditorState *e) { return str_view(&e->hover_title_); }

StrView ed_hover_text(EditorState *e) { return str_view(&e->hover_text_); }

int ed_hover_width(EditorState *e) { return e->hover_width_; }  // 0 = size to content

int ed_hover_formatted_width(EditorState *e) { return e->hover_formatted_width_; }

int ed_hover_reflow_ref(EditorState *e) { return e->hover_reflow_ref_; }

const PickerHlSpanList *ed_hover_line_spans(EditorState *e, int row) {
    static const PickerHlSpanList empty = {NULL, 0, 0};
    PickerHlSpanList **slot = (PickerHlSpanList **)intmap_get(&e->hover_spans_, (uint64_t)(int64_t)row);
    return slot ? *slot : &empty;
}

int ed_hover_focus_row(EditorState *e) { return e->hover_focus_row_; }

int ed_hover_focus_col(EditorState *e) { return e->hover_focus_col_; }

int ed_hover_focus_scroll(EditorState *e) { return e->hover_focus_scroll_; }

bool ed_hover_focus_selecting(EditorState *e) { return e->hover_focus_selecting_; }

bool ed_hover_focus_select_linewise(EditorState *e) { return e->hover_focus_select_linewise_; }

int ed_hover_focus_select_anchor_row(EditorState *e) { return e->hover_focus_select_anchor_row_; }

int ed_hover_focus_select_anchor_col(EditorState *e) { return e->hover_focus_select_anchor_col_; }

// ---------------------------------------------------------------------------
// Buffer/pane/tab plumbing
// ---------------------------------------------------------------------------

BufferCore *ed_buf(EditorState *e) { return ed_buffer_at(e, (size_t)ed_cur_pane_2(e)->buffer_id); }

const BufferCore *ed_buf_2(EditorState *e) { return ed_buffer_at_2(e, (size_t)ed_cur_pane_2(e)->buffer_id); }

// Grow the id table without moving its Buffer objects. Deleted ids keep
// their slots so reopening a file can revive the same buffer id.
BufferCore *ed_buffer_at(EditorState *e, size_t index) { return e->buffers_.items[index]; }

const BufferCore *ed_buffer_at_2(EditorState *e, size_t index) { return e->buffers_.items[index]; }

// WORKSPACES_PLAN.md decision 1: the tab list lives on the active
// workspace of the active project; Tabs()/ActiveTab() are the shims every
// former `tabs_`/`active_tab_` site now goes through.
LayoutTabs *ed_tabs(EditorState *e) { return &ed_mutable_active_workspace(e)->tabs; }

const LayoutTabs *ed_tabs_2(EditorState *e) { return &ed_active_workspace(e)->tabs; }

Tab *ed_active_tab(EditorState *e) { return &ed_tabs(e)->items[(size_t)ed_active_workspace(e)->active_tab]; }

const Tab *ed_active_tab_2(EditorState *e) {
    return &ed_tabs_2(e)->items[(size_t)ed_active_workspace(e)->active_tab];
}

// buffer_id -> Lua registry ref (EditorState's *_hook_refs_ IntMaps,
// editor_normal.c); see SetBufferOnEnter/SetBufferOnWrite/
// SetBufferOnImageToggle/SetBufferOnKey's own comments above.
void ed_set_buffer_hook_ref(EditorState *editor, EditorBufferHook hook, int buffer_id, int lua_ref) {
    editor_buffer_hook_set(editor, hook, buffer_id, lua_ref);
}

int ed_buffer_hook_ref(EditorState *e, EditorBufferHook hook, int buffer_id) {
    return editor_buffer_hook_get(e, hook, buffer_id);
}

// True when `buffer_id` has a SetBufferOnKey filter -- such a buffer
// (kBuiltinFileTree's sidebar tree) is a read-only view, so HandleInput
// keeps Insert/Visual mode out of it and Normal mode refuses the Ctrl
// edits the filter never sees.
bool ed_is_key_filtered_buffer(EditorState *e, int buffer_id) {
    return ed_buffer_hook_ref(e, EDITOR_HOOK_KEY, buffer_id) != 0;
}
