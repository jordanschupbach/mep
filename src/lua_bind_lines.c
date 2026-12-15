// mep.* bindings over the current buffer's lines and the buffer list:
// line ranges and text, background buffers' lines, files read through
// open buffers or from disk, unsaved/changed buffers, and the LaTeX maths
// test the snippet engine asks per keystroke (the C++ editor through
// editor_bridge.h).

#include "lua_bind_lines.h"

#include "base/mem.h"
#include "base/str.h"
#include "editor_bridge.h"
#include "editor_buffer_core.h"
#include "editor_normal.h"
#include "editor_state.h"
#include "lua_env.h"
#include "text_diff.h"

#include "lauxlib.h"
#include "lua.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef ARRAY(int) LuaLinesIntList;

static const BufferCore *current_buffer(EditorState *ed) {
    return editor_buffer_core_at(ed, editor_current_buffer_id(ed));
}

static void push_strlist(lua_State *L, const StrList *list) {
    lua_createtable(L, (int)list->len, 0);
    for (size_t i = 0; i < list->len; i++) {
        lua_pushlstring(L, str_cstr(&list->items[i]), list->items[i].len);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
}

static void int_list_add(void *ctx, int value) {
    LuaLinesIntList *list = (LuaLinesIntList *)ctx;
    array_push(list, value);
}

static void push_int_list(lua_State *L, LuaLinesIntList *list) {
    lua_createtable(L, (int)list->len, 0);
    for (size_t i = 0; i < list->len; i++) {
        lua_pushinteger(L, list->items[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    array_free(list);
}

// Validates every element of the array at `idx` as luaL_optstring would
// read it (nil -> ""), so a later copying pass cannot raise.
static lua_Integer check_opt_strings(lua_State *L, int idx) {
    const lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        luaL_optstring(L, -1, "");
        lua_pop(L, 1);
    }
    return n;
}

// The array at `idx` (already checked) as C strings: nil reads "", a
// string with a NUL ends there (the strings were std::string(const char *)).
static void read_opt_strings(lua_State *L, int idx, lua_Integer n, StrList *out) {
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        strlist_push_cstr(out, luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
}

// mep.replace_lines(start, end, lines): replaces lines [start, end)
// (1-indexed, end exclusive) with the given array of strings.
/**
 * @brief Implements mep.replace_lines(start, end, lines): replaces a 1-indexed, end-exclusive line range with a new set of lines.
 * @param L Lua state; arg 1 is the 1-indexed start row, arg 2 the 1-indexed exclusive end row, arg 3 an array of replacement strings.
 * @return Number of values pushed (0).
 */
int l_replace_lines(lua_State *L) {
    int start_row = (int)luaL_checkinteger(L, 1) - 1;
    int end_row = (int)luaL_checkinteger(L, 2) - 1;
    luaL_checktype(L, 3, LUA_TTABLE);
    const lua_Integer n = check_opt_strings(L, 3);
    StrList lines = STRLIST_INIT;
    read_opt_strings(L, 3, n, &lines);
    editor_lua_replace_lines(lua_env_editor(L), start_row, end_row, &lines);
    strlist_free(&lines);
    return 0;
}

// mep.visual_range() -> nil | {start_row, start_col, end_row, end_col, kind}.
// The current Visual selection's endpoints, normalized to buffer order
// (start <= end) and 1-indexed like every other row/col in the Lua API;
// `kind` is 'char'/'line'/'block'. nil when no Visual mode is active.
// This is the coordinate-level complement to mep.visual_selection()'s
// text-only view: consumers that rewrite the selected *lines* in place
// (e.g. kBuiltinSpell's duplicate-word dedupe over a line range, via one
// mep.replace_lines call = one undo step) need the range, not the text.
// Like visual_selection it is read-only: no register write, selection
// left untouched. For 'block', start_col/end_col are the rectangle's
// left/right columns (end_col is the line length side when the block is
// in to-end-of-line mode -- callers treating it linewise can ignore cols).
/**
 * @brief Implements mep.visual_range(): returns the current Visual selection's normalized 1-indexed endpoints and kind, or nil if none.
 * @param L Lua state.
 * @return Number of values pushed (1: a table {start_row, start_col, end_row, end_col, kind} or nil).
 */
int l_visual_range(lua_State *L) {
    int range[4];
    const int kind = editor_lua_visual_range(lua_env_editor(L), range);
    if (kind < 0) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 5);
    lua_pushinteger(L, range[0] + 1);
    lua_setfield(L, -2, "start_row");
    lua_pushinteger(L, range[1] + 1);
    lua_setfield(L, -2, "start_col");
    lua_pushinteger(L, range[2] + 1);
    lua_setfield(L, -2, "end_row");
    lua_pushinteger(L, range[3] + 1);
    lua_setfield(L, -2, "end_col");
    lua_pushstring(L, kind == 2 ? "block" : kind == 1 ? "line" : "char");
    lua_setfield(L, -2, "kind");
    return 1;
}

/**
 * @brief Implements mep.insert_text(text): inserts text at the cursor position.
 * @param L Lua state; arg 1 is the text to insert.
 * @return Number of values pushed (0).
 */
int l_insert_text(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    editor_lua_insert_text(lua_env_editor(L), sv_make(s, len));
    return 0;
}

// mep.buffer_text() -> the current buffer as one string (see CurrentBufferText).
int l_buffer_text(lua_State *L) {
    Str text = strlist_join(&current_buffer(lua_env_editor(L))->lines, SV_LIT("\n"));
    lua_pushlstring(L, str_cstr(&text), text.len);
    str_free(&text);
    return 1;
}

// mep.get_lines([first[, last]]) -> array of the current buffer's lines
// first..last (1-indexed, inclusive, clamped; default the whole buffer) --
// one call where a loop of mep.get_line made a C call per line.
int l_get_lines(lua_State *L) {
    const StrList *lines = &current_buffer(lua_env_editor(L))->lines;
    const lua_Integer n = (lua_Integer)lines->len;
    lua_Integer first = luaL_optinteger(L, 1, 1);
    lua_Integer last = luaL_optinteger(L, 2, n);
    if (first < 1) first = 1;
    if (last > n) last = n;
    lua_createtable(L, last - first + 1 > 0 ? (int)(last - first + 1) : 0, 0);
    for (lua_Integer i = first; i <= last; i++) {
        const Str *l = &lines->items[i - 1];
        lua_pushlstring(L, str_cstr(l), l->len);
        lua_rawseti(L, -2, i - first + 1);
    }
    return 1;
}

/** @brief Removes every non-overlapping occurrence of `pat`, left to right (Lua's gsub(pat, '') for a literal). */
static Str erase_all(StrView s, StrView pat) {
    Str out = STR_INIT;
    str_reserve(&out, s.len);
    for (size_t i = 0; i < s.len;) {
        if (s.len - i >= pat.len && memcmp(s.ptr + i, pat.ptr, pat.len) == 0) {
            i += pat.len;
            continue;
        }
        str_push(&out, s.ptr[i++]);
    }
    return out;
}

static bool is_math_env(StrView name) {
    static const char *const kEnvs[] = {"equation", "align",   "alignat", "gather",  "multline",
                                        "flalign",  "math",    "displaymath", "array", "cases",
                                        "matrix",   "pmatrix", "bmatrix", "Bmatrix", "vmatrix",
                                        "Vmatrix",  "smallmatrix", "split", "aligned", "gathered"};
    for (size_t i = 0; i < sizeof kEnvs / sizeof kEnvs[0]; i++)
        if (sv_eq(name, sv_from_cstr(kEnvs[i]))) return true;
    return false;
}

static bool is_alpha_byte(char c) { return isalpha((unsigned char)c) != 0; }

static size_t find_dollar_or_backslash(StrView text, size_t from) {
    for (size_t i = from; i < text.len; i++)
        if (text.ptr[i] == '$' || text.ptr[i] == '\\') return i;
    return SV_NPOS;
}

/**
 * @brief Implements mep.in_mathzone(row, col): whether the text before a 1-indexed position is inside LaTeX maths.
 * @param L Lua state; arg 1 the 1-indexed row, arg 2 the 1-indexed column (bytes before it are read).
 * @return Number of values pushed (1: the flag).
 *
 * kBuiltinMathSnippets' mep_in_mathzone, rule for rule (its comment says
 * what each rule is for): up to 500 rows back, a blank line or headline
 * closes `$`/`\(`/`\[`, a maths environment's depth carries across them,
 * `\\` and `\$` are dropped first. In Lua it walked every character of
 * those rows, up to three times a keystroke, which under a table full of
 * formulas was a large part of what typing cost.
 */
int l_in_mathzone(lua_State *L) {
    const int row = (int)luaL_checkinteger(L, 1);
    const lua_Integer col = luaL_checkinteger(L, 2);
    const StrList *lines = &current_buffer(lua_env_editor(L))->lines;
    bool inl = false, display = false;
    int depth = 0;
    for (int r = row - 500 > 1 ? row - 500 : 1; r <= row; r++) {
        StrView line = SV_LIT("");
        if (r - 1 >= 0 && (size_t)(r - 1) < lines->len) line = str_view(&lines->items[r - 1]);
        if (r == row) {
            if (col - 1 <= 0) line.len = 0;
            else if (col - 1 < (lua_Integer)line.len) line.len = (size_t)(col - 1);
        }
        size_t k = 0;
        while (k < line.len && isspace((unsigned char)line.ptr[k])) k++;
        size_t stars = 0;
        while (stars < line.len && line.ptr[stars] == '*') stars++;
        if (k == line.len || (stars > 0 && stars < line.len && isspace((unsigned char)line.ptr[stars]))) {
            inl = false;
            display = false;
        }
        Str once = erase_all(line, SV_LIT("\\\\"));
        Str stripped = erase_all(str_view(&once), SV_LIT("\\$"));
        str_free(&once);
        const StrView text = str_view(&stripped);
        const size_t n = text.len;
        for (size_t i = find_dollar_or_backslash(text, 0); i < n; i = find_dollar_or_backslash(text, i)) {
            if (text.ptr[i] == '$') {
                if (i + 1 < n && text.ptr[i + 1] == '$') {
                    display = !display;
                    i += 2;
                } else {
                    inl = !inl;
                    i += 1;
                }
                continue;
            }
            const char d = i + 1 < n ? text.ptr[i + 1] : '\0';
            if (d == '(' || d == '[') {
                display = true;
                i += 2;
                continue;
            }
            if (d == ')' || d == ']') {
                display = false;
                i += 2;
                continue;
            }
            // `\kw{name}` or `\kw{name*}`: Lua's '^\\(%a+){(%a+)%*?}()'.
            size_t j = i + 1;
            while (j < n && is_alpha_byte(text.ptr[j])) j++;
            const StrView kw = sv_make(text.ptr + i + 1, j - i - 1);
            bool matched = false;
            if (kw.len && j < n && text.ptr[j] == '{') {
                size_t q = j + 1;
                while (q < n && is_alpha_byte(text.ptr[q])) q++;
                const StrView name = sv_make(text.ptr + j + 1, q - j - 1);
                if (name.len && q < n && text.ptr[q] == '*') q++;
                if (name.len && q < n && text.ptr[q] == '}' && is_math_env(name)) {
                    if (sv_eq(kw, SV_LIT("begin"))) {
                        depth++;
                        matched = true;
                    } else if (sv_eq(kw, SV_LIT("end"))) {
                        depth = depth - 1 > 0 ? depth - 1 : 0;
                        matched = true;
                    }
                    if (matched) i = q + 1;
                }
            }
            if (!matched) i += 1;
        }
        str_free(&stripped);
    }
    lua_pushboolean(L, inl || display || depth > 0);
    return 1;
}

// mep.buffer_set_lines(buffer_id, lines, reset_undo?) (Part VI Phase 27).
/**
 * @brief Implements mep.buffer_set_lines(buffer_id, lines): replaces the entire contents of a (possibly background) buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 an array of replacement line strings.
 * @return Number of values pushed (0).
 */
int l_buffer_set_lines(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    const lua_Integer n = check_opt_strings(L, 2);
    StrList lines = STRLIST_INIT;
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, 2, i);
        const char *line = lua_tostring(L, -1);
        strlist_push_cstr(&lines, line ? line : "");
        lua_pop(L, 1);
    }
    editor_lua_set_buffer_lines(lua_env_editor(L), buffer_id, &lines, lua_toboolean(L, 3));
    strlist_free(&lines);
    return 0;
}

// mep.buffer_get_lines(buffer_id) -> array of a specific (possibly
// background) buffer's lines, or nil for an out-of-range id --
// mep.buffer_set_lines' read-side counterpart. kBuiltinFileTree's oil-style
// directory buffers are the first caller: their :w hook can fire for a
// buffer that isn't the active pane's (:wa), so mep.get_line won't do.
/**
 * @brief Implements mep.buffer_get_lines(buffer_id): returns a buffer's lines.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: the array of lines, or nil).
 */
int l_buffer_get_lines(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    EditorState *ed = lua_env_editor(L);
    if (buffer_id < 0 || (size_t)buffer_id >= ed->buffers_.len) {
        lua_pushnil(L);
        return 1;
    }
    push_strlist(L, &editor_buffer_core_at(ed, buffer_id)->lines);
    return 1;
}

// mep.read_lines(path [, max_lines]) -> array of lines, or nil if the
// file is neither open in a buffer nor readable. Prefers an open buffer's
// live (possibly unsaved) lines -- see Editor::ReadLinesForPath.
/**
 * @brief Implements mep.read_lines(path, max_lines): returns a file's lines, preferring an open buffer's live contents.
 * @param L Lua state; arg 1 is the path, optional arg 2 caps the line count (a trailing "..." marks truncation).
 * @return Number of values pushed (1: the array of lines, or nil).
 */
int l_read_lines(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    int max_lines = (int)luaL_optinteger(L, 2, 0);
    StrList lines = STRLIST_INIT;
    if (!editor_read_lines_for_path(lua_env_editor(L), path, max_lines, &lines)) {
        strlist_free(&lines);
        lua_pushnil(L);
        return 1;
    }
    push_strlist(L, &lines);
    strlist_free(&lines);
    return 1;
}

// mep.read_disk_lines(path) -> array of lines, or nil. Always reads the file
// on disk, even when it's open as a buffer with unsaved edits (unlike
// mep.read_lines). The save/discard popup diffs against this.
int l_read_disk_lines(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    StrList lines = STRLIST_INIT;
    if (!editor_read_disk_lines(lua_env_editor(L), path, &lines)) {
        strlist_free(&lines);
        lua_pushnil(L);
        return 1;
    }
    push_strlist(L, &lines);
    strlist_free(&lines);
    return 1;
}

int l_filename(lua_State *L) {
    lua_pushstring(L, str_cstr(&current_buffer(lua_env_editor(L))->filename));
    return 1;
}

typedef struct LuaUnsavedBuffer {
    int id;
    Str name;
} LuaUnsavedBuffer;
typedef ARRAY(LuaUnsavedBuffer) LuaUnsavedBufferList;

static void unsaved_add(void *ctx, int id, StrView name) {
    LuaUnsavedBufferList *list = (LuaUnsavedBufferList *)ctx;
    LuaUnsavedBuffer b = {id, str_from(name)};
    array_push(list, b);
}

// mep.unsaved_buffers() -> array of {id=, name=}: every buffer with unsaved
// changes a normal save could clear (Editor::IsUnsavedForQuit). Same skip
// set as the :qa guard, so the popup and the guard never disagree.
int l_unsaved_buffers(lua_State *L) {
    LuaUnsavedBufferList list = ARRAY_INIT;
    editor_unsaved_buffers(lua_env_editor(L), unsaved_add, &list);
    lua_createtable(L, (int)list.len, 0);
    for (size_t i = 0; i < list.len; i++) {
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, list.items[i].id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, str_cstr(&list.items[i].name));
        lua_setfield(L, -2, "name");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    for (size_t i = 0; i < list.len; i++) str_free(&list.items[i].name);
    array_free(&list);
    return 1;
}

// mep.reload_changed_buffers([root]) -> reloaded_count, conflicts
// Re-reads every unmodified buffer under `root` whose file changed on disk;
// `conflicts` is an array of display names of the buffers that changed on
// disk but hold unsaved edits, so were deliberately left alone. What the git
// integration calls after any command that rewrites the working tree -- mep
// watches no files, so that moment is the only notification there is.
int l_reload_changed_buffers(lua_State *L) {
    const char *root = luaL_optstring(L, 1, "");
    StrList conflicts = STRLIST_INIT;
    const int reloaded = editor_reload_changed_buffers_under(lua_env_editor(L), root, &conflicts);
    lua_pushinteger(L, reloaded);
    push_strlist(L, &conflicts);
    strlist_free(&conflicts);
    return 2;
}

// mep.buffer_list() -> array of {display=label, data=buffer_id (as string)}.
/**
 * @brief Implements mep.buffer_list(): lists every open buffer as {display=, data=} picker items.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of buffer entries).
 */
int l_buffer_list(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    // Workspace-scoped by default (WORKSPACES_PLAN.md Phase 4);
    // mep.buffer_list(true) lists every workspace's buffers.
    const bool all = lua_toboolean(L, 1) != 0;
    const int n = (int)ed->buffers_.len;
    lua_newtable(L);
    int out_i = 1;
    Str label = STR_INIT;
    for (int id = 0; id < n; id++) {
        if (!all && !editor_buffer_in_active_workspace(ed, id)) continue;
        editor_buffer_label_for_lua(ed, id, &label);
        if (!label.len) continue;
        lua_newtable(L);
        lua_pushstring(L, str_cstr(&label));
        lua_setfield(L, -2, "display");
        lua_pushfstring(L, "%d", id);
        lua_setfield(L, -2, "data");
        lua_rawseti(L, -2, out_i++);
    }
    str_free(&label);
    return 1;
}

// mep.pane_buffers() -> array of buffer ids currently shown by a pane in
// the active tab's own split layout (Editor::PaneBuffersInActiveTab) --
// for a script that wants to "find an already-open terminal pane"
// without spawning one itself (kBuiltinTermSend).
/**
 * @brief Implements mep.pane_buffers(): lists the buffer ids shown by panes in the active tab's split layout.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of buffer ids).
 */
int l_pane_buffers(lua_State *L) {
    LuaLinesIntList ids = ARRAY_INIT;
    editor_pane_buffers_in_active_tab(lua_env_editor(L), int_list_add, &ids);
    push_int_list(L, &ids);
    return 1;
}

// mep.buffer_set_on_key(buffer_id, fn): fn(key) is offered every plain
// Normal-mode keypress (a one-character string) while `buffer_id` is the
// active pane's buffer and no operator/count/prefix is pending; returning
// true swallows the key, anything else lets the builtin command run
// (Editor::SetBufferOnKey's own comment, editor.h). Pass nil to clear.
/**
 * @brief Implements mep.buffer_set_on_key(buffer_id, fn): registers a buffer-scoped Normal-mode key filter.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the callback function (or nil to clear).
 * @return Number of values pushed (0).
 */
int l_buffer_set_on_key(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    int ref = 0;
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2);
        ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    editor_buffer_hook_set(lua_env_editor(L), EDITOR_HOOK_KEY, buffer_id, ref);
    return 0;
}

