# C migration: mep in C, one unit at a time

Goal: every source file mep owns is C. `project(mep LANGUAGES C)`, no
libstdc++/libc++ in the link, no C++ compiler in the toolchain. The work
is done one unit at a time, and **mep builds, runs and passes `just test`
after every single checkbox**.

Status legend: `[ ]` not started, `[~]` in progress, `[x]` done.

---------------------------------------------------------------------------

## 1. Audit (2026-12-07)

What is being converted, excluding `grammars/` and `third_party/` (already C):

| | Files | Lines |
| --- | --- | --- |
| `src/**/*.cpp`, `*.h`, `*.cppm`, `*.c`, `*.mm` | 1,227 | 1.71M |
| of which embedded data (fonts, `dr_*.h`, `stb_vorbis.c`) -- already C or trivially so | 13 | 570k |
| of which C++ to convert | ~1,210 | **~1.14M** |
| ...of that, generated vocabulary tables (`*_vocab*`, `*_names`, `*_bcl`, `*_stdlib`) | ~75 | ~210k |
| ...of that, tests, benches and smoke mains | ~300 | ~105k |
| `tools/*.cpp`, `tools/ts_generate/` | ~25 | ~12k |

What the C++ leans on (line counts across `src/`, embedded data excluded):

| Construct | Lines | C replacement (section 3) |
| --- | --- | --- |
| `std::string` / `std::string_view` | 42k / 3k | `Str` (owned) and `StrView` |
| `std::vector` | 17.5k | typed growable array macro |
| lambdas | ~4.3k | static function + `void *ctx` |
| `class`/`struct` definitions | ~4.3k | plain structs + `prefix_verb()` functions |
| `std::sort`/`find`/`min`/`max` | 4.1k | `qsort`, loops, macros |
| `try`/`throw`/`catch` | 2.1k | error return + out-parameter |
| `virtual` | 1.9k | struct of function pointers |
| `operator` overloads | 1.8k | named functions (`v3_add`) -- mostly `cad_*`, `gfx/vecmath.h` |
| maps and sets | 1.8k | one hash map, one ordered map |
| `std::filesystem` | 1.4k | `fs_*` wrappers over POSIX / Win32 |
| `unique_ptr`/`shared_ptr` | 940 | explicit ownership, `_free()` functions, refcount where truly shared |
| `optional`/`variant` | 690 | `bool has_x` + value; tagged union |
| threads, mutexes, atomics | 380 | thin wrapper over pthreads / Win32, `<stdatomic.h>` |
| `template<` | 350 | macros, or one concrete type |
| `std::function` | 330 | `struct { fn; ctx; }` |
| raw string literals `R"(...)"` | 63 files | build-time embedding (section 2, decision D3) |
| C++20 modules | 3 `.cppm` | plain headers (Stage 0) |

The size is the honest headline: about 800k lines of hand-written C++
are rewritten, plus their tests. The order below is chosen so it can stop at any checkbox and still
be a working editor, with a mixed C/C++ build in between.

---------------------------------------------------------------------------

## 2. Decisions to make before Stage 1

- [ ] **D1. C dialect.** Recommended: C11 plus the two GNU extensions both
  Clang and GCC have (`__attribute__((cleanup))` is *not* one to rely on;
  `typeof` is). C23 would give `#embed`, `nullptr`, `constexpr` and
  `typeof` as standard, but needs Clang 19+/GCC 15+ everywhere, including
  emcc.
- [ ] **D2. Windows compiler.** `scripts/windows-build.bat` uses MSVC `cl`.
  MSVC's C mode is C11/C17 with no GNU extensions and partial C23. Either
  switch the Windows build to clang-cl (recommended: one dialect on every
  platform), or restrict the whole tree to what `cl /std:c17` accepts.
- [x] **D3. Embedded text.** 63 files hold Lua, tree-sitter queries, JS
  and CSS in raw string literals (`treesitter_queries.h`, the
  `language_ui_*.h` set, four blocks in `main.cpp`). C has no raw
  strings. Recommended: move each to a real file (`src/embed/...`) and
  generate a `.h` byte array at configure time. `CMakeLists.txt` already
  does the file-to-generated-header half four times (grammar
  `<name>_queries.h`, `mepml_default_style.h`, the test drivers,
  `ts_generate_embedded.h`), but into raw string literals; one shared
  `mep_embed()` helper emitting `file(READ ... HEX)` byte arrays replaces
  all four and needs no new tool. Byte arrays also avoid MSVC's 64 KB
  string-literal limit. Scope: about 24k lines in 47 non-test files
  (`treesitter_queries.h` 3.6k, the `language_ui_*.h` set ~16k,
  `reference_manager.h` 1k, `main.cpp` 0.7k, shaders, LSP preludes).
  One-line raw strings (`mcp_bridge.cpp` has 124) are left for each
  file's own conversion, where they become ordinary escaped literals. This can be
  done *now*, in C++, and is worth doing first: it turns those headers
  into data before anything has to be converted.
- [ ] **D4. Error convention.** Recommended: functions that can fail
  return `bool` (or an enum) and take `Str *err`. No `setjmp`/`longjmp`
  outside the two places that are already structured that way (Lua's own
  error handling, the JS engine).
- [ ] **D5. Allocation convention.** Recommended: plain `malloc`/`free`
  behind `xmalloc` (abort on OOM), every owning struct gets
  `x_init`/`x_free`, plus an arena for parse trees -- the language
  tooling (Stage 5) is almost entirely allocate-many, free-all-at-once.
- [ ] **D6. Naming.** Recommended: `module_verb_noun()`, types
  `PascalCase`, no typedef'd pointers. `gfx::Mesh` becomes `GfxMesh`,
  `cad::Body` becomes `CadBody`.
- [ ] **D7. Objective-C++.** The six `.mm` files become `.m` when the
  headers they include are C. Nothing to decide, but it fixes their place
  in the order: each converts with its sibling `.cpp`.

---------------------------------------------------------------------------

## 3. How one unit is converted

A *unit* is a `.h` with its `.cpp` (and its `_test.cpp`). The rule that
keeps mep working is that **C++ can include a C header, but C cannot
include a C++ header** -- so units convert leaves-first, in include order,
and every stage below only depends on stages above it (checked
mechanically against the `#include` graph; the three cycles it found are
each kept inside one stage).

For each checkbox:

1. `foo.cpp` becomes `foo.c`; `foo.h` becomes a C header wrapped in
   `#ifdef __cplusplus extern "C" { #endif`.
2. Its C++ callers still need to compile. Two ways, pick per unit:
   - **Few callers:** update the call sites to the C API in the same
     commit.
   - **Many callers** (`json.h` has 69 dependents, `rpc_framing.h` 46,
     `cad_math.h` 29): add `foo_cxx.h`, a header-only C++ shim that
     presents the old `std::string`/`std::vector` signatures on top of
     the C API. Callers switch their include and nothing else. The shim
     is deleted when its last C++ includer has been converted.
3. `foo_test.cpp` is left **unchanged** for this step (through the shim if
   need be). An untouched test passing against the rewritten unit is the
   evidence the rewrite is right. The test itself becomes C in a later
   pass over the stage.
4. Update `CMakeLists.txt` (the source lists name files explicitly).
5. Gate: `just build-native && just test`, then launch mep and exercise
   the feature. For anything under `gfx/` or reachable from the web
   build, also `just build-web`.
6. One unit, one commit.

Generated code is regenerated, not hand-converted: `src/tex/gen/` comes
from `tools/web2cpp` (which becomes a web2c), the `*_vocab*`, `*_names`
and `*_bcl` tables come from `scripts/gen_*` and `tools/gen_*`, and the
grammar tooling in `tools/ts_generate` already emits C.

---------------------------------------------------------------------------

## Stage 0. Groundwork (still all C++; no behaviour change)

- [ ] Decisions D1-D6 recorded here.
- [x] `path_util.cppm`, `text_diff.cppm`, `gfx/model_read_util.cppm` back
  to ordinary headers. Removes C++20 module scanning
  (`CMAKE_CXX_SCAN_FOR_MODULES OFF`), and with it the `clang-scan-deps`
  include-path and `emscan-deps` wrapper blocks at the top of
  `CMakeLists.txt`. PCH stays disabled on macOS and Emscripten -- its
  stated reason (PCH vs module BMIs) is gone, but re-enabling it is
  untested there.
- [x] D3: embedded Lua/queries/JS/CSS out of raw string literals into
  files plus generated byte arrays. 94 files under `src/embed/` (950 KB)
  from 41 sources; `mep_embed_array()` in `CMakeLists.txt` also drives the
  four generators that already existed. Each moved string was checked
  byte for byte against what the original program produced, and the
  `tools/*_ui_check.py` scripts read the files now. Raw literals of one or
  two lines (124 in `mcp_bridge.cpp`, a few elsewhere) and those in tests
  remain, for each file's own conversion.
- [ ] `MEP_STRICT_C_FLAGS` beside `MEP_STRICT_FLAGS` (drop
  `-Wnon-virtual-dtor`, `-Wold-style-cast`, `-Woverloaded-virtual`; add
  `-Wstrict-prototypes`, `-Wmissing-prototypes`, `-Wvla`).
