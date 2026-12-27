// mep.org_* / mep.md_* / mep.buf_*_latex/image rows and the mep_org_* bare
// globals over the current buffer: editor_org.c, editor_org_render.c and
// org_doc.c directly, the Org/Markdown editor functions (src/pure_c/)
// through editor_bridge.h.

#include "lua_bind_org.h"

#include "base/mem.h"
#include "base/sort.h"
#include "editor_bridge.h"
#include "editor_buffer_core.h"
#include "editor_mepml_runs.h"
#include "editor_org.h"
#include "editor_org_render.h"
#include "editor_state.h"
#include "lua_bind_syntax.h"
#include "lua_env.h"
#include "org_doc.h"
#include "persist.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdlib.h>

// --- The current buffer -----------------------------------------------------

static const StrList *current_lines(EditorState *ed) {
    return &editor_buffer_core_at(ed, editor_current_buffer_id(ed))->lines;
}

static const StrList *host_lines(void *ctx) { return current_lines(ctx); }
static void host_replace_lines(void *ctx, int start, int end, const StrList *with) {
    editor_lua_replace_lines(ctx, start, end, with);
}
static void host_set_line(void *ctx, int row, StrView text) { editor_lua_set_line(ctx, row, text); }
static void host_get_cursor(void *ctx, int *row, int *col) { editor_lua_cursor(ctx, row, col); }
static void host_set_cursor(void *ctx, int row, int col) { editor_lua_set_cursor(ctx, row, col); }
static void host_notify(void *ctx, StrView text, bool warn) { editor_mepml_host_notify(ctx, text, warn); }

// The Org commands' view of the editor: the current
// pane's buffer through the Lua-facing edit calls.
static EditorOrgEditHost org_edit_host(EditorState *ed) {
    EditorOrgEditHost host = {ed, host_lines, host_replace_lines, host_set_line, host_get_cursor, host_set_cursor,
                              host_notify};
    return host;
}

// mep.org_todo_keywords, as views (`*kws` owns the strings; free both).
static StrView *todo_keywords(lua_State *L, StrList *kws) {
    lua_env_org_todo_keywords(L, kws);
    return lua_org_views(kws);
}

static void add_dir_entry(void *ctx, StrView name, bool is_dir) {
    void **out = ctx;
    editor_org_dir_entry_add(out[0], out[1], name, is_dir);
}

static void list_directory(void *ctx, StrView dir, StrList *names, EditorOrgBoolArray *is_dir) {
    void *out[2] = {names, is_dir};
    editor_list_directory(ctx, dir, add_dir_entry, out);
}

static void push_str(lua_State *L, const Str *s) { lua_pushlstring(L, s->ptr ? s->ptr : "", s->len); }
static void push_sv(lua_State *L, StrView s) { lua_pushlstring(L, s.ptr ? s.ptr : "", s.len); }

static void push_str_or_nil(lua_State *L, bool has, const Str *s) {
    if (has) {
        push_str(L, s);
    } else {
        lua_pushnil(L);
    }
}

// --- Rendering toggles and scans ----------------------------------------------

// mep.org_highlight_emphasis(ns): org emphasis markup over the *current*
// buffer -- see ed_org_highlight_emphasis.
/**
 * @brief Implements mep.org_highlight_emphasis(ns): highlights org emphasis markup over the current buffer.
 * @param L Lua state; arg 1 is the namespace id.
 * @return Number of values pushed (0).
 */
int l_org_highlight_emphasis(lua_State *L) {
    const int ns = (int)luaL_checkinteger(L, 1);
    editor_org_highlight_emphasis(lua_env_editor(L), ns);
    return 0;
}

// mep.org_link_scan(ns): rebuilds the current buffer's org link registry
// and emits its conceal/underline decorations into `ns` -- see
// ed_org_link_scan. The registry half is what makes links clickable
// (DrawPane, src/pure_c/ui_pane_3.c), so this runs whether or not concealment is on.
/**
 * @brief Implements mep.org_link_scan(ns): rescans the current org buffer's links.
 * @param L Lua state; arg 1 is the namespace id.
 * @return Number of values pushed (0).
 */
int l_org_link_scan(lua_State *L) {
    const int ns = (int)luaL_checkinteger(L, 1);
    editor_org_link_scan(lua_env_editor(L), ns);
    return 0;
}

