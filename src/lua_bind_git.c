#include "lua_bind_git.h"

#include "editor_git.h"
#include "lua_bind_terminal.h"

#include "lauxlib.h"
#include "lua.h"

int l_git_gutter_refresh_native(lua_State *lua) {
    const char *base = luaL_checkstring(lua, 1);
    struct EditorState *editor = lua_binding_editor(lua);
    editor_git_gutter_refresh(editor, editor_git_current_buffer(editor), editor_git_namespace(editor), sv_from_cstr(base));
    return 0;
}

int l_git_gutter_tick(lua_State *lua) {
    const char *base = luaL_checkstring(lua, 1);
    struct EditorState *editor = lua_binding_editor(lua);
    editor_git_gutter_tick(editor, editor_git_current_buffer(editor), sv_from_cstr(base), lua_toboolean(lua, 2) != 0);
    return 0;
}

int l_git_gutter_invalidate(lua_State *lua) {
    editor_git_gutter_invalidate(lua_binding_editor(lua), -1);
    return 0;
}

int l_git_gutter_clear(lua_State *lua) {
    struct EditorState *editor = lua_binding_editor(lua);
    editor_git_gutter_clear(editor, editor_git_namespace(editor));
    return 0;
}

int l_git_gutter_summary(lua_State *lua) {
    struct EditorState *editor = lua_binding_editor(lua);
    Str summary = editor_git_gutter_summary(editor, editor_git_current_buffer(editor));
    lua_pushlstring(lua, str_cstr(&summary), summary.len);
    str_free(&summary);
    return 1;
}

static int hunk_row(lua_State *lua, bool forward) {
    struct EditorState *editor = lua_binding_editor(lua);
    int row = editor_git_gutter_jump(editor, editor_git_current_buffer(editor), editor_git_current_row(editor), forward);
    if (row > 0) lua_pushinteger(lua, row);
    else lua_pushnil(lua);
    return 1;
}

int l_git_next_hunk_row(lua_State *lua) { return hunk_row(lua, true); }

int l_git_prev_hunk_row(lua_State *lua) { return hunk_row(lua, false); }

int l_git_preview_hunk_text(lua_State *lua) {
    struct EditorState *editor = lua_binding_editor(lua);
    Str preview = {0};
    if (editor_git_gutter_preview(editor, editor_git_current_buffer(editor), editor_git_current_row(editor), &preview))
        lua_pushlstring(lua, str_cstr(&preview), preview.len);
    else lua_pushnil(lua);
    str_free(&preview);
    return 1;
}

int l_git_reset_hunk_native(lua_State *lua) {
    const char *base = luaL_checkstring(lua, 1);
    struct EditorState *editor = lua_binding_editor(lua);
    editor_git_gutter_reset(editor, editor_git_current_buffer(editor), editor_git_current_row(editor), sv_from_cstr(base));
    return 0;
}

int l_git_stage_hunk(lua_State *lua) {
    struct EditorState *editor = lua_binding_editor(lua);
    editor_git_stage_hunk(editor, editor_git_current_buffer(editor), editor_git_current_row(editor));
    return 0;
}
