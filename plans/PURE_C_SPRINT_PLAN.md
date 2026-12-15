# Pure-C sprint: get `mep` itself building with only a C compiler

**Completed 2026-12-15.** Both build modes now use the C editor in
`src/pure_c/`. CMake defaults to `MEP_CXX=OFF`. Run `just build` for the
TinyCC editor in `build/c-dev/mep`, or `just clean-build` to remove all of
`build/` first. Use `just build-cxx` for optional formatters, language
servers and tests in `build/cxx/`. The restore lists below are tracked in
[the main migration plan](C_MIGRATION_PLAN.md).

Status legend: `[ ]` not started, `[~]` in progress, `[x]` done.

## Starting point (measured 2026-12-14)

`ninja -t commands mep` in `build/native-dev` compiles **122 C++ files
(~108k lines)** into `mep`. The LSP servers are separate executables, and
the C++ tests and benches are separate targets, so none of them blocks
this goal. They are simply not built when `MEP_CXX=OFF`.

| Group | Files | Lines | Plan here |
| --- | --- | --- | --- |
| In-process formatters (rust, crystal, csharp, scheme, bash, sql, clojure, zig, vb, php, perl, pascal, c) | 79 | 61k | **cut or rebind, do not port** (S1) |
| Core: `editor*.cpp`, `ui_*.cpp`, `main.cpp`, `lua_bind.cpp`, `gfx/backend_cxx.cpp`, `gui_embed_cxx.cpp` | 43 | 46k | **port** (S3, after S2 shrinks it) |

The core's data is already mostly C. `EditorState` is a C struct. What
remains is the `Editor` class (~1,280 member functions, 15k lines in
`editor.cpp` plus 11k lines in `editor.h`), with `std::string` and
`std::vector` in its signatures and in `Buffer`/`Pane`/split-tree fields,
plus the `ui_*` frame code that calls it.

## Original sprint rules (before the S4 switch)

- **One codebase, two build modes.** `MEP_CXX=ON` (the default until S4)
  is today's build, and it must keep working. `MEP_CXX=OFF` is the target.
  A feature cut from the pure-C build is cut with a C stub file that only
  the OFF build compiles. Do not scatter `#ifdef` through shared code.
- **The C core is written beside the C++ one** (`src/pure_c/`, OFF build
  only; see S3 "Approach"). At the flip (S4) the C++ core is deleted.
  C++ callers that only the C++ core supported (the core tests, mail, the
  HTML pane) are then disabled and listed in the restore lists below.
- **Lighter verification than the main plan.** Each batch must build in
  both modes, pass the C unit tests, and match a HEAD build on the Xvfb
  screenshot/replay oracle (see memory notes). Differential harnesses are
  only for code with real logic changes, not for mechanical method-to-function
  moves.
- **Meter.** The OFF build's link: the number of undefined symbols when
  `mep_core` is linked with `--whole-archive`. It started at 450. The
  sprint is done when `mep` links and runs. `build/c-dev/cxx_remaining.txt`
  lists the C++ files the OFF build drops, and is emptied at the flip.

## S0. Build switch and meter

- [x] `option(MEP_CXX ... ON)`. When it is OFF, call `project(mep LANGUAGES C)`
      and wrap `add_executable`/`add_library` (`cmake/pure_c.cmake`) so that:
  - a library in `mep`'s link drops its `.cpp`/`.mm` sources (each is
    recorded in `cxx_remaining.txt`) and takes its `pure_c/` replacement
    sources instead;
  - any other target with C++ sources becomes an `EXCLUDE_FROM_ALL` stub
    executable, so the later `target_*` calls on it still configure.
- [x] Guard the C++-only configuration with `MEP_CXX`. Only two `include`s
      needed it. `pure_c.cmake` answers `check_cxx_compiler_flag` in C and
      `check_cxx_source_compiles` as "no" (mep-objc-lsp falls back to its
      portable run key). The PCH and `CMAKE_CXX_*` settings are inert
      without CXX.