// mep.org_rescan_rows(link_ns, emphasis_ns, row, ...) -> true, or false when
// a full rescan is needed: re-renders the Org links and emphasis of just
// the given rows (1-indexed) -- what a cursor move changes, since only the
// cursor's row is shown unconcealed. Rescanning all of a 20k-line file on
// every cursor move was most of an Org frame (plans/PERFORMANCE_PLAN.md
// Phase 3). False when the text changed since the last full scans.
int l_org_rescan_rows(lua_State *L) {
    const int link_ns = (int)luaL_checkinteger(L, 1);
    const int emphasis_ns = (int)luaL_checkinteger(L, 2);
    OrgIntArray rows = ARRAY_INIT;
    for (int i = 3; i <= lua_gettop(L); i++)
        if (lua_isinteger(L, i)) array_push(&rows, (int)lua_tointeger(L, i) - 1);
    const bool ok = editor_org_rescan_rows(lua_env_editor(L), link_ns, emphasis_ns, rows.items, rows.len);
    array_free(&rows);
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

// mep.org_table_auto_align(): realigns a table the cursor has just left
// -- see ed_org_table_auto_align. Called from the org rescan frame hook.
/**
 * @brief Implements mep.org_table_auto_align(): realigns the org table the cursor just moved out of.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_table_auto_align(lua_State *L) {
    editor_org_table_auto_align(lua_env_editor(L));
    return 0;
}

// mep.org_conceal_toggle()/mep.org_conceal_visible(): org markup
// concealment (<leader>otm). The getter exists for the same reason
// mep.org_latex_visible() does -- the scan itself has to consult the
// state, and Lua has no direct field access.
/**
 * @brief Implements mep.org_conceal_toggle(): toggles org markup concealment.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_org_conceal_toggle(lua_State *L) {
    lua_pushboolean(L, editor_org_conceal_toggle(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.org_conceal_visible(): reports whether org markup concealment is on.
 * @param L Lua state.
 * @return Number of values pushed (1: the current state).
 */
int l_org_conceal_visible(lua_State *L) {
    lua_pushboolean(L, lua_env_editor(L)->org_conceal_visible_);
    return 1;
}

// mep.org_heading_scale_toggle(): depth-scaled headline text
// (<leader>oth) -- see ed_org_heading_scale_visible.
/**
 * @brief Implements mep.org_heading_scale_toggle(): toggles depth-scaled org headline text.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_org_heading_scale_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    ed->org_heading_scale_visible_ = !ed->org_heading_scale_visible_;
    lua_pushboolean(L, ed->org_heading_scale_visible_);
    return 1;
}

// mep.org_plain_toggle()/mep.org_plain_visible(): plain-text (unrendered)
// display of org buffers in the *active pane* (<leader>otr) -- see
// Pane::org_plain / ed_pane_org_plain. Per pane, unlike every other
// org toggle here, so the state a getter can report is the active pane's.
/**
 * @brief Implements mep.org_plain_toggle(): toggles plain-text org display in the active pane.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state, true = plain text).
 */
int l_org_plain_toggle(lua_State *L) {
    lua_pushboolean(L, editor_org_plain_toggle(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.org_plain_visible(): whether the active pane shows org as plain text.
 * @param L Lua state.
 * @return Number of values pushed (1: the state).
 */
int l_org_plain_visible(lua_State *L) {
    lua_pushboolean(L, editor_org_plain_active_pane(lua_env_editor(L)));
    return 1;
}

// mep.org_plain_cursor_line_toggle(): plain (undecorated) rendering of
// the cursor's own row (<leader>otc) -- see
// ed_org_plain_cursor_line_visible.
/**
 * @brief Implements mep.org_plain_cursor_line_toggle(): toggles plain rendering of the cursor's own row.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_org_plain_cursor_line_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    ed->org_plain_cursor_line_ = !ed->org_plain_cursor_line_;
    lua_pushboolean(L, ed->org_plain_cursor_line_);
    return 1;
}

/**
 * @brief Implements mep.org_plain_cursor_line_visible(): reports whether the cursor's own row (and any math fragment it is in) renders as raw source.
 * @param L Lua state.
 * @return Number of values pushed (1: the current state).
 */
int l_org_plain_cursor_line_visible(lua_State *L) {
    lua_pushboolean(L, lua_env_editor(L)->org_plain_cursor_line_);
    return 1;
}

// mep.org_latex_popup_toggle()/mep.org_latex_popup_visible(): the math
// preview popup over the formula being edited (<leader>otp) -- see
// ed_org_latex_popup_visible.
/**
 * @brief Implements mep.org_latex_popup_toggle(): toggles the math preview popup.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_org_latex_popup_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    ed->org_latex_popup_ = !ed->org_latex_popup_;
    lua_pushboolean(L, ed->org_latex_popup_);
    return 1;
}

/**
 * @brief Implements mep.org_latex_popup_visible(): reports whether the formula being edited is previewed in a popup.
 * @param L Lua state.
 * @return Number of values pushed (1: the current state).
 */
int l_org_latex_popup_visible(lua_State *L) {
    lua_pushboolean(L, lua_env_editor(L)->org_latex_popup_);
    return 1;
}

// mep.org_table_wrap_toggle()/mep.org_table_wrap_scan(): wrapped
// rendering of a table too wide for `:set textwidth` (<leader>otw) --
// see ed_org_table_wrap_visible/ed_org_table_wrap_scan. The scan rides the
// same per-frame org hook as mep.org_table_auto_align, since it is
// cursor-driven too (the table the cursor is in stays unwrapped).
/**
 * @brief Implements mep.org_table_wrap_toggle(): toggles wrapped rendering of over-wide org tables.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_org_table_wrap_toggle(lua_State *L) {
    lua_pushboolean(L, editor_org_table_wrap_toggle(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.org_table_wrap_scan([force]): rebuilds the wrapped display layout for over-wide org tables.
 * @param L Lua state (arg 1: optional boolean, re-plan even when only the cursor moved).
 * @return Number of values pushed (0).
 */
int l_org_table_wrap_scan(lua_State *L) {
    // An optional `force`: the edit hook passes true (the text changed
    // under every table), the per-frame cursor hook passes nothing and
    // lets the scan early-out when the cursor didn't cross a table.
    editor_org_table_wrap_scan(lua_env_editor(L), lua_toboolean(L, 1) != 0);
    return 0;
}

/**
 * @brief Implements mep.org_table_wrap_stale(): whether a table's inline maths rendered since its layout was planned.
 * @param L Lua state.
 * @return Number of values pushed (1: the flag).
 */
int l_org_table_wrap_stale(lua_State *L) {
    lua_pushboolean(L, editor_org_table_wrap_stale(lua_env_editor(L)));
    return 1;
}

// mep.md_toggle_checkbox()/mep.md_fold()/mep.md_table_align()/
// mep.md_table_insert_row()/mep.md_table_insert_col(): kBuiltinMarkdown's
// (builtin_lua.c) checkbox toggle, fold computation, and GFM table commands --
// see the matching ed_md_* functions (src/pure_c/editor_impl_7.c) for the
// ported logic. Bound directly under their original mep.* names since each
// is now fully self-contained in C, with no surrounding Lua glue left to keep.
/**
 * @brief Implements mep.md_toggle_checkbox(): toggles the Markdown checkbox on the current line.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_md_toggle_checkbox(lua_State *L) {
    editor_md_toggle_checkbox(lua_env_editor(L));
    return 0;
}
/**
 * @brief Implements mep.md_fold(): computes Markdown heading-based folds for the current buffer.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_md_fold(lua_State *L) {
    editor_md_compute_folds(lua_env_editor(L));
    return 0;
}
/**
 * @brief Implements mep.md_table_align(): reflows the GFM table under the cursor into aligned columns.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_md_table_align(lua_State *L) {
    editor_md_table_align(lua_env_editor(L));
    return 0;
}
/**
 * @brief Implements mep.md_table_insert_row(): inserts a new row into the GFM table under the cursor.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_md_table_insert_row(lua_State *L) {
    editor_md_table_insert_row(lua_env_editor(L));
    return 0;
}
/**
 * @brief Implements mep.md_table_insert_col(): inserts a new column into the GFM table under the cursor.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_md_table_insert_col(lua_State *L) {
    editor_md_table_insert_col(lua_env_editor(L));
    return 0;
}

// mep.md_conceal_scan(ns): the link/emphasis concealment scan itself
// (ed_md_conceal) -- kBuiltinMarkdown's mep.md_conceal keeps the
// namespace create/clear and the auto/filetype gating in Lua, calling
// this once those checks pass.
/**
 * @brief Implements mep.md_conceal_scan(ns): runs the link/emphasis concealment scan over the current buffer.
 * @param L Lua state; arg 1 is the namespace id.
 * @return Number of values pushed (0).
 */
int l_md_conceal_scan(lua_State *L) {
    const int ns = (int)luaL_checkinteger(L, 1);
    editor_md_conceal(lua_env_editor(L), ns);
    return 0;
}

/**
 * @brief Implements mep.md_conceal_moved(ns, from, to): patches the concealment for a cursor move between two rows.
 * @return Number of values pushed (1: false when the document must be scanned again instead).
 */
int l_md_conceal_moved(lua_State *L) {
    const int ns = (int)luaL_checkinteger(L, 1);
    const int from = (int)luaL_checkinteger(L, 2) - 1, to = (int)luaL_checkinteger(L, 3) - 1;
    lua_pushboolean(L, editor_md_conceal_moved(lua_env_editor(L), ns, from, to));
    return 1;
}

// mep.buf_set_image_row(row, path) -- row 1-indexed, matching mep.deco_add/
// mep.fold_create's own convention. Registers `path` (already resolved by
// the caller, mep.org_image_scan in kBuiltinOrgImages) as the current
// buffer's inline-image target for `row`.
/**
 * @brief Implements mep.buf_set_image_row(row, path): registers an inline-image target for a line of the current buffer.
 * @param L Lua state; arg 1 is the 1-indexed row, arg 2 the already-resolved image path.
 * @return Number of values pushed (0).
 */
int l_buf_set_image_row(lua_State *L) {
    const int row = (int)luaL_checkinteger(L, 1) - 1;
    const char *path = luaL_checkstring(L, 2);
    editor_org_set_image_row(lua_syntax_current_buffer(L), row, sv_from_cstr(path));
    return 0;
}

// mep.buf_clear_image_rows(): clears the current buffer's whole registry --
// mep.org_image_scan calls this before rescanning.
/**
 * @brief Implements mep.buf_clear_image_rows(): clears the current buffer's whole inline-image row registry.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_buf_clear_image_rows(lua_State *L) {
    editor_org_clear_image_rows(lua_syntax_current_buffer(L));
    return 0;
}

// mep.org_images_toggle() -> new visibility (bool). Bound to <leader>oti
// via kBuiltinOrgImages' own mep.leader_map call.
/**
 * @brief Implements mep.org_images_toggle(): toggles inline org image rendering on/off.
 * @param L Lua state.
 * @return Number of values pushed (1: the new visibility state).
 */
int l_org_images_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    ed->org_images_visible_ = !ed->org_images_visible_;
    lua_pushboolean(L, ed->org_images_visible_);
    return 1;
}

// mep.org_image_invalidate(path): forces the next render of `path` (an
// already-resolved absolute path, mep_org_resolve_path) to reload from
// disk unconditionally, instead of trusting the mtime-based cache
// GetOrLoadOrgInlineImageTexture otherwise uses. Called by
// mep.org_babel_execute (kBuiltinOrgBabel) right after a :file block
// finishes -- see InvalidateOrgInlineImageTexture's own comment (src/pure_c/main.c)
// for the race this closes.
/**
 * @brief Implements mep.org_image_invalidate(path): forces the next render of an inline org image to reload from disk, bypassing the mtime cache.
 * @param L Lua state; arg 1 is the already-resolved absolute image path.
 * @return Number of values pushed (0).
 */
int l_org_image_invalidate(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    editor_mepml_host_invalidate_image(sv_from_cstr(path));
    return 0;
}

// mep.buf_set_latex_row(row, path, slots, end_row) -- row/end_row
// 1-indexed, same convention as mep.buf_set_image_row. `path` is a
// rendered fragment's PNG (already produced by mep_org_latex_render,
// kBuiltinOrgLatex); `slots` is that fragment's own display height in
// line-heights; `end_row` is the last raw source row the fragment's own
// text spanned (== row for a single-line fragment) -- see
// Buffer::OrgLatexRender.
/**
 * @brief Implements mep.buf_set_latex_row(row, path, slots, end_row): registers a rendered LaTeX fragment for a source-line span of the current buffer.
 * @param L Lua state; arg 1 is the 1-indexed row, arg 2 the rendered fragment's PNG path, arg 3 the fragment's display height in line-heights, arg 4 the 1-indexed last raw source row the fragment spans.
 * @return Number of values pushed (0).
 */
int l_buf_set_latex_row(lua_State *L) {
    const int row = (int)luaL_checkinteger(L, 1) - 1;
    const char *path = luaL_checkstring(L, 2);
    const int slots = (int)luaL_checkinteger(L, 3);
    const int end_row = (int)luaL_checkinteger(L, 4) - 1;
    editor_org_set_latex_row(lua_syntax_current_buffer(L), row, sv_from_cstr(path), slots, end_row);
    return 0;
}

// mep.buf_clear_latex_rows(): clears the current buffer's whole registry --
// mep.org_latex_scan calls this before rescanning (and when the toggle
// turns off, since -- unlike images -- a populated entry here implies a
// 'latex'-provider Fold is also hiding real source text; see
// Buffer::org_latex_rows' own comment).
/**
 * @brief Implements mep.buf_clear_latex_rows(): clears the current buffer's whole rendered-LaTeX row registry.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_buf_clear_latex_rows(lua_State *L) {
    editor_org_clear_latex_rows(lua_syntax_current_buffer(L), lua_syntax_current_row(L));
    return 0;
}

// mep.org_latex_toggle() -> new visibility (bool). Bound to <leader>otl via
// kBuiltinOrgLatex's own mep.leader_map call.
/**
 * @brief Implements mep.org_latex_toggle(): toggles inline org LaTeX rendering on/off.
 * @param L Lua state.
 * @return Number of values pushed (1: the new visibility state).
 */
int l_org_latex_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    ed->org_latex_visible_ = !ed->org_latex_visible_;
    lua_pushboolean(L, ed->org_latex_visible_);
    return 1;
}

// mep.org_block_cards_toggle() -> new visibility (bool). Bound to
// <leader>otb via kBuiltinOrgImages' own mep.leader_map call. Unlike the
// two toggles above there's no scan to (re)run on the way in -- the
// renderer parses the blocks itself, per frame (ed_org_block_cards).
/**
 * @brief Implements mep.org_block_cards_toggle(): toggles org block-card rendering on/off.
 * @param L Lua state.
 * @return Number of values pushed (1: the new visibility state).
 */
int l_org_block_cards_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    ed->org_block_cards_visible_ = !ed->org_block_cards_visible_;
    lua_pushboolean(L, ed->org_block_cards_visible_);
    return 1;
}

// mep.org_block_cards_visible() -> bool.
/**
 * @brief Implements mep.org_block_cards_visible(): reports whether org block-card rendering is on.
 * @param L Lua state.
 * @return Number of values pushed (1: the current visibility state).
 */
int l_org_block_cards_visible(lua_State *L) {
    lua_pushboolean(L, lua_env_editor(L)->org_block_cards_visible_);
    return 1;
}

// mep.org_block_settings() -> opened (bool). <leader>os /
// `:MepOrgBlockSettings` -- opens the header-argument popup for the
// block the cursor is in, the same popup a card's gear button opens
// (ed_open_org_block_settings_at_cursor, which toasts and returns false
// when the cursor isn't in a block that has any).
/**
 * @brief Implements mep.org_block_settings(): opens the block settings popup at the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: whether the popup opened).
 */
int l_org_block_settings(lua_State *L) {
    lua_pushboolean(L, editor_org_block_settings_open(lua_env_editor(L)));
    return 1;
}

// mep.org_lsp_status_toggle() -> new visibility (bool). <leader>ots --
// whether a `#+begin_src` card carries the language-server status line
// along its bottom edge.
/**
 * @brief Implements mep.org_lsp_status_toggle(): toggles org src-block LSP status rendering on/off.
 * @param L Lua state.
 * @return Number of values pushed (1: the new visibility state).
 */
int l_org_lsp_status_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    // The flip alone is what stops the line being drawn (OrgLspStatusForRow
    // gates on it); mep.org_lsp_status_toggle_ui rescans right after.
    ed->org_lsp_status_visible_ = !ed->org_lsp_status_visible_;
    lua_pushboolean(L, ed->org_lsp_status_visible_);
    return 1;
}

