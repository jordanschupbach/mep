// mep.sidebar_* -- sidebar instances, their docks, tabs, help and popout
// (editor_sidebar.c; the rest of the editor through editor_bridge.h).

#include "lua_bind_sidebar.h"

#include "editor_bridge.h"
#include "editor_state.h"
#include "lua_env.h"
#include "lua_bind_picker.h"
#include "gfx/platform.h"

#include "lauxlib.h"
#include "lua.h"

static int check_int(lua_State *L, int arg) { return (int)luaL_checkinteger(L, arg); }

// Registry ref for the function at `arg` (checked); `id` is read first.
static int check_function_ref(lua_State *L, int arg) {
    luaL_checktype(L, arg, LUA_TFUNCTION);
    lua_pushvalue(L, arg);
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

// mep.sidebar_set_double_click(id, enabled): makes this sidebar's rows
// need a *double* click to activate when it's hosted in a pane
// (mep.sidebar_open_pane), a single one only moving the row cursor --
// the behavior a docked sidebar's rows already have. Opt-in per sidebar;
// see SidebarInstance::activate_on_double_click (old C++ editor.h) for why it
// isn't simply the default everywhere.
/**
 * @brief Implements mep.sidebar_set_double_click(id, enabled): requires a double click to activate this sidebar's pane-hosted rows.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 whether to require a double click.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_double_click(lua_State *L) {
    int id = check_int(L, 1);
    editor_sidebar_set_double_click(lua_env_editor(L), id, lua_toboolean(L, 2) != 0);
    return 0;
}

/**
 * @brief Implements mep.sidebar_open(id [, focus]): opens a sidebar, optionally moving focus into it.
 * @param L Lua state; arg 1 is the sidebar id, optional arg 2 whether to focus it (default true).
 * @return Number of values pushed (0).
 */
int l_sidebar_open(lua_State *L) {
    int id = check_int(L, 1);
    bool focus = lua_gettop(L) < 2 || lua_toboolean(L, 2);
    editor_sidebar_open(lua_env_editor(L), id, focus);
    return 0;
}

// mep.sidebar_open_pane([id]): opens a sidebar's content as an ordinary
// tabbed buffer in the focused pane, the way mep.open/mep.pane_open opens
// a file -- so a sidebar can be split/moved/tab-cycled/merged with mod1's
// usual pane chords instead of staying docked to a screen edge. See
// SidebarInstance::tab_group's own comment (old C++ editor.h) and
// Mode::SidebarPane for the alternative this largely superseded for
// kBuiltinLanguageUiR's own Plot/Data/Help/Objects/Packages/History. With
// `id` omitted (or 0), same "whichever sidebar has focus" default as
// mep.sidebar_popout_toggle -- what mod1+o (kDefaultMod1Bindings) calls, so
// every sidebar (left- or right-docked) gets this without needing its own
// bespoke _open_pane wrapper like kBuiltinGit's mep.git_open_pane.
/**
 * @brief Implements mep.sidebar_open_pane([id]): opens a sidebar's content as a tabbed buffer in
 * the focused pane.
 * @param L Lua state; optional arg 1 is the sidebar id (default: whichever sidebar has focus).
 * @return Number of values pushed (0).
 */
int l_sidebar_open_pane(lua_State *L) {
    editor_sidebar_open_pane(lua_env_editor(L), (int)luaL_optinteger(L, 1, 0));
    return 0;
}

/**
 * @brief Implements mep.sidebar_close(id): closes a sidebar.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (0).
 */
int l_sidebar_close(lua_State *L) {
    editor_sidebar_close(lua_env_editor(L), check_int(L, 1));
    return 0;
}

/**
 * @brief Implements mep.sidebar_toggle(id [, focus]): opens a sidebar if closed, closes it if open.
 * @param L Lua state; arg 1 is the sidebar id, optional arg 2 whether to focus it when opening (default true).
 * @return Number of values pushed (0).
 */
int l_sidebar_toggle(lua_State *L) {
    int id = check_int(L, 1);
    bool focus = lua_gettop(L) < 2 || lua_toboolean(L, 2);
    editor_sidebar_toggle(lua_env_editor(L), id, focus);
    return 0;
}

/**
 * @brief Implements mep.sidebar_for_buffer(buffer_id): the id of the sidebar a pane-hosted sidebar buffer shows, or nil.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1).
 */
int l_sidebar_for_buffer(lua_State *L) {
    int id = editor_sidebar_for_pane_buffer(lua_env_editor(L), check_int(L, 1));
    if (id == 0) lua_pushnil(L);
    else lua_pushinteger(L, id);
    return 1;
}

/**
 * @brief Implements mep.sidebar_is_open(id): reports whether a sidebar is currently open.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (1: true if open).
 */
int l_sidebar_is_open(lua_State *L) {
    lua_pushboolean(L, editor_sidebar_is_open(lua_env_editor(L), check_int(L, 1)));
    return 1;
}

// mep.sidebar_set_on_key(id, fn): fn(char) for any key HandleSidebarInput
// doesn't already reserve (Phase 15's file tree uses this for create/
// rename/delete/refresh/toggle-hidden).
/**
 * @brief Implements mep.sidebar_set_on_key(id, fn): registers a callback for keys the sidebar's own input handler doesn't already reserve.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 the callback function, invoked with the pressed character.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_on_key(lua_State *L) {
    int id = check_int(L, 1);
    int ref = check_function_ref(L, 2);
    editor_sidebar_set_on_key(lua_env_editor(L), id, ref);
    return 0;
}

// mep.sidebar_set_help(id, {{key, description}, ...}): the sidebar-specific
// keys its `?` view lists (above the navigation keys every sidebar shares).
// An entry with an empty key is drawn as a sub-heading. Replaces any
// previous list -- a tabbed sidebar re-sets it per view.
/**
 * @brief Implements mep.sidebar_set_help(id, entries): sets the key bindings a sidebar's `?` help view lists.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 an array of {key, description} pairs.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_help(lua_State *L) {
    int id = check_int(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    StrList keys = STRLIST_INIT, descs = STRLIST_INIT;
    const lua_Integer n = (lua_Integer)lua_rawlen(L, 2);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        if (lua_istable(L, -1)) {
            lua_rawgeti(L, -1, 1);
            lua_rawgeti(L, -2, 2);
            const char *key = lua_tostring(L, -2);
            const char *desc = lua_tostring(L, -1);
            strlist_push_cstr(&keys, key ? key : "");
            strlist_push_cstr(&descs, desc ? desc : "");
            lua_pop(L, 2);
        }
        lua_pop(L, 1);
    }
    editor_sidebar_set_help(lua_env_editor(L), id, &keys, &descs);
    strlist_free(&keys);
    strlist_free(&descs);
    return 0;
}

/**
 * @brief Implements mep.sidebar_toggle_help(id): flips a sidebar between its rows and its `?` key-binding view.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (0).
 */
int l_sidebar_toggle_help(lua_State *L) {
    editor_sidebar_toggle_help(lua_env_editor(L), check_int(L, 1));
    return 0;
}

/**
 * @brief Implements mep.sidebar_help_open(id): whether a sidebar is showing its `?` key-binding view.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (1, a boolean).
 */
int l_sidebar_help_open(lua_State *L) {
    lua_pushboolean(L, editor_sidebar_help_open(lua_env_editor(L), check_int(L, 1)));
    return 1;
}

/**
 * @brief Implements mep.sidebar_set_on_tab(id, fn): fn(index) runs whenever the sidebar's active tab changes (1-based).
 * @param L Lua state; arg 1 sidebar id, arg 2 the callback.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_on_tab(lua_State *L) {
    int id = check_int(L, 1);
    int ref = check_function_ref(L, 2);
    editor_sidebar_set_on_tab(lua_env_editor(L), id, ref);
    return 0;
}

/**
 * @brief Implements mep.sidebar_set_active_tab(id, index): switches a sidebar to the 1-based tab (wrapping), firing its on_tab callback.
 * @param L Lua state; arg 1 sidebar id, arg 2 the 1-based tab index.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_active_tab(lua_State *L) {
    int id = check_int(L, 1);
    int index = check_int(L, 2) - 1;
    editor_sidebar_select_tab(lua_env_editor(L), id, index);
    return 0;
}

/**
 * @brief Implements mep.sidebar_active_tab(id) -> 1-based index of the sidebar's active tab (1 when it has none).
 * @param L Lua state; arg 1 sidebar id.
 * @return Number of values pushed (1).
 */
int l_sidebar_active_tab(lua_State *L) {
    int id = check_int(L, 1);
    lua_pushinteger(L, editor_sidebar_active_tab(lua_env_editor(L), id) + 1);
    return 1;
}

// mep.sidebar_set_on_preview(id, fn): fn(widget_id) is called whenever the
// row under the cursor changes while sidebar `id` is popped out (mod1+m,
// ed_toggle_sidebar_popout) -- "" for a section header. The callback
// answers via mep.sidebar_set_preview, either right away or later from a
// job's on_exit (the git status sidebar's `git diff`), so an async source
// needs no special plumbing.
/**
 * @brief Implements mep.sidebar_set_on_preview(id, fn): registers the callback that supplies a sidebar's popout preview.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 the callback, invoked with the cursor widget's id ("" on a section header).
 * @return Number of values pushed (0).
 */
int l_sidebar_set_on_preview(lua_State *L) {
    int id = check_int(L, 1);
    int ref = check_function_ref(L, 2);
    editor_sidebar_set_on_preview(lua_env_editor(L), id, ref);
    return 0;
}

// mep.sidebar_popout_toggle([id]): pop the focused sidebar (or `id`, if
// it is the focused one) out into the large centered float, or collapse
// it back -- what mod1+m is bound to (kDefaultMod1Bindings, builtin_lua.c).
/**
 * @brief Implements mep.sidebar_popout_toggle([id]): toggles the focused sidebar's popout float.
 * @param L Lua state; optional arg 1 is the sidebar id (default: whichever sidebar has focus).
 * @return Number of values pushed (0).
 */
int l_sidebar_popout_toggle(lua_State *L) {
    int id = (int)luaL_optinteger(L, 1, 0);
    EditorState *ed = lua_env_editor(L);
    if (id == 0 && ed->mode_ != EDITOR_MODE_SIDEBAR && !editor_sidebar_popout_active(ed)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    editor_sidebar_popout_toggle(ed, id);
    lua_pushboolean(L, 1);
    return 1;
}

/**
 * @brief Implements mep.sidebar_popout_open(id): opens a sidebar focused and popped out, with no
 * docked column behind the float (closing the popout closes the sidebar).
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (0).
 */
int l_sidebar_popout_open(lua_State *L) {
    editor_sidebar_popout_open(lua_env_editor(L), check_int(L, 1));
    return 0;
}

/**
 * @brief Implements mep.sidebar_popout_close(): collapses the popped-out sidebar (if any) back to its docked panel.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_sidebar_popout_close(lua_State *L) {
    editor_sidebar_popout_close(lua_env_editor(L));
    return 0;
}

/**
 * @brief Implements mep.sidebar_is_popout([id]): reports whether a sidebar (default: any) is currently popped out.
 * @param L Lua state; optional arg 1 is the sidebar id.
 * @return Number of values pushed (1: boolean).
 */
int l_sidebar_is_popout(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int id = (int)luaL_optinteger(L, 1, 0);
    bool active = editor_sidebar_popout_active(ed) && (id == 0 || editor_sidebar_popout_id(ed) == id);
    lua_pushboolean(L, active);
    return 1;
}

/**
 * @brief Implements mep.sidebar_cursor(): returns the currently-open sidebar's cursor row.
 * @param L Lua state.
 * @return Number of values pushed (1: the 1-indexed cursor row).
 */
int l_sidebar_cursor(lua_State *L) {
    lua_pushinteger(L, editor_sidebar_cursor(lua_env_editor(L)) + 1);
    return 1;
}

/**
 * @brief Implements mep.sidebar_cursor_widget_id(id): looks up the widget id under the cursor in a given sidebar.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (1: the widget id string, or nil if none).
 */
int l_sidebar_cursor_widget_id(lua_State *L) {
    int id = check_int(L, 1);
    EditorState *ed = lua_env_editor(L);
    if (lua_toboolean(L, 2) &&
        (ed->mode_ != EDITOR_MODE_SIDEBAR_PANE ||
         editor_sidebar_for_pane_buffer(ed, editor_current_buffer_id(ed)) != id))
        return 0;
    Str wid = STR_INIT;
    editor_sidebar_cursor_widget_id(ed, id, &wid);
    if (wid.len == 0) {
        lua_pushnil(L);
    } else {
        lua_pushstring(L, str_cstr(&wid));
    }
    str_free(&wid);
    return 1;
}

// mep.sidebar_is_focused(id) -> bool: whether sidebar `id` currently
// holds keyboard focus (Mode::Sidebar with this id) -- what makes
// mep.sidebar_cursor()'s row belong to it, and what a re-render that
// wants to put the cursor back (mep.sidebar_focus_row) must check first,
// since focusing from any other mode would capture that mode as the one
// to restore to.
/**
 * @brief Implements mep.sidebar_is_focused(id): reports whether a sidebar holds keyboard focus.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (1: boolean).
 */
int l_sidebar_is_focused(lua_State *L) {
    int id = check_int(L, 1);
    EditorState *ed = lua_env_editor(L);
    lua_pushboolean(L, ed->mode_ == EDITOR_MODE_SIDEBAR && editor_sidebar_focused_id(ed) == id);
    return 1;
}

// mep.sidebar_focus_row(id, row): focuses sidebar `id` with its cursor on
// 1-indexed flattened `row` (clamped in range) -- ed_focus_sidebar_row,
// the same call a mouse click on a row makes. A Lua panel uses it to keep
// the cursor on the same row across a re-render that removed rows.
/**
 * @brief Implements mep.sidebar_focus_row(id, row): focuses a sidebar and moves its cursor to a row.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 the 1-indexed row (clamped in range).
 * @return Number of values pushed (0).
 */
int l_sidebar_focus_row(lua_State *L) {
    int id = check_int(L, 1);
    int row = check_int(L, 2) - 1;
    editor_sidebar_focus_row(lua_env_editor(L), id, row > 0 ? row : 0);
    return 0;
}

/**
 * @brief Implements mep.sidebars_toggle(): hides every sidebar (sidebar panes in every tab, docked sidebars) or shows them all again where they were.
 * @param L Lua state.
 * @return Number of values pushed (1: false when there was nothing to hide, else true).
 */
int l_sidebars_toggle(lua_State *L) {
    lua_pushboolean(L, editor_sidebars_toggle_all(lua_env_editor(L)) ? 1 : 0);
    return 1;
}

/**
 * @brief Implements mep.sidebars_hidden(): whether mep.sidebars_toggle currently has the sidebars hidden.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_sidebars_hidden(lua_State *L) {
    lua_pushboolean(L, editor_sidebars_hidden(lua_env_editor(L)) ? 1 : 0);
    return 1;
}

// mep.sidebar_set_parent(id, text [, spans [, title [, current_row]]]):
// the popout's optional left column (SidebarInstance::parent_column) --
// `text` nil removes it; the other arguments are mep.sidebar_set_preview's.
/**
 * @brief Implements mep.sidebar_set_parent(id, text, spans, title, current_row): sets or clears a sidebar popout's left parent column.
 * @param L Lua state; arg 1 the sidebar id, arg 2 the text (nil removes the column), optional arg 3 spans, arg 4 a caption, arg 5 the 1-indexed line to tint.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_parent(lua_State *L) {
    const int id = (int)luaL_checkinteger(L, 1);
    if (lua_isnoneornil(L, 2)) {
        editor_sidebar_set_parent_column(lua_env_editor(L), id, false, sv_make("", 0), NULL, "", -1);
        return 0;
    }
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    lua_settop(L, 5);  // the box must not stand in for a missing argument
    PickerHlSpanList *spans = lua_picker_span_box(L);
    lua_read_preview_spans(L, 3, spans);
    const char *title = luaL_optstring(L, 4, "");
    const int current_row = (int)luaL_optinteger(L, 5, 0) - 1;
    editor_sidebar_set_parent_column(lua_env_editor(L), id, true, sv_make(text, len), spans, title, current_row);
    lua_env_box_free(spans);
    return 0;
}

// mep.sidebar_set_preview(text [, spans [, title [, current_row]]]): the
// popout's preview-column content -- see ed_set_sidebar_popout_preview.
// `spans` has mep.picker_set_preview's exact shape; `current_row` is the
// 1-indexed preview line to tint as the row the widget refers to (the
// definition line of a structure item, a todo's headline).
/**
 * @brief Implements mep.sidebar_set_preview(text, spans, title, current_row): sets the popped-out sidebar's preview column.
 * @param L Lua state; arg 1 is the preview text ("" clears it), optional arg 2 an array of {row=, col_start=, col_end=, hl=} spans, optional arg 3 a caption, optional arg 4 the 1-indexed line to tint.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_preview(lua_State *L) {
    size_t len = 0;
    const char *text = luaL_optlstring(L, 1, "", &len);
    lua_settop(L, 4);  // the box must not stand in for a missing argument
    PickerHlSpanList *spans = lua_picker_span_box(L);
    lua_read_preview_spans(L, 2, spans);
    const char *title = luaL_optstring(L, 3, "");
    int current_row = (int)luaL_optinteger(L, 4, 0) - 1;
    editor_sidebar_set_popout_preview(lua_env_editor(L), sv_make(text, len), spans, title, current_row);
    lua_env_box_free(spans);
    return 0;
}

// mep.sidebar_default_cols(fraction?): character-column width equal to
// `fraction` (0..1, default 0.2) of the current window's pixel width --
// lets a sidebar's opening size scale with the window instead of being a
// hardcoded column count that grows awkwardly wide/narrow as the font size
// changes (see mep.tree_refresh's mep.sidebar_create call).
/**
 * @brief Implements mep.sidebar_default_cols(fraction?): computes a character-column width equal to a fraction of the window's pixel width.
 * @param L Lua state; optional arg 1 is the 0..1 fraction of window width (default 0.2).
 * @return Number of values pushed (1: the column count, at least 10).
 */
int l_sidebar_default_cols(lua_State *L) {
    double frac = luaL_optnumber(L, 1, 0.2);
    float char_width = editor_char_width_px();
    int cols = 34;
    if (char_width > 0.0f) cols = (int)(((double)gfx_get_screen_width() * frac) / (double)char_width);
    lua_pushinteger(L, cols > 10 ? cols : 10);
    return 1;
}

// mep.sidebar_create(title, position, size) -> id.
/**
 * @brief Implements mep.sidebar_create(title, position, size, tab_group): creates a new sidebar panel.
 * @param L Lua state; arg 1 is the sidebar title, optional arg 2 the dock position (default "right"), optional arg 3 the size in columns (default 34), optional arg 4 a tab_group string merging it with every other open sidebar sharing that string (and position) into one tabbed stack slot.
 * @return Number of values pushed (1: the new sidebar's id).
 */
int l_sidebar_create(lua_State *L) {
    const char *title = luaL_checkstring(L, 1);
    const char *position = luaL_optstring(L, 2, "right");
    int size = (int)luaL_optinteger(L, 3, 34);
    const char *tab_group = luaL_optstring(L, 4, "");
    lua_pushinteger(L, editor_sidebar_create(lua_env_editor(L), title, position, size, tab_group));
    return 1;
}

// What l_sidebar_set_sections builds, in a box (lua_env.h): the new
// sections and one widget's spans and strings while they are read.
typedef struct SectionsBuild {
    SidebarPayload payload;
    PickerHlSpanList spans;
    Str id, text, icon, hl, tooltip, trailing_icon, image;
} SectionsBuild;

static void clear_widget_scratch(SectionsBuild *b) {
    editor_picker_span_list_free(&b->spans);
    str_clear(&b->id);
    str_clear(&b->text);
    str_clear(&b->icon);
    str_clear(&b->hl);
    str_clear(&b->tooltip);
    str_clear(&b->trailing_icon);
    str_clear(&b->image);
}

static void free_sections_build(void *payload) {
    SectionsBuild *b = (SectionsBuild *)payload;
    editor_sidebar_payload_free(&b->payload, NULL, NULL);
    editor_picker_span_list_free(&b->spans);
    str_free(&b->id);
    str_free(&b->text);
    str_free(&b->icon);
    str_free(&b->hl);
    str_free(&b->tooltip);
    str_free(&b->trailing_icon);
    str_free(&b->image);
}

// field `name` of the table on top of the stack into `out` when a string.
static void read_string_field(lua_State *L, const char *name, Str *out) {
    lua_getfield(L, -1, name);
    if (lua_isstring(L, -1)) str_set(out, sv_from_cstr(lua_tostring(L, -1)));
    lua_pop(L, 1);
}

static int ref_field(lua_State *L, const char *name) {
    lua_getfield(L, -1, name);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return LUA_NOREF;
    }
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

static StrView view_of(const Str *s) { return sv_make(s->ptr, s->len); }

// The widget table on top of the stack, appended to `section`.
static void read_widget(lua_State *L, SectionsBuild *b, SidebarStoredSection *section) {
    clear_widget_scratch(b);
    read_string_field(L, "id", &b->id);
    read_string_field(L, "text", &b->text);
    read_string_field(L, "icon", &b->icon);
    read_string_field(L, "hl", &b->hl);
    read_string_field(L, "tooltip", &b->tooltip);
    lua_getfield(L, -1, "current");
    const bool current = lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, -1, "wrap");
    const bool wrap = lua_toboolean(L, -1);
    lua_pop(L, 1);
    int wrap_indent = 0;
    lua_getfield(L, -1, "wrap_indent");
    if (lua_isinteger(L, -1)) wrap_indent = (int)lua_tointeger(L, -1);
    lua_pop(L, 1);
    read_string_field(L, "trailing_icon", &b->trailing_icon);
    // `drag_buffer` (the widget's drag_buffer_id): the already-open buffer
    // this row stands for, making the row draggable onto a pane even when
    // it names no file -- mep.sidebar_set_sections' only field that is a
    // buffer id rather than presentation.
    int drag_buffer_id = -1;
    lua_getfield(L, -1, "drag_buffer");
    if (lua_isnumber(L, -1)) drag_buffer_id = (int)lua_tointeger(L, -1);
    lua_pop(L, 1);
    const int trailing_on_click_ref = ref_field(L, "trailing_on_click");
    const int on_click_ref = ref_field(L, "on_click");
    // Optional `spans`: mep.ts_captures' own {col_start=, col_end=, hl=}
    // shape, 1-indexed and col_end-exclusive, read by the same reader the
    // popout preview's spans go through (`row` is read too but unused).
    lua_getfield(L, -1, "spans");
    lua_read_preview_spans(L, lua_gettop(L), &b->spans);
    lua_pop(L, 1);
    read_string_field(L, "image", &b->image);
    int image_rows = 8;
    lua_getfield(L, -1, "image_rows");
    if (lua_isinteger(L, -1)) {
        const int rows = (int)lua_tointeger(L, -1);
        image_rows = rows > 1 ? rows : 1;
    }
    lua_pop(L, 1);
    const SidebarWidgetView view = {
        view_of(&b->id), view_of(&b->text), view_of(&b->icon), view_of(&b->image),
        view_of(&b->hl), view_of(&b->tooltip), view_of(&b->trailing_icon),
        on_click_ref, trailing_on_click_ref,  // LUA_NOREF when absent, as before
        drag_buffer_id, image_rows, wrap_indent, current, wrap,
    };
    SidebarStoredWidget *item = editor_sidebar_add_widget(section, &view);
    for (size_t i = 0; i < b->spans.len; i++) {
        const PickerHlSpan *span = &b->spans.items[i];
        editor_sidebar_add_span(item, span->row, span->col_start, span->col_end, view_of(&span->hl_group), span->bg);
    }
}

// mep.sidebar_set_sections(id, sections): sections is an array of
// {id=, title=, collapsed=, widgets={{id=,text=,icon=,hl=,tooltip=,on_click=fn,spans={{col_start=,col_end=,hl=},...},image=path,image_rows=n},...}}.
/**
 * @brief Implements mep.sidebar_set_sections(id, sections): replaces a sidebar's whole content with a new set of collapsible sections of widgets.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 an array of section tables (each with id/title/collapsed/widgets).
 * @return Number of values pushed (0).
 */
int l_sidebar_set_sections(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    SectionsBuild *b = (SectionsBuild *)lua_env_box_new(L, sizeof(SectionsBuild), free_sections_build);
    lua_Integer n = (lua_Integer)lua_rawlen(L, 2);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        luaL_checktype(L, -1, LUA_TTABLE);
        Str sec_id = STR_INIT, title = STR_INIT;
        read_string_field(L, "id", &b->id);
        read_string_field(L, "title", &b->text);
        lua_getfield(L, -1, "collapsed");
        const bool collapsed = lua_toboolean(L, -1);
        lua_pop(L, 1);
        sec_id = b->id;  // moved out of the scratch slots, which the widgets reuse
        title = b->text;
        b->id = (Str)STR_INIT;
        b->text = (Str)STR_INIT;
        SidebarStoredSection *section = editor_sidebar_add_section(&b->payload, view_of(&sec_id), view_of(&title), collapsed);
        str_free(&sec_id);
        str_free(&title);
        lua_getfield(L, -1, "widgets");
        if (lua_istable(L, -1)) {
            lua_Integer wn = (lua_Integer)lua_rawlen(L, -1);
            for (lua_Integer j = 1; j <= wn; j++) {
                lua_rawgeti(L, -1, j);
                luaL_checktype(L, -1, LUA_TTABLE);
                read_widget(L, b, section);
                lua_pop(L, 1);  // the widget table itself
            }
        }
        lua_pop(L, 1);  // "widgets" field
        lua_pop(L, 1);  // the section table itself
    }
    editor_sidebar_set_payload(lua_env_editor(L), id, &b->payload);
    lua_env_box_free(b);
    return 0;
}