- [x] `just pure-c` configures `build/c-dev`, builds `mep`, and prints the
      meter.
  - 2026-12-14: everything in the OFF build compiles. Only `mep`'s link
    fails. Relinked with `--whole-archive mep_core`, it is missing **450
    symbols**, all of them the C side calling into the C++ `Editor`:
    `editor_bridge` 292, `editor_mepml` 46, `editor_html` 17, `lua_bind`
    and the LuaEnv glue 28, `editor_notebook` 12, `editor_pdf` 11,
    `editor_cad` 10, `editor_normal` 8, the rest at most 6 each. No
    formatter symbol is missing, so S1's cut is complete.
  - The OFF build uses native-dev's Debug flags (`-O0
    -Wno-error=format-nonliteral`): clang Debug reports several pre-existing
    `-Wformat-nonliteral` hits (fish_parse_grammar.c and others).
    `str_vappendf` got its missing `MEP_PRINTF(2, 0)`. Run ninja with
    `fortify`/`fortify3` removed from `NIX_HARDENING_ENABLE` in shells
    where they are set (an -O0 build otherwise fails on `_FORTIFY_SOURCE`).

## S1. Formatters out of the way (61k lines, zero porting)

`lua_bind.cpp` is the only seam: `lua_bind_register.c` lists its
`l_format_*` functions through `lua_bind_cxx.h`.

- [x] Rebind in C the formatters whose engines are already C: `c`, `zig`,
      `vb`, `php`, `perl`, `pascal`, `lisp`, `mepml`, `clojure`, plus
      `pl_dialect`, `m_dialect`, `objc_header`. They now live in
      `lua_bind_format.c`, used by both builds, and were deleted from
      `lua_bind.cpp`. Verified against a pre-change mep (`build/c-agent-mm`)
      through `:source` of a probe script on Xvfb. 52 calls covered widths,
      indent/tabs/case_indent specs, lisp indent tables (name order kept),
      parse failures, the Prolog refusal and bad arguments: identical
      output.
  - Clojure: the earlier session had finished `clojure_format.c` and its
    C header, but CMake still listed the deleted `clojure_reader_compat.cpp`
    and `clojure_format.cpp`, so the tree did not configure. Both are now
    replaced by `clojure_format.c` (mep_core, mep-clojure-lsp, the format
    test). `src/clojure_format.cpp` is dead code left in the tree. The
    Clojure LSP's own conversion is unfinished and outside this sprint.
  - `editor_bridge.cpp` was missing `#include "lua_env.h"` after the
    lua_env conversion and no longer compiled. Fixed.
- [x] Engines still written in C++ (`rust`, `crystal`, `csharp`, `scheme`,
      `bash`, `sql`): the OFF build compiles
      `src/pure_c/lua_bind_format_stubs.c`, where each binding returns
      `nil, "<lang> formatter is not in the pure-C build yet"`. `gf` then
      shows that message as it would any formatter error.
- [x] Drop their source lists from `mep_core` when OFF (pure_c.cmake drops
      every `.cpp`). They still build for the LSP servers when ON. Bash has
      a half-finished C port in the tree (`bash_format.c` calls
      `bash_format_ast_ops()`, which nothing defines yet), so it stays
      stubbed for now.

## S2. Cut peripheral features from the pure-C build

Before S4 the C++ reference retained these features. Both builds now use
the same C stubs. Their commands report that the feature is unavailable.

Decided 2026-12-14 (user): **cut mail and the HTML/web pane**. Keep
YouTube. Music and collab are only 66 and 76 lines of C++ glue, cheaper to
port than to stub, so they are kept too.

- [x] Mail (`editor_mail.cpp` 1.9k + its `ui_*` drawing): stubbed
- [x] HTML/web pane (`ui_html.cpp` 2.9k + `editor_html.cpp`): stubbed

Kept no matter what: text editing, modes, motions, undo, buffers, panes,
tabs, splits, the command line, Lua config and plugins, search, picker,
completion, syntax highlighting, folds, the file tree, the terminal pane,
org/markdown rendering, images, PDF, sheets, git status, and save/restore
of sessions.

## S3. Port the core

### Approach (decided 2026-12-14)

The core is written as a **new C copy beside the C++ one**, in
`src/pure_c/`, and only the pure-C build compiles it. It is not converted
in place. The C++ build keeps compiling the C++ core unchanged, which keeps
it working and makes it the oracle: once the OFF build links, the two
binaries are compared with the replay/screenshot tools and the live checks.
S4 then deletes the C++ core.

Why not in place: the `Editor` class holds ~115 C++ members, and `ui_*.cpp`
reads them through accessors. Moving any of them to C types first would
need C++ wrapper fields and changes in every caller. Writing the copy needs
neither, the files can be split among agents, and the C++ build is never
broken in between.

What happens to the cut features at the flip: mail and the HTML/web pane
leave **both** builds until they are ported (their C++ needs the C++
`Editor`). The same applies to the C++ core tests (`editor_*_test.cpp`).
Both are on the restore lists below.