// mep.org_lsp_status_visible() -> bool. Read by mep.org_lsp_status_scan
// itself, which clears the registry and returns while this is off rather
// than keeping a polyglot-state poll running for something nothing draws.
/**
 * @brief Implements mep.org_lsp_status_visible(): reports whether org src-block LSP status rendering is on.
 * @param L Lua state.
 * @return Number of values pushed (1: the current visibility state).
 */
int l_org_lsp_status_visible(lua_State *L) {
    lua_pushboolean(L, lua_env_editor(L)->org_lsp_status_visible_);
    return 1;
}

// One string field of the opts table at stack index 2, left on the stack: its
// value up to the first NUL, or "" when absent or not a string.
static const char *lsp_status_str_field(lua_State *L, const char *key) {
    lua_getfield(L, 2, key);
    return lua_isstring(L, -1) != 0 ? lua_tostring(L, -1) : "";
}

// One non-negative integer field of the opts table (0 when absent).
static int lsp_status_int_field(lua_State *L, const char *key) {
    lua_getfield(L, 2, key);
    const int out = lua_isnumber(L, -1) != 0 ? (int)lua_tointeger(L, -1) : 0;
    lua_pop(L, 1);
    return out < 0 ? 0 : out;
}

// mep.buf_set_org_lsp_status(row, opts) -- `row` is the block's
// 1-indexed `#+begin_src` line (the same 1-indexed convention every other
// mep.buf_* registration function uses); `opts` is
// {state=, lang=, server=, errors=, warnings=, hints=}, with `state` one
// of the names OrgLspStateFromName understands. Called once per block by
// mep.org_lsp_status_scan (kBuiltinOrgPolyglot).
/**
 * @brief Implements mep.buf_set_org_lsp_status(row, opts): registers one org src block's language-server status.
 * @param L Lua state; arg 1 is the 1-indexed `#+begin_src` row, arg 2 the status table.
 * @return Number of values pushed (0).
 */
int l_buf_set_org_lsp_status(lua_State *L) {
    const int row = (int)luaL_checkinteger(L, 1) - 1;
    luaL_checktype(L, 2, LUA_TTABLE);
    const char *state = lsp_status_str_field(L, "state");
    const char *lang = lsp_status_str_field(L, "lang");
    const char *server = lsp_status_str_field(L, "server");
    const int errors = lsp_status_int_field(L, "errors");
    const int warnings = lsp_status_int_field(L, "warnings");
    const int hints = lsp_status_int_field(L, "hints");
    OrgLspStatus st;
    org_lsp_status_init(&st);
    st.state = org_lsp_state_from_name(sv_from_cstr(state));
    str_set(&st.lang, sv_from_cstr(lang));
    str_set(&st.server, sv_from_cstr(server));
    st.errors = errors;
    st.warnings = warnings;
    st.hints = hints;
    editor_org_lsp_status_set(editor_cur_buffer(lua_env_editor(L)), row, &st);
    org_lsp_status_free(&st);
    lua_pop(L, 3);
    return 0;
}

// mep.buf_clear_org_lsp_status() -- mep.org_lsp_status_scan calls this
// before refilling, and instead of refilling while the toggle is off, so
// a block that stopped existing leaves nothing stale behind.
/**
 * @brief Implements mep.buf_clear_org_lsp_status(): clears the current buffer's org src-block LSP status registry.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_buf_clear_org_lsp_status(lua_State *L) {
    editor_org_lsp_status_clear(editor_cur_buffer(lua_env_editor(L)));
    return 0;
}

// mep.org_latex_visible() -> bool. Lua-side readable state (unlike
// OrgImagesVisible(), org_latex_scan itself needs to consult this -- see
// Buffer::org_latex_rows' own comment for why the two toggles' scan
// functions differ here).
/**
 * @brief Implements mep.org_latex_visible(): reports whether inline org LaTeX rendering is currently on.
 * @param L Lua state.
 * @return Number of values pushed (1: the current visibility state).
 */
int l_org_latex_visible(lua_State *L) {
    lua_pushboolean(L, lua_env_editor(L)->org_latex_visible_);
    return 1;
}

// mep.buf_add_latex_inline(row, col_start, col_end, path[, first_row,
// last_row[, variant, body]]) -- same 1-indexed/exclusive-col_end convention as
// mep.deco_add's opts table. Appends one inline-math span
// (Buffer::OrgLatexInlineSpan) for `row`; called once per match by
// mep_org_latex_register_inline (kBuiltinOrgLatex). first_row/last_row
// (1-indexed) are the whole fragment's rows, for one that wraps.
/**
 * @brief Implements mep.buf_add_latex_inline(row, col_start, col_end, path[, first_row, last_row]): appends one inline-math span for a line of the current buffer.
 * @param L Lua state; arg 1 is the 1-indexed row, arg 2 the 1-indexed start column, arg 3 the 1-indexed exclusive end column, arg 4 the rendered fragment's path, optional args 5/6 the fragment's first/last 1-indexed rows.
 * @return Number of values pushed (0).
 */
int l_buf_add_latex_inline(lua_State *L) {
    const int row = (int)luaL_checkinteger(L, 1) - 1;
    const int col_start = (int)luaL_checkinteger(L, 2) - 1;
    const int col_end = (int)luaL_checkinteger(L, 3) - 1;
    const char *path = luaL_checkstring(L, 4);
    const int first_row = (int)luaL_optinteger(L, 5, 0) - 1;
    const int last_row = (int)luaL_optinteger(L, 6, 0) - 1;
    // Optional 7/8: the render variant and the fragment's source, which
    // the span is recorded as the render of (ed_org_latex_scan_delta).
    size_t identity = 0;
    if (lua_isstring(L, 7) && lua_isstring(L, 8))
        identity = editor_org_latex_fragment_identity(sv_from_cstr(lua_tostring(L, 7)), sv_from_cstr(lua_tostring(L, 8)));
    editor_lua_add_latex_inline_span(lua_env_editor(L), row, col_start, col_end, sv_from_cstr(path), first_row, last_row,
                                     identity);
    return 0;
}

typedef struct InlineSpanRef {
    int row;
    const OrgLatexInlineSpan *span;
} InlineSpanRef;

static int inline_span_ref_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const InlineSpanRef *x = a, *y = b;
    if (x->row != y->row) return x->row < y->row ? -1 : 1;
    if (x->span->col_start != y->span->col_start) return x->span->col_start < y->span->col_start ? -1 : 1;
    return 0;
}

// mep.buf_latex_inline_list() -> the current buffer's inline-maths spans,
// {row=, col_start=, col_end=, path=, first_row=, last_row=} (1-indexed,
// col_end exclusive, as mep.buf_add_latex_inline takes them), by row then
// column: the read side of the registry, for checking what the
// incremental scan kept (tools/latex_scan_live_check.py).
/**
 * @brief Implements mep.buf_latex_inline_list(): lists the current buffer's registered inline-math spans.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of spans, ordered by row then column).
 */