- [ ] `set(CMAKE_C_STANDARD ...)`, and a `.clang-tidy` / cppcheck / IWYU
  configuration that covers `.c` files (`just lint`).
- [ ] Precompiled header and `MEP_UNITY_BUILD` reviewed: both are C++
  specific today and must not pull C++ headers into `.c` files.
- [ ] A CI-style check that fails if a `.c` file or an `extern "C"`
  header includes a C++ header.

### Known failures that predate this work

Recorded so they are not mistaken for regressions (2026-12-07):

- `just test` stops at its first step, `mep-check-help --strict`, on 9
  problems in `help/` (missing/stale exported HTML, broken links). Run
  the unit-test loop from that recipe directly until it is fixed.
- `mep-treesitter-test` fails its D-language capture check (a
  dynamically loaded grammar from `.ts-grammars/`).
- `mep-collab-session-test` exits 2 without a `ws://` URL (noted in the
  justfile).
- `just build-web` fails to link: `src/git/proc.cpp` calls
  `posix_spawnp`, which Emscripten does not provide. Everything compiles.
- In a shell whose `LD_LIBRARY_PATH` carries a newer nixpkgs `alsa-lib`,
  `build/native/mep` fails to start (`GLIBC_2.43 not found`); run with
  `env -u LD_LIBRARY_PATH`.

## Stage 1. The base library (new code, `src/base/`)

Everything else is written against this, so it comes first and gets its
own tests. Nothing in mep changes behaviour in this stage.

- [ ] `base/mem.{h,c}` -- `xmalloc`/`xrealloc`, arena
- [ ] `base/str.{h,c}` -- `Str`, `StrView`, builder, formatting, UTF-8
- [ ] `base/array.h` -- typed growable array
- [ ] `base/map.{h,c}` -- hash map (string and integer keys), ordered map
- [ ] `base/sort.{h,c}` -- stable sort, binary search
- [ ] `base/fs.{h,c}` -- paths, directory walk, read/write whole file
  (replaces `std::filesystem`; absorbs `path_util`)
- [ ] `base/thread.{h,c}` -- thread, mutex, condition variable, atomics
- [ ] `base/closure.h` -- the `{fn, ctx}` callback convention
- [ ] `base/cxx_shim.h` -- `Str`<->`std::string`, array<->`std::vector`
  helpers for the `*_cxx.h` shims (deleted at the end)

## Stage 2. Leaf utilities (no project dependencies)

36 units, 9.7k lines.


### `json` (534 lines)

- [ ] `json.h` (534, used by 69)

### `rpc` (82 lines)

- [ ] `rpc_framing.h` (82, used by 46)

### `frame` (70 lines)

- [ ] `frame_activity.h` (70, used by 10)

### `platform` (238 lines)

- [ ] `platform_compat.{cpp,h}` (238, used by 8)

### `path` (31 lines)

- [ ] `path_util.cppm` (31)

### `url` (220 lines)

- [ ] `url_util.h` (220, used by 5)

### `base64` (59 lines)

- [ ] `base64.h` (59)

### `uint128` (103 lines)

- [ ] `uint128.h` (103)

### `line` (82 lines)

- [ ] `line_edit.h` (82)

### `text` (945 lines)

- [ ] `text_diff.{cpp,cppm}` + `text_diff_test.cpp` (397)
- [ ] `text_quality.h` + `text_quality_test.cpp` (246)
- [ ] `text_buffer_bench.cpp` (132, test/bench)
- [ ] `text_crdt_bench.cpp` (170, test/bench)

### `regex` (1.2k lines)

- [ ] `regex.{cpp,h}` (1.2k)

### `indent` (906 lines)

- [ ] `indent.{cpp,h}` + `indent_test.cpp` (906)

### `spell` (657 lines)

- [ ] `spell.{cpp,h}` + `spell_test.cpp` (657)

### `persist` (263 lines)

- [ ] `persist.h` (263, used by 6)

### `term` (271 lines)

- [ ] `term_run_timer.h` + `term_run_timer_test.cpp` (271)

### `theme` (320 lines)

- [ ] `theme_recolor.h` + `theme_recolor_test.cpp` (320)

### `symbol` (327 lines)

- [ ] `symbol_picker.h` (327)

### `hover` (124 lines)

- [ ] `hover_highlight_lua.h` (124)

### `reference` (1.0k lines)

- [ ] `reference_manager.h` (1.0k)

### `pl` (82 lines)

- [ ] `pl_dialect.h` (82, used by 5)

### `m` (192 lines)

- [ ] `m_dialect.h` (192)

### `web` (655 lines)

- [ ] `web_theme_script.h` (353)
- [ ] `web_ladder_test.cpp` (302, test/bench)

### `fold` (595 lines)

- [ ] `fold_test.cpp` (595, test/bench)

### `folds` (585 lines)

- [ ] `folds.h` (585)

### `file` (121 lines)

- [ ] `file_dialog.{cpp,h}` (89)
- [ ] `file_dialog_macos.mm` (32)

## Stage 3. Codecs and containers

47 units, 585.1k lines.


### `deflate` (642 lines)

- [ ] `deflate.{cpp,h}` (642, used by 9)

### `zstd` (770 lines)

- [ ] `zstd_decode.{cpp,h}` (770)

### `zip` (282 lines)

- [ ] `zip_archive.{cpp,h}` (282, used by 7)

### `xml` (692 lines)

- [ ] `xml_doc.{cpp,h}` (692, used by 9)

### `png` (445 lines)

- [ ] `png_codec.{cpp,h}` (445, used by 7)

### `jpeg` (1.4k lines)

- [ ] `jpeg_codec.{cpp,h}` (1.1k, used by 6)
- [ ] `jpeg_encoder_test.cpp` (327, test/bench)

### `gif` (320 lines)

- [ ] `gif_codec.{cpp,h}` (320)

### `bmp` (174 lines)

- [ ] `bmp_codec.{cpp,h}` (174)

### `ccitt` (686 lines)

- [ ] `ccitt_codec.{cpp,h}` + `ccitt_codec_test.cpp` (686)

### `image` (1.2k lines)

- [ ] `image_procgen.{cpp,h}` + `image_procgen_test.cpp` (520)
- [ ] `image_codec.{cpp,h}` + `image_codec_test.cpp` (478, used by 6)
- [ ] `image_doc.{cpp,h}` (220, used by 8)

### `wav` (120 lines)

- [ ] `wav_doc.{cpp,h}` (120)

### `aac` (1.8k lines)

- [ ] `aac_decoder.{cpp,h}` + `aac_decoder_test.cpp` (1.8k)

### `mov` (555 lines)

- [ ] `mov_container.{cpp,h}` + `mov_container_test.cpp` (555)

### `h264` (5.8k lines)

- [ ] `h264_cabac.{cpp,h}` (694)
- [ ] `h264_internal.h` (316)
- [ ] `h264_mb.{cpp,h}` (1.5k)
- [ ] `h264_tables.cpp` (203)
- [ ] `h264_cabac_mb.cpp` (565)
- [ ] `h264_deblock.cpp` (166)
- [ ] `h264_slice.{cpp,h}` (477)
- [ ] `h264_decoder.{cpp,h}` + `h264_decoder_test.cpp` (1.9k)

### `music` (111 lines)

- [ ] `music_decode.{cpp,h}` + `music_decode_smoke_main.cpp` (111)

### `audio` (1.4k lines)

- [ ] `audio_capture.{cpp,h}` + `audio_capture_smoke_main.cpp` + `audio_capture_test.cpp` (1.1k)
- [ ] `audio_decoders.{cpp,h}` (130)
- [ ] `audio_capture_macos.mm` (209)

### `(data)` (568.8k lines)

- [ ] `dr_flac.h` (12.6k)
- [ ] `dr_mp3.h` (5.3k)
- [ ] `emoji_font_data.h` (62.0k)
- [ ] `font_data.h` (22.5k)
- [ ] `icon_font_data.h` (90.5k)
- [ ] `office_font_data.h` (137.6k)
- [ ] `office_font_data_mono.h` (97.9k)
- [ ] `office_font_data_serif.h` (126.4k)
- [ ] `stb_vorbis.c` (5.6k)
- [ ] `symbol_font_data.h` (8.5k)

## Stage 4. Process, network, VCS

48 units, 30.4k lines.


### `job` (2.0k lines)

- [ ] `job.{cpp,h}` + `job_test.cpp` (1.7k, used by 9)
- [ ] `job_win_test.cpp` (267, test/bench)

### `tcp` (400 lines)

- [ ] `tcp_client.{cpp,h}` (400)

### `http` (633 lines)

- [ ] `http_server.{cpp,h}` (304)
- [ ] `http_client.{cpp,h}` (329)

### `collab` (2.5k lines)

- [ ] `collab_websocket.{cpp,h}` (531)
- [ ] `collab_crdt.{cpp,h}` + `collab_crdt_test.cpp` (855)
- [ ] `collab_relay.cpp` (341)
- [ ] `collab_websocket_stub.cpp` (169)
- [ ] `collab_session.{cpp,h}` + `collab_session_test.cpp` (527)
- [ ] `collab_web_session.cpp` (127)

