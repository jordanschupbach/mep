#ifndef MEP_SYMBOL_PICKER_H
#define MEP_SYMBOL_PICKER_H
#include "embed/lua/symbol_picker.lua.h"

// Unicode character names and a few common search aliases for the symbol
// picker. The codepoints also drive insertion, independent of the UI font.
#ifdef __cplusplus
extern "C" {
#endif

// A macro rather than a pointer variable: the same meaning in C and C++,
// and nothing to warn about in a translation unit that does not use it.
#define kBuiltinSymbolPicker kEmbed_lua_symbol_picker_lua

#ifdef __cplusplus
}
#endif

#endif  // MEP_SYMBOL_PICKER_H