int l_buf_latex_inline_list(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const IntMap *rows = &editor_buffer_core_at(ed, editor_current_buffer_id(ed))->org_latex_inline;
    ARRAY(InlineSpanRef) all = ARRAY_INIT;
    for (size_t i = 0; i < intmap_len(rows); i++) {
        const OrgLatexInlineRowEntry *entry = intmap_value_at(rows, i);
        for (size_t k = 0; k < entry->value.len; k++) {
            const InlineSpanRef ref = {entry->row, &entry->value.items[k]};
            array_push(&all, ref);
        }
    }
    // As std::sort ordered them (spans at one row and column stay in its order).
    sort_like_std(all.items, all.len, sizeof *all.items, inline_span_ref_cmp, NULL);
    lua_createtable(L, (int)all.len, 0);
    for (size_t i = 0; i < all.len; i++) {
        const OrgLatexInlineSpan *sp = all.items[i].span;
        const int row = all.items[i].row;
        lua_createtable(L, 0, 6);
        lua_pushinteger(L, row + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, sp->col_start + 1);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, sp->col_end + 1);
        lua_setfield(L, -2, "col_end");
        push_str(L, &sp->path);
        lua_setfield(L, -2, "path");
        lua_pushinteger(L, (sp->first_row < 0 ? row : sp->first_row) + 1);
        lua_setfield(L, -2, "first_row");
        lua_pushinteger(L, (sp->last_row < 0 ? row : sp->last_row) + 1);
        lua_setfield(L, -2, "last_row");
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }
    array_free(&all);
    return 1;
}

// mep.buf_clear_latex_inline(): clears the current buffer's whole inline-span
// registry -- mep.org_latex_scan calls this before rescanning (and when the
// toggle turns off; see Buffer::org_latex_inline's own comment for why that
// matters here even more than it does for buf_clear_latex_rows).
/**
 * @brief Implements mep.buf_clear_latex_inline(): clears the current buffer's whole inline-LaTeX span registry.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_buf_clear_latex_inline(lua_State *L) {
    editor_lua_clear_latex_inline_spans(lua_env_editor(L));
    return 0;
}

// mep.buf_set_latex_preview(first_row, last_row, col[, path | opts]) -- the
// math preview popup's fragment (Buffer::org_latex_preview), 1-indexed rows
// and column; without `path` the render already set is kept (the fragment
// moved, or its newest state is still compiling). `opts` = {path=,
// path_tex=, tex=}: the render, the source it came from, and the
// fragment's current source (the popup lays that out itself until a
// render of it lands).
/**
 * @brief Implements mep.buf_set_latex_preview(first_row, last_row, col[, path]): sets the current buffer's math preview popup fragment.
 * @param L Lua state; args 1/2 the fragment's 1-indexed first/last rows, arg 3 its 1-indexed column, optional arg 4 the rendered PNG path.
 * @return Number of values pushed (0).
 */
int l_buf_set_latex_preview(lua_State *L) {
    const int first_row = (int)luaL_checkinteger(L, 1) - 1;
    const int last_row = (int)luaL_checkinteger(L, 2) - 1;
    const int col = (int)luaL_checkinteger(L, 3) - 1;
    if (lua_istable(L, 4)) {
        // {path=, path_tex=, tex=}: each optional, absent ones kept. The
        // values stay on the stack until the call.
        const char *fields[3] = {"path", "path_tex", "tex"};
        StrView values[3];
        bool has[3];
        for (int i = 0; i < 3; i++) {
            lua_getfield(L, 4, fields[i]);
            has[i] = lua_isstring(L, -1) != 0;
            values[i] = has[i] ? sv_from_cstr(lua_tostring(L, -1)) : sv_make("", 0);
        }
        editor_org_set_latex_preview(lua_syntax_current_buffer(L), first_row, last_row, col, has[0] ? &values[0] : NULL,
                                     has[1] ? &values[1] : NULL, has[2] ? &values[2] : NULL);
        lua_pop(L, 3);
    } else if (lua_isstring(L, 4)) {
        const StrView path = sv_from_cstr(lua_tostring(L, 4));
        editor_org_set_latex_preview(lua_syntax_current_buffer(L), first_row, last_row, col, &path, NULL, NULL);
    } else {
        editor_org_set_latex_preview(lua_syntax_current_buffer(L), first_row, last_row, col, NULL, NULL, NULL);
    }
    return 0;
}

// mep.buf_clear_latex_preview(): the cursor is in no fragment any more.
/**
 * @brief Implements mep.buf_clear_latex_preview(): clears the current buffer's math preview popup fragment.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_buf_clear_latex_preview(lua_State *L) {
    editor_org_clear_latex_preview(lua_syntax_current_buffer(L));
    return 0;
}

// --- The Roam graph view ------------------------------------------------------

typedef struct RoamGraphBox {
    StrList ids, titles, paths;
    OrgIntArray hops, edges;
} RoamGraphBox;

static void roam_graph_box_free(void *payload) {
    RoamGraphBox *box = payload;
    strlist_free(&box->ids);
    strlist_free(&box->titles);
    strlist_free(&box->paths);
    array_free(&box->hops);
    array_free(&box->edges);
}

// A node's string field (up to its first NUL; "" when absent or not a string).
static void roam_node_str_field(lua_State *L, const char *key, StrList *out) {
    lua_getfield(L, -1, key);
    strlist_push_cstr(out, lua_isstring(L, -1) ? lua_tostring(L, -1) : "");
    lua_pop(L, 1);
}

static int roam_int_field(lua_State *L, const char *key) {
    lua_getfield(L, -1, key);
    const int out = lua_isnumber(L, -1) ? (int)lua_tointeger(L, -1) : 0;
    lua_pop(L, 1);
    return out;
}

// mep.roam_graph_open(title, nodes, edges, on_select): opens the Roam
// backlink-graph view (NVIM_PARITY_PLAN.md Phase 37's flagged "no fuzzy
// backlink-graph visualization" gap, closed -- see ed_open_roam_graph's
// own comment, and DrawRoamGraphOverlay (src/pure_c/), for the deterministic
// ring-layout scope decision this makes instead of a full force-directed
// simulation). `nodes` is an array of {id=, title=, path=, hop=} tables
// (exactly one node should have hop=0: the note the view is centered on);
// `edges` is an array of {a=, b=} 1-based indices into `nodes`, one per
// link between two nodes in the set. `on_select(path)` is called with the
// chosen node's `path` on Enter, or with no argument if the view is
// dismissed via Escape -- the same nil-on-cancel convention as
// mep.picker_open's on_select.
/**
 * @brief Implements mep.roam_graph_open(title, nodes, edges, on_select): opens the Roam backlink-graph overlay.
 * @param L Lua state; arg 1 title string, arg 2 array of {id=, title=, path=, hop=} node tables, arg 3 array of {a=, b=} 1-based edge index pairs, arg 4 on_select function called with the chosen node's path (or no argument on cancel).
 * @return Number of values pushed (0).
 */
int l_roam_graph_open(lua_State *L) {
    const char *title = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    luaL_checktype(L, 3, LUA_TTABLE);
    luaL_checktype(L, 4, LUA_TFUNCTION);

    // A field's __index may raise: the lists live in a box until the call.
    RoamGraphBox *box = lua_env_box_new(L, sizeof(RoamGraphBox), roam_graph_box_free);
    const lua_Integer n_nodes = (lua_Integer)lua_rawlen(L, 2);
    for (lua_Integer i = 1; i <= n_nodes; i++) {
        lua_rawgeti(L, 2, i);
        if (lua_istable(L, -1)) {
            roam_node_str_field(L, "id", &box->ids);
            roam_node_str_field(L, "title", &box->titles);
            roam_node_str_field(L, "path", &box->paths);
            array_push(&box->hops, roam_int_field(L, "hop"));
        } else {
            strlist_push_cstr(&box->ids, "");
            strlist_push_cstr(&box->titles, "");
            strlist_push_cstr(&box->paths, "");
            array_push(&box->hops, 0);
        }
        lua_pop(L, 1);
    }

    const lua_Integer n_edges = (lua_Integer)lua_rawlen(L, 3);
    for (lua_Integer i = 1; i <= n_edges; i++) {
        lua_rawgeti(L, 3, i);
        int a = 0, b = 0;
        if (lua_istable(L, -1)) {
            // Lua is 1-based; the graph's edge indices are 0-based.
            a = roam_int_field(L, "a") - 1;
            b = roam_int_field(L, "b") - 1;
        }
        array_push(&box->edges, a);
        array_push(&box->edges, b);
        lua_pop(L, 1);
    }

    lua_pushvalue(L, 4);
    const int on_select = luaL_ref(L, LUA_REGISTRYINDEX);
    editor_roam_graph_open(lua_env_editor(L), title, &box->ids, &box->titles, &box->paths, box->hops.items,
                           box->edges.items, box->edges.len / 2, on_select);
    lua_env_box_free(box);
    lua_pop(L, 1);
    return 0;
}

// --- Org commands over the current buffer -----------------------------------