### `youtube` (802 lines)

- [ ] `youtube_player.{cpp,h}` + `youtube_player_test.cpp` (802)

### `test` (717 lines)

- [ ] `test_runner.{cpp,h}` + `test_runner_test.cpp` (717)

### `project` (1.2k lines)

- [ ] `project_search.{cpp,h}` + `project_search_test.cpp` (1.2k)

### `workspace` (661 lines)

- [ ] `workspace_git.{cpp,h}` (237)
- [ ] `workspace_test.cpp` (424, test/bench)

### `git` (12.0k lines)

- [ ] `git/git.h` + `git/git_test.cpp` (1.5k, used by 14)
- [ ] `git/sha1.{cpp,h}` (131)
- [ ] `git/util.{cpp,h}` (609, used by 11)
- [ ] `git/config.cpp` (421)
- [ ] `git/diff.cpp` (1.5k)
- [ ] `git/index.cpp` (451)
- [ ] `git/log.{cpp,h}` (1.0k)
- [ ] `git/object.cpp` (453)
- [ ] `git/odb.{cpp,h}` (548)
- [ ] `git/proc.cpp` (143)
- [ ] `git/status.cpp` (585)
- [ ] `git/git_job.{cpp,h}` (111)
- [ ] `git/ops.{cpp,h}` (2.2k)
- [ ] `git/repo.cpp` (1.0k)
- [ ] `git/cli.cpp` (1.3k)

### `mail` (7.6k lines)

- [ ] `mail_keychain_macos.{cpp,h}` (178)
- [ ] `mail.{cpp,h}` + `mail_test.cpp` (3.7k, used by 5)
- [ ] `mail_crypto.{cpp,h}` (364)
- [ ] `mail_ui.h` (122)
- [ ] `mail_net.{cpp,h}` (2.4k)
- [ ] `mail_imap.{cpp,h}` (784)

### `mp4` (2.0k lines)

- [ ] `mp4_demux.{cpp,h}` + `mp4_demux_test.cpp` (1.5k)
- [ ] `mp4_player.{cpp,h}` (490)

## Stage 5. Language tooling (parsers, formatters, LSP servers) -- independent of each other, any order

424 units, 609.5k lines.


### `ada` (5.1k lines)

- [ ] `ada_lsp.{cpp,h}` + `ada_lsp_test.cpp` (4.4k)
- [ ] `ada_lsp_server.cpp` (718)

### `apl` (4.8k lines)

- [ ] `apl_lex.{cpp,h}` (337)
- [ ] `apl_lsp_vocab.{cpp,h}` (629)
- [ ] `apl_format.{cpp,h}` + `apl_format_test.cpp` (549)
- [ ] `apl_lsp.{cpp,h}` + `apl_lsp_test.cpp` (2.4k)
- [ ] `apl_lsp_index.{cpp,h}` (230)
- [ ] `apl_lsp_server.cpp` (710)

### `bash` (8.9k lines)

- [ ] `bash_parse.{cpp,h}` (2.5k)
- [ ] `bash_format.{cpp,h}` + `bash_format_test.cpp` (2.1k)
- [ ] `bash_lsp_index.{cpp,h}` (774)
- [ ] `bash_lsp.{cpp,h}` + `bash_lsp_test.cpp` (1.1k, used by 5)
- [ ] `bash_lsp_completion.cpp` (656)
- [ ] `bash_lsp_diagnostics.cpp` (633)
- [ ] `bash_lsp_server.cpp` (621)
- [ ] `bash_lsp_vocab.cpp` (515)

### `c` (37.0k lines)

- [ ] `c_ast.{cpp,h}` (4.1k)
- [ ] `c_format_internal.h` (833, used by 7)
- [ ] `c_lsp_std_names.{cpp,h}` (18.4k)
- [ ] `c_format.{cpp,h}` + `c_format_test.cpp` (675)
- [ ] `c_format_annotator.cpp` (2.2k)
- [ ] `c_format_indenter.cpp` (1.7k)
- [ ] `c_format_lexer.cpp` (870)
- [ ] `c_format_line_formatter.cpp` (601)
- [ ] `c_format_parser.cpp` (1.6k)
- [ ] `c_format_whitespace.cpp` (572)
- [ ] `c_lsp.{cpp,h}` + `c_lsp_test.cpp` (4.4k)
- [ ] `c_lsp_server.cpp` (687)
- [ ] `c_lsp_vocab.cpp` (337)

### `cobol` (4.9k lines)

- [ ] `cobol_syntax.{cpp,h}` (279)
- [ ] `cobol_format.{cpp,h}` + `cobol_format_test.cpp` (1.5k)
- [ ] `cobol_lsp.{cpp,h}` + `cobol_lsp_test.cpp` (2.4k)
- [ ] `cobol_lsp_server.cpp` (682)

### `cpp` (18.3k lines)

- [ ] `cpp_format.{cpp,h}` + `cpp_format_test.cpp` (3.6k)
- [ ] `cpp_lsp_std_names.cpp` (968)
- [ ] `cpp_ast_internal.h` (44)
- [ ] `cpp_ast.{cpp,h}` (2.0k, used by 6)
- [ ] `cpp_lsp_index.h` (238)
- [ ] `cpp_parse.cpp` (3.8k)
- [ ] `cpp_lsp.{cpp,h}` + `cpp_lsp_test.cpp` (4.0k, used by 5)
- [ ] `cpp_lsp_diagnostics.cpp` (861)
- [ ] `cpp_lsp_features.cpp` (1.5k)
- [ ] `cpp_lsp_server.cpp` (856)
- [ ] `cpp_lsp_vocab.cpp` (564)

### `crystal` (39.7k lines)

- [ ] `crystal_lsp_stdlib.{cpp,h}` (17.3k)
- [ ] `crystal_syntax.{cpp,h}` (3.3k)
- [ ] `crystal_ast.{cpp,h}` (1.0k)
- [ ] `crystal_parser.{cpp,h}` (6.9k)
- [ ] `crystal_format_internal.h` (482)
- [ ] `crystal_lsp_analysis.{cpp,h}` (1.2k)
- [ ] `crystal_format.{cpp,h}` + `crystal_format_test.cpp` (2.4k)
- [ ] `crystal_format_call.cpp` (1.9k)
- [ ] `crystal_format_visit.cpp` (2.5k)
- [ ] `crystal_lsp.{cpp,h}` + `crystal_lsp_test.cpp` (1.8k)
- [ ] `crystal_lsp_diagnostics.cpp` (188)
- [ ] `crystal_lsp_format.cpp` (40)
- [ ] `crystal_lsp_server.cpp` (671)

### `csharp` (64.3k lines)

- [ ] `csharp_lsp_bcl.{cpp,h}` (23.9k)
- [ ] `csharp_syntax_factory.{cpp,h}` (2.8k)
- [ ] `csharp_syntax.{cpp,h}` (1.2k)
- [ ] `csharp_parser_internal.h` (629, used by 15)
- [ ] `csharp_syntax_facts.cpp` (2.1k)
- [ ] `csharp_directive_parser.cpp` (977)
- [ ] `csharp_directives.cpp` (344)
- [ ] `csharp_doc_parser.cpp` (1.6k)
- [ ] `csharp_lexer.cpp` (2.6k)
- [ ] `csharp_lexer_string.cpp` (1.1k)
- [ ] `csharp_lexer_xml.cpp` (1.7k)
- [ ] `csharp_parser.{cpp,h}` (621)
- [ ] `csharp_parser_a.cpp` (2.0k)
- [ ] `csharp_parser_b.cpp` (2.3k)
- [ ] `csharp_parser_c.cpp` (2.4k)
- [ ] `csharp_parser_d.cpp` (2.3k)
- [ ] `csharp_parser_e.cpp` (1.7k)
- [ ] `csharp_parser_f.cpp` (1.4k)
- [ ] `csharp_parser_f2.cpp` (1.2k)
- [ ] `csharp_syntax_parser.cpp` (560)
- [ ] `csharp_format_internal.h` (466)
- [ ] `csharp_lsp_analysis.{cpp,h}` (1.4k)
- [ ] `csharp_format.{cpp,h}` + `csharp_format_test.cpp` (607)
- [ ] `csharp_format_engine.cpp` (1.4k)
- [ ] `csharp_format_rules.cpp` (1.5k)
- [ ] `csharp_format_trivia.cpp` (1.0k)
- [ ] `csharp_lsp_diagnostics.cpp` (764)
- [ ] `csharp_lsp_types.cpp` (1.4k)
- [ ] `csharp_lsp.{cpp,h}` + `csharp_lsp_test.cpp` (1.7k)
- [ ] `csharp_lsp_server.cpp` (670)

### `clojure` (8.2k lines)

- [ ] `clojure_lsp_core_names.{cpp,h}` (1.7k)
- [ ] `clojure_reader.{cpp,h}` (1.3k)
- [ ] `clojure_format.{cpp,h}` + `clojure_format_test.cpp` (760)
- [ ] `clojure_lsp_analysis.{cpp,h}` (2.1k)
- [ ] `clojure_lsp.{cpp,h}` + `clojure_lsp_test.cpp` (1.2k)
- [ ] `clojure_lsp_diagnostics.cpp` (460)
- [ ] `clojure_lsp_server.cpp` (678)

