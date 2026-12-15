// mep.completion_* and mep.snippet_* -- the completion popup and snippet
// sessions (editor_complete.c; the C++ parts through editor_bridge.h).

#include "lua_bind_complete.h"

#include "base/sort.h"
#include "editor_bridge.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

#include <string.h>

// mep.completion_scan_buffer_words(prefix) -> array of plain word
// strings: see Editor::CompletionScanBufferWords. The caller
// (kBuiltinCompletion's mep.completion_buffer_words, main.cpp) wraps each
// into {text=w, kind='buffer'} itself, after filtering against whatever
// it's already claimed via snippet trigger names.
/**
 * @brief Implements mep.completion_scan_buffer_words(prefix): scans the current buffer for words starting with a prefix.
 * @param L Lua state; arg 1 is the prefix to match.
 * @return Number of values pushed (1: array of matching word strings).
 */
int l_completion_scan_buffer_words(lua_State *L) {
    const char *prefix = luaL_checkstring(L, 1);
    StrList words = STRLIST_INIT;
    editor_completion_scan_buffer_words(lua_env_editor(L), prefix, &words);
    lua_createtable(L, (int)words.len, 0);
    for (size_t i = 0; i < words.len; i++) {
        lua_pushlstring(L, words.items[i].ptr ? words.items[i].ptr : "", words.items[i].len);
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }
    strlist_free(&words);
    return 1;
}

// mep.completion_path_prefix(prefix, col, line) -> dir, base or nil: see
// Editor::CompletionPathPrefixFor. `col` is mep.cursor()'s own 1-indexed
// convention.
/**
 * @brief Implements mep.completion_path_prefix(prefix, col, line): detects a path fragment ending at the cursor for path completion.
 * @param L Lua state; arg 1 is the text before the cursor, arg 2 the 1-indexed column, arg 3 the full line.
 * @return Number of values pushed (2: dir and base strings if a path prefix was found; 1: nil otherwise).
 */
int l_completion_path_prefix(lua_State *L) {
    const char *prefix = luaL_checkstring(L, 1);
    int col = (int)luaL_checkinteger(L, 2);
    const char *line = luaL_checkstring(L, 3);
    Str dir = STR_INIT, base = STR_INIT;
    if (!editor_completion_path_prefix(lua_env_editor(L), prefix, col, line, &dir, &base)) {
        str_free(&dir);
        str_free(&base);
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, str_cstr(&dir), dir.len);
    lua_pushlstring(L, str_cstr(&base), base.len);
    str_free(&dir);
    str_free(&base);
    return 2;
}

typedef struct RankKey {
    const char *text;  // anchored in the scratch table below
    size_t len;
    lua_Integer priority;
    lua_Integer index;
} RankKey;

static int compare_rank_keys(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const RankKey *a = (const RankKey *)pa, *b = (const RankKey *)pb;
    if (a->priority != b->priority) return a->priority < b->priority ? -1 : 1;
    if (a->len != b->len) return a->len < b->len ? -1 : 1;
    return memcmp(a->text, b->text, a->len);
}

// mep.completion_rank(items, max_items): sorts `items` (an array of
// {text=, ...} tables -- any other fields pass through untouched) by
// #text then alphabetically, capped to `max_items`. Preserves the
// original item tables verbatim (no field-shape assumptions beyond
// `text` existing) -- kBuiltinCompletion's own mep_completion_rank port.
/**
 * @brief Implements mep.completion_rank(items, max_items): sorts completion items by text length then alphabetically, capped to a maximum count.
 * @param L Lua state; arg 1 is an array of {text=, ...} item tables, optional arg 2 the maximum number of items to keep.
 * @return Number of values pushed (1: the sorted, capped array of item tables).
 */
int l_completion_rank(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_Integer max_items = luaL_optinteger(L, 2, -1);
    lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    // Both the key array and the texts live in Lua-owned memory (a userdata
    // and a scratch table), so an error from an item's __index leaks nothing.
    RankKey *keys = (RankKey *)lua_newuserdatauv(L, sizeof(RankKey) * (size_t)(n > 0 ? n : 1), 0);
    lua_createtable(L, (int)n, 0);
    const int texts = lua_gettop(L);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        lua_getfield(L, -1, "text");
        if (lua_isstring(L, -1)) {
            lua_pushstring(L, lua_tostring(L, -1));  // up to an embedded NUL, as the std::string key was
        } else {
            lua_pushliteral(L, "");
        }
        lua_rawseti(L, texts, i);
        lua_pop(L, 1);
        lua_rawgeti(L, texts, i);
        RankKey *k = &keys[i - 1];
        k->text = lua_tolstring(L, -1, &k->len);
        k->index = i;
        lua_pop(L, 1);
        lua_getfield(L, -1, "priority");
        k->priority = lua_isinteger(L, -1) ? lua_tointeger(L, -1) : 0;
        lua_pop(L, 2);
    }
    sort_stable(keys, (size_t)n, sizeof(RankKey), compare_rank_keys, NULL);
    lua_Integer out_n = (max_items >= 0 && n > max_items) ? max_items : n;
    lua_createtable(L, (int)out_n, 0);
    for (lua_Integer i = 0; i < out_n; i++) {
        lua_rawgeti(L, 1, keys[i].index);
        lua_rawseti(L, -2, (int)(i + 1));
    }
    return 1;
}

