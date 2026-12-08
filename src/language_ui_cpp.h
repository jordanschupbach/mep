// C++ language UI runtime adapters and crepl session panels. Included by main.cpp only.
#pragma once
#include <string>
#include "embed/language_ui/cpp.lua.h"

/// @brief Returns the C++ extension layered over the existing C/C++ compiler panels.
inline const char* BuiltinLanguageUiCpp() {
  return kEmbed_language_ui_cpp_lua;
}
