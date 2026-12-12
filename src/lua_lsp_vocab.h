#ifndef MEP_LUA_LSP_VOCAB_H
#define MEP_LUA_LSP_VOCAB_H

// The names mep-lua-lsp knows: Lua 5.4's standard library (with the
// reference manual's signatures and text), names from other Lua versions,
// and mep's own `mep.*` API. Generated into lua_lsp_vocab.c by
// tools/gen_lua_vocab.py.

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LuaLspApi {
    const char *source;     // "std", "old" (another Lua version), "mep"
    const char *name;       // "print", "string.format", "file:read", "mep.get_line"
    const char *signature;  // "(formatstring, ...)" -- "" for a value
    const char *kind;       // "function", "table", "string", "number", "value"
    const char *doc;        // markdown
} LuaLspApi;

const LuaLspApi *LuaLspApiTable(size_t *count);

#ifdef __cplusplus
}
#endif

#endif  // MEP_LUA_LSP_VOCAB_H