### Conventions (every translation follows these)

- **Location.** Every new file goes in `src/pure_c/`. Headers there with
  the same name as a C++ header (`editor.h`, `ui_state.h`, `editor_types.h`,
  `editor_internal.h`, `editor_sessions.h`) replace it for `.c` files in that
  directory, because `#include "x.h"` searches the including file's
  directory first. `main.c` and `ui_*.c` go into the `mep` executable, and
  every other `src/pure_c/*.c` into `mep_core` (cmake/pure_c.cmake globs
  them, so add new files and reconfigure). `tools/pure_c_check.sh FILE...`
  compiles files with the OFF build's flags.
- **Editor state.** There is no `Editor` type in C. The C++ class's data
  members become fields of `EditorState` with the **same names**
  (`src/pure_c/editor_core_fields.h`, included inside the struct under
  `MEP_PURE_C_CORE`, which only the OFF build defines). Their C types live in
  `src/pure_c/editor_core_types.h`. Member `foo_` in a method body becomes
  `e->foo_`.
- **Methods.** `Editor::FooBar(args)` becomes `ed_foo_bar(EditorState *e,
  args)`, with the prototype in `src/pure_c/editor_api.h`. That header is
  generated with type-mapping rules written at its top. Before each
  prototype it shows the C++ declaration and where the C++ body lives. The
  owner of a function may fix its prototype. Everyone else calls it as
  declared. A call to another method `Bar(x)` becomes `ed_bar(e, x)`. C++
  default arguments are listed beside the prototype, and C callers pass
  them explicitly.
- **Globals of the frame loop.** `ui_state.h`'s C version declares
  `extern EditorState g_editor;`, so `g_editor.Foo(x)` becomes
  `ed_foo(&g_editor, x)` and field access is unchanged. UI functions keep
  their C++ names (`DrawPane`, ...) unless a name collides with a C symbol
  already in the build. Collisions get a `Ui` prefix, recorded in
  `ui_state.h`.
- **Strings and containers.** Use `base/str.h` (`Str`, `StrView`,
  `StrList`, `SV_LIT`), `base/array.h` (`ARRAY(T)`), `base/map.h`
  (`IntMap`/`StrMap`), and `base/umap.h` where libstdc++'s unordered_map
  iteration order shows in output. `std::sort` becomes `sort_like_std` (or
  `sort_stable` for stable_sort) from `base/sort.h`.
- **Fidelity.** Translate behaviour as written. Do not redesign or fix
  bugs, so the C++ binary stays a valid oracle. Exceptions become error
  returns (the C++ frame loop's catch-all has no C equivalent: where C++
  relied on it, make the failure path explicit). Lambdas become static
  functions with a context struct.
- **Cut features** (mail, HTML/web pane): a `src/pure_c/*_stub.c` defines
  their `ed_*` functions to do nothing or return the "absent" value
  (false, -1, NULL, an empty view), and commands report "not in the pure-C
  build yet".

### Work split (agents own whole files; the meter is the link)

- [x] W1a contract types: `editor_core_types.h/.c`, `editor_core_fields.h`,
      `pure_c/editor.h`, `editor_types.h`, `editor_sessions.h`,
      `editor_internal.h`; `editor_api.h` compiles
- [x] W1b `pure_c/ui_state.h` (globals and prototypes in C)
- [x] W2 translations (after W1): editor.cpp in 8 slices by section,
      editor.h inline bodies, the `editor_*.cpp` area files, editor_bridge +
      lua_bind, main, ui_pane (2 parts), the other ui files, the mail/html
      stubs
  - The C editor archive defines all 1,734 methods with implementations.
    Four unused notebook declarations have no C++ bodies. Their job callbacks
    already live in `src/editor_notebook.c`.
  - `just test-c mep-pure-c-editor-test` links the editor, bridge, and Lua
    with TinyCC. It verifies edits, undo, save and reload on Unix, pane
    splitting, and both cut-feature messages. Its Linux runtime dependencies
    include no C++ runtime. The test supplies five window-system hooks.
  - TinyCC compiles the driver, menus, input, popups, layout, sidebars, tabs,
    pane dispatch and headers, notebook controls, embedded programs, PDF,
    office, spreadsheet, text layout, folded and wrapped rows, decorations,
    inline math, overlays, and post-processing. Embedded MEPML output uses the C
    HTML block, inline, table and paint code, including SVG and math.
    Standalone browser navigation stays disabled under S2.
