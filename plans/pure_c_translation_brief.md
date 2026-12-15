# Pure-C core: brief for translation agents

Context: plans/PURE_C_SPRINT_PLAN.md (read S3 "Approach" and "Conventions").
The C++ core (`class Editor`, src/editor*.cpp, src/ui_*.cpp, src/main.cpp) is
being re-written as C in `src/pure_c/`, compiled only by the pure-C build
(build/pure-c: -DMEP_CXX=OFF, define MEP_PURE_C_CORE). The C++ build is left
untouched: it is the behavioural oracle.

## Your job

Translate the C++ definitions you were assigned into C, in the new file(s)
you were assigned under src/pure_c/, **faithfully** (same behaviour, same
order of operations, same strings and messages; no redesign, no bug fixes).

## The contract (already written; read before starting)

- `src/pure_c/editor_api.h`: one prototype per Editor method:
  `Editor::FooBar(...)` -> `ed_foo_bar(EditorState *e, ...)`. Each prototype
  is preceded by the C++ declaration and where its body lives. Mapping rules
  are at the top. You may fix the prototype of a function YOU own (keep the
  comment line); call everyone else's as declared.
- `src/pure_c/editor_core_fields.h` / `editor_core_types.h(.c)`: the C++
  members of `class Editor` are fields of `EditorState` with the same names:
  member `foo_` -> `e->foo_`. Types, list typedefs, init/free/copy helpers and
  a C++ -> C type-name table are at the top of editor_core_types.h.
- `src/pure_c/editor.h` (include this), `editor_types.h` (free functions of
  C++ editor_types.h, C++ names kept), `editor_internal.h` (`ed_internal_*`).
- `src/pure_c/ui_state.h`: the frame loop's types, globals and every ui/main
  function prototype (C++ names kept, `// <file>` tags show ownership);
  `extern EditorState g_editor;` so `g_editor.Foo(x)` -> `ed_foo(&g_editor, x)`.
- Existing C APIs: most data and logic is already C. C++ code you translate
  often calls a C++ shim (an inline wrapper in a C header's `#ifdef
  __cplusplus` block, or a `mepc::`/`std::` adapter) around a C function:
  call the C function directly. `base/str.h` (Str, StrView, StrList, SV_LIT,
  str_* / sv_*), `base/array.h` (ARRAY, array_push...), `base/map.h`
  (IntMap/StrMap), `base/umap.h`, `base/sort.h` (sort_like_std = std::sort
  order, sort_stable = std::stable_sort), `base/fs.h`, `json.h` (C API),
  `lua_env.h` (lua_env_* C API), gfx C API (`gfx_*`).

## Rules

- Free (non-member) helper functions of src/editor.cpp: C name
  `edh_<snake_name>`, declared in `src/pure_c/editor_helpers.h`
  (APPEND-ONLY, shared). The slice whose line range contains the helper's
  definition owns and defines it. If you call a helper owned by another slice
  and its declaration is not there yet, append it yourself using the mapping
  rules (the owner will match it). Helpers used only inside your own file:
  plain `static`.
- A definition belongs to the slice/file whose line range contains its first
  line.
- Strings: StrView params; returned `Str` is owned by the caller (free it).
  Be careful with lifetimes: a StrView into a Str that is then modified or
  freed is a bug; copy when C++ copied.
- std::sort -> sort_like_std; std::stable_sort -> sort_stable; maps iterate
  in insertion order in C (IntMap/StrMap): where C++ iterated a std::map in
  key order use *_sorted_order; where unordered_map order was observable,
  note it in a `// ORDER:` comment.
- Exceptions: make the failure path explicit (error return / message), as
  the C++ catch would have done.
- Lambdas -> static functions + context struct; std::function stored ->
  the closure structs the contract defines.
- Keep the C++ comments that explain behaviour (trim nothing important).
- Shared files you may edit: `editor_api.h` (only prototypes of functions you
  own, or adding a missing declaration), `editor_helpers.h` (append),
  `editor_core_types.h/.c` and `editor_core_fields.h` (only if a type you
  need is genuinely missing or wrong: make a minimal, additive change and
  report it). Re-read before editing: other agents edit them concurrently.
  Never touch other agents' .c files. Never edit anything outside
  src/pure_c/ (the C++ build must stay byte-for-byte untouched). Never run
  git commands that change state.
- Check: `tools/pure_c_check.sh src/pure_c/<yourfile>.c` (the OFF build's
  exact flags: C17, -Werror, -Wpedantic, -Wconversion, -Wsign-conversion,
  -Wshadow, -Wmissing-prototypes...). Your files must compile cleanly.
  Errors in headers caused by others' in-flight edits: wait a minute and
  retry; if they persist, make the minimal fix and report it.
- New .c files are picked up by `cmake -S . -B build/pure-c` (run with
  NIX_HARDENING_ENABLE stripped of fortify, as tools/pure_c_check.sh does);
  you don't need to build the whole tree.
- Large files: write the C file in several appends (e.g. a section at a
  time) and compile-check as you go.

## Report

When done: files written; functions you could not translate faithfully and
why (with a `// TODO(pure-c):` comment at each in the code); prototypes you
changed; helpers you declared for others; anything the integrator must know.