### `dart` (5.1k lines)

- [ ] `dart_lsp.{cpp,h}` + `dart_lsp_test.cpp` (4.3k)
- [ ] `dart_lsp_server.cpp` (753)

### `fish` (6.1k lines)

- [ ] `fish_lsp_vocab.{cpp,h}` (313)
- [ ] `fish_parse.{cpp,h}` (2.0k)
- [ ] `fish_format.{cpp,h}` + `fish_format_test.cpp` (894)
- [ ] `fish_parse_errors.cpp` (504)
- [ ] `fish_lsp.{cpp,h}` + `fish_lsp_test.cpp` (1.8k)
- [ ] `fish_lsp_server.cpp` (564)

### `fortran` (16.3k lines)

- [ ] `fortran_format.{cpp,h}` + `fortran_format_test.cpp` (2.8k)
- [ ] `fortran_lsp_vocab.{cpp,h}` (5.0k)
- [ ] `fortran_parse_internal.h` (23)
- [ ] `fortran_parse.{cpp,h}` (1.6k, used by 5)
- [ ] `fortran_lsp.{cpp,h}` + `fortran_lsp_test.cpp` (3.8k)
- [ ] `fortran_parse_stmt.cpp` (2.2k)
- [ ] `fortran_lsp_modules.{cpp,h}` (371)
- [ ] `fortran_lsp_server.cpp` (669)

### `gap` (30.1k lines)

- [ ] `gap_lsp_vocab.{cpp,h}` (25.2k)
- [ ] `gap_parse.{cpp,h}` (1.7k)
- [ ] `gap_format.{cpp,h}` + `gap_format_test.cpp` (432)
- [ ] `gap_lsp.{cpp,h}` + `gap_lsp_test.cpp` (2.0k)
- [ ] `gap_lsp_server.cpp` (811)

### `go` (42.4k lines)

- [ ] `go_ast_walk.h` (189)
- [ ] `go_lsp_vocab.{cpp,h}` (100)
- [ ] `go_printer_internal.h` (19)
- [ ] `go_ast.{cpp,h}` (1.1k, used by 7)
- [ ] `go_lsp_vocab_data.cpp` (28.1k)
- [ ] `go_doc_comment.{cpp,h}` (803)
- [ ] `go_parse.{cpp,h}` (3.2k, used by 6)
- [ ] `go_printer_impl.h` (159)
- [ ] `go_tabwriter.{cpp,h}` (257)
- [ ] `go_lsp_internal.h` (134)
- [ ] `go_lsp_pkgdoc.{cpp,h}` (1.2k)
- [ ] `go_printer.{cpp,h}` (844)
- [ ] `go_printer_build.cpp` (451)
- [ ] `go_printer_nodes.cpp` (1.4k)
- [ ] `go_format.{cpp,h}` + `go_format_test.cpp` (335)
- [ ] `go_sort_imports.cpp` (168)
- [ ] `go_lsp.{cpp,h}` + `go_lsp_test.cpp` (2.0k)
- [ ] `go_lsp_features.cpp` (1.2k)
- [ ] `go_lsp_server.cpp` (753)

### `haskell` (5.6k lines)

- [ ] `haskell_lsp_stdlib.{cpp,h}` (1.4k)
- [ ] `haskell_lsp.{cpp,h}` + `haskell_lsp_test.cpp` (3.6k)
- [ ] `haskell_lsp_server.cpp` (682)

### `java` (6.6k lines)

- [ ] `java_ast.h` (462)
- [ ] `java_format.{cpp,h}` + `java_format_test.cpp` (111)
- [ ] `java_gjf_javadoc.{cpp,h}` (1.3k)
- [ ] `java_lsp_javadoc.{cpp,h}` (978)
- [ ] `java_lsp_vocab.h` (82)
- [ ] `java_gjf_doc.{cpp,h}` (1.9k)
- [ ] `java_lsp.{cpp,h}` + `java_lsp_test.cpp` (1.0k)
- [ ] `java_lsp_server.cpp` (747)

### `julia` (17.1k lines)

- [ ] `julia_lsp_vocab.{cpp,h}` (2.0k)
- [ ] `julia_parse.h` + `julia_parse_test.cpp` (682)
- [ ] `julia_format_internal.h` (260)
- [ ] `julia_lsp_packages.{cpp,h}` (499)
- [ ] `julia_parse_internal.h` (291)
- [ ] `julia_format.{cpp,h}` + `julia_format_test.cpp` (1.2k)
- [ ] `julia_format_indent.cpp` (974)
- [ ] `julia_format_passes.cpp` (1.7k)
- [ ] `julia_lsp_internal.h` (146)
- [ ] `julia_parse_kinds.cpp` (109)
- [ ] `julia_parse_stream.cpp` (705)
- [ ] `julia_parser.cpp` (2.7k)
- [ ] `julia_tokenize.cpp` (2.0k)
- [ ] `julia_lsp.{cpp,h}` + `julia_lsp_test.cpp` (2.5k)
- [ ] `julia_lsp_features.cpp` (788)
- [ ] `julia_lsp_server.cpp` (592)

### `kotlin` (2.6k lines)

- [ ] `kotlin_format.{cpp,h}` + `kotlin_format_test.cpp` (111)
- [ ] `kotlin_psi.{cpp,h}` (675)
- [ ] `kotlin_lsp.{cpp,h}` + `kotlin_lsp_test.cpp` (361)
- [ ] `kotlin_parse.h` (75)
- [ ] `kotlin_lex.cpp` (795)
- [ ] `kotlin_lsp_server.cpp` (550)

### `lisp` (13.7k lines)

- [ ] `lisp_format.{cpp,h}` + `lisp_format_test.cpp` (1.9k)
- [ ] `lisp_lsp_cl_names.{cpp,h}` (2.0k)
- [ ] `lisp_reader.{cpp,h}` (1.2k)
- [ ] `lisp_indent.{cpp,h}` (99)
- [ ] `lisp_lsp_library.{cpp,h}` (1.1k)
- [ ] `lisp_lsp.{cpp,h}` + `lisp_lsp_test.cpp` (6.3k)
- [ ] `lisp_lsp_server.cpp` (646)
- [ ] `lisp_lsp_vocab.cpp` (461)

### `maxima` (12.1k lines)

- [ ] `maxima_ast.{cpp,h}` (1.6k)
- [ ] `maxima_lsp_builtin_names.{cpp,h}` (5.7k)
- [ ] `maxima_format.{cpp,h}` + `maxima_format_test.cpp` (1.4k)
- [ ] `maxima_lsp.{cpp,h}` + `maxima_lsp_test.cpp` (2.6k)
- [ ] `maxima_lsp_server.cpp` (581)
- [ ] `maxima_lsp_vocab.cpp` (235)

### `nim` (2.5k lines)

- [ ] `nim_format.{cpp,h}` + `nim_format_test.cpp` (111)
- [ ] `nim_parse.h` (207)
- [ ] `nim_lex.cpp` (1.2k)
- [ ] `nim_lsp.{cpp,h}` + `nim_lsp_test.cpp` (361)
- [ ] `nim_lsp_server.cpp` (550)

### `nix` (9.7k lines)

- [ ] `nix_format_internal.h` (250)
- [ ] `nix_parse_tables.h` (608)
- [ ] `nix_format.{cpp,h}` + `nix_format_test.cpp` (376)
- [ ] `nix_format_layout.cpp` (612)
- [ ] `nix_format_parse.cpp` (2.2k)
- [ ] `nix_format_pretty.cpp` (810)
- [ ] `nix_parse.{cpp,h}` (2.0k)
- [ ] `nix_lsp.{cpp,h}` + `nix_lsp_test.cpp` (2.0k)
- [ ] `nix_lsp_builtins.cpp` (135)
- [ ] `nix_lsp_server.cpp` (693)

### `objc` (5.9k lines)

- [ ] `objc_lsp.{cpp,h}` + `objc_lsp_test.cpp` (5.1k)
- [ ] `objc_lsp_server.cpp` (783)

### `ocaml` (7.3k lines)

- [ ] `ocaml_format.{cpp,h}` + `ocaml_format_test.cpp` (1.6k)
- [ ] `ocaml_lsp_internal.h` (197)
- [ ] `ocaml_lsp.{cpp,h}` + `ocaml_lsp_test.cpp` (2.6k)
- [ ] `ocaml_lsp_index.cpp` (1.3k)
- [ ] `ocaml_lsp_odoc.cpp` (468)
- [ ] `ocaml_lsp_vocab.cpp` (488)
- [ ] `ocaml_lsp_server.cpp` (658)

### `octave` (10.5k lines)

- [ ] `octave_lsp_vocab.{cpp,h}` (1.8k)
- [ ] `octave_parse.{cpp,h}` (3.2k)
- [ ] `octave_format.{cpp,h}` + `octave_format_test.cpp` (1.7k)
- [ ] `octave_lsp.{cpp,h}` + `octave_lsp_test.cpp` (3.0k)
- [ ] `octave_lsp_server.cpp` (683)

