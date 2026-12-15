#ifndef MEP_LUA_JSON_H
#define MEP_LUA_JSON_H

// Generic JSON <-> Lua marshalling (LSP/DAP messages are arbitrarily
// shaped). A JSON array is a Lua array table; an object a table keyed by
// string; JSON null is the lightuserdata LUA_JSON_NULL (mep.json_null), not
// Lua nil, so an explicitly null field survives the round trip. An empty
// Lua table reads as an empty object; LUA_JSON_EMPTY_ARRAY
// (mep.json_empty_array) is how Lua writes `[]`. The same values the C++
// PushJson/LuaToJson in lua_bind.cpp use.

#include "json.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

#define LUA_JSON_NULL ((void *)(uintptr_t)0x1)
#define LUA_JSON_EMPTY_ARRAY ((void *)(uintptr_t)0x2)

void lua_push_json(struct lua_State *L, const JsonValue *v);
// Converts the value at `idx` into `out` (initialized, replaced): a table
// with a contiguous 1..n integer key run is an array, else an object of
// its string-keyed fields.
void lua_to_json(struct lua_State *L, int idx, JsonValue *out);

#ifdef __cplusplus
}
#endif

#endif