static void push_headline_parse(lua_State *L, const OrgHeadlineParse *h) {
    if (!h->is_headline) {
        lua_pushnil(L);
        return;
    }
    lua_createtable(L, 0, 5);
    lua_pushinteger(L, h->level);
    lua_setfield(L, -2, "level");
    push_str_or_nil(L, h->has_todo, &h->todo);
    lua_setfield(L, -2, "todo");
    push_str_or_nil(L, h->has_priority, &h->priority);
    lua_setfield(L, -2, "priority");
    push_str(L, &h->title);
    lua_setfield(L, -2, "title");
    push_str_or_nil(L, h->has_tags, &h->tags);
    lua_setfield(L, -2, "tags");
}

// mep_org_parse_headline(line) -> {level=,todo=,priority=,title=,tags=}
// or nil: see ParseOrgHeadline (src/pure_c/editor_impl_1.c). Registered
// as a *bare global* (lua_register, not the mep.* table).
/**
 * @brief Implements the bare global mep_org_parse_headline(line): parses an org headline into its components.
 * @param L Lua state; arg 1 is the line text to parse.
 * @return Number of values pushed (1: a {level=,todo=,priority=,title=,tags=} table, or nil if the line isn't a headline).
 */
int l_org_parse_headline_global(lua_State *L) {
    const char *line = luaL_checkstring(L, 1);
    StrList kws = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    OrgHeadlineParse h;
    org_headline_parse_init(&h);
    editor_org_parse_headline(sv_from_cstr(line), k, kws.len, &h);
    free(k);
    strlist_free(&kws);
    push_headline_parse(L, &h);
    org_headline_parse_free(&h);
    return 1;
}

// mep_org_current_headline_row([row]) -> row or nil: see
// editor_org_current_headline_row. Bare global, same reason.
/**
 * @brief Implements the bare global mep_org_current_headline_row([row]): finds the nearest headline row at or above the given/current row.
 * @param L Lua state; optional arg 1 is the row to search from (defaults to 0, meaning the current cursor row).
 * @return Number of values pushed (1: the headline row number, or nil if none was found).
 */
int l_org_current_headline_row_global(lua_State *L) {
    int row = (int)luaL_optinteger(L, 1, 0);
    StrList kws = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    EditorState *ed = lua_env_editor(L);
    if (row <= 0) {
        int r = 0, c = 0;
        editor_lua_cursor(ed, &r, &c);
        row = r + 1;
    }
    const StrList *lines = current_lines(ed);
    StrView *v = lua_org_views(lines);
    const int r = editor_org_current_headline_row(v, lines->len, row, k, kws.len);
    free(v);
    free(k);
    strlist_free(&kws);
    if (r <= 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, r);
    }
    return 1;
}

// mep_org_subtree_end(row) -> row: see editor_org_subtree_end. Bare
// global, same reason.
/**
 * @brief Implements the bare global mep_org_subtree_end(row): finds the last row belonging to the subtree rooted at a headline row.
 * @param L Lua state; arg 1 is the headline row.
 * @return Number of values pushed (1: the subtree's last row number).
 */
int l_org_subtree_end_global(lua_State *L) {
    const int row = (int)luaL_checkinteger(L, 1);
    StrList kws = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    const StrList *lines = current_lines(lua_env_editor(L));
    StrView *v = lua_org_views(lines);
    const int end = editor_org_subtree_end(v, lines->len, row, k, kws.len);
    free(v);
    free(k);
    strlist_free(&kws);
    lua_pushinteger(L, end);
    return 1;
}

// mep.org_clock_in()/mep.org_clock_out(): see editor_org_clock_in/editor_org_clock_out.
/**
 * @brief Implements mep.org_clock_in(): starts an org clock entry at the current headline.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_clock_in(lua_State *L) {
    StrList kws = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    editor_org_clock_in(&host, k, kws.len);
    free(k);
    strlist_free(&kws);
    return 0;
}

/**
 * @brief Implements mep.org_clock_out(): stops the currently running org clock entry.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_clock_out(lua_State *L) {
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    editor_org_clock_out(&host);
    return 0;
}

// mep.org_clock_table_items() -> array of "indent+title  H:MM" strings:
// see editor_org_clock_table_items. kBuiltinOrgClock's own
// mep.org_clock_table() is a thin wrapper feeding this into
// mep.picker_open (which needs a Lua callback ref, so stays Lua glue).
/**
 * @brief Implements mep.org_clock_table_items(): builds the list of clocked-time entries for the buffer.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of "indent+title  H:MM" strings).
 */
int l_org_clock_table_items(lua_State *L) {
    StrList kws = STRLIST_INIT, items = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    const StrList *lines = current_lines(lua_env_editor(L));
    StrView *v = lua_org_views(lines);
    editor_org_clock_table_items(v, lines->len, k, kws.len, &items);
    free(v);
    free(k);
    strlist_free(&kws);
    lua_org_push_lines(L, &items);
    strlist_free(&items);
    return 1;
}

// mep.org_property_get(row, key) -> value or nil: see editor_org_property_get.
// row may be nil/0 ("use the nearest headline at/above the cursor").
/**
 * @brief Implements mep.org_property_get(row, key): reads an org property drawer value from a headline.
 * @param L Lua state; arg 1 is the headline row (0/nil for the nearest headline at/above the cursor), arg 2 is the property key.
 * @return Number of values pushed (1: the property value, or nil if not set).
 */
int l_org_property_get(lua_State *L) {
    int row = (int)luaL_optinteger(L, 1, 0);
    const char *key = luaL_checkstring(L, 2);
    StrList kws = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    EditorState *ed = lua_env_editor(L);
    const EditorOrgEditHost host = org_edit_host(ed);
    row = editor_org_headline_row_or_cursor(&host, row, k, kws.len);
    const StrList *lines = current_lines(ed);
    StrView *v = lua_org_views(lines);
    StrView value;
    if (editor_org_property_get(v, lines->len, row, sv_from_cstr(key), k, kws.len, &value)) {
        push_sv(L, value);
    } else {
        lua_pushnil(L);
    }
    free(v);
    free(k);
    strlist_free(&kws);
    return 1;
}

// mep.org_property_set(row, key, value): see editor_org_property_set.
/**
 * @brief Implements mep.org_property_set(row, key, value): writes an org property drawer value on a headline.
 * @param L Lua state; arg 1 is the headline row (0/nil for the nearest headline), arg 2 is the property key, arg 3 is the value to set.
 * @return Number of values pushed (0).
 */
int l_org_property_set(lua_State *L) {
    const int row = (int)luaL_optinteger(L, 1, 0);
    const char *key = luaL_checkstring(L, 2);
    const char *value = luaL_checkstring(L, 3);
    StrList kws = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    editor_org_property_set(&host, row, sv_from_cstr(key), sv_from_cstr(value), k, kws.len);
    free(k);
    strlist_free(&kws);
    return 0;
}

// mep.org_property_remove(row, key): see editor_org_property_remove.
/**
 * @brief Implements mep.org_property_remove(row, key): removes a property from a headline's property drawer.
 * @param L Lua state; arg 1 is the headline row (0/nil for the nearest headline), arg 2 is the property key to remove.
 * @return Number of values pushed (0).
 */
int l_org_property_remove(lua_State *L) {
    const int row = (int)luaL_optinteger(L, 1, 0);
    const char *key = luaL_checkstring(L, 2);
    StrList kws = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    editor_org_property_remove(&host, row, sv_from_cstr(key), k, kws.len);
    free(k);
    strlist_free(&kws);
    return 0;
}

// mep.org_drill_grade(row, quality): see editor_org_drill_grade.
/**
 * @brief Implements mep.org_drill_grade(row, quality): records a spaced-repetition drill grade against a headline.
 * @param L Lua state; arg 1 is the headline row, arg 2 is the recall quality score.
 * @return Number of values pushed (0).
 */
int l_org_drill_grade(lua_State *L) {
    const int row = (int)luaL_checkinteger(L, 1);
    const int quality = (int)luaL_checkinteger(L, 2);
    StrList kws = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    editor_org_drill_grade(&host, row, quality, k, kws.len);
    free(k);
    strlist_free(&kws);
    return 0;
}

// mep.org_agenda_expand_glob(pattern) -> array of paths: see
// editor_org_agenda_expand_glob.
/**
 * @brief Implements mep.org_agenda_expand_glob(pattern): expands a glob pattern into matching agenda file paths.
 * @param L Lua state; arg 1 is the glob pattern.
 * @return Number of values pushed (1: the array of matching file paths).
 */
int l_org_agenda_expand_glob(lua_State *L) {
    const char *pattern = luaL_checkstring(L, 1);
    StrList results = STRLIST_INIT;
    editor_org_agenda_expand_glob(sv_from_cstr(pattern), list_directory, lua_env_editor(L), &results);
    lua_org_push_lines(L, &results);
    strlist_free(&results);
    return 1;
}

// mep.org_agenda_scan_lines(lines, path) -> array of
// {file=,line=,todo=,title=,tags=,priority=,scheduled=,deadline=}: see
// editor_org_agenda_scan_lines.
/**
 * @brief Implements mep.org_agenda_scan_lines(lines, path): scans a set of lines for org agenda entries (headlines with TODO/scheduling info).
 * @param L Lua state; arg 1 is a Lua array of line strings, arg 2 is the source file path to attach to each entry.
 * @return Number of values pushed (1: the array of {file=,line=,todo=,title=,tags=,priority=,scheduled=,deadline=} tables).
 */
