#ifndef MEP_REFERENCE_MANAGER_H
#define MEP_REFERENCE_MANAGER_H
#include "embed/lua/reference_manager.lua.h"

// The built-in reference manager, loaded once per editor.
#ifdef __cplusplus
extern "C" {
#endif

// A macro rather than a pointer variable: the same meaning in C and C++,
// and nothing to warn about in a translation unit that does not use it.
#define kBuiltinReferenceManager kEmbed_lua_reference_manager_lua

#ifdef __cplusplus
}
#endif

#endif  // MEP_REFERENCE_MANAGER_H