### `pascal` (5.8k lines)

- [ ] `pascal_format.{cpp,h}` + `pascal_format_test.cpp` (1.3k)
- [ ] `pascal_lsp.{cpp,h}` + `pascal_lsp_test.cpp` (3.8k)
- [ ] `pascal_lsp_server.cpp` (764)

### `perl` (5.1k lines)

- [ ] `perl_format.{cpp,h}` + `perl_format_test.cpp` (795)
- [ ] `perl_lsp.{cpp,h}` + `perl_lsp_test.cpp` (3.6k)
- [ ] `perl_lsp_server.cpp` (738)

### `php` (5.7k lines)

- [ ] `php_format.{cpp,h}` + `php_format_test.cpp` (1.5k)
- [ ] `php_lsp.{cpp,h}` + `php_lsp_test.cpp` (3.4k)
- [ ] `php_lsp_server.cpp` (737)

### `prolog` (5.7k lines)

- [ ] `prolog_lsp_builtins.{cpp,h}` (1.1k)
- [ ] `prolog_lsp.{cpp,h}` + `prolog_lsp_test.cpp` (3.9k)
- [ ] `prolog_lsp_server.cpp` (704)

### `python` (18.0k lines)

- [ ] `python_ast.{cpp,h}` (2.9k)
- [ ] `python_doc_format.{cpp,h}` + `python_doc_format_test.cpp` (398)
- [ ] `python_format.{cpp,h}` + `python_format_test.cpp` (2.9k)
- [ ] `python_lsp.{cpp,h}` + `python_lsp_test.cpp` (5.5k)
- [ ] `python_lsp_server.cpp` (1.5k)
- [ ] `python_lsp_vocab.cpp` (4.8k)

### `r` (11.5k lines)

- [ ] `r_format.{cpp,h}` + `r_format_test.cpp` (2.0k)
- [ ] `r_lsp_parse.{cpp,h}` (1.4k)
- [ ] `r_lsp.{cpp,h}` + `r_lsp_test.cpp` (3.8k)
- [ ] `r_lsp_base_names.cpp` (2.8k)
- [ ] `r_lsp_help.{cpp,h}` (271)
- [ ] `r_lsp_vocab.cpp` (636)
- [ ] `r_lsp_server.cpp` (580)

### `ruby` (6.7k lines)

- [ ] `ruby_format.{cpp,h}` + `ruby_format_test.cpp` (913)
- [ ] `ruby_lsp_internal.h` (223)
- [ ] `ruby_lsp.{cpp,h}` + `ruby_lsp_test.cpp` (2.8k)
- [ ] `ruby_lsp_index.cpp` (1.2k)
- [ ] `ruby_lsp_vocab.cpp` (550)
- [ ] `ruby_lsp_yard.cpp` (374)
- [ ] `ruby_lsp_server.cpp` (647)

### `rust` (65.5k lines)

- [ ] `rust_lex.{cpp,h}` (2.4k, used by 7)
- [ ] `rust_lsp_vocab.{cpp,h}` + `rust_lsp_vocab_test.cpp` (779)
- [ ] `rust_lsp_index.{cpp,h}` (1.4k)
- [ ] `rust_lsp_vocab_data.cpp` (23.8k)
- [ ] `rust_parse_internal.h` (739, used by 10)
- [ ] `rust_parse.{cpp,h}` + `rust_parse_test.cpp` (1.8k, used by 5)
- [ ] `rust_parse_attr.cpp` (144)
- [ ] `rust_parse_expr.cpp` (3.4k)
- [ ] `rust_parse_generics.cpp` (424)
- [ ] `rust_parse_item.cpp` (2.8k)
- [ ] `rust_parse_pat.cpp` (1.3k)
- [ ] `rust_parse_path.cpp` (789)
- [ ] `rust_parse_stmt.cpp` (842)
- [ ] `rust_parse_ty.cpp` (1.2k)
- [ ] `rust_ast.{cpp,h}` (1.7k)
- [ ] `rust_format_internal.h` (1.2k, used by 21)
- [ ] `rust_format_parse_stubs.cpp` (53)
- [ ] `rust_format.{cpp,h}` + `rust_format_test.cpp` (595)
- [ ] `rust_format_attr.cpp` (665)
- [ ] `rust_format_chains.cpp` (660)
- [ ] `rust_format_check.cpp` (652)
- [ ] `rust_format_closures.cpp` (376)
- [ ] `rust_format_comment.cpp` (1.8k)
- [ ] `rust_format_expr.cpp` (1.6k)
- [ ] `rust_format_imports.{cpp,h}` (806)
- [ ] `rust_format_items.cpp` (2.6k)
- [ ] `rust_format_lists.cpp` (648)
- [ ] `rust_format_macros.cpp` (1.1k)
- [ ] `rust_format_matches.cpp` (518)
- [ ] `rust_format_missed_spans.cpp` (287)
- [ ] `rust_format_overflow.cpp` (601)
- [ ] `rust_format_pairs.cpp` (284)
- [ ] `rust_format_patterns.cpp` (464)
- [ ] `rust_format_stmt.cpp` (84)
- [ ] `rust_format_stubs.cpp` (225)
- [ ] `rust_format_types.cpp` (985)
- [ ] `rust_format_utils.cpp` (837)
- [ ] `rust_format_visitor.cpp` (759)
- [ ] `rust_format_reorder.cpp` (491)
- [ ] `rust_lsp.{cpp,h}` + `rust_lsp_test.cpp` (2.9k)
- [ ] `rust_lsp_server.cpp` (752)

### `scheme` (12.4k lines)

- [ ] `scheme_format.{cpp,h}` + `scheme_format_test.cpp` (1.7k)
- [ ] `scheme_lsp_names.{cpp,h}` (5.7k)
- [ ] `scheme_reader.{cpp,h}` (1.4k)
- [ ] `scheme_lsp.{cpp,h}` + `scheme_lsp_test.cpp` (3.0k)
- [ ] `scheme_lsp_server.cpp` (671)

### `sql` (10.5k lines)

- [ ] `sql_ast.h` (365, used by 5)
- [ ] `sql_format.{cpp,h}` + `sql_format_test.cpp` (1.4k)
- [ ] `sql_lex.cpp` (623)
- [ ] `sql_lsp.h` + `sql_lsp_test.cpp` (925, used by 5)
- [ ] `sql_parse.cpp` (2.0k)
- [ ] `sql_lsp_index.h` (78)
- [ ] `sql_lsp_names.cpp` (804)
- [ ] `sql_lsp_server.cpp` (877)
- [ ] `sql_lsp_analysis.cpp` (1.7k)
- [ ] `sql_lsp_features.cpp` (1.2k)
- [ ] `sql_lsp_vocab.cpp` (532)

### `swift` (5.9k lines)

- [ ] `swift_format.{cpp,h}` + `swift_format_test.cpp` (1.3k)
- [ ] `swift_lsp.{cpp,h}` + `swift_lsp_test.cpp` (3.8k)
- [ ] `swift_lsp_server.cpp` (754)

### `tcl` (8.2k lines)

- [ ] `tcl_format_internal.h` (85)
- [ ] `tcl_lsp_vocab.{cpp,h}` (442)
- [ ] `tcl_parse.{cpp,h}` (1.8k)
- [ ] `tcl_format.{cpp,h}` + `tcl_format_test.cpp` (726)
- [ ] `tcl_format_parse.cpp` (1.4k)
- [ ] `tcl_lsp.{cpp,h}` + `tcl_lsp_test.cpp` (3.1k)
- [ ] `tcl_lsp_server.cpp` (723)

### `vb` (5.4k lines)

- [ ] `vb_format.{cpp,h}` + `vb_format_test.cpp` (1.7k)
- [ ] `vb_lsp.{cpp,h}` + `vb_lsp_test.cpp` (2.9k)
- [ ] `vb_lsp_server.cpp` (759)

### `zig` (31.8k lines)

- [ ] `zig_ast.{cpp,h}` (2.7k)
- [ ] `zig_lsp_vocab.h` (45)
- [ ] `zig_check.{cpp,h}` (2.5k)
- [ ] `zig_format.{cpp,h}` + `zig_format_test.cpp` (3.6k)
- [ ] `zig_lsp_vocab_data.cpp` (18.6k)
- [ ] `zig_parse.cpp` (2.7k)
- [ ] `zig_tokenizer.cpp` (743)
- [ ] `zig_lsp.{cpp,h}` + `zig_lsp_test.cpp` (361)
- [ ] `zig_lsp_server.cpp` (550)

### `language_ui` (16.2k lines)

