# src/embed

Text that mep carries inside its binaries: Lua chunks, tree-sitter
highlight queries, GLSL shaders, helper programs in Python/R/Java/C#,
CSS/JS/LaTeX templates and the declaration files the LSP servers read.

Every file here becomes a generated header at configure time
(`mep_embed_array` in `CMakeLists.txt`):

    src/embed/lua/symbol_picker.lua
      -> build/<dir>/generated/embed/lua/symbol_picker.lua.h
      -> const char kEmbed_lua_symbol_picker_lua[]   (NUL-terminated)

so a source file does `#include "embed/lua/symbol_picker.lua.h"` and uses
the symbol wherever it needs the text. Adding a file needs no CMake edit;
editing one re-runs configure on the next build.

The bytes are embedded exactly as they are on disk, so:

- a leading or missing trailing newline is significant (several chunks
  start with an empty line, and Lua reports errors by line number);
- `language_ui/*.lua` are whole Lua chunks, including the helper program
  each one writes out, inside a `[===[ ... ]===]` long string -- the same
  text `BuiltinLanguageUi*()` hands to Lua, so error line numbers match
  the file.

These used to be C++ raw string literals (`R"LUA(...)LUA"`); they moved
here because C has no raw strings (plans/C_MIGRATION_PLAN.md, D3).
