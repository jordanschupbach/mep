#pragma once

#include "editor.h"
#include "lua_env.h"

// Run every built-in in startup order. Report any Lua failure after all
// scripts have had the opportunity to register their commands.
bool ed_load_builtin_scripts(EditorState *e, LuaEnvState *lua, StrView dictionary);
