// mep.* bindings for editor panels and small UI state: the Settings
// panel, the inline suggestion (ghost text), the file tree's rows,
// project and URL lookups, the status bar's active todo, debugger and
// terminal-send queries, quick jump matches, snippets' expansion, the font
// size and frame statistics (the editor through editor_bridge.h).

#include "lua_bind_panels.h"

#include "base/mem.h"
#include "base/str.h"
#include "editor_bridge.h"
#include "editor_complete.h"
#include "editor_org.h"
#include "editor_picker.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef ARRAY(int) LuaPanelsIntList;

static void panels_int_add(void *ctx, int value) {
    LuaPanelsIntList *list = (LuaPanelsIntList *)ctx;
    array_push(list, value);
}

static void panels_push_ints(lua_State *L, LuaPanelsIntList *list) {
    lua_createtable(L, (int)list->len, 0);
    for (size_t i = 0; i < list->len; i++) {
        lua_pushinteger(L, list->items[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    array_free(list);
}

static void panels_push_strings(lua_State *L, const StrList *list) {
    lua_createtable(L, (int)list->len, 0);
    for (size_t i = 0; i < list->len; i++) {
        lua_pushlstring(L, str_cstr(&list->items[i]), list->items[i].len);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
}

// The string array at `idx`: its string (or number) elements as C strings,
// others skipped -- the lua_isstring/lua_tostring reads these bindings did.
static void panels_read_strings(lua_State *L, int idx, StrList *out) {
    const lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        if (lua_isstring(L, -1)) strlist_push_cstr(out, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
}

// mep.dap_breakpoint_lines(filename) -> array of 1-indexed line numbers
// (ed_dap_breakpoint_lines) -- kBuiltinDap's mep.dap_start (builtin_lua.c)
// wraps each into a DAP {line = ...} object for the setBreakpoints
// request, once its own 'initialized' notification handler fires.
/**
 * @brief Implements mep.dap_breakpoint_lines(filename): lists the breakpoint line numbers set for a file.
 * @param L Lua state; arg 1 is the filename.
 * @return Number of values pushed (1: array of 1-indexed line numbers).
 */
int l_dap_breakpoint_lines(lua_State *L) {
    const char *filename = luaL_checkstring(L, 1);
    LuaPanelsIntList lines = ARRAY_INIT;
    editor_dap_breakpoint_lines(lua_env_editor(L), filename, panels_int_add, &lines);
    panels_push_ints(L, &lines);
    return 1;
}

// mep.termsend_candidates() -> array of terminal buffer ids currently
// shown by a pane in the active tab (ed_termsend_candidates) -- what
// kBuiltinTermSend's registration prompt offers as its default.
/**
 * @brief Implements mep.termsend_candidates(): lists terminal buffer ids currently shown by a pane in the active tab.
 * @param L Lua state.
 * @return Number of values pushed (1: array of terminal buffer ids).
 */
int l_termsend_candidates(lua_State *L) {
    LuaPanelsIntList ids = ARRAY_INIT;
    editor_termsend_candidates(lua_env_editor(L), panels_int_add, &ids);
    panels_push_ints(L, &ids);
    return 1;
}

// mep.active_todo_set(text, start) / mep.active_todo_set(nil): what the
// status bar's todo chip shows -- `text` with a live timer counting from
// `start` (Unix seconds), or the red "[No active TODO]" state when nil.
/**
 * @brief Implements mep.active_todo_set(text, start): sets (or, with nil, clears) the status bar's active-todo chip.
 * @param L Lua state; arg 1 is the todo title or nil, arg 2 the clock start as Unix seconds (defaults to now).
 * @return Number of values pushed (0).
 */
int l_active_todo_set(lua_State *L) {
    if (lua_isnoneornil(L, 1)) {
        editor_active_todo_clear(lua_env_editor(L));
        return 0;
    }
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    long long start = luaL_optinteger(L, 2, (lua_Integer)time(NULL));
    editor_active_todo_set(lua_env_editor(L), sv_make(text, len), start);
    return 0;
}

// mep.svg_view_toggle() -> bool | nil: the current .svg buffer flipped
// between the image viewer's picture and its source text
// (ed_svg_toggle_view; :SvgViewToggle). True when it now shows the
// picture, false the source, nil when the buffer is not an SVG file.
/**
 * @brief Implements mep.svg_view_toggle(): flips the current SVG buffer between picture and source.
 * @param L Lua state.
 * @return Number of values pushed (1: true picture, false source, nil not an SVG buffer).
 */
int l_svg_view_toggle(lua_State *L) {
    const int r = editor_svg_toggle_view(lua_env_editor(L));
    if (r < 0) lua_pushnil(L);
    else lua_pushboolean(L, r == 1);
    return 1;
}

// mep.set_completion_keyword_triggers(filetype, words): the statement-
// leading keywords (`{'import', 'from'}` for Python) after which the
// completion popup queries its source with no prefix typed yet -- see
// ed_set_completion_keyword_triggers. An empty/absent `words` clears
// the filetype's entry, restoring the plain 2+-character rule.
/**
 * @brief Implements mep.set_completion_keyword_triggers(filetype, words): registers the statement keywords that trigger completion with no prefix.
 * @param L Lua state; arg 1 is the filetype tag, arg 2 an array of keyword strings (absent or empty clears it).
 * @return Number of values pushed (0).
 */
int l_set_completion_keyword_triggers(lua_State *L) {
    const char *filetype = luaL_checkstring(L, 1);
    StrList words = STRLIST_INIT;
    if (lua_istable(L, 2)) panels_read_strings(L, 2, &words);
    editor_completion_keyword_triggers_set(lua_env_editor(L), filetype, &words);
    strlist_free(&words);
    return 0;
}

// mep.snippet_parse(body) -> lines, stops: a snippet body (an array of
// template lines) expanded exactly as mep.snippet_splice would insert it,
// without touching any buffer. `lines` is the plain text; `stops` is an
// array of {num=, s_row=, s_col=, e_row=, e_col=, choices={...}} (rows and
// cols 1-indexed into `lines`, e exclusive), ordered by num with the exit
// point ($0) last. The snippets picker's preview is built on it.
/**
 * @brief Implements mep.snippet_parse(body): expands snippet template lines into text plus tabstop positions.
 * @param L Lua state; arg 1 is the array of template lines.
 * @return Number of values pushed (2: the expanded lines and the stops).
 */
int l_snippet_parse(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    StrList body = STRLIST_INIT;
    const lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        size_t len = 0;
        const char *line = lua_tolstring(L, -1, &len);
        strlist_push(&body, line ? sv_make(line, len) : SV_LIT(""));
        lua_pop(L, 1);
    }
    StrView *views = (StrView *)xmalloc((body.len + 1) * sizeof *views);
    for (size_t i = 0; i < body.len; i++) views[i] = str_view(&body.items[i]);
    SnippetParseResult result;
    memset(&result, 0, sizeof result);
    editor_snippet_parse(views, body.len, &result);
    free(views);
    strlist_free(&body);
    panels_push_strings(L, &result.lines);
    lua_createtable(L, (int)result.fields.len, 0);
    for (size_t i = 0; i < result.fields.len; i++) {
        const SnippetParsedField *st = &result.fields.items[i];
        lua_createtable(L, 0, 6);
        lua_pushinteger(L, st->number);
        lua_setfield(L, -2, "num");
        lua_pushinteger(L, st->start.row + 1);
        lua_setfield(L, -2, "s_row");
        lua_pushinteger(L, st->start.col + 1);
        lua_setfield(L, -2, "s_col");
        lua_pushinteger(L, st->end.row + 1);
        lua_setfield(L, -2, "e_row");
        lua_pushinteger(L, st->end.col + 1);
        lua_setfield(L, -2, "e_col");
        panels_push_strings(L, &st->choices);
        lua_setfield(L, -2, "choices");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    editor_snippet_parse_free(&result);
    return 2;
}

// Persisted project-root list (Phase 16), stored at
// $XDG_DATA_HOME/mep/projects.json as {"projects": [path, ...]} natively,
// or via the `just run-wasm` loopback bridge under wasm (no real filesystem/env
// vars in that sandbox to compute the path from) -- see
// ed_list_projects/ed_add_project/ed_remove_project for the platform split.
/**
 * @brief Implements mep.project_list(): lists the persisted project-root paths.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of project paths).
 */
int l_project_list(lua_State *L) {
    StrList list = STRLIST_INIT;
    editor_list_projects(lua_env_editor(L), &list);
    lua_newtable(L);
    for (size_t i = 0; i < list.len; i++) {
        lua_pushstring(L, str_cstr(&list.items[i]));
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    strlist_free(&list);
    return 1;
}

typedef struct LuaTreeRow {
    Str path, name;
    bool is_dir, expanded;
    int depth;
} LuaTreeRow;
typedef ARRAY(LuaTreeRow) LuaTreeRowList;

static void tree_row_add(void *ctx, StrView path, StrView name, bool is_dir, int depth, bool expanded) {
    LuaTreeRowList *rows = (LuaTreeRowList *)ctx;
    LuaTreeRow row = {str_from(path), str_from(name), is_dir, expanded, depth};
    array_push(rows, row);
}

// mep.tree_build_rows(root, expanded_list, show_hidden, ignored_list) ->
// array of {path=, name=, is_dir=, depth=, expanded=}: see
// ed_build_file_tree_rows. `expanded_list`/`ignored_list` are plain
// arrays of path strings (the caller's own mep_tree_expanded/
// mep_tree_ignored tables, flattened via `for k in pairs(t) do ... end`
// since Lua set-membership tables aren't naturally iterable as C arrays).
/**
 * @brief Implements mep.tree_build_rows(root, expanded_list, show_hidden, ignored_list): builds the flattened row list for the file-tree sidebar.
 * @param L Lua state; arg 1 is the root directory, arg 2 an array of expanded directory paths, arg 3 whether to show hidden entries, arg 4 an array of ignored paths.
 * @return Number of values pushed (1: the array of {path=, name=, is_dir=, depth=, expanded=} rows).
 */
int l_tree_build_rows(lua_State *L) {
    const char *root = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    bool show_hidden = lua_toboolean(L, 3);
    luaL_checktype(L, 4, LUA_TTABLE);
    StrList expanded = STRLIST_INIT, ignored = STRLIST_INIT;
    panels_read_strings(L, 2, &expanded);
    panels_read_strings(L, 4, &ignored);
    LuaTreeRowList rows = ARRAY_INIT;
    editor_file_tree_rows(lua_env_editor(L), root, &expanded, show_hidden, &ignored, tree_row_add, &rows);
    strlist_free(&expanded);
    strlist_free(&ignored);
    lua_createtable(L, (int)rows.len, 0);
    for (size_t i = 0; i < rows.len; i++) {
        lua_createtable(L, 0, 5);
        lua_pushlstring(L, str_cstr(&rows.items[i].path), rows.items[i].path.len);
        lua_setfield(L, -2, "path");
        lua_pushlstring(L, str_cstr(&rows.items[i].name), rows.items[i].name.len);
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, rows.items[i].is_dir);
        lua_setfield(L, -2, "is_dir");
        lua_pushinteger(L, rows.items[i].depth);
        lua_setfield(L, -2, "depth");
        lua_pushboolean(L, rows.items[i].expanded);
        lua_setfield(L, -2, "expanded");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    for (size_t i = 0; i < rows.len; i++) {
        str_free(&rows.items[i].path);
        str_free(&rows.items[i].name);
    }
    array_free(&rows);
    return 1;
}

// Pushes `s`, or nil when it is empty, and frees it.
static void push_or_nil(lua_State *L, Str *s) {
    if (s->len == 0) lua_pushnil(L);
    else lua_pushlstring(L, str_cstr(s), s->len);
    str_free(s);
}

// mep.project_readme_path(dir) -> path or nil: see ed_project_readme_path.
/**
 * @brief Implements mep.project_readme_path(dir): finds a directory's README file, if any.
 * @param L Lua state; arg 1 is the directory path.
 * @return Number of values pushed (1: the README path, or nil if none was found).
 */
int l_project_readme_path(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    Str path = STR_INIT;
    editor_project_readme_path(lua_env_editor(L), dir, &path);
    push_or_nil(L, &path);
    return 1;
}

// mep.url_under_cursor() -> string or nil: see ed_url_under_cursor.
// Bound directly, no wrapper.
/**
 * @brief Implements mep.url_under_cursor(): returns the URL under the cursor, if any.
 * @param L Lua state.
 * @return Number of values pushed (1: the URL string, or nil if the cursor isn't over one).
 */
int l_url_under_cursor(lua_State *L) {
    Str url = STR_INIT;
    editor_url_under_cursor(lua_env_editor(L), &url);
    push_or_nil(L, &url);
    return 1;
}

// mep.list_urls_scan() -> array of URL strings: see ed_list_urls.
// kBuiltinTextTools' own mep.list_urls (builtin_lua.c) wraps this with the
// picker.
/**
 * @brief Implements mep.list_urls_scan(): scans the current buffer for URLs.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of URL strings found).
 */
int l_list_urls_scan(lua_State *L) {
    StrList urls = STRLIST_INIT;
    editor_list_urls(lua_env_editor(L), &urls);
    panels_push_strings(L, &urls);
    strlist_free(&urls);
    return 1;
}

// --- mep.settings_open -------------------------------------------------------

static void settings_rows_box_free(void *payload) { editor_setting_rows_free((EditorSettingRowList *)payload); }

// One string field of the row table on top of the stack, with a fallback
// (std::string(const char *): a NUL ends it).
static void settings_field_str(lua_State *L, const char *name, const char *fallback, Str *out) {
    lua_getfield(L, -1, name);
    const char *v = lua_tostring(L, -1);
    str_set(out, sv_from_cstr(v ? v : fallback));
    lua_pop(L, 1);
}

static double settings_field_num(lua_State *L, const char *name, double fallback) {
    lua_getfield(L, -1, name);
    const double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : fallback;
    lua_pop(L, 1);
    return v;
}

static bool settings_field_bool(lua_State *L, const char *name) {
    lua_getfield(L, -1, name);
    const bool v = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return v;
}

// One array-of-strings field of the row table on top of the stack; nil
// (and non-string) entries read as "".
static void settings_field_strings(lua_State *L, const char *name, StrList *out) {
    lua_getfield(L, -1, name);
    if (lua_istable(L, -1)) {
        const lua_Integer n = (lua_Integer)lua_rawlen(L, -1);
        for (lua_Integer a = 1; a <= n; a++) {
            lua_rawgeti(L, -1, a);
            const char *v = lua_tostring(L, -1);
            strlist_push_cstr(out, v ? v : "");
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

static void strlist_insert_front_empty(StrList *list) {
    strlist_push(list, SV_LIT(""));
    const Str empty = list->items[list->len - 1];
    memmove(list->items + 1, list->items, (list->len - 1) * sizeof *list->items);
    list->items[0] = empty;
}

// mep.settings_open(specs, on_change): opens the typed-settings popup on
// mep's own preferences. `specs` is an array of row tables:
//   {key=, label=, kind='choice'|'number'|'text'|'switch', value=,
//    section=, hint=, choices={...}, min=, max=, step=, default=,
//    list=, labels={...}, groups={...}, preview=, allow_custom=, wide=}
// `value` is the option's CURRENT value as a string, "" meaning unset (the
// popup draws that as "--"). on_change(key, value, commit) fires per row:
// commit=true means "apply and save", commit=false means "apply only" --
// a drop-down's live preview, where a value is being tried on rather than
// chosen, so moving over 20 colour schemes re-tints the UI 20 times and
// writes settings.json none. The Lua side owns both, so nothing about
// which options exist or how they are stored lives in C.
//
// The second group of fields is presentation, and all of it is optional:
//   list          pick from a list that opens over the panel, instead of
//                 stepping the value in place with Ctrl-N/Ctrl-P
//   labels        display text per `choices` entry (a model id is not
//                 what a person recognises the model by)
//   groups        a heading above an entry, "" to continue the previous
//                 one -- "Anthropic" / "OpenAI" over a model list
//   preview       apply each choice as the highlight moves; Escape then
//                 cancels and puts the original back
//   allow_custom  a filter matching no choice commits as typed, for a
//                 list that cannot be exhaustive (OpenAI-compatible
//                 servers have their own model names)
//   wide          draw a text row as a wrapped box across the panel's
//                 width, for a value that is prose rather than a word
//
// The widget is the one org blocks use for their header arguments (see
// ed_begin_settings_panel): dropdowns cycled with Ctrl-N/Ctrl-P,
// stepped numbers, text fields, section headings and a per-row hint.
/**
 * @brief Implements mep.settings_open(specs, on_change): opens the typed-settings popup on mep's preferences.
 * @param L Lua state; arg 1 the array of row specs, optional arg 2 an on_change(key, value) function.
 * @return Number of values pushed (0).
 */
int l_settings_open(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    int on_change_ref = 0;
    if (lua_gettop(L) >= 2 && lua_isfunction(L, 2)) {
        lua_pushvalue(L, 2);
        on_change_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    const bool has_title = lua_gettop(L) >= 3 && lua_isstring(L, 3);
    // The rows live in a Lua-owned box: a row table's __index may raise.
    EditorSettingRowList *rows =
        (EditorSettingRowList *)lua_env_box_new(L, sizeof(EditorSettingRowList), settings_rows_box_free);
    Str kind = STR_INIT;
    const lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            continue;
        }
        EditorSettingRow *row = editor_setting_rows_push(rows);
        OrgDocHeaderArgSpec *spec = &row->spec;
        settings_field_str(L, "key", "", &spec->key);
        if (spec->key.len == 0 || str_cstr(&spec->key)[0] == '\0') {  // a row with no key reports nothing
            editor_setting_row_free(&rows->items[--rows->len]);
            lua_pop(L, 1);
            continue;
        }
        settings_field_str(L, "section", "", &spec->section);
        settings_field_str(L, "label", str_cstr(&spec->key), &spec->label);
        settings_field_str(L, "hint", "", &spec->hint);
        settings_field_str(L, "value", "", &row->value);
        settings_field_str(L, "kind", "text", &kind);
        const char *k = str_cstr(&kind);
        if (strcmp(k, "choice") == 0) spec->kind = ORG_HEADER_ARG_CHOICE;
        else if (strcmp(k, "number") == 0) spec->kind = ORG_HEADER_ARG_NUMBER;
        else if (strcmp(k, "switch") == 0) spec->kind = ORG_HEADER_ARG_SWITCH;
        else spec->kind = ORG_HEADER_ARG_TEXT;
        if (spec->kind == ORG_HEADER_ARG_NUMBER) {
            spec->min_value = settings_field_num(L, "min", 0.0);
            spec->max_value = settings_field_num(L, "max", 0.0);
            spec->step = settings_field_num(L, "step", 1.0);
            spec->default_value = settings_field_num(L, "default", 0.0);
        }
        settings_field_strings(L, "choices", &spec->choices);
        // Presentation, all opt-in (see OrgHeaderArgSpec): `list` opens a
        // drop-down instead of cycling in place, `labels`/`groups` give
        // its entries readable names and headings, `preview` applies each
        // as the highlight moves, `allow_custom` lets a filter matching
        // nothing be committed as typed, and `wide` draws a text row as a
        // box across the panel rather than a field in the value column.
        spec->list_popup = settings_field_bool(L, "list");
        spec->live_preview = settings_field_bool(L, "preview");
        spec->allow_custom = settings_field_bool(L, "allow_custom");
        spec->wide_text = settings_field_bool(L, "wide");
        settings_field_strings(L, "labels", &spec->choice_labels);
        settings_field_strings(L, "groups", &spec->choice_groups);
        // A choice row's list must start with "" -- the widget uses the
        // empty first entry as "not set", which is how a setting left to
        // mep's own default stays distinguishable from one explicitly
        // pinned to the same value. Added here so every caller does not
        // have to remember it. `labels`/`groups` are positional, so they
        // shift with it (only when the caller supplied them at all).
        if (spec->kind == ORG_HEADER_ARG_CHOICE && (spec->choices.len == 0 || spec->choices.items[0].len != 0)) {
            strlist_insert_front_empty(&spec->choices);
            if (spec->choice_labels.len) strlist_insert_front_empty(&spec->choice_labels);
            if (spec->choice_groups.len) strlist_insert_front_empty(&spec->choice_groups);
        }
        lua_pop(L, 1);
    }
    str_free(&kind);
    const char *title = has_title ? lua_tostring(L, 3) : "Settings";
    editor_settings_begin_panel(lua_env_editor(L), rows, sv_from_cstr(title), on_change_ref);
    lua_env_box_free(rows);
    return 0;
}

// --- Inline suggestion / "ghost text" (kBuiltinCopilot) ---------------
// These (over ed_set_inline_suggestion and friends) are the whole C
// surface the Copilot module needs: everything protocol-shaped
// (which server, which request, what the response means) stays in Lua.

// mep.set_inline_suggestion(text [, row, col]): show `text` dimmed at the
// cursor, as if it were already typed. row/col (1-based row, 1-based col,
// matching mep.cursor()) anchor it; omitted, the current cursor is used.
// An empty/absent text clears it.
int l_set_inline_suggestion(lua_State *L) {
    size_t len = 0;
    const char *text = lua_isnoneornil(L, 1) ? "" : luaL_checklstring(L, 1, &len);
    EditorState *ed = lua_env_editor(L);
    int row0 = 0, col0 = 0;
    editor_lua_cursor(ed, &row0, &col0);
    int row = row0 + 1, col = col0 + 1;
    if (lua_isnumber(L, 2)) row = (int)lua_tointeger(L, 2);
    if (lua_isnumber(L, 3)) col = (int)lua_tointeger(L, 3);
    editor_inline_suggestion_set(ed, sv_make(text, len), row - 1, col - 1);
    return 0;
}

// mep.inline_suggestion() -> text, visible. `text` is whatever is left of
// the suggestion (a partial accept or typing through it trims the front),
// "" if there is none; `visible` is false while it's anchored somewhere
// the cursor no longer is.
int l_inline_suggestion(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    const StrView text = editor_inline_suggestion_text(ed);
    lua_pushlstring(L, text.ptr, text.len);
    lua_pushboolean(L, editor_inline_suggestion_visible(ed));
    return 2;
}

// mep.accept_inline_suggestion([what]) -> bool. `what` is 'all' (default),
// 'word' or 'line'. Exposed for user mappings; the built-in Tab/Alt-Right
// keys go straight to the same Editor methods (HandleInsertInput).
int l_accept_inline_suggestion(lua_State *L) {
    const char *what = luaL_optstring(L, 1, "all");
    EditorState *ed = lua_env_editor(L);
    bool ok = false;
    if (strcmp(what, "word") == 0) {
        ok = editor_inline_suggestion_accept_partial(ed, false) > 0;
    } else if (strcmp(what, "line") == 0) {
        ok = editor_inline_suggestion_accept_partial(ed, true) > 0;
    } else {
        ok = editor_inline_suggestion_accept(ed);
    }
    lua_pushboolean(L, ok);
    return 1;
}

typedef struct LuaQuickJumpMatch {
    int pane_id, row, col;
    Str label;
} LuaQuickJumpMatch;
typedef ARRAY(LuaQuickJumpMatch) LuaQuickJumpMatchList;

static void quick_jump_add(void *ctx, int pane_id, int row, int col, const char *label) {
    LuaQuickJumpMatchList *list = (LuaQuickJumpMatchList *)ctx;
    LuaQuickJumpMatch m = {pane_id, row, col, str_from_cstr(label)};
    array_push(list, m);
}

// mep.quick_jump_matches() -> array of {pane_id=, row=, col=, label=}
// (row/col 1-indexed like mep.cursor(); label "" for an unlabeled match),
// active pane's matches first -- empty when quick jump isn't active.
int l_quick_jump_matches(lua_State *L) {
    lua_newtable(L);
    LuaQuickJumpMatchList list = ARRAY_INIT;
    if (!editor_quick_jump_matches(lua_env_editor(L), quick_jump_add, &list)) return 1;
    for (size_t i = 0; i < list.len; i++) {
        lua_newtable(L);
        lua_pushinteger(L, list.items[i].pane_id);
        lua_setfield(L, -2, "pane_id");
        lua_pushinteger(L, list.items[i].row + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, list.items[i].col + 1);
        lua_setfield(L, -2, "col");
        lua_pushstring(L, str_cstr(&list.items[i].label));
        lua_setfield(L, -2, "label");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    for (size_t i = 0; i < list.len; i++) str_free(&list.items[i].label);
    array_free(&list);
    return 1;
}

// mep.font_size() -> the current editor pixel font size (g_font_size,
// pure_c/main.c -- Ctrl+=/Ctrl+- adjust it). kBuiltinOrgLatex uses this to pick
// a rasterization DPI that keeps a rendered fragment's glyphs visually
// close to surrounding buffer text, and to replicate LineHeight()'s own
// `font_size + 6` formula for its own slot-count math (the editor core has no
// pixel/font-metric knowledge of its own to do this instead).
/**
 * @brief Implements mep.font_size(): returns the current editor pixel font size.
 * @param L Lua state.
 * @return Number of values pushed (1: the font size in pixels).
 */
int l_font_size(lua_State *L) {
    // With a number, a setter: the interface zoom Ctrl+Shift+=/- drives,
    // so the Settings panel can show and change it as a row rather than
    // it only being reachable by keystroke. SetFontSizePx clamps to the
    // build's own limits and schedules the font re-bake, so there is
    // nothing to validate here.
    if (lua_gettop(L) >= 1 && lua_isnumber(L, 1)) editor_set_font_size_px((float)lua_tonumber(L, 1));
    lua_pushnumber(L, (double)editor_font_size_px());
    return 1;
}

// mep.frame_stats(): {work=, hooks=, draw=, swap=, clock=, frames=} for the last
// complete frame, in ms (editor_last_frame_stats) -- the benchmark harness's view
// of what a frame cost (`clock`: when it ended, as mep.clock() counts), independent of vsync and idle throttling.
int l_frame_stats(lua_State *L) {
    double ms[5];
    unsigned long frames = 0;
    editor_last_frame_stats(lua_env_editor(L), ms, &frames);
    lua_createtable(L, 0, 6);
    lua_pushnumber(L, ms[0]);
    lua_setfield(L, -2, "work");
    lua_pushnumber(L, ms[1]);
    lua_setfield(L, -2, "hooks");
    lua_pushnumber(L, ms[2]);
    lua_setfield(L, -2, "draw");
    lua_pushnumber(L, ms[3]);
    lua_setfield(L, -2, "swap");
    lua_pushnumber(L, ms[4]);
    lua_setfield(L, -2, "clock");
    lua_pushinteger(L, (lua_Integer)frames);
    lua_setfield(L, -2, "frames");
    return 1;
}

// mep.icon_for_file(name) -> a short ASCII glyph (Phase 10).
int l_icon_for_file(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    Str icon = STR_INIT;
    editor_icon_for_filename(name, &icon);
    lua_pushstring(L, str_cstr(&icon));
    str_free(&icon);
    return 1;
}

// mep.fuzzy_score(str, query) -> score (-1 if no match), positions (1-indexed array).
int l_fuzzy_score(lua_State *L) {
    const char *str = luaL_checkstring(L, 1);
    const char *query = luaL_checkstring(L, 2);
    const size_t str_len = strlen(str), query_len = strlen(query);
    size_t n = str_len < query_len ? str_len : query_len;
    int *positions = n ? (int *)xcalloc(n, sizeof *positions) : NULL;
    const int score = editor_picker_fuzzy_score(sv_make(str, str_len), sv_make(query, query_len), positions);
    if (score < 0) n = 0;
    lua_pushinteger(L, score);
    lua_newtable(L);
    for (size_t i = 0; i < n; i++) {
        lua_pushinteger(L, positions[i] + 1);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    free(positions);
    return 2;
}
