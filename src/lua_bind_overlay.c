// mep.float_* and mep.hover_* -- the floating pane, the preview float and
// the hover popup (editor_overlay.c; the rest of the editor through
// editor_bridge.h).

#include "lua_bind_overlay.h"

#include "editor_bridge.h"
#include "editor_state.h"
#include "lua_env.h"
#include "lua_bind_picker.h"
#include "python_doc_format.h"
#include "gfx/platform.h"

#include "lauxlib.h"
#include "lua.h"

// mep.float_preview(title, text): shows `text` (may embed '\n's, one
// line each) in a centered floating box -- DrawFloatFrame's box style,
// the UI's DrawPreviewOverlay -- dismissed by any keypress or a click.
// Read-only/informational, unlike ui_input/ui_confirm/ui_select above:
// no callback, nothing to decide. Added for git-gutter's hunk preview
// (NVIM_PARITY_PLAN.md Phase 17 gap) but deliberately generic/reusable.
/**
 * @brief Implements mep.float_preview(title, text): shows read-only text in a centered floating box, dismissed by any keypress or click.
 * @param L Lua state; arg 1 is the box title, arg 2 the text to show (may contain '\n').
 * @return Number of values pushed (0).
 */
int l_float_preview(lua_State *L) {
    const char *title = luaL_optstring(L, 1, "");
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    EditorState *ed = lua_env_editor(L);
    editor_preview_begin(ed, title, sv_make(text, len));
    if (lua_gettop(L) >= 3 && lua_istable(L, 3)) {
        lua_getfield(L, 3, "action_key");
        const char *key = lua_tostring(L, -1);
        const int key_cp = (key && key[0]) ? (unsigned char)key[0] : 0;
        lua_pop(L, 1);
        // The hint stays on the stack (a number is converted there only)
        // while on_action is read, so nothing is allocated before it.
        lua_getfield(L, 3, "action_hint");
        const char *hint = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
        lua_getfield(L, 3, "on_action");
        int ref = 0;
        if (lua_isfunction(L, -1)) ref = luaL_ref(L, LUA_REGISTRYINDEX);
        else lua_pop(L, 1);
        if (key_cp != 0 && ref != 0) editor_preview_set_action(ed, key_cp, hint, ref);
        else if (ref != 0) lua_env_unref(lua_env_from_state(L), ref);
        lua_pop(L, 1);
    }
    return 0;
}

// mep.float_preview_set_text(text): replaces the open box's text. For a
// box being filled by a streaming response -- reopening it per chunk
// with mep.float_preview would restack the mode it is covering.
/**
 * @brief Implements mep.float_preview_set_text(text): replaces the open float_preview box's text; a no-op when none is showing.
 * @param L Lua state; arg 1 is the new text.
 * @return Number of values pushed (0).
 */
int l_float_preview_set_text(lua_State *L) {
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    editor_preview_update(lua_env_editor(L), sv_make(text, len));
    return 0;
}

// mep.float_preview_title() -> the title of the float_preview box showing
// right now, or nil when none is -- what a toggle binding checks to decide
// between closing its own box and opening it.
/**
 * @brief Implements mep.float_preview_title(): returns the open float_preview box's title, or nil when none is showing.
 * @param L Lua state.
 * @return Number of values pushed (1: the title string, or nil).
 */
int l_float_preview_title(lua_State *L) {
    const EditorState *ed = lua_env_editor(L);
    if (ed->mode_ != EDITOR_MODE_PREVIEW) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, editor_preview_title(ed));
    return 1;
}

/**
 * @brief Implements mep.float_preview_close(): dismisses the open float_preview box, if any.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_float_preview_close(lua_State *L) {
    editor_preview_close(lua_env_editor(L));
    return 0;
}

// mep.float_preview_leader_closed() -> title of the float_preview box the
// leader sequence now firing just dismissed (pressing <leader> over a box
// closes it and starts the sequence -- ed_handle_preview_input), or nil.
// A toggle binding returns early when this names its own box, so typing
// its sequence over the box closes it instead of closing and reopening.
/**
 * @brief Implements mep.float_preview_leader_closed(): returns the title of the float_preview box the current leader sequence dismissed on its way in, or nil.
 * @param L Lua state.
 * @return Number of values pushed (1: the title string, or nil).
 */
int l_float_preview_leader_closed(lua_State *L) {
    const char *title = editor_preview_closed_by_leader(lua_env_editor(L));
    if (title[0] == '\0') lua_pushnil(L);
    else lua_pushstring(L, title);
    return 1;
}

// mep.float_open(path, line?, opts?) -> bool: opens `path` in a floating
// editable pane centered over everything (ed_open_float_pane; drawn by
// the UI's DrawFloatPane), cursor on 1-based `line` (default 1). Unlike
// float_preview below this is a real Pane over a real buffer -- every
// editing mode, :w, the mouse wheel all work inside it -- and it closes
// on Escape with nothing pending, :q/:close/:wq, or a click outside the
// box. opts.save_on_close (default true) writes the buffer on close if
// it was modified. opts.escape_dismiss (default true) is that Escape
// dismissal: set it false for a float whose typed content shouldn't be
// one stray Escape away from gone (the git commit message, aborted with
// mod1+d or :bd instead). Opened from a focused sidebar (the Todo
// panel's 'e'), closing returns focus to that sidebar row.
/**
 * @brief Implements mep.float_open(path, line?, opts?): opens a file in a floating editable pane.
 * @param L Lua state; arg 1 is the path, optional arg 2 the 1-based line, optional arg 3 an options table ({save_on_close=bool, escape_dismiss=bool, on_close=fn}).
 * @return Number of values pushed (1: true if the float opened).
 */
