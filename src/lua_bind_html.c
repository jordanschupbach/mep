// mep.html_* -- the in-pane browser / rendered html panes (editor_html.c).

#include "lua_bind_html.h"

#include "base/array.h"
#include "base/fs.h"
#include "editor_bridge.h"
#include "editor_html.h"
#include "editor_notify.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdio.h>
#include <stdlib.h>

static void notify(EditorState *ed, StrView message, EditorNotifyLevel level) {
    editor_notify_push(ed, message, level, sv_make("", 0), NULL, 0, 0, 0, false);
}

static void notify_cant_open(EditorState *ed, const char *path) {
    Str message = str_printf("Can't open \"%s\"", path);
    notify(ed, str_view(&message), EDITOR_NOTIFY_ERROR);
    str_free(&message);
}

#if !defined(__EMSCRIPTEN__)
// Reads `path` whole, as std::ifstream did (a path that opens -- even a
// directory -- reads whatever it yields). False when it does not open.
static bool read_whole(const char *path, Str *out) {
    FILE *in = fopen(path, "rb");
    if (!in) return false;
    char chunk[65536];
    size_t got;
    while ((got = fread(chunk, 1, sizeof chunk, in)) > 0) str_append_n(out, chunk, got);
    fclose(in);
    return true;
}

// std::filesystem::absolute(path) with an error code, the error falling
// back to `path` itself: an absolute path as is, else the working
// directory joined to it (no normalisation).
static void absolute_path(const char *path, Str *out) {
    const StrView p = sv_from_cstr(path);
    Str cwd = STR_INIT;
    if (!p.len || path_is_absolute(p) || !fs_cwd(&cwd)) {
        str_set(out, p);
    } else {
        Str joined = path_join(str_view(&cwd), p);
        str_set(out, str_view(&joined));
        str_free(&joined);
    }
    str_free(&cwd);
}
#endif

// mep.html_view_toggle() -> bool | nil: the current .html/.htm buffer
// flipped between its rendered browser view and its source text
// (Editor::HtmlToggleView; :HtmlViewToggle). True when it is now rendered,
// false when it now shows its source, nil when the buffer is not an HTML
// file.
/**
 * @brief Implements mep.html_view_toggle(): flips the current HTML buffer between rendered and source views.
 * @param L Lua state.
 * @return Number of values pushed (1: true rendered, false source, nil not an HTML buffer).
 */
int l_html_view_toggle(lua_State *L) {
    const int r = editor_html_toggle_view(lua_env_editor(L));
    if (r < 0) lua_pushnil(L);
    else lua_pushboolean(L, r == 1);
    return 1;
}

/**
 * @brief Implements mep.html_settle([timeout_ms]): runs the focused html pane's page (timers, promises, animation frames) until it goes idle or the budget is spent.
 * @param L Lua state; optional arg 1 is the wall-clock budget in ms (default 3000).
 * @return 1 (pushes whether the page went idle within the budget).
 */
int l_html_settle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const int budget = (int)luaL_optinteger(L, 1, 3000);
    lua_pushboolean(L, editor_html_settle_scripts(ed, editor_current_buffer_id(ed), budget));
    return 1;
}

/**
 * @brief Implements mep.html_title(): the focused html pane's document title (what a page's script last set).
 * @param L Lua state.
 * @return Number of values pushed (1: the title, or nil when the focused buffer isn't an html pane).
 */
int l_html_title(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const int buffer_id = editor_current_buffer_id(ed);
    if (!editor_html_find(ed, buffer_id)) {
        lua_pushnil(L);
        return 1;
    }
    const StrView title = editor_html_title(ed, buffer_id);
    lua_pushlstring(L, title.ptr ? title.ptr : "", title.len);
    return 1;
}

// mep.html_source_lines([buf]) -> {scroll =, view_h =, lines = {{line =,
// line_end =, y =, h =}, ...}} | nil: a mepml export's source-line tags
// (data-line) in html pane `buf` (default: the current buffer) -- each
// tagged element's 1-based source lines and where it was last laid out,
// in page px like `scroll` (the pane's scroll offset) and `view_h` (its
// visible height). Sorted by line. nil when `buf` isn't an html pane.
/**
 * @brief Implements mep.html_source_lines([buf]): an html pane's mepml source-line tags with their laid-out positions, plus its scroll offset and visible height.
 * @param L Lua state; optional arg 1 is the html buffer id (default: the current buffer).
 * @return Number of values pushed (1: the table, or nil when the buffer isn't an html pane).
 */