- [x] W3 link, run, replay-diff against the C++ build, fix
  - Six headless CLI comparisons matched the C++ build for Lua, Org export,
    CAD, and MEPML. A temporary dashboard build that aborts on pane drawing
    matched both 1000×650 Xvfb screenshots pixel for pixel, including all
    27 hint targets.
  - With the remaining unfinished render paths guarded by aborts in a
    temporary build, image, PDF, CSV, and DOCX fixtures matched the C++
    build pixel for pixel in normal and hint views at 1000×650. The PDF
    live check passed 38/38. After the text renderer landed, all 30 checks
    in the three previously failing sheet scenarios (panekeys, text, yank)
    passed. UTF-8 plain text and Org fixtures also matched both screenshots
    pixel for pixel, with 31 and 38 hint targets respectively. The plain
    text comparison exposed a Lua decoration ownership bug, now covered by
    `mep-pure-c-editor-test`.
  - `just test-c` passed all 132 tests. The C++ reference executable built
    with `MEP_CXX=ON`.

## S4. Flip (2026-12-15)

- [x] `cxx_remaining.txt` empty; the OFF build links. `scripts/deps-audit.sh`
      (or a one-line `ldd`/`nm` check) shows no libstdc++.
- [x] Pure-C `mep` passes the live checks (`tools/*_live_check.py`) and the
      replay/screenshot oracle for every feature that is kept.
- [x] `MEP_CXX` defaults to OFF. `just build` is pure C, and
      `just build-cxx` adds the LSP servers, the C++ formatters, and the
      C++ tests.
- [x] Return to `C_MIGRATION_PLAN.md`. Its remaining work is the S1/S2
      cuts (restoring each feature as a C port), Stage 5, and the C++
      tests.

### Final verification on Linux

- TinyCC and Clang linked the editor. The CMake default selected C alone.
  Ninja listed zero C++ compilations for `mep`, the meter was empty, and
  `ldd` showed neither libstdc++ nor libc++. A clean build in a disposable
  checkout removed an unrelated marker under `build/`, linked the editor
  in 4.4 seconds and passed the editor test. The next incremental build
  had no work. The default Clang installation included 31 C language
  servers and omitted the disabled C++ programs.
- All 132 TinyCC tests passed in one run. The 27 additional C++ mode
  tests passed across two runs, as did its editor smoke test. Six CLI
  comparisons against the saved C++ editor matched again after the switch.
- All 17 live programs passed. A loaded run missed one spreadsheet
  double-click. Both the mouse scenario and the full 122-check spreadsheet
  run passed again. The Git suite now runs serially because it measures
  wall time for repository status.
- Compared all 23 replay scenarios with screenshots against the saved
  C++ editor. The retained checkpoints matched. Both editors used the
  same TeX helper for math. Temporary copies skipped only standalone HTML
  actions and their checkpoints in `click-corpus`, `editor-document-sessions`,
  `pane-corpus` and `texture-corpus`. The new `mepml-inline` scenario checks
  embedded HTML, tables and SVG through view toggles.
- `just build-cxx` built the C editor with its optional C++ tools. All
  six optional Lua formatters returned text with C++ enabled and the
  expected unavailable messages with it disabled. The Clojure server
  uses a C++ adapter to the shared C reader and formatter. Its 100 server
  checks and 30 formatter checks passed.

## Features cut from the pure-C build (restore list)

- Mail and the HTML/web pane (S2). Replace `editor_mail_stub.c`,
  `editor_html_stub.c`, and `lua_bind_html_stub.c` with the editor commands,
  bindings, and pane rendering when these features return.

- `mep.format_rust`, `format_crystal`, `format_csharp`, `format_scheme`,
  `format_bash`, `format_sql` (S1): stubs in
  `src/pure_c/lua_bind_format_stubs.c`. Restoring one means porting its
  engine (or finishing the Bash port) and moving its binding into
  `lua_bind_format.c`.

## Tests to restore

The following sources still depend on the retired C++ Editor class.
Port them to the C API and the hooks in `src/bench/editor_ui_stubs.c`.
The C editor smoke test covers part of this behavior.

- `mep-editor-fold-test` (`src/editor_fold_test.cpp`)
- `mep-editor-reload-test` (`src/editor_reload_test.cpp`)
- `mep-editor-text-object-test` (`src/editor_text_object_test.cpp`)
- `mep-editor-block-settings-test` (`src/editor_block_settings_test.cpp`)