// mep.completion_invalidate(): see Editor::InvalidateCompletionQuery --
// what an async completion source calls once a response has landed, so
// the popup asks again at an unchanged cursor instead of waiting for the
// next keystroke.
/**
 * @brief Implements mep.completion_invalidate(): drops the completion popup's "already queried this prefix" throttle.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_completion_invalidate(lua_State *L) {
    editor_completion_invalidate_query(lua_env_editor(L));
    return 0;
}

// mep.completion_state() -> {open=, selected=, items={text...}}: the
// Insert-mode completion menu as it stands (selected is 1-indexed).
/**
 * @brief Implements mep.completion_state(): reports whether the completion menu is open and what it lists.
 * @param L Lua state.
 * @return Number of values pushed (1: table).
 */
int l_completion_state(lua_State *L) {
    const EditorState *ed = lua_env_editor(L);
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, ed->completion_open_);
    lua_setfield(L, -2, "open");
    lua_pushinteger(L, ed->completion_selected_ + 1);
    lua_setfield(L, -2, "selected");
    const size_t count = editor_completion_item_count(ed);
    lua_createtable(L, (int)count, 0);
    for (size_t i = 0; i < count; i++) {
        lua_pushstring(L, editor_completion_item_text(ed, i));
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }
    lua_setfield(L, -2, "items");
    return 1;
}

// mep.snippet_splice(row, before, after, body): see Editor::SnippetSplice.
// `row` is mep.cursor()'s own 1-indexed convention (converted here);
// `body` is a plain array of template-line strings.
/**
 * @brief Implements mep.snippet_splice(row, before, after, body): splices a multi-line snippet body into the buffer at a row.
 * @param L Lua state; arg 1 is the 1-indexed row, arg 2 the text before the insertion point, arg 3 the text after it, arg 4 an array of template-line strings.
 * @return Number of values pushed (0).
 */
int l_snippet_splice(lua_State *L) {
    int row = (int)luaL_checkinteger(L, 1) - 1;
    const char *before = luaL_checkstring(L, 2);
    const char *after = luaL_checkstring(L, 3);
    luaL_checktype(L, 4, LUA_TTABLE);
    lua_Integer n = (lua_Integer)lua_rawlen(L, 4);
    // Every argument check (each body line must be a string, a number or
    // nil) before the first allocation.
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 4, i);
        luaL_optstring(L, -1, "");
        lua_pop(L, 1);
    }
    StrList body = STRLIST_INIT;
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 4, i);
        strlist_push_cstr(&body, luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    editor_snippet_splice(lua_env_editor(L), row, before, after, &body);
    strlist_free(&body);
    return 0;
}

// mep.snippet_jump(delta): see Editor::SnippetJump. Bound directly under
// its original name -- MepSnippetNext/MepSnippetPrev call it unchanged.
/**
 * @brief Implements mep.snippet_jump(delta): moves to the next/previous snippet tab-stop.
 * @param L Lua state; arg 1 is the jump direction/count.
 * @return Number of values pushed (0).
 */
int l_snippet_jump(lua_State *L) {
    int delta = (int)luaL_checkinteger(L, 1);
    editor_snippet_jump(lua_env_editor(L), delta);
    return 0;
}

// mep.snippet_active() -> bool. See Editor::SnippetActive: true while a
// spliced snippet's tabstop state is live, i.e. a snippet_jump would
// actually move. The insert-Tab hook uses this to route Tab between
// tabstop jumping and trigger expansion.
/**
 * @brief Implements mep.snippet_active(): returns whether a snippet's tabstop state is live.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_snippet_active(lua_State *L) {
    lua_pushboolean(L, editor_snippet_active(lua_env_editor(L)));
    return 1;
}

// mep.snippet_choice_cycle(dir) -> bool: see Editor::SnippetChoiceCycle.
/**
 * @brief Implements mep.snippet_choice_cycle(dir): cycles the active choice stop.
 * @param L Lua state; arg 1 is the direction (1 or -1, default 1).
 * @return Number of values pushed (1: whether a choice stop was active).
 */
int l_snippet_choice_cycle(lua_State *L) {
    int dir = (int)luaL_optinteger(L, 1, 1);
    lua_pushboolean(L, editor_snippet_choice_cycle(lua_env_editor(L), dir < 0 ? -1 : 1));
    return 1;
}

// mep.snippet_info() -> {depth=, num=, s_row=, s_col=, e_row=, e_col=,
// selected=, choice=}: the innermost snippet session's current stop
// (rows/cols 1-indexed, e exclusive); depth 0 when none is open.
/**
 * @brief Implements mep.snippet_info(): describes the innermost snippet session's current stop.
 * @param L Lua state.
 * @return Number of values pushed (1: table).
 */
int l_snippet_info(lua_State *L) {
    int info[8];
    editor_snippet_info(lua_env_editor(L), info);
    lua_createtable(L, 0, 8);
    lua_pushinteger(L, info[0]);
    lua_setfield(L, -2, "depth");
    lua_pushinteger(L, info[1]);
    lua_setfield(L, -2, "num");
    lua_pushinteger(L, info[2] + 1);
    lua_setfield(L, -2, "s_row");
    lua_pushinteger(L, info[3] + 1);
    lua_setfield(L, -2, "s_col");
    lua_pushinteger(L, info[4] + 1);
    lua_setfield(L, -2, "e_row");
    lua_pushinteger(L, info[5] + 1);
    lua_setfield(L, -2, "e_col");
    lua_pushboolean(L, info[6]);
    lua_setfield(L, -2, "selected");
    lua_pushboolean(L, info[7]);
    lua_setfield(L, -2, "choice");
    return 1;
}