int l_diff_lines(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TTABLE);
    const lua_Integer na = check_opt_strings(L, 1);
    const lua_Integer nb = check_opt_strings(L, 2);
    StrList a = STRLIST_INIT, b = STRLIST_INIT;
    read_opt_strings(L, 1, na, &a);
    read_opt_strings(L, 2, nb, &b);
    StrView *va = (StrView *)xmalloc((a.len + b.len + 1) * sizeof *va);
    StrView *vb = va + a.len;
    for (size_t i = 0; i < a.len; i++) va[i] = str_view(&a.items[i]);
    for (size_t i = 0; i < b.len; i++) vb[i] = str_view(&b.items[i]);
    TextDiffHunks hunks = {NULL, 0, 0};
    text_diff_myers(va, a.len, vb, b.len, &hunks);
    free(va);
    strlist_free(&a);
    strlist_free(&b);
    lua_newtable(L);
    for (size_t i = 0; i < hunks.len; i++) {
        lua_newtable(L);
        lua_pushinteger(L, hunks.items[i].old_start);
        lua_setfield(L, -2, "old_start");
        lua_pushinteger(L, hunks.items[i].old_count);
        lua_setfield(L, -2, "old_count");
        lua_pushinteger(L, hunks.items[i].new_start);
        lua_setfield(L, -2, "new_start");
        lua_pushinteger(L, hunks.items[i].new_count);
        lua_setfield(L, -2, "new_count");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    free(hunks.items);
    return 1;
}

// mep.file_preview_kind(path) -> kind, size: how the file preview float
// would show `path` -- "dir", "image", "pdf", "binary", "text" or
// "missing" -- and its size in bytes (0 for a directory).
/**
 * @brief Implements mep.file_preview_kind(path): classifies a path for the file preview float.
 * @param L Lua state; arg 1 is the path.
 * @return Number of values pushed (2: the kind name and the size in bytes).
 */
int l_file_preview_kind(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    Str kind = STR_INIT;
    const long long size = editor_lua_file_preview_kind(path, &kind);
    lua_pushlstring(L, str_cstr(&kind), kind.len);
    str_free(&kind);
    lua_pushinteger(L, size);
    return 2;
}