int l_org_agenda_scan_lines(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const char *path = luaL_checkstring(L, 2);
    lua_org_check_string_array(L, 1);
    StrList store = STRLIST_INIT, kws = STRLIST_INIT;
    lua_org_read_string_array(L, 1, &store);
    StrView *lines = lua_org_views(&store);
    StrView *k = todo_keywords(L, &kws);
    EditorOrgAgendaEntryArray entries = ARRAY_INIT;
    editor_org_agenda_scan_lines(lines, store.len, k, kws.len, &entries);
    lua_createtable(L, (int)entries.len, 0);
    for (size_t i = 0; i < entries.len; i++) {
        const EditorOrgAgendaEntry *e = &entries.items[i];
        lua_createtable(L, 0, 8);
        lua_pushstring(L, path);
        lua_setfield(L, -2, "file");
        lua_pushinteger(L, e->line);
        lua_setfield(L, -2, "line");
        push_str_or_nil(L, e->h.has_todo, &e->h.todo);
        lua_setfield(L, -2, "todo");
        push_str(L, &e->h.title);
        lua_setfield(L, -2, "title");
        push_str_or_nil(L, e->h.has_tags, &e->h.tags);
        lua_setfield(L, -2, "tags");
        push_str_or_nil(L, e->h.has_priority, &e->h.priority);
        lua_setfield(L, -2, "priority");
        if (e->has_scheduled) {
            push_sv(L, e->scheduled);
        } else {
            lua_pushnil(L);
        }
        lua_setfield(L, -2, "scheduled");
        if (e->has_deadline) {
            push_sv(L, e->deadline);
        } else {
            lua_pushnil(L);
        }
        lua_setfield(L, -2, "deadline");
        lua_rawseti(L, -2, (int)(i + 1));
    }
    editor_org_agenda_entries_free(&entries);
    free(k);
    free(lines);
    strlist_free(&kws);
    strlist_free(&store);
    return 1;
}

// mep.org_capture_expand_template(tmpl) -> expanded string: see
// editor_org_expand_capture_template. (kBuiltinOrgCapture's own
// mep_org_expand_template port -- named differently to avoid colliding
// with kBuiltinOrg's unrelated mep.org_expand_template, the "<s Tab"
// easy-templates command.)
/**
 * @brief Implements mep.org_capture_expand_template(tmpl): expands %-escapes in an org capture template string.
 * @param L Lua state; arg 1 is the template string.
 * @return Number of values pushed (1: the expanded string).
 */
int l_org_expand_capture_template(lua_State *L) {
    const char *tmpl = luaL_checkstring(L, 1);
    EditorState *ed = lua_env_editor(L);
    Str filename = STR_INIT, expanded = STR_INIT;
    editor_buffer_filename(ed, editor_current_buffer_id(ed), &filename);
    editor_org_expand_capture_template(sv_from_cstr(tmpl), str_view(&filename), &expanded);
    str_free(&filename);
    push_str(L, &expanded);
    str_free(&expanded);
    return 1;
}

// mep.org_refile_move(target_row) -> new cursor row or nil: see
// editor_org_refile_move.
/**
 * @brief Implements mep.org_refile_move(target_row): moves the current subtree under a target headline.
 * @param L Lua state; arg 1 is the row of the destination headline.
 * @return Number of values pushed (1: the new cursor row, or nil if the move failed).
 */
int l_org_refile_move(lua_State *L) {
    const int target_row = (int)luaL_checkinteger(L, 1);
    StrList kws = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    const int dest = editor_org_refile_move(&host, target_row, k, kws.len);
    free(k);
    strlist_free(&kws);
    if (dest <= 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, dest);
    }
    return 1;
}

// mep.org_literal_spans() -> {{row=,col_start=,col_end=}, ...}: the
// current buffer's literal (non-prose) spans -- see OrgLiteralSpans
// (org_doc.h) for what counts as one. Empty for a buffer that is not an
// org file, so a caller needs no filetype test of its own.
// An optional set of rows ({[row]=true, ...}, 1-based) limits the answer
// to those rows: the spell checker asks only about rows with a misspelling,
// and a table per literal span of a large document was most of its pass.
/**
 * @brief Implements mep.org_literal_spans([rows]): the current buffer's literal (non-prose) spans.
 * @param L Lua state; optional arg 1 a set of 1-based rows to limit the answer to.
 * @return Number of values pushed (1: an array of {row=,col_start=,col_end=} tables).
 */
int l_org_literal_spans(lua_State *L) {
    const bool filtered = lua_istable(L, 1);
    OrgLiteralSpanArray spans = ARRAY_INIT;
    editor_org_buffer_literal_spans(lua_env_editor(L), &spans);
    lua_createtable(L, filtered ? 0 : (int)spans.len, 0);
    int out = 0;
    for (size_t i = 0; i < spans.len; i++) {
        if (filtered) {
            lua_rawgeti(L, 1, spans.items[i].row);
            const bool wanted = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            if (!wanted) continue;
        }
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, spans.items[i].row);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, spans.items[i].col_start);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, spans.items[i].col_end);
        lua_setfield(L, -2, "col_end");
        lua_rawseti(L, -2, ++out);
    }
    array_free(&spans);
    return 1;
}

// mep.org_latex_scan_fragments() -> {blocks = {{start_row=,end_row=,
// body=}, ...}, inlines = {{body=, parts={{row=,col_start=,col_end=},
// ...}}, ...}}: see OrgLatexScan (org_doc.h). An inline fragment carries
// one `parts` entry per row it touches -- nearly always exactly one, more
// only when the fragment crosses a line break -- rather than being one
// flat span, because all of its parts share a single render: the first
// part is where that render is drawn and the rest have to be concealed,
// which the caller can only get right if it knows they belong together.
/**
 * @brief Implements mep.org_latex_scan_fragments(): scans the buffer for LaTeX fragments (block and inline).
 * @param L Lua state.
 * @return Number of values pushed (1: a {blocks={{start_row=,end_row=,body=},...}, inlines={{body=,parts={{row=,col_start=,col_end=},...}},...}} table).
 */
static void push_latex_fragments(lua_State *L, const OrgDocLatexFragments *result) {
    lua_createtable(L, 0, 2);
    lua_createtable(L, (int)result->blocks.len, 0);
    for (size_t i = 0; i < result->blocks.len; i++) {
        const OrgDocLatexBlock *b = &result->blocks.items[i];
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, b->start_row);
        lua_setfield(L, -2, "start_row");
        lua_pushinteger(L, b->end_row);
        lua_setfield(L, -2, "end_row");
        push_str(L, &b->body);
        lua_setfield(L, -2, "body");
        lua_rawseti(L, -2, (int)(i + 1));
    }
    lua_setfield(L, -2, "blocks");
    lua_createtable(L, (int)result->inlines.len, 0);
    for (size_t i = 0; i < result->inlines.len; i++) {
        const OrgDocLatexInline *s = &result->inlines.items[i];
        lua_createtable(L, 0, 2);
        push_str(L, &s->body);
        lua_setfield(L, -2, "body");
        lua_createtable(L, (int)s->parts.len, 0);
        for (size_t k = 0; k < s->parts.len; k++) {
            const OrgLatexInlinePart *part = &s->parts.items[k];
            lua_createtable(L, 0, 3);
            lua_pushinteger(L, part->row);
            lua_setfield(L, -2, "row");
            lua_pushinteger(L, part->col_start);
            lua_setfield(L, -2, "col_start");
            lua_pushinteger(L, part->col_end);
            lua_setfield(L, -2, "col_end");
            lua_rawseti(L, -2, (int)(k + 1));
        }
        lua_setfield(L, -2, "parts");
        lua_rawseti(L, -2, (int)(i + 1));
    }
    lua_setfield(L, -2, "inlines");
}

int l_org_latex_scan_fragments(lua_State *L) {
    OrgDocLatexFragments f = {ARRAY_INIT, ARRAY_INIT};
    editor_org_latex_fragments(lua_env_editor(L), false, 0, sv_make("", 0), &f);
    push_latex_fragments(L, &f);
    org_latex_fragments_free(&f);
    return 1;
}

// mep.org_latex_scan_delta(cursor_row|nil, variant) -> the same shape as
// mep.org_latex_scan_fragments, less every inline fragment whose render is
// still registered where it is (ed_org_latex_scan_delta, which drops
// every span that is not). `variant` is the render's size and backend.
/**
 * @brief Implements mep.org_latex_scan_delta(cursor_row, variant): the fragment scan, keeping the inline renders that are still right.
 * @param L Lua state; arg 1 the 1-indexed row showing its source (nil for none), arg 2 the render variant string.
 * @return Number of values pushed (1: {blocks=, inlines=}).
 */
int l_org_latex_scan_delta(lua_State *L) {
    const int cursor_row = lua_isinteger(L, 1) ? (int)lua_tointeger(L, 1) - 1 : -1;
    const char *variant = luaL_optstring(L, 2, "");
    OrgDocLatexFragments f = {ARRAY_INIT, ARRAY_INIT};
    editor_org_latex_fragments(lua_env_editor(L), true, cursor_row, sv_from_cstr(variant), &f);
    push_latex_fragments(L, &f);
    org_latex_fragments_free(&f);
    return 1;
}

// Native reference-manager I/O. The manager owns the storage format and
// passes the snapshot it read so a stale edit cannot replace a newer one.
/**
 * @brief Implements mep.ref_data_dir(): returns mep's native user data directory.
 */
int l_ref_data_dir(lua_State *L) {
    Str dir = persist_data_dir();
    lua_pushstring(L, str_cstr(&dir));
    str_free(&dir);
    return 1;
}