// mep.sidebar_set_tabs(id, {name, ...}, active?): gives sidebar `id` a tab
// strip (SidebarInstance::tabs) -- one view name per entry, `active` the
// 1-based one to start on (default 1). Tab/Shift-Tab while focused, a
// click on a name, or mep.sidebar_set_active_tab switch; each fires the
// mep.sidebar_set_on_tab callback with the new 1-based index, which is
// where the consumer re-renders its sections for that view.
/**
 * @brief Implements mep.sidebar_set_tabs(id, names, active?): sets a sidebar's tab strip.
 * @param L Lua state; arg 1 sidebar id, arg 2 array of tab names, optional arg 3 the 1-based active tab.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_tabs(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_Integer n = (lua_Integer)lua_rawlen(L, 2);
    for (lua_Integer i = 1; i <= n; i++) {  // every check before anything is allocated
        lua_rawgeti(L, 2, i);
        luaL_optstring(L, -1, "");
        lua_pop(L, 1);
    }
    int active = (int)luaL_optinteger(L, 3, 1) - 1;
    StrList tabs = STRLIST_INIT;
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        strlist_push_cstr(&tabs, luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    editor_sidebar_set_tabs(lua_env_editor(L), id, &tabs, active);
    strlist_free(&tabs);
    return 0;
}
