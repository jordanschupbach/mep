#include "lua_bind_syntax.h"

#include "editor_fold.h"
#include "editor_syntax.h"
#include "treesitter_extract.h"
#include "treesitter_row_cache.h"
#include "lua_bind_terminal.h"

#include "lauxlib.h"
#include "lua.h"

#include <limits.h>

int l_syntax_highlight_fallback(lua_State *lua) {
    int ns = (int)luaL_checkinteger(lua, 1);
    luaL_checktype(lua, 2, LUA_TTABLE);
    StrMap keywords;
    strmap_init(&keywords, sizeof(bool));
    lua_Integer count = (lua_Integer)lua_rawlen(lua, 2);
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(lua, 2, i);
        const char *keyword = lua_tostring(lua, -1);
        if (keyword) strmap_put(&keywords, sv_from_cstr(keyword), NULL);
        lua_pop(lua, 1);
    }
    editor_syntax_highlight_fallback(lua_syntax_current_buffer(lua), ns, &keywords, sv_from_cstr(lua_tostring(lua, 3)));
    strmap_free(&keywords);
    return 0;
}

int l_csv_highlight(lua_State *lua) {
    int ns = (int)luaL_checkinteger(lua, 1);
    editor_syntax_highlight_csv(lua_syntax_current_buffer(lua), ns);
    return 0;
}

static int row_arg(lua_State *lua, int argument) {
    lua_Integer row = luaL_checkinteger(lua, argument);
    if (row <= INT_MIN) return INT_MIN;
    if (row > INT_MAX) return INT_MAX;
    return (int)row - 1;
}

int l_fold_create(lua_State *lua) {
    int start = row_arg(lua, 1);
    int end = row_arg(lua, 2);
    bool closed = lua_isnoneornil(lua, 3) || lua_toboolean(lua, 3) != 0;
    const char *provider = luaL_optstring(lua, 4, "manual");
    editor_fold_create(lua_syntax_current_buffer(lua), start, end, closed, sv_from_cstr(provider));
    return 0;
}

int l_fold_clear_provider(lua_State *lua) {
    const char *provider = luaL_checkstring(lua, 1);
    editor_fold_clear_provider(lua_syntax_current_buffer(lua), sv_from_cstr(provider));
    return 0;
}