/**
 * @brief Implements mep.ref_can_insert(): checks whether the current buffer accepts citation text.
 */
int l_ref_can_insert(lua_State *L) {
    lua_pushboolean(L, editor_can_insert_at_text_cursor(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.ref_open_file(path): opens a file in a document pane on the right.
 */
int l_ref_open_file(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    editor_open_file_to_right(lua_env_editor(L), path, (int)luaL_optinteger(L, 2, -1));
    return 0;
}

// --- Bibliography and Roam ----------------------------------------------------

// mep.org_bib_parse_files({text1, text2, ...}, first_crossref?) -> array of
// {type=, key=, file_index=, fields={name=value,...}} in source order.
/**
 * @brief Implements mep.org_bib_parse_files({text1, text2, ...}): parses BibTeX-style file contents into bibliography entries.
 * @param L Lua state; arg 1 is a Lua array of file-content strings.
 * @return Number of values pushed (1: the array of {type=,key=,fields={name=value,...}} tables).
 */
int l_org_bib_parse_files(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    StrList store = STRLIST_INIT;
    lua_org_read_string_array(L, 1, &store);
    StrView *texts = lua_org_views(&store);
    EditorOrgBibEntryArray entries = ARRAY_INIT;
    editor_org_bib_parse_files(texts, store.len, lua_toboolean(L, 2), &entries);
    free(texts);
    strlist_free(&store);
    lua_createtable(L, (int)entries.len, 0);
    for (size_t i = 0; i < entries.len; i++) {
        const EditorOrgBibEntry *e = &entries.items[i];
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, (lua_Integer)(e->file_index + 1));
        lua_setfield(L, -2, "file_index");
        push_str(L, &e->type);
        lua_setfield(L, -2, "type");
        push_str(L, &e->key);
        lua_setfield(L, -2, "key");
        lua_org_push_sorted_map(L, &e->field_names, &e->field_values);
        lua_setfield(L, -2, "fields");
        lua_rawseti(L, -2, (int)(i + 1));
    }
    editor_org_bib_entries_free(&entries);
    return 1;
}

// mep_org_bib_cite_at_cursor() -> array of citation keys under the
// cursor, or an empty table if none: see editor_org_bib_cite_at_cursor.
// Bare global, same reason as the Org-0/mep_lsp_*/mep_org_resolve_path
// primitives.
/**
 * @brief Implements the bare global mep_org_bib_cite_at_cursor(): finds citation keys at the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of citation keys under the cursor, empty if none).
 */
int l_org_bib_cite_at_cursor_global(lua_State *L) {
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    StrList keys = STRLIST_INIT;
    editor_org_bib_cite_at_cursor(&host, &keys);
    lua_org_push_lines(L, &keys);
    strlist_free(&keys);
    return 1;
}

// mep.org_roam_files_in({dir1, dir2, ...}) -> array of paths: see
// editor_org_roam_files_in.
/**
 * @brief Implements mep.org_roam_files_in({dir1, dir2, ...}): lists org-roam note files under the given directories.
 * @param L Lua state; arg 1 is a Lua array of directory paths.
 * @return Number of values pushed (1: the array of file paths).
 */
int l_org_roam_files_in(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    StrList store = STRLIST_INIT, files = STRLIST_INIT;
    lua_org_read_string_array(L, 1, &store);
    StrView *dirs = lua_org_views(&store);
    editor_org_roam_files_in(dirs, store.len, list_directory, lua_env_editor(L), &files);
    free(dirs);
    strlist_free(&store);
    lua_org_push_lines(L, &files);
    strlist_free(&files);
    return 1;
}

// mep.org_roam_title_of({line1, line2, ...}) -> title string or nil:
// see editor_org_roam_title_of.
/**
 * @brief Implements mep.org_roam_title_of({line1, line2, ...}): extracts an org-roam note's title from its file lines.
 * @param L Lua state; arg 1 is a Lua array of the file's lines.
 * @return Number of values pushed (1: the title string, or nil if none was found).
 */
int l_org_roam_title_of(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    StrList store = STRLIST_INIT, kws = STRLIST_INIT;
    lua_org_read_string_array(L, 1, &store);
    StrView *lines = lua_org_views(&store);
    StrView *k = todo_keywords(L, &kws);
    StrView title;
    if (editor_org_roam_title_of(lines, store.len, k, kws.len, &title)) {
        push_sv(L, title);
    } else {
        lua_pushnil(L);
    }
    free(k);
    free(lines);
    strlist_free(&kws);
    strlist_free(&store);
    return 1;
}

// mep.org_roam_ensure_id() -> id string: see editor_org_roam_ensure_id.
/**
 * @brief Implements mep.org_roam_ensure_id(): ensures the current org-roam note has an :ID:, generating one if missing.
 * @param L Lua state.
 * @return Number of values pushed (1: the note's ID string).
 */
int l_org_roam_ensure_id(lua_State *L) {
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    Str id = STR_INIT;
    editor_org_roam_ensure_id(&host, &id);
    push_str(L, &id);
    str_free(&id);
    return 1;
}

// mep.org_roam_find_backlink_lines({line1, ...}, target_id) -> array of
// 1-indexed line numbers: see editor_org_roam_find_backlink_lines.
/**
 * @brief Implements mep.org_roam_find_backlink_lines({line1, ...}, target_id): finds lines linking to a given org-roam ID.
 * @param L Lua state; arg 1 is a Lua array of the file's lines, arg 2 is the target note's ID.
 * @return Number of values pushed (1: the array of 1-indexed line numbers containing a link to target_id).
 */
int l_org_roam_find_backlink_lines(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    const char *target_id = luaL_checkstring(L, 2);
    StrList store = STRLIST_INIT;
    lua_org_read_string_array(L, 1, &store);
    StrView *lines = lua_org_views(&store);
    OrgIntArray result = ARRAY_INIT;
    editor_org_roam_find_backlink_lines(lines, store.len, sv_from_cstr(target_id), &result);
    free(lines);
    strlist_free(&store);
    lua_createtable(L, (int)result.len, 0);
    for (size_t i = 0; i < result.len; i++) {
        lua_pushinteger(L, result.items[i]);
        lua_rawseti(L, -2, (int)(i + 1));
    }
    array_free(&result);
    return 1;
}

// mep.org_roam_parse_file_index({line1, ...}) -> {has_id=,id=,title=,
// links={...}} or {has_id=false} if the file has no :ID:: see
// editor_org_roam_parse_file_index.
/**
 * @brief Implements mep.org_roam_parse_file_index({line1, ...}): extracts an org-roam file's ID, title, and outgoing links for index-building.
 * @param L Lua state; arg 1 is a Lua array of the file's lines.
 * @return Number of values pushed (1: a {has_id=,id=,title=,links={...}} table, or {has_id=false} if the file has no :ID:).
 */
int l_org_roam_parse_file_index(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    StrList store = STRLIST_INIT, kws = STRLIST_INIT;
    lua_org_read_string_array(L, 1, &store);
    StrView *lines = lua_org_views(&store);
    StrView *k = todo_keywords(L, &kws);
    EditorOrgRoamIndex idx = {false, false, {NULL, 0}, {NULL, 0}, STRLIST_INIT};
    editor_org_roam_parse_file_index(lines, store.len, k, kws.len, &idx);
    lua_createtable(L, 0, 4);
    lua_pushboolean(L, idx.has_id);
    lua_setfield(L, -2, "has_id");
    if (idx.has_id) {
        push_sv(L, idx.id);
        lua_setfield(L, -2, "id");
        if (idx.has_title) {
            push_sv(L, idx.title);
        } else {
            lua_pushnil(L);
        }
        lua_setfield(L, -2, "title");
        lua_org_push_lines(L, &idx.links);
        lua_setfield(L, -2, "links");
    }
    strlist_free(&idx.links);
    free(k);
    free(lines);
    strlist_free(&kws);
    strlist_free(&store);
    return 1;
}

// mep.org_table_align(): see editor_org_table_align.
/**
 * @brief Implements mep.org_table_align(): reformats the org table under the cursor to align its columns.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_table_align(lua_State *L) {
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    editor_org_table_align(&host);
    return 0;
}

// mep.org_link_at_cursor() -> target, desc (desc nil if none), or nil:
// see editor_org_link_at_cursor.
/**
 * @brief Implements mep.org_link_at_cursor(): reads the org link under the cursor, if any.
 * @param L Lua state.
 * @return Number of values pushed (1 or 2: the link target and, if present, its description; or 1 nil if no link is under the cursor).
 */
int l_org_link_at_cursor(lua_State *L) {
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    EditorOrgLinkAt at;
    editor_org_link_at_cursor(&host, &at);
    if (!at.found) {
        lua_pushnil(L);
        return 1;
    }
    push_sv(L, at.target);
    if (at.has_desc) {
        push_sv(L, at.desc);
    } else {
        lua_pushnil(L);
    }
    return 2;
}

// mep.org_timestamp_insert(active): see editor_org_timestamp_insert.
/**
 * @brief Implements mep.org_timestamp_insert(active): inserts an org timestamp at the cursor.
 * @param L Lua state; arg 1 is a boolean, true for an active (<...>) timestamp, false for inactive ([...]).
 * @return Number of values pushed (0).
 */
int l_org_timestamp_insert(lua_State *L) {
    const bool active = lua_toboolean(L, 1);
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    editor_org_timestamp_insert(&host, active);
    return 0;
}

// mep.org_timestamp_shift(delta_days): see editor_org_timestamp_shift.
/**
 * @brief Implements mep.org_timestamp_shift(delta_days): shifts the org timestamp under/near the cursor by a number of days.
 * @param L Lua state; arg 1 is the number of days to shift by (may be negative).
 * @return Number of values pushed (0).
 */
int l_org_timestamp_shift(lua_State *L) {
    const int delta_days = (int)luaL_checkinteger(L, 1);
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    editor_org_timestamp_shift(&host, delta_days);
    return 0;
}

// mep.org_timestamp_at(line, col) -> {col_start=,col_end=,body=,
// active=} or nil: see editor_org_timestamp_at. Exposed so the still-Lua
// mep.org_timestamp_set_repeater can keep calling it.
/**
 * @brief Implements mep.org_timestamp_at(line, col): finds an org timestamp overlapping a given column in a line.
 * @param L Lua state; arg 1 is the line text, arg 2 is the column to check.
 * @return Number of values pushed (1: a {col_start=,col_end=,body=,active=} table, or nil if no timestamp is at that column).
 */
int l_org_timestamp_at(lua_State *L) {
    const char *line = luaL_checkstring(L, 1);
    const int col = (int)luaL_checkinteger(L, 2);
    EditorOrgTimestampAt m;
    editor_org_timestamp_at(sv_from_cstr(line), col, &m);
    if (!m.found) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, m.col_start);
    lua_setfield(L, -2, "col_start");
    lua_pushinteger(L, m.col_end);
    lua_setfield(L, -2, "col_end");
    push_sv(L, m.body);
    lua_setfield(L, -2, "body");
    lua_pushboolean(L, m.active);
    lua_setfield(L, -2, "active");
    return 1;
}

// mep.org_footnote_jump(): see editor_org_footnote_jump.
/**
 * @brief Implements mep.org_footnote_jump(): jumps between an org footnote reference and its definition.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_footnote_jump(lua_State *L) {
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    editor_org_footnote_jump(&host);
    return 0;
}

// mep.org_set_planning(kind): see editor_org_set_planning.
/**
 * @brief Implements mep.org_set_planning(kind): sets/updates a SCHEDULED or DEADLINE planning line on the current headline.
 * @param L Lua state; arg 1 is the planning kind ("SCHEDULED" or "DEADLINE").
 * @return Number of values pushed (0).
 */
int l_org_set_planning(lua_State *L) {
    const char *kind = luaL_checkstring(L, 1);
    StrList kws = STRLIST_INIT;
    StrView *k = todo_keywords(L, &kws);
    const EditorOrgEditHost host = org_edit_host(lua_env_editor(L));
    editor_org_set_planning(&host, sv_from_cstr(kind), k, kws.len);
    free(k);
    strlist_free(&kws);
    return 0;
}

// Pushes a src block as the table shape the original Lua mep_org_src_block_at built.
static void push_src_block(lua_State *L, const EditorOrgSrcBlock *blk) {
    lua_createtable(L, 0, 10);
    lua_pushinteger(L, blk->start_row);
    lua_setfield(L, -2, "start_row");
    lua_pushinteger(L, blk->end_row);
    lua_setfield(L, -2, "end_row");
    push_str_or_nil(L, blk->has_lang, &blk->lang);
    lua_setfield(L, -2, "lang");
    lua_org_push_sorted_map(L, &blk->var_names, &blk->var_values);
    lua_setfield(L, -2, "vars");
    push_str_or_nil(L, blk->has_tangle, &blk->tangle);
    lua_setfield(L, -2, "tangle");
    push_str_or_nil(L, blk->has_cache, &blk->cache);
    lua_setfield(L, -2, "cache");
    push_str_or_nil(L, blk->has_file, &blk->file);
    lua_setfield(L, -2, "file");
    lua_org_push_set(L, &blk->results_modes);
    lua_setfield(L, -2, "results_modes");
    push_str(L, &blk->args_str);
    lua_setfield(L, -2, "args_str");
    push_str(L, &blk->own_args_str);
    lua_setfield(L, -2, "own_args_str");
    push_str(L, &blk->begin_line);
    lua_setfield(L, -2, "begin_line");
    push_str(L, &blk->name);
    lua_setfield(L, -2, "name");
    push_str(L, &blk->body);
    lua_setfield(L, -2, "body");
}

// mep_org_src_block_at(row) -> {start_row=,end_row=,lang=,vars=,
// tangle=,cache=,file=,results_modes=,args_str=,body=} or nil: see
// ed_org_src_block_at. Bare global, same reason as the Org-0/
// mep_lsp_*/mep_org_resolve_path/mep_org_bib_cite_at_cursor primitives
// -- kBuiltinOrgPolyglot shares this exact name.
/**
 * @brief Implements the bare global mep_org_src_block_at(row): finds the babel source block containing a given row.
 * @param L Lua state; arg 1 is the row to check.
 * @return Number of values pushed (1: the source block table, or nil if row isn't inside one).
 */
int l_org_src_block_at_global(lua_State *L) {
    const int row = (int)luaL_checkinteger(L, 1);
    const StrList *lines = current_lines(lua_env_editor(L));
    StrView *v = lua_org_views(lines);
    EditorOrgSrcBlock blk;
    editor_org_src_block_init(&blk);
    editor_org_src_block_at(v, lines->len, row, &blk);
    free(v);
    if (!blk.found) {
        lua_pushnil(L);
    } else {
        push_src_block(L, &blk);
    }
    editor_org_src_block_free(&blk);
    return 1;
}

static bool strlist_same(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++)
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    return true;
}