- [ ] `language_ui_apl.h` (454)
- [ ] `language_ui_cobol.h` (479)
- [ ] `language_ui_cpp.h` (251)
- [ ] `language_ui_csharp.h` (1.9k)
- [ ] `language_ui_document.h` (242)
- [ ] `language_ui_fortran.h` (1.6k)
- [ ] `language_ui_go.h` (606)
- [ ] `language_ui_guile.h` (593)
- [ ] `language_ui_java.h` (1.3k)
- [ ] `language_ui_javascript.h` (1.2k)
- [ ] `language_ui_julia.h` (541)
- [ ] `language_ui_lua.h` (699)
- [ ] `language_ui_ocaml.h` (568)
- [ ] `language_ui_octave.h` (744)
- [ ] `language_ui_perl.h` (555)
- [ ] `language_ui_php.h` (515)
- [ ] `language_ui_ruby.h` (655)
- [ ] `language_ui_rust.h` (596)
- [ ] `language_ui_sql.h` (1.1k)
- [ ] `language_ui_swift.h` (537)
- [ ] `language_ui_tcl.h` (653)
- [ ] `language_ui_vb.h` (534)

### `treesitter` (10.3k lines)

- [ ] `treesitter_queries.h` (3.8k)
- [ ] `treesitter_structure_queries.h` (26)
- [ ] `treesitter.{cpp,h}` + `treesitter_test.cpp` (6.5k)

## Stage 6. Numerics, CAD and FEM

102 units, 74.4k lines.


### `num` (3.0k lines)

- [ ] `num_sparse.{cpp,h}` + `num_sparse_test.cpp` (3.0k, used by 5)

### `cad` (41.0k lines)

- [ ] `cad_dual.h` (133)
- [ ] `cad_fem_methods.{cpp,h}` (406)
- [ ] `cad_math.{cpp,h}` + `cad_math_test.cpp` (2.6k, used by 19)
- [ ] `cad_predicates.{cpp,h}` + `cad_predicates_test.cpp` (1.3k)
- [ ] `cad_fem_docs_main.cpp` (59)
- [ ] `cad_nurbs.{cpp,h}` + `cad_nurbs_test.cpp` (2.3k)
- [ ] `cad_curve.{cpp,h}` + `cad_curve_test.cpp` (1.7k, used by 5)
- [ ] `cad_surface.{cpp,h}` + `cad_surface_test.cpp` (3.0k)
- [ ] `cad_intersect.{cpp,h}` + `cad_intersect_test.cpp` (2.2k)
- [ ] `cad_mass.{cpp,h}` + `cad_mass_test.cpp` (563)
- [ ] `cad_topology.{cpp,h}` + `cad_topology_test.cpp` (1.6k, used by 18)
- [ ] `cad_arrangement.{cpp,h}` (584)
- [ ] `cad_naming.{cpp,h}` (363)
- [ ] `cad_pcurve.{cpp,h}` (542, used by 10)
- [ ] `cad_step.h` + `cad_step_test.cpp` (637, used by 5)
- [ ] `cad_classify.{cpp,h}` (329)
- [ ] `cad_sketch.{cpp,h}` + `cad_sketch_test.cpp` (2.2k, used by 7)
- [ ] `cad_step_parse.cpp` (531)
- [ ] `cad_step_write.cpp` (525)
- [ ] `cad_tessellate.{cpp,h}` (903, used by 6)
- [ ] `cad_validate.{cpp,h}` (594, used by 6)
- [ ] `cad_boolean.{cpp,h}` + `cad_boolean_test.cpp` (1.6k)
- [ ] `cad_constraint.{cpp,h}` (1.2k)
- [ ] `cad_drawing.{cpp,h}` (429)
- [ ] `cad_exchange.h` + `cad_exchange_test.cpp` (597, used by 5)
- [ ] `cad_modify.{cpp,h}` + `cad_modify_test.cpp` (1.2k)
- [ ] `cad_step_read.cpp` (737)
- [ ] `cad_exchange_dxf.cpp` (326)
- [ ] `cad_exchange_iges.cpp` (480)
- [ ] `cad_exchange_mesh.cpp` (293)
- [ ] `cad_feature.{cpp,h}` + `cad_feature_test.cpp` (3.7k)
- [ ] `cad_pattern.{cpp,h}` + `cad_pattern_test.cpp` (958)
- [ ] `cad_assembly.{cpp,h}` + `cad_assembly_test.cpp` (2.1k)
- [ ] `cad_doc.{cpp,h}` + `cad_doc_test.cpp` (1.0k)
- [ ] `cad_fem_api.{cpp,h}` + `cad_fem_api_test.cpp` (2.7k)
- [ ] `cad_fem_api_live_test.cpp` (303, test/bench)
- [ ] `cad_live_test.cpp` (203, test/bench)
- [ ] `cad_sketch_live_test.cpp` (342, test/bench)

### `fem` (30.4k lines)

- [ ] `fem_model.{cpp,h}` (476, used by 6)
- [ ] `fem_solve.{cpp,h}` (565, used by 7)
- [ ] `fem_elem.{cpp,h}` + `fem_elem_test.cpp` (2.0k, used by 6)
- [ ] `fem_server.cpp` (233)
- [ ] `fem_viz.{cpp,h}` (362)
- [ ] `fem_mesh.h` + `fem_mesh_test.cpp` (1.4k, used by 9)
- [ ] `fem_mesh_curved.cpp` (434)
- [ ] `fem_mesh_surface.cpp` (793)
- [ ] `fem_mesh_sweep.cpp` (648)
- [ ] `fem_mesh_volume.cpp` (1.4k)
- [ ] `fem_study.{cpp,h}` + `fem_study_test.cpp` (1.3k, used by 11)
- [ ] `fem_assemble.{cpp,h}` + `fem_assemble_test.cpp` (1.2k)
- [ ] `fem_contact.{cpp,h}` (134)
- [ ] `fem_map.{cpp,h}` (384)
- [ ] `fem_mesh_size.cpp` (530)
- [ ] `fem_plastic.{cpp,h}` (289)
- [ ] `fem_thermal.{cpp,h}` + `fem_thermal_test.cpp` (1.8k)
- [ ] `fem_probe.{cpp,h}` (360)
- [ ] `fem_static.{cpp,h}` + `fem_static_test.cpp` (932, used by 5)
- [ ] `fem_modal.{cpp,h}` + `fem_modal_test.cpp` (1.5k)
- [ ] `fem_nonlinear.{cpp,h}` + `fem_nonlinear_test.cpp` (1.6k)
- [ ] `fem_result.{cpp,h}` + `fem_result_test.cpp` (1.8k, used by 5)
- [ ] `fem_adapt.{cpp,h}` + `fem_adapt_test.cpp` (1.1k)
- [ ] `fem_animate.{cpp,h}` (224)
- [ ] `fem_render.{cpp,h}` + `fem_render_test.cpp` (1.4k)
- [ ] `fem_movie.{cpp,h}` + `fem_movie_test.cpp` (1.7k)
- [ ] `fem_couple_test.cpp` (527, test/bench)
- [ ] `fem_mesh_compare_test.cpp` (394, test/bench)
- [ ] `fem_nafems_test.cpp` (3.5k, test/bench)
- [ ] `fem_report_test.cpp` (555, test/bench)
- [ ] `fem_static_compare_test.cpp` (334, test/bench)
- [ ] `fem_test.cpp` (685, test/bench)

## Stage 7. Graphics layer

45 units, 19.2k lines.


### `gfx` (17.9k lines)

- [ ] `gfx/gl_loader.{cpp,h}` (409, used by 5)
- [ ] `gfx/model_read_util.cppm` (74, used by 5)
- [ ] `gfx/native_window_handle.h` (23, used by 8)
- [ ] `gfx/rasterizer.{cpp,h}` + `gfx/rasterizer_test.cpp` (544, used by 5)
- [ ] `gfx/types.h` (315, used by 9)
- [ ] `gfx/backend.{cpp,h}` (421, used by 8)
- [ ] `gfx/cff.{cpp,h}` + `gfx/cff_test.cpp` (1.6k)
- [ ] `gfx/gl_shader.{cpp,h}` (105)
- [ ] `gfx/truetype.{cpp,h}` (689)
- [ ] `gfx/type1.{cpp,h}` + `gfx/type1_test.cpp` (1.0k)
- [ ] `gfx/vecmath.h` (211, used by 11)
- [ ] `gfx/audio.h` (35)
- [ ] `gfx/backend_native_internal.h` (352, used by 14)
- [ ] `gfx/input.h` (31, used by 5)
- [ ] `gfx/platform.h` (44, used by 6)
- [ ] `gfx/renderer2d.h` (137, used by 6)
- [ ] `gfx/renderer3d.h` (94)
- [ ] `gfx/text.h` (51)
- [ ] `gfx/backend_native.{cpp,h}` (1.4k)
- [ ] `gfx/backend_native_audio.cpp` (1.0k)
- [ ] `gfx/backend_native_model_gltf.cpp` (652)
- [ ] `gfx/backend_native_model_iqm.cpp` (178)
- [ ] `gfx/backend_native_model_m3d.cpp` (395)
- [ ] `gfx/backend_native_model_obj.cpp` (255)
- [ ] `gfx/backend_native_model_vox.cpp` (305)
- [ ] `gfx/backend_native_renderer2d.cpp` (897)
- [ ] `gfx/backend_native_renderer3d.cpp` (1.4k)
- [ ] `gfx/backend_native_text.cpp` (410)
- [ ] `gfx/backend_software.cpp` (971)
- [ ] `gfx/backend_native_emscripten.cpp` (653)
- [ ] `gfx/backend_native_macos.mm` (1.0k)
- [ ] `gfx/backend_native_win32.cpp` (1.1k)
- [ ] `gfx/native_audio_smoke_main.cpp` (86, test/bench)
- [ ] `gfx/native_brep_smoke_main.cpp` (206, test/bench)
- [ ] `gfx/native_fem_smoke_main.cpp` (191, test/bench)
- [ ] `gfx/native_gfx_smoke_main.cpp` (183, test/bench)
- [ ] `gfx/native_index32_smoke_main.cpp` (199, test/bench)
- [ ] `gfx/native_model_smoke_main.cpp` (100, test/bench)
- [ ] `gfx/native_music_playback_smoke_main.cpp` (95, test/bench)