int l_fold_list(lua_State *lua) {
    const FoldList *folds = &lua_syntax_current_buffer(lua)->folds;
    lua_createtable(lua, (int)folds->len, 0);
    for (size_t i = 0; i < folds->len; ++i) {
        const FoldSpan *fold = &folds->items[i];
        lua_createtable(lua, 0, 4);
        lua_pushinteger(lua, (lua_Integer)fold->start_row + 1);
        lua_setfield(lua, -2, "start_row");
        lua_pushinteger(lua, (lua_Integer)fold->end_row + 1);
        lua_setfield(lua, -2, "end_row");
        lua_pushboolean(lua, fold->closed);
        lua_setfield(lua, -2, "closed");
        lua_pushstring(lua, str_cstr(&fold->provider));
        lua_setfield(lua, -2, "provider");
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    return 1;
}

int l_fold_toggle(lua_State *lua) {
    editor_fold_toggle_at(lua_syntax_current_buffer(lua), lua_syntax_current_row(lua));
    return 0;
}

int l_todo_scan_matches(lua_State *lua) {
    EditorTodoMatches matches = {0};
    editor_syntax_todo_matches(lua_syntax_current_buffer(lua), &matches);
    lua_createtable(lua, (int)matches.len, 0);
    for (size_t i = 0; i < matches.len; ++i) {
        const EditorTodoMatch *match = &matches.items[i];
        lua_createtable(lua, 0, 4);
        lua_pushinteger(lua, (lua_Integer)match->row + 1);
        lua_setfield(lua, -2, "row");
        lua_pushinteger(lua, (lua_Integer)match->col_start + 1);
        lua_setfield(lua, -2, "col_start");
        lua_pushinteger(lua, (lua_Integer)match->col_end + 1);
        lua_setfield(lua, -2, "col_end");
        lua_pushstring(lua, match->keyword);
        lua_setfield(lua, -2, "kw");
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    array_free(&matches);
    return 1;
}

static void read_groups(lua_State *lua, int table, StrMap *groups) {
    strmap_init(groups, sizeof(Str));
    lua_pushnil(lua);
    while (lua_next(lua, table)) {
        if (lua_type(lua, -2) == LUA_TSTRING && lua_isstring(lua, -1)) {
            const char *name = lua_tostring(lua, -2);
            Str *group = strmap_put(groups, sv_from_cstr(name), NULL);
            str_set(group, sv_from_cstr(lua_tostring(lua, -1)));
        }
        lua_pop(lua, 1);
    }
}

static void free_groups(StrMap *groups) {
    for (size_t i = 0; i < strmap_len(groups); ++i) str_free(strmap_value_at(groups, i));
    strmap_free(groups);
}

static int capture_pos(lua_State *lua, const char *field, lua_Integer fallback) {
    lua_getfield(lua, -1, field);
    int pos = (int)luaL_optinteger(lua, -1, fallback) - 1;
    lua_pop(lua, 1);
    return pos;
}

int l_ts_apply_captures(lua_State *lua) {
    int ns = (int)luaL_checkinteger(lua, 1);
    luaL_checktype(lua, 2, LUA_TTABLE);
    luaL_checktype(lua, 3, LUA_TTABLE);
    int row_offset = (int)luaL_optinteger(lua, 4, 0);
    int priority = (int)luaL_optinteger(lua, 5, 0);
    StrMap groups;
    read_groups(lua, 3, &groups);
    BufferCore *buffer = lua_syntax_current_buffer(lua);
    lua_Integer count = (lua_Integer)lua_rawlen(lua, 2);
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(lua, 2, i);
        luaL_checktype(lua, -1, LUA_TTABLE);
        int row = capture_pos(lua, "row", 1);
        int start = capture_pos(lua, "col_start", 1);
        int end = capture_pos(lua, "col_end", (lua_Integer)start + 1);
        lua_getfield(lua, -1, "capture");
        const Str *group = editor_syntax_capture_group(&groups, sv_from_cstr(lua_tostring(lua, -1)));
        editor_syntax_add_capture(buffer, ns, row + row_offset, start, end, priority, group);
        lua_pop(lua, 2);
    }
    free_groups(&groups);
    return 0;
}

int l_ts_highlight(lua_State *lua) {
    int ns = (int)luaL_checkinteger(lua, 1);
    StrView filetype = sv_from_cstr(luaL_checkstring(lua, 2));
    size_t len;
    const char *text = luaL_checklstring(lua, 3, &len);
    luaL_checktype(lua, 4, LUA_TTABLE);
    int row_offset = (int)luaL_optinteger(lua, 5, 0);
    StrView key = sv_from_cstr(luaL_optstring(lua, 6, ""));
    if (!mep_ts_has_grammar(filetype)) {
        lua_pushnil(lua);
        return 1;
    }
    StrMap groups;
    read_groups(lua, 4, &groups);
    editor_syntax_highlight_text(lua_syntax_current_buffer(lua), ns, filetype, sv_make(text, len), key, row_offset, &groups);
    free_groups(&groups);
    lua_pushboolean(lua, 1);
    return 1;
}

int l_ts_highlight_buffer(lua_State *lua) {
    int ns = (int)luaL_checkinteger(lua, 1);
    StrView filetype = sv_from_cstr(luaL_checkstring(lua, 2));
    luaL_checktype(lua, 3, LUA_TTABLE);
    StrView key = sv_from_cstr(luaL_optstring(lua, 4, ""));
    if (!mep_ts_has_grammar(filetype)) {
        lua_pushnil(lua);
        return 1;
    }
    StrMap groups;
    read_groups(lua, 3, &groups);
    editor_syntax_highlight_buffer(lua_binding_editor(lua), lua_syntax_current_buffer(lua),
                                   lua_syntax_current_buffer_id(lua), ns, filetype, key, &groups);
    free_groups(&groups);
    lua_pushboolean(lua, 1);
    return 1;
}

int l_ts_highlight_async_ready(lua_State *lua) {
    lua_pushboolean(lua, mep_ts_async_result_waiting());
    return 1;
}

static void mepml_language(void *context, StrView language, Str *filetype) {
    lua_State *lua = context;
    lua_getfield(lua, 4, language.ptr);
    const char *mapped = lua_tostring(lua, -1);
    if (mapped) str_set(filetype, sv_from_cstr(mapped));
    lua_pop(lua, 1);
}

int l_ts_highlight_mepml_buffer(lua_State *lua) {
    int ns = (int)luaL_checkinteger(lua, 1);
    luaL_checktype(lua, 2, LUA_TTABLE);
    luaL_checktype(lua, 3, LUA_TTABLE);
    if (!mep_ts_has_grammar(SV_LIT("mepml"))) {
        lua_pushnil(lua);
        return 1;
    }
    StrMap document_groups, code_groups;
    read_groups(lua, 2, &document_groups);
    read_groups(lua, 3, &code_groups);
    editor_syntax_highlight_mepml(lua_binding_editor(lua), lua_syntax_current_buffer(lua),
                                  lua_syntax_current_buffer_id(lua), ns, &document_groups, &code_groups,
                                  lua_istable(lua, 4) ? mepml_language : NULL, lua);
    free_groups(&code_groups);
    free_groups(&document_groups);
    lua_pushboolean(lua, 1);
    return 1;
}
