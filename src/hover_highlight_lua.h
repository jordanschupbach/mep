#pragma once
#include "embed/lua/hover_highlight.lua.h"

// Format Python docs before computing spans, so focus/yanking/highlighting
// all address the same display text.
// Only signatures and explicit examples go through a programming grammar;
// parsing an entire docstring as Python would color ordinary prose as code.
inline constexpr const char *kBuiltinHoverHighlight = kEmbed_lua_hover_highlight_lua;