### `view` (945 lines)

- [ ] `view_scene.{cpp,h}` + `view_scene_test.cpp` (945)

### `nafems` (391 lines)

- [ ] `nafems_examples_main.cpp` (391)

## Stage 8. Document formats

133 units, 135.6k lines.


### `math` (3.4k lines)

- [ ] `math_speech.{cpp,h}` (714)
- [ ] `math_tex.{cpp,h}` + `math_tex_test.cpp` (1.7k)
- [ ] `math_markup.{cpp,h}` (1.0k)

### `formula` (1.0k lines)

- [ ] `formula.{cpp,h}` (1.0k, used by 6)

### `html` (4.2k lines)

- [ ] `html_doc.{cpp,h}` + `html_doc_test.cpp` (4.2k, used by 8)

### `svg` (1.7k lines)

- [ ] `svg_doc.{cpp,h}` (1.0k)
- [ ] `svg_raster.{cpp,h}` + `svg_raster_test.cpp` (635)

### `org` (11.8k lines)

- [ ] `org_doc.{cpp,h}` + `org_doc_test.cpp` (7.6k)
- [ ] `org_lsp.{cpp,h}` + `org_lsp_test.cpp` (3.4k)
- [ ] `org_lsp_server.cpp` (493)
- [ ] `org_ts_test.cpp` (215, test/bench)

### `notebook` (2.4k lines)

- [ ] `notebook_doc.{cpp,h}` + `notebook_doc_test.cpp` (2.4k)

### `blend` (2.2k lines)

- [ ] `blend_file.{cpp,h}` (694)
- [ ] `blend_scene.{cpp,h}` (1.1k)
- [ ] `blend_import_test.cpp` (440, test/bench)

### `model3d` (3.4k lines)

- [ ] `model3d_doc.{cpp,h}` + `model3d_doc_test.cpp` (3.0k)
- [ ] `model3d_blend_import.{cpp,h}` (379)

### `office` (3.8k lines)

- [ ] `office_math.{cpp,h}` (257)
- [ ] `office_doc.{cpp,h}` (1.7k, used by 7)
- [ ] `office_odt.cpp` (944)
- [ ] `office_rtf.cpp` + `office_rtf_test.cpp` (962)

### `sheet` (4.8k lines)

- [ ] `sheet_doc.{cpp,h}` (1.1k, used by 5)
- [ ] `sheet_view.{cpp,h}` + `sheet_view_test.cpp` (2.9k)
- [ ] `sheet_ods.cpp` (368)
- [ ] `sheet_xlsx.cpp` (445)

### `pres` (3.3k lines)

- [ ] `pres_internal.h` (51)
- [ ] `pres_doc.{cpp,h}` + `pres_doc_test.cpp` (1.2k)
- [ ] `pres_odp.cpp` (941)
- [ ] `pres_pptx.cpp` (1.1k)

### `pdf` (17.2k lines)

- [ ] `pdf_encodings.{cpp,h}` + `pdf_encodings_test.cpp` (1.1k)
- [ ] `pdf_object.{cpp,h}` + `pdf_object_test.cpp` (971, used by 10)
- [ ] `pdf_crypt.{cpp,h}` + `pdf_crypt_test.cpp` (864, used by 6)
- [ ] `pdf_filters.{cpp,h}` + `pdf_filters_test.cpp` (856, used by 5)
- [ ] `pdf_xref.{cpp,h}` + `pdf_xref_test.cpp` (1.1k, used by 12)
- [ ] `pdf_document.{cpp,h}` + `pdf_document_test.cpp` (591, used by 12)
- [ ] `pdf_font.{cpp,h}` + `pdf_font_test.cpp` (1.7k)
- [ ] `pdf_annots.{cpp,h}` + `pdf_annots_test.cpp` (329)
- [ ] `pdf_content.{cpp,h}` + `pdf_content_test.cpp` (3.6k)
- [ ] `pdf_outline.{cpp,h}` + `pdf_outline_test.cpp` (550)
- [ ] `pdf_struct.{cpp,h}` (300)
- [ ] `pdf_links.{cpp,h}` + `pdf_links_test.cpp` (314)
- [ ] `pdf_raster.{cpp,h}` (83)
- [ ] `pdf_text.{cpp,h}` + `pdf_text_test.cpp` (2.3k)
- [ ] `pdf_writer.{cpp,h}` + `pdf_writer_test.cpp` (974)
- [ ] `pdf_doc.{cpp,h}` (1.1k)
- [ ] `pdf_bench_main.cpp` (264, test/bench)
- [ ] `pdf_probe_main.cpp` (389, test/bench)

### `tex/gen` (26.2k lines)

- [ ] `tex/gen/tex_consts.h` (931)
- [ ] `tex/gen/tex_gen.h` (718, used by 15)
- [ ] `tex/gen/tex_pool.cpp` (1.3k)
- [ ] `tex/gen/tex_gen_0.cpp` (3.6k)
- [ ] `tex/gen/tex_gen_1.cpp` (3.0k)
- [ ] `tex/gen/tex_gen_2.cpp` (4.0k)
- [ ] `tex/gen/tex_gen_3.cpp` (3.0k)
- [ ] `tex/gen/tex_gen_4.cpp` (2.7k)
- [ ] `tex/gen/tex_gen_5.cpp` (2.6k)
- [ ] `tex/gen/tex_gen_6.cpp` (3.4k)
- [ ] `tex/gen/tex_gen_7.cpp` (857)

### `tex` (7.8k lines)

- [ ] `tex/tex_accessors.h` (72)
- [ ] `tex/tex_backend.{cpp,h}` + `tex/tex_backend_test.cpp` (338)
- [ ] `tex/tex_pdf_state.h` (188)
- [ ] `tex/tex_resolver.{cpp,h}` (180, used by 5)
- [ ] `tex/tex_time.h` (47)
- [ ] `tex/tex_engine_members.h` (219)
- [ ] `tex/tex_runtime.{cpp,h}` (499)
- [ ] `tex/tex_bundle.{cpp,h}` (274)
- [ ] `tex/tex_compile.{cpp,h}` (471)
- [ ] `tex/tex_etex.cpp` (762)
- [ ] `tex/tex_microtype.cpp` (472)
- [ ] `tex/tex_pdf.cpp` (1.5k)
- [ ] `tex/tex_system.cpp` (206)
- [ ] `tex/tex_pdf_out.cpp` (2.5k)
- [ ] `tex/tex_main.cpp` (137)

### `mepml` (30.5k lines)

- [ ] `mepml_element.h` (90)
- [ ] `mepml_style.{cpp,h}` + `mepml_style_test.cpp` (2.2k)
- [ ] `mepml_doc.{cpp,h}` + `mepml_doc_test.cpp` (10.7k, used by 8)
- [ ] `mepml_a11y.{cpp,h}` (427)
- [ ] `mepml_convert.h` + `mepml_convert_test.cpp` (1.1k, used by 7)
- [ ] `mepml_format.{cpp,h}` + `mepml_format_test.cpp` (991)
- [ ] `mepml_lsp.{cpp,h}` + `mepml_lsp_test.cpp` (3.0k)
- [ ] `mepml_lsp_server.cpp` (600)
- [ ] `mepml_slides.cpp` (1.9k)
- [ ] `mepml_export.cpp` (3.1k)
- [ ] `mepml_import.cpp` (5.0k)
- [ ] `mepml_tool.cpp` (581)
- [ ] `mepml_bench.cpp` (483, test/bench)
- [ ] `mepml_ts_test.cpp` (318, test/bench)

### `doc` (2.2k lines)

- [ ] `doc_export.{cpp,h}` (2.2k)

### `a11y` (2.0k lines)

- [ ] `a11y_doc.{cpp,h}` (635, used by 5)
- [ ] `a11y_html.{cpp,h}` (283)
- [ ] `a11y_pdf.{cpp,h}` (270)
- [ ] `a11y_file.{cpp,h}` (117)
- [ ] `a11y_test.cpp` (683, test/bench)

### `vterm` (2.0k lines)

- [ ] `vterm.{cpp,h}` + `vterm_test.cpp` + `vterm_bench.cpp` (2.0k)

### `gui` (5.0k lines)