int l_html_source_lines(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const int buffer_id = (int)luaL_optinteger(L, 1, editor_current_buffer_id(ed));
    const HtmlSession *sess = editor_html_find(ed, buffer_id);
    if (!sess) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushnumber(L, (lua_Number)sess->scroll_y);
    lua_setfield(L, -2, "scroll");
    lua_pushnumber(L, (lua_Number)(sess->doc.view_h > 0.0f ? sess->doc.view_h : (float)sess->viewport_h));
    lua_setfield(L, -2, "view_h");
    lua_newtable(L);
    EditorHtmlSourceLineList lines = {NULL, 0, 0};
    editor_html_source_lines(ed, buffer_id, &lines);
    for (size_t i = 0; i < lines.len; i++) {
        lua_newtable(L);
        lua_pushinteger(L, lines.items[i].line);
        lua_setfield(L, -2, "line");
        lua_pushinteger(L, lines.items[i].line_end);
        lua_setfield(L, -2, "line_end");
        lua_pushnumber(L, (lua_Number)lines.items[i].y);
        lua_setfield(L, -2, "y");
        lua_pushnumber(L, (lua_Number)lines.items[i].h);
        lua_setfield(L, -2, "h");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    array_free(&lines);
    lua_setfield(L, -2, "lines");
    return 1;
}

// mep.html_scroll_to(buf, y): scrolls html pane `buf` to page-space scroll
// offset `y` (the units mep.html_source_lines reports), clamped to the page.
/**
 * @brief Implements mep.html_scroll_to(buf, y): scrolls an html pane straight to a page-space offset.
 * @param L Lua state; arg 1 is the html buffer id, arg 2 the target scroll offset in page px.
 * @return Number of values pushed (0).
 */
int l_html_scroll_to(lua_State *L) {
    const int buffer_id = (int)luaL_checkinteger(L, 1);
    const float y = (float)luaL_checknumber(L, 2);
    editor_html_scroll_to(lua_env_editor(L), buffer_id, y);
    return 0;
}

/**
 * @brief Implements mep.html_omnibar_edit(): puts the focused html pane's omnibar into edit mode.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_html_omnibar_edit(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    editor_html_begin_omnibar_edit(ed, editor_current_buffer_id(ed));
    return 0;
}

// mep.html_open(path [, origin]): opens `path` (a real local .html file's
// path -- see html_doc.h) as a rendered HtmlSession preview pane in the
// current pane, parsing+running its scripts (editor_html_open_in_place).
// Deliberately not reachable from :e's own LoadFile dispatch (see
// Mode::Html's own comment) -- mep.browse_command's in-pane default
// (kBuiltinTextTools) is the only intended caller; a remote URL goes
// through that same function too, but only after mep.browse_command has
// already fetched it to a local temp file, since this function itself
// never does any network I/O. `origin` (HtmlSession::origin) is the
// user-facing URL/path to remember for reload/the address bar -- defaults
// to `path` itself, correct for a plain local-file open;
// mep.browse_open_in_pane passes the real URL explicitly for its own
// fetched-tempfile case.
int l_html_open(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    const char *origin = luaL_optstring(L, 2, path);
    EditorState *ed = lua_env_editor(L);
#if !defined(__EMSCRIPTEN__)
    Str bytes = STR_INIT;
    if (!read_whole(path, &bytes)) {
        notify_cant_open(ed, path);
        return 0;
    }
    // Absolute-ized so a <img src="relative/path"> inside the page resolves
    // against this file's own directory whatever mep's cwd is by the time
    // the pane is laid out (mep.fs_chdir can change it at any time).
    Str source = STR_INIT;
    absolute_path(path, &source);
    editor_html_open_in_place(ed, sv_from_cstr(origin), str_view(&source), (const unsigned char *)bytes.ptr, bytes.len);
    str_free(&source);
    str_free(&bytes);
#else
    // The wasm sandbox has no local filesystem of its own to read a page
    // from outside the bridge.
    (void)origin;
    notify(ed, SV_LIT("mep.html_open: not supported in the wasm build"), EDITOR_NOTIFY_ERROR);
#endif
    return 0;
}

// mep.html_current_origin(): the current pane's HtmlSession::origin, or
// nil if the current pane isn't an HTML pane -- lets mep.browse_reload/
// mep.browse_open_bar (kBuiltinTextTools) know what to re-fetch/prefill
// without a numeric buffer-id round-trip through Lua (both this and
// mep.html_reload below always act on "whatever pane is current", the
// same implicit-current-buffer convention mep.filename()/mep.line_count()
// already use throughout).
int l_html_current_origin(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const HtmlSession *sess = editor_html_find(ed, editor_current_buffer_id(ed));
    if (!sess) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, sess->origin.ptr ? sess->origin.ptr : "", sess->origin.len);
    return 1;
}

// Shared by mep.html_reload and mep.html_navigate: the current pane's html
// session, re-read from `path`.
static int reload_like(lua_State *L, bool navigate, const char *wasm_message) {
    const char *path = luaL_checkstring(L, 1);
    const char *origin = luaL_optstring(L, 2, path);
    EditorState *ed = lua_env_editor(L);
#if !defined(__EMSCRIPTEN__)
    (void)wasm_message;
    const int buffer_id = editor_current_buffer_id(ed);
    if (!editor_html_find(ed, buffer_id)) {
        notify(ed, SV_LIT("Not an HTML pane"), EDITOR_NOTIFY_WARN);
        return 0;
    }
    Str bytes = STR_INIT;
    if (!read_whole(path, &bytes)) {
        notify_cant_open(ed, path);
        return 0;
    }
    if (navigate) {
        Str source = STR_INIT;
        absolute_path(path, &source);
        editor_html_navigate_buffer(ed, buffer_id, sv_from_cstr(origin), str_view(&source), (const unsigned char *)bytes.ptr,
                                    bytes.len);
        str_free(&source);
    } else {
        editor_html_reload_buffer(ed, buffer_id, sv_from_cstr(origin), sv_from_cstr(path), (const unsigned char *)bytes.ptr,
                                  bytes.len);
    }
    str_free(&bytes);
#else
    (void)navigate;
    (void)origin;
    notify(ed, sv_from_cstr(wasm_message), EDITOR_NOTIFY_ERROR);
#endif
    return 0;
}

// mep.html_reload(path [, origin]): re-reads local file `path` and
// re-parses it INTO the current pane's existing HtmlSession in place
// (editor_html_reload_buffer) -- unlike mep.html_open, never creates a new
// buffer/session or does a dedup-by-source lookup; a hard overwrite of
// whichever HTML pane is currently active. `origin` defaults to `path`,
// same convention as mep.html_open. A no-op (with a notification) if the
// current pane isn't an HTML pane, or if `path` can't be read.
int l_html_reload(lua_State *L) { return reload_like(L, false, "mep.html_reload: not supported in the wasm build"); }

// mep.html_navigate(path [, origin]) is html_reload's history-recording
// counterpart, used by the in-pane browser for links and the address bar.
int l_html_navigate(lua_State *L) { return reload_like(L, true, "mep.html_navigate: not supported in the wasm build"); }

static int buffer_arg(lua_State *L, int idx) {
    return lua_isnoneornil(L, idx) ? editor_current_buffer_id(lua_env_editor(L)) : (int)luaL_checkinteger(L, idx);
}

// A 1-based match index argument as 0-based; -1 for nil.
static int match_index_arg(lua_State *L, int idx) {
    return lua_isnoneornil(L, idx) ? -1 : (int)luaL_checkinteger(L, idx) - 1;
}

// mep.html_find(buffer_id, query) -> occurrences of query on the html page as {context=, col_start=, col_end=}, and the total count
// -- top to bottom (the first 2000), case-insensitive, a phrase free to wrap onto the next
// line; context is the text around it and col_start/col_end the match's
// span in it (1-based, end exclusive). nil if buffer_id isn't an html page.
// Reads the text the last `/` collected (mep.html_search).
int l_html_find(lua_State *L) {
    const int buffer_id = buffer_arg(L, 1);
    // Up to a NUL, as the C string it was handed on as.
    const char *query = luaL_checkstring(L, 2);
    const HtmlMatchList *matches = editor_html_find_text(lua_env_editor(L), buffer_id, sv_from_cstr(query));
    if (!matches) {
        lua_pushnil(L);
        return 1;
    }
    const size_t shown = matches->len < EDITOR_HTML_FIND_RESULT_LIMIT ? matches->len : EDITOR_HTML_FIND_RESULT_LIMIT;
    lua_createtable(L, (int)shown, 0);
    for (size_t i = 0; i < shown; ++i) {
        const HtmlMatch *m = &matches->items[i];
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, m->context.ptr ? m->context.ptr : "", m->context.len);
        lua_setfield(L, -2, "context");
        lua_pushinteger(L, m->hl_start + 1);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, m->hl_end + 1);
        lua_setfield(L, -2, "col_end");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_pushinteger(L, (lua_Integer)matches->len);
    return 2;
}

// mep.html_preview_match(buffer_id, index): previews result `index` of the last mep.html_find, rendered, in the picker
// (on the page, the match marked); nil clears the preview.
int l_html_preview_match(lua_State *L) {
    const int buffer_id = buffer_arg(L, 1);
    const int index = match_index_arg(L, 2);
    editor_html_host_preview_match(lua_env_editor(L), buffer_id, index);
    return 0;
}

// mep.html_goto_match(buffer_id, index): scrolls to result `index` of the last mep.html_find and highlights them all
// -- n/p in the page then step through them, Esc clears them.
int l_html_goto_match(lua_State *L) {
    const int buffer_id = buffer_arg(L, 1);
    const int index = match_index_arg(L, 2);
    editor_html_goto_match(lua_env_editor(L), buffer_id, index);
    return 0;
}

// mep.html_search([buffer_id]): opens the `/` find-in-page picker over an html page
// (default: the current buffer) -- on the next frame, once the pane has
// been laid out (editor_html_request_lines).
int l_html_search(lua_State *L) {
    editor_html_request_lines(lua_env_editor(L), buffer_arg(L, 1));
    return 0;
}
