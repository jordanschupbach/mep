#include "lua_bind_activity.h"

#include "editor_activity.h"
#include "lua_bind_terminal.h"

#include "lauxlib.h"
#include "lua.h"

#include <limits.h>
#include <time.h>

static void set_integer(lua_State *lua, const char *field, lua_Integer value) {
    lua_pushinteger(lua, value);
    lua_setfield(lua, -2, field);
}

static void set_string(lua_State *lua, const char *field, const Str *value) {
    lua_pushlstring(lua, str_cstr(value), value->len);
    lua_setfield(lua, -2, field);
}

static void push_optional_integer(lua_State *lua, lua_Integer value) {
    if (value < 0) lua_pushnil(lua);
    else lua_pushinteger(lua, value);
}

static int todo_row(lua_Integer line) {
    return line > INT_MIN && line <= INT_MAX ? (int)line - 1 : INT_MIN;
}

static int free_todos(lua_State *lua) {
    OrgDocTodoItemArray *items = lua_touserdata(lua, 1);
    org_todo_items_free(items);
    return 0;
}

static OrgDocTodoItemArray *new_todos(lua_State *lua) {
    OrgDocTodoItemArray *items = lua_newuserdatauv(lua, sizeof(*items), 0);
    *items = (OrgDocTodoItemArray){0};
    if (luaL_newmetatable(lua, "mep.activity.todos")) {
        lua_pushcfunction(lua, free_todos);
        lua_setfield(lua, -2, "__gc");
    }
    lua_setmetatable(lua, -2);
    return items;
}

int l_activity_todo_load(lua_State *lua) {
    const char *path = luaL_checkstring(lua, 1);
    OrgDocTodoItemArray *items = new_todos(lua);
    editor_activity_todo_load(lua_binding_editor(lua), path, items);
    lua_createtable(lua, (int)items->len, 0);
    for (size_t i = 0; i < items->len; ++i) {
        const OrgDocTodoItem *item = &items->items[i];
        lua_createtable(lua, 0, 5);
        lua_pushboolean(lua, item->done);
        lua_setfield(lua, -2, "done");
        set_string(lua, "text", &item->text);
        if (item->line >= 0) set_integer(lua, "line", (lua_Integer)item->line + 1);
        set_integer(lua, "level", item->level);
        set_string(lua, "keyword", &item->keyword);
        lua_rawseti(lua, -2, (lua_Integer)i + 1);
    }
    org_todo_items_free(items);
    return 1;
}

int l_activity_todo_save(lua_State *lua) {
    const char *path = luaL_checkstring(lua, 1);
    luaL_checktype(lua, 2, LUA_TTABLE);
    OrgDocTodoItemArray *items = new_todos(lua);
    lua_Integer count = (lua_Integer)lua_rawlen(lua, 2);
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(lua, 2, i);
        luaL_checktype(lua, -1, LUA_TTABLE);
        OrgDocTodoItem init;
        org_todo_item_init(&init);
        array_push(items, init);
        OrgDocTodoItem *item = &items->items[items->len - 1];
        lua_getfield(lua, -1, "done");
        item->done = lua_toboolean(lua, -1) != 0;
        lua_pop(lua, 1);
        lua_getfield(lua, -1, "text");
        if (lua_isstring(lua, -1)) item->text = str_from_cstr(lua_tostring(lua, -1));
        lua_pop(lua, 1);
        lua_getfield(lua, -1, "line");
        if (lua_isinteger(lua, -1)) item->line = todo_row(lua_tointeger(lua, -1));
        lua_pop(lua, 2);
    }
    editor_activity_todo_save(lua_binding_editor(lua), path, items);
    org_todo_items_free(items);
    return 0;
}

int l_activity_todo_clock_status(lua_State *lua) {
    const char *path = luaL_checkstring(lua, 1);
    EditorActivityClock clock = {0};
    editor_activity_clock_read(lua_binding_editor(lua), path, &clock);
    if (clock.line < 0) {
        lua_pushnil(lua);
    } else {
        lua_createtable(lua, 0, 4);
        set_integer(lua, "line", (lua_Integer)clock.line + 1);
        set_string(lua, "start_ts", &clock.start_ts);
        set_integer(lua, "start", clock.start_epoch);
        set_string(lua, "title", &clock.title);
    }
    editor_activity_clock_free(&clock);
    return 1;
}

int l_activity_todo_clock_start(lua_State *lua) {
    const char *path = luaL_checkstring(lua, 1);
    int row = todo_row(luaL_checkinteger(lua, 2));
    lua_Integer now = (lua_Integer)time(NULL);
    int result = editor_activity_edit_path(lua_binding_editor(lua), path, EDITOR_ACTIVITY_CLOCK_START,
                                           row, 0, (StrView){0});
    push_optional_integer(lua, result >= 0 ? now : -1);
    return 1;
}

int l_activity_todo_clock_stop(lua_State *lua) {
    const char *path = luaL_checkstring(lua, 1);
    int result = editor_activity_edit_path(lua_binding_editor(lua), path, EDITOR_ACTIVITY_CLOCK_STOP,
                                           -1, 0, (StrView){0});
    push_optional_integer(lua, result);
    return 1;
}

int l_activity_todo_retitle(lua_State *lua) {
    const char *path = luaL_checkstring(lua, 1);
    int row = todo_row(luaL_checkinteger(lua, 2));
    size_t len;
    const char *text = luaL_checklstring(lua, 3, &len);
    int result = editor_activity_edit_path(lua_binding_editor(lua), path, EDITOR_ACTIVITY_RETITLE,
                                           row, 0, sv_make(text, len));
    lua_pushboolean(lua, result >= 0);
    return 1;
}

int l_activity_todo_archive(lua_State *lua) {
    const char *path = luaL_checkstring(lua, 1);
    int row = todo_row(luaL_checkinteger(lua, 2));
    int result = editor_activity_edit_path(lua_binding_editor(lua), path, EDITOR_ACTIVITY_ARCHIVE,
                                           row, 0, (StrView){0});
    lua_pushboolean(lua, result >= 0);
    return 1;
}

int l_activity_todo_move(lua_State *lua) {
    const char *path = luaL_checkstring(lua, 1);
    int row = todo_row(luaL_checkinteger(lua, 2));
    lua_Integer delta = luaL_checkinteger(lua, 3);
    int direction = delta == -1 ? -1 : delta == 1 ? 1 : 0;
    int result = editor_activity_edit_path(lua_binding_editor(lua), path, EDITOR_ACTIVITY_MOVE,
                                           row, direction, (StrView){0});
    push_optional_integer(lua, result >= 0 ? (lua_Integer)result + 1 : -1);
    return 1;
}

int l_activity_test_failure_lines(lua_State *lua) {
    luaL_checktype(lua, 1, LUA_TTABLE);
    lua_newtable(lua);
    lua_Integer count = (lua_Integer)lua_rawlen(lua, 1);
    lua_Integer found = 0;
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(lua, 1, i);
        const char *line = lua_tostring(lua, -1);
        if (editor_activity_failure_line(sv_from_cstr(line))) {
            lua_createtable(lua, 0, 2);
            set_integer(lua, "index", i);
            lua_pushstring(lua, line);
            lua_setfield(lua, -2, "line");
            lua_rawseti(lua, -3, ++found);
        }
        lua_pop(lua, 1);
    }
    return 1;
}