- [ ] `gui_embed.{cpp,h}` + `gui_embed_test.cpp` (1.7k, used by 7)
- [ ] `gui_embed_macos.mm` (911)
- [ ] `gui_embed_webkit_macos.mm` (744)
- [ ] `gui_embed_webview_x11.cpp` (254)
- [ ] `gui_embed_x11.cpp` (673)
- [ ] `gui_embed_xvfb.cpp` (735)

### `webview` (665 lines)

- [ ] `webview_gtk_main.cpp` (665)

## Stage 9. JavaScript engine and JS tooling

31 units, 50.6k lines.


### `js` (50.6k lines)

- [ ] `js_format_doc.{cpp,h}` (1.3k)
- [ ] `js_lsp_vocab.{cpp,h}` (9.3k)
- [ ] `js_lsp_dts.{cpp,h}` (1.1k)
- [ ] `js_parse_parser.h` (544, used by 8)
- [ ] `js_parse_expression.cpp` (1.0k)
- [ ] `js_parse_jsx.cpp` (398)
- [ ] `js_parse_regexp.cpp` (1.0k)
- [ ] `js_parse_statement.cpp` (1.6k)
- [ ] `js_parse_tokenize.cpp` (1.6k)
- [ ] `js_parse_ts.{cpp,h}` (1.7k)
- [ ] `js_parse_unicode.cpp` (541)
- [ ] `js_engine.{cpp,h}` (8.9k)
- [ ] `js_parse.{cpp,h}` + `js_parse_test.cpp` (2.1k)
- [ ] `js_parse_ts_expression.cpp` (1.1k)
- [ ] `js_parse_ts_statement.cpp` (1.2k)
- [ ] `js_format_internal.h` (560, used by 7)
- [ ] `js_lsp_internal.h` (259)
- [ ] `js_format.{cpp,h}` + `js_format_test.cpp` (1.5k)
- [ ] `js_format_comments.cpp` (921)
- [ ] `js_format_expr.cpp` (1.6k)
- [ ] `js_format_jsx.cpp` (503)
- [ ] `js_format_print.cpp` (1.3k)
- [ ] `js_format_ts.cpp` (598)
- [ ] `js_format_util.cpp` (1.5k)
- [ ] `js_lsp.{cpp,h}` + `js_lsp_test.cpp` (2.8k)
- [ ] `js_lsp_features.cpp` (2.6k)
- [ ] `js_lsp_scope.cpp` (2.1k)
- [ ] `js_lsp_server.cpp` (780)

## Stage 10. Editor core

31 units, 114.9k lines.


### `lua` (34.2k lines)

- [ ] `lua_lsp_vocab.{cpp,h}` (1.7k)
- [ ] `lua_parse.{cpp,h}` (2.0k)
- [ ] `lua_format_walk.h` (285)
- [ ] `lua_lsp_meta.{cpp,h}` (1.1k)
- [ ] `lua_format_cst.{cpp,h}` (1.4k)
- [ ] `lua_format_internal.h` (463)
- [ ] `lua_format.{cpp,h}` + `lua_format_test.cpp` (1.5k)
- [ ] `lua_format_expr.cpp` (1.0k)
- [ ] `lua_lsp.{cpp,h}` + `lua_lsp_test.cpp` (3.4k)
- [ ] `lua_lsp_server.cpp` (581)
- [ ] `lua_env.{cpp,h}` (20.6k)
- [ ] `lua_frame_hook_bench.cpp` (125, test/bench)

### `agent` (4.3k lines)

- [ ] `agent_ui_input.{cpp,h}` (230)
- [ ] `agent_ui_input_macos.mm` (94)
- [ ] `agent_rpc.{cpp,h}` + `agent_rpc_test.cpp` (3.8k)
- [ ] `agent_rpc_test_harness.h` (189, test/bench)

### `mcp` (1.8k lines)

- [ ] `mcp_bridge.cpp` (1.3k)
- [ ] `mcp_live_test.cpp` (456, test/bench)

### `editor` (74.6k lines)

- [ ] `editor.{cpp,h}` (61.4k, used by 8)
- [ ] `editor_exec.cpp` (711)
- [ ] `editor_file_preview.cpp` (259)
- [ ] `editor_mail.cpp` (3.4k)
- [ ] `editor_mepml.cpp` (5.7k)
- [ ] `editor_pres.cpp` (842)
- [ ] `editor_block_settings_test.cpp` (136, test/bench)
- [ ] `editor_fold_test.cpp` (1.3k, test/bench)
- [ ] `editor_reload_test.cpp` (545, test/bench)
- [ ] `editor_text_object_test.cpp` (326, test/bench)

## Stage 11. The frame loop

12 units, 77.4k lines.


### `main` (75.5k lines)

- [ ] `main.cpp` (75.5k)

### `quit` (137 lines)

- [ ] `quit_live_test.cpp` (137, test/bench)

### `session` (385 lines)

- [ ] `session_restore_test.cpp` (385, test/bench)

### `viewer` (234 lines)

- [ ] `viewer_live_test.cpp` (234, test/bench)

### `bench` (1.2k lines)

- [ ] `bench_util.h` (425)
- [ ] `bench/bench_core.cpp` (224, test/bench)
- [ ] `bench/bench_docs.cpp` (69, test/bench)
- [ ] `bench/bench_editor.cpp` (139, test/bench)
- [ ] `bench/bench_project.cpp` (73, test/bench)
- [ ] `bench/bench_syntax.cpp` (108, test/bench)
- [ ] `bench/fixtures.h` (102, test/bench)
- [ ] `bench/mep_bench_main.cpp` (18, test/bench)

## Stage 12. Finish

- [ ] `tools/amalgamate.cpp`, `check_help.cpp`, `filter_compile_commands.cpp`, `gen_reference_pages.cpp`
- [ ] `tools/ts_generate/*.cpp` (19k; it already emits C, the generator itself is C++) and `tools/ts_grammar_diff/maxima_check.cpp`
- [ ] `tools/web2cpp` renamed and emitting C (done as part of `tex/gen` in Stage 8; tick here when the old emitter is gone)
- [ ] Remaining `*_test.cpp`, `*_bench.cpp` and smoke mains converted
- [ ] Every `*_cxx.h` shim and `base/cxx_shim.h` deleted
- [ ] `project(mep LANGUAGES C)`; remove `CMAKE_CXX_*`, the libstdc++ rpath block, the GCC `-isystem` discovery, `/permissive-`, the PCH-vs-modules macOS workaround
- [ ] `flake.nix`, `justfile`, `scripts/windows-build.bat`, `.clang-tidy`: no C++ toolchain
- [ ] `scripts/deps-audit.sh` asserts no `libstdc++`/`libc++` in `mep`'s link
- [ ] `docs/architecture.org`, `README.org`, `plans/DEPENDENCY_REMOVAL_PLAN.md` ("builds with a C compiler")

---------------------------------------------------------------------------

## Hard spots, in the order they are met

- **`json.h`** (Stage 2). A value type with implicit converting
  constructors and `obj["k"] = 42`, used by 69 units. The first real
  conversion and the test of the shim approach: if `json_cxx.h` cannot
  keep those call sites compiling, find out here.
- **Language tooling** (Stage 5). 610k lines, but about 210k is vocabulary
  tables that are regenerated, and the rest is 40 near-identical
  parser/formatter/LSP stacks with their own tests and no dependents but
  the editor. Convert one end to end (suggest `nim`, 2.5k lines, then
  `rust`, the largest), then the rest follow the same recipe and can go
  in any order or in parallel.
- **`cad_dual.h`** (Stage 6). Forward-mode dual numbers through
  templates, so each constraint residual is written once and
  instantiated for `double` and `Dual`. In C the residuals are written
  against the dual type only, and the plain value is its real part.
- **`cad_*` and `gfx/vecmath.h` operators** (Stages 6-7). `a + b * t`
  becomes `v3_add(a, v3_scale(b, t))` across about 70k lines of
  geometry. Mechanical but error-prone; the `mep-cad-*-test` and NAFEMS
  suites are the net.
- **`gfx/backend.h`** (Stage 7). The virtual backend interface becomes a
  struct of function pointers; native, software, emscripten, win32 and
  macOS backends convert together.
- **`js_engine.cpp`** (Stage 9). 8.8k lines with exceptions used for JS
  `throw`, and `ucontext` coroutines for generators.
- **`editor.h` / `editor.cpp`** (Stage 10). One 17k-line class and a 44k
  line implementation, in an include cycle with `lua_env` and
  `agent_rpc`. Cannot be converted in one commit. Split first, in C++,
  into per-area files with free functions taking `Editor *`, until what
  is left of the class is a struct; then each file flips to C on its own.
- **`main.cpp`** (Stage 11). 75k lines. Same treatment: split by pane
  type while still C++, then convert the pieces.

---------------------------------------------------------------------------

## Appendix: how the order was derived

Units are a header and its implementation; an edge is a project
`#include` (or module `import`). Subsystems are filename prefixes.
Stages are a topological order of the subsystem graph, with its three
cycles (`cad`+`fem`; `pdf`+`tex`+`mepml`+`doc_export`+`a11y`;
`lua`+`editor`+`agent`) each kept whole. Within a subsystem, units are
listed leaves-first. "used by N" counts non-test units that include it,
shown when N is 5 or more -- those are the shim candidates.