int l_float_open(lua_State *L) {
    size_t len = 0;
    const char *path = luaL_checklstring(L, 1, &len);
    int line = (int)luaL_optinteger(L, 2, 1);
    bool save_on_close = true;
    bool escape_dismiss = true;
    int on_close_ref = 0;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "save_on_close");
        if (!lua_isnil(L, -1)) save_on_close = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 3, "escape_dismiss");
        if (!lua_isnil(L, -1)) escape_dismiss = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 3, "on_close");
        if (lua_isfunction(L, -1)) {
            on_close_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        } else {
            lua_pop(L, 1);
        }
    }
    lua_pushboolean(L, editor_float_open(lua_env_editor(L), sv_make(path, len), line - 1, save_on_close, on_close_ref,
                                         escape_dismiss));
    return 1;
}

/**
 * @brief Implements mep.float_close(): closes the floating editable pane if one is open.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_float_close(lua_State *L) {
    editor_float_close(lua_env_editor(L));
    return 0;
}

/**
 * @brief Implements mep.float_is_open(): reports whether a floating editable pane is open.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_float_is_open(lua_State *L) {
    lua_pushboolean(L, lua_env_editor(L)->float_node_ != NULL);
    return 1;
}

// mep.hover_close(): dismiss an open hover tooltip early (e.g. a new
// hover request superseding a still-open one).
/**
 * @brief Implements mep.hover_close(): dismisses an open hover tooltip.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_hover_close(lua_State *L) {
    editor_hover_close(lua_env_editor(L));
    return 0;
}

// mep.hover_is_open() -> bool. Lets a caller like mep.lsp_hover tell "K
// opened a fresh popup" from "K was pressed again while one's already
// showing" without keeping its own possibly-stale copy of that state.
/**
 * @brief Implements mep.hover_is_open(): reports whether a hover tooltip is currently showing.
 * @param L Lua state.
 * @return Number of values pushed (1: true if a hover tooltip is open).
 */
int l_hover_is_open(lua_State *L) {
    lua_pushboolean(L, lua_env_editor(L)->hover_open_);
    return 1;
}

// mep.hover_focus_enter(): moves the cursor into the open hover popup's
// own text (Mode::HoverFocus) so it can be navigated/selected/yanked like
// a normal buffer -- see Mode::HoverFocus's doc comment (editor_state.h) and
// ed_handle_hover_focus_input. No-op if hover isn't open.
/**
 * @brief Implements mep.hover_focus_enter(): moves the cursor into the open hover popup's text so it can be navigated/yanked; a no-op if hover isn't open.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_hover_focus_enter(lua_State *L) {
    editor_hover_focus_enter(lua_env_editor(L));
    return 0;
}

// mep.hover_show(title, text): a small floating window anchored near the
// cursor (NVIM_PARITY_PLAN.md Phase 3's "hover tooltip" gap, closed) --
// unlike float_preview above, this does *not* take over input/mode: it's
// a passive overlay (EditorState::hover_open_) that the UI draws on top of
// whatever mode is active, auto-dismissed by ed_maybe_dismiss_hover
// the moment the cursor moves, Escape is pressed, or Normal mode is left.
// First real consumer: mep.lsp_hover() (builtin_lua.c's kBuiltinLsp), which
// previously only surfaced hover text via mep.notify (a toast, not a
// floating popup). A truthy third argument opts out of the
// move/mode-change dismissal for the one consumer that cannot live with
// it, mep.lsp_signature_help's while-you-type parameter hint.
/**
 * @brief Implements mep.hover_show(title, text[, sticky[, spans[, width]]]): shows a passive floating tooltip anchored near the
 * cursor, optionally sticky so that typing and cursor movement do not dismiss it.
 * @param L Lua state; arg 1 is the title, arg 2 the text, optional arg 3 whether the popup survives typing,
 * optional arg 4 highlight spans ({row, col_start, col_end, hl}, 1-based, exclusive end).
 * Optional arg 5 fixes the content width in columns (0 sizes to content).
 * Optional arg 6 reflows the content when its available width changes.
 * @return Number of values pushed (0).
 */
int l_hover_show(lua_State *L) {
    const char *title = luaL_optstring(L, 1, "");
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    // The optional third argument (default false) is ed_show_hover's
    // `sticky`: keep the popup up through Insert mode and cursor
    // movement, for a parameter hint that is only useful mid-typing, and
    // leave closing it to the caller (mep.hover_close). See ShowHover.
    const bool sticky = lua_toboolean(L, 3) != 0;
    const int requested = (int)luaL_optinteger(L, 5, 0);
    const int width = requested > 0 ? (requested < 8 ? 8 : requested > 240 ? 240 : requested) : 0;
    const int formatted = width > 0 ? python_doc_columns(width, gfx_get_screen_width(), editor_char_width_px()) : 0;
    int reflow = 0;
    if (lua_isfunction(L, 6)) {
        lua_pushvalue(L, 6);
        reflow = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    lua_settop(L, 6);  // the box must not stand in for a missing argument
    PickerHlSpanList *spans = lua_picker_span_box(L);
    lua_read_preview_spans(L, 4, spans);
    editor_hover_show(lua_env_editor(L), title, sv_make(text, len), sticky, spans, width, formatted, reflow);
    lua_env_box_free(spans);
    return 0;
}

/** @brief Implements mep.hover_text_width([width]): clamps the column budget to the current screen and font. */
int l_hover_text_width(lua_State *L) {
    const int width = (int)luaL_optinteger(L, 1, 72);
    lua_pushinteger(L, python_doc_columns(width, gfx_get_screen_width(), editor_char_width_px()));
    return 1;
}