/**
 * @brief Implements the bare global mep_org_src_blocks_all(): mep_org_src_block_at of every #+begin_src row, in order.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of source block tables).
 */
int l_org_src_blocks_all_global(lua_State *L) {
    // Several callers ask after each edit: the answer is kept until the text
    // changes. (They read the table and leave it as it is.)
    static StrList seen;
    static const char kept_key = 0;
    const StrList *lines = current_lines(lua_env_editor(L));
    if (strlist_same(&seen, lines) && lua_rawgetp(L, LUA_REGISTRYINDEX, &kept_key) == LUA_TTABLE) return 1;
    strlist_free(&seen);
    for (size_t i = 0; i < lines->len; i++) strlist_push(&seen, str_view(&lines->items[i]));
    StrView *v = lua_org_views(lines);
    OrgRowList properties = {0};
    editor_org_property_rows(v, lines->len, &properties);
    EditorOrgSrcBlock blk;
    editor_org_src_block_init(&blk);
    lua_newtable(L);
    lua_Integer found = 0;
    for (size_t i = 0; i < lines->len; i++) {
        if (!editor_org_is_src_block_open(v[i])) continue;
        editor_org_src_block_at_with(v, lines->len, (int)i + 1, &properties, &blk);
        if (!blk.found) continue;
        push_src_block(L, &blk);
        lua_rawseti(L, -2, ++found);
    }
    editor_org_src_block_free(&blk);
    free(properties.items);
    free(v);
    lua_pushvalue(L, -1);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &kept_key);
    return 1;
}

// mep_org_resolve_path(path) -> resolved path: see ed_org_resolve_path.
// Bare global, same reason as the Org-0/mep_lsp_* primitives.
/**
 * @brief Implements the bare global mep_org_resolve_path(path): resolves an org file/link path relative to the current buffer.
 * @param L Lua state; arg 1 is the path to resolve.
 * @return Number of values pushed (1: the resolved path string).
 */
int l_org_resolve_path_global(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    Str resolved = STR_INIT;
    editor_org_resolve_path_current(lua_env_editor(L), sv_from_cstr(path), &resolved);
    push_str(L, &resolved);
    str_free(&resolved);
    return 1;
}

// mep_org_doc_dir() -> the current document's own directory: see
// ed_org_document_dir. Bare global, same reason as
// mep_org_resolve_path -- kBuiltinOrgBabel/kBuiltinOrgExport/
// kBuiltinOrgBib are separate DoString chunks that each need it.
/**
 * @brief Implements the bare global mep_org_doc_dir(): the absolute directory of the current buffer's file.
 * @param L Lua state.
 * @return Number of values pushed (1: the directory string).
 */
int l_org_doc_dir_global(lua_State *L) {
    Str dir = STR_INIT;
    editor_org_doc_dir_current(lua_env_editor(L), &dir);
    push_str(L, &dir);
    str_free(&dir);
    return 1;
}

// mep_org_doc_base() -> the current document's extension-less absolute
// path: see ed_org_document_base. Bare global, same reason as
// mep_org_doc_dir.
/**
 * @brief Implements the bare global mep_org_doc_base(): the current document's absolute path with ".org" stripped.
 * @param L Lua state.
 * @return Number of values pushed (1: the base path string).
 */
int l_org_doc_base_global(lua_State *L) {
    Str base = STR_INIT;
    editor_org_doc_base_current(lua_env_editor(L), &base);
    push_str(L, &base);
    str_free(&base);
    return 1;
}

// mep.org_image_scan(): see ed_org_image_scan.
/**
 * @brief Implements mep.org_image_scan(): scans the current org buffer for image links to render inline.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_image_scan(lua_State *L) {
    editor_org_image_scan_current(lua_env_editor(L));
    return 0;
}
