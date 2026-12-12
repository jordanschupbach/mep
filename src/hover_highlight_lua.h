#ifndef MEP_HOVER_HIGHLIGHT_LUA_H
#define MEP_HOVER_HIGHLIGHT_LUA_H
#include "embed/lua/hover_highlight.lua.h"

// Format Python docs before computing spans, so focus/yanking/highlighting
// all address the same display text.
// Only signatures and explicit examples go through a programming grammar;
// parsing an entire docstring as Python would color ordinary prose as code.
#ifdef __cplusplus
extern "C" {
#endif

// A macro rather than a pointer variable: the same meaning in C and C++,
// and nothing to warn about in a translation unit that does not use it.
#define kBuiltinHoverHighlight kEmbed_lua_hover_highlight_lua

#ifdef __cplusplus
}
#endif

#endif  // MEP_HOVER_HIGHLIGHT_LUA_H
