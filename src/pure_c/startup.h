#pragma once

#include "editor.h"
#include "lua_env.h"

// Run every built-in in startup order. Report any Lua failure after all
// scripts have had the opportunity to register their commands.
bool ed_load_builtin_scripts(EditorState *e, LuaEnvState *lua, StrView dictionary);

// Starts compiling the built-in scripts on other threads, for the
// ed_load_builtin_scripts call to come. Optional, and good for one load.
void ed_compile_builtin_scripts_async(void);
