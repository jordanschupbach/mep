#include "lua_json.h"

#include "lua.h"

void lua_push_json(lua_State *L, const JsonValue *v) {
    switch (v->type) {
        case JSON_NULL:
            lua_pushlightuserdata(L, LUA_JSON_NULL);
            break;
        case JSON_BOOL:
            lua_pushboolean(L, v->boolean);
            break;
        case JSON_NUMBER:
            lua_pushnumber(L, v->number);
            break;
        case JSON_STRING:
            lua_pushlstring(L, str_cstr(&v->string), v->string.len);
            break;
        case JSON_ARRAY:
            lua_newtable(L);
            for (size_t i = 0; i < v->len; i++) {
                lua_push_json(L, &v->items[i]);
                lua_rawseti(L, -2, (int)i + 1);
            }
            break;
        case JSON_OBJECT:
            lua_newtable(L);
            for (size_t i = 0; i < v->nmembers; i++) {
                lua_push_json(L, &v->members[i].value);
                lua_setfield(L, -2, str_cstr(&v->members[i].key));
            }
            break;
    }
}

void lua_to_json(lua_State *L, int idx, JsonValue *out) {
    json_free(out);
    idx = lua_absindex(L, idx);
    const int t = lua_type(L, idx);
    if (t == LUA_TLIGHTUSERDATA && lua_touserdata(L, idx) == LUA_JSON_EMPTY_ARRAY) {
        json_set_array(out);
    } else if (t == LUA_TBOOLEAN) {
        json_set_bool(out, lua_toboolean(L, idx));
    } else if (t == LUA_TNUMBER) {
        json_set_number(out, lua_tonumber(L, idx));
    } else if (t == LUA_TSTRING) {
        size_t len = 0;
        const char *s = lua_tolstring(L, idx, &len);
        json_set_string(out, sv_make(s, len));
    } else if (t == LUA_TTABLE) {
        // Array if it has a contiguous 1..n integer key run (lua_rawlen);
        // Lua tables built by literal `{...}` syntax or by sequential push
        // loops always satisfy that. Otherwise, object.
        lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
        if (n > 0) {
            json_set_array(out);
            for (lua_Integer i = 1; i <= n; i++) {
                lua_rawgeti(L, idx, i);
                lua_to_json(L, -1, json_array_push(out));
                lua_pop(L, 1);
            }
        } else {
            json_set_object(out);
            lua_pushnil(L);
            while (lua_next(L, idx) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING) lua_to_json(L, -1, json_object_set(out, sv_from_cstr(lua_tostring(L, -2))));
                lua_pop(L, 1);
            }
        }
    }
    // nil, the null sentinel and anything else: null (as json_free left it).
}
