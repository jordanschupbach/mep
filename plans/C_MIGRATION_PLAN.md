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

## 2. Decisions (all made 2026-12-07)

- [x] **D1. C dialect: C17, no GNU language extensions in mep's code.**
  `CMAKE_C_STANDARD 17` with extensions on (gnu17, the compilers'
  default) so vendored Lua/tree-sitter keep their POSIX declarations;
  mep's own C sticks to ISO C17 (no `typeof`, no statement expressions,
  no `__attribute__((cleanup))`, no VLAs). Generic containers take their
  element type as a macro argument instead of using `typeof`.
- [x] **D2. Windows compiler: stays MSVC.** Follows from D1: plain C17 is
  what `cl /std:c17` compiles, so there is no compiler switch to make on
  a platform this work cannot test.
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
- [x] **D4. Error convention.** Adopted: functions that can fail
  return `bool` (or an enum) and take `Str *err`. No `setjmp`/`longjmp`
  outside the two places that are already structured that way (Lua's own
  error handling, the JS engine).
- [x] **D5. Allocation convention.** Adopted: plain `malloc`/`free`
  behind `xmalloc` (abort on OOM), every owning struct gets
  `x_init`/`x_free`, plus an arena for parse trees -- the language
  tooling (Stage 5) is almost entirely allocate-many, free-all-at-once.
- [x] **D6. Naming.** Adopted: `module_verb_noun()`, types
  `PascalCase`, no typedef'd pointers. `gfx::Mesh` becomes `GfxMesh`,
  `cad::Body` becomes `CadBody`.
- [x] **D7. Objective-C++.** The six `.mm` files become `.m` when the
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
   `#ifdef __cplusplus extern "C" { #endif`. That guard is also what marks
   a header as C: `tools/check_c_headers.py` (run by `just test`) compiles
   every guarded header alone as strict C17.
2. Its C++ callers still need to compile. The header ends with a C++ shim
   block -- `#ifdef __cplusplus` after the `extern "C"` close, marked
   `--- C++ shim` -- holding inline wrappers with the old names and
   `std::string`/`std::vector` signatures, built on `base/cxx_shim.h`.
   Callers change nothing, not even their include; the shim is deleted
   when its last C++ caller is converted (Stage 12 removes any left).
   C bodies never stay `static inline` in a header: a C++ includer would
   compile them as C++ (and trip C++-only warnings like
   `-Wold-style-cast`), so the C would not really be running as C.
3. `foo_test.cpp` is left **unchanged** for this step (through the shim if
   need be). An untouched test passing against the rewritten unit is the
   evidence the rewrite is right. The test itself becomes C in a later
   pass over the stage.
4. The `.c` file goes into the `mep_c` library (`CMakeLists.txt`, after
   the embed block), which every later target links, and leaves every
   per-target source list it was in.
5. Gate: `just build-native && just test`, then launch mep and exercise
   the feature. For anything under `gfx/` or reachable from the web
   build, also `just build-web`.
6. One unit, one commit.

Generated code is regenerated, not hand-converted: `src/tex/gen/` comes
from `tools/web2c` (formerly web2cpp), the `*_vocab*`, `*_names`
and `*_bcl` tables come from `scripts/gen_*` and `tools/gen_*`, and the
grammar tooling in `tools/ts_generate` already emits C.

---------------------------------------------------------------------------

## Stage 0. Groundwork (still all C++; no behaviour change)

- [x] Decisions D1-D7 recorded here.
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
- [x] C warnings: `MEP_STRICT_FLAGS` is language-aware instead of having a
  C twin -- the C++-only flags (`-Wnon-virtual-dtor`, `-Wold-style-cast`,
  `-Woverloaded-virtual`, `-Wuseless-cast`, `/permissive-`) sit in
  `$<COMPILE_LANGUAGE:CXX>`, and `-Wstrict-prototypes`,
  `-Wmissing-prototypes`, `-Wvla` in `$<COMPILE_LANGUAGE:C>`, so mixed
  targets pass one list.
- [x] `set(CMAKE_C_STANDARD 17)`; `just lint-tidy`/`lint-iwyu` include
  `.c` files, and cppcheck picks C or C++ per file (`--std=c17
  --std=c++20` instead of `--language=c++`).
- [x] Precompiled header and `MEP_UNITY_BUILD` reviewed: `MEP_PCH_HEADERS`
  is wrapped in `$<COMPILE_LANGUAGE:CXX>` (CMake builds a PCH per
  language, and a C one of `<string>` cannot compile); unity batches are
  per language already, so nothing to change there.
- [x] `tools/check_c_headers.py`, first step of `just test`. (A `.c` file
  including a C++ header already fails to compile; what needed a check is
  a C header only `.cpp` files include yet.)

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

- [x] `base/mem.{h,c}` -- `xmalloc`/`xcalloc`/`xrealloc`/`xstrndup`, `Arena`
- [x] `base/str.{h,c}` -- `StrView`, `Str` (always NUL-terminated), `StrList`,
  find/trim/split/parse, `str_appendf`, UTF-8 decode/encode/validate
- [x] `base/array.h` -- `ARRAY(T)` with push/pop/insert/remove/resize macros
- [x] `base/map.{h,c}` -- `StrMap`/`IntMap`, insertion-ordered, with
  `*_sorted_order` for `std::map`-style key-order iteration (no separate
  tree: none of the C++ needed more than ordered iteration)
- [x] `base/sort.{h,c}` -- stable merge sort with a context pointer, lower/upper bound
- [x] `base/fs.{h,c}` -- whole-file read/write, metadata, mkdir -p,
  remove_all, rename, sorted directory listing, cwd/realpath/temp/home,
  pure path helpers. POSIX here; the Win32 branch is written against the
  W APIs but has not been compiled -- no Windows toolchain in this
  environment.
- [x] `base/thread.{h,c}` -- `Thread`, `Mutex`, `Cond` (+ timed wait),
  `AtomicInt`; pthreads/C11 atomics, or Win32/Interlocked (same caveat)
- [x] `base/closure.h` -- the `fn(void *ctx, ...)` convention, `Closure`
- [x] `base/cxx_shim.h` -- `mepc::sv`/`view`/`to_std`/`take_std`/
  `to_strlist`/`OwnedStr`
- [x] `mep_base` (every later target links it), `mep-base-test` (51k
  checks; clean under ASan/UBSan/LSan and GCC `-std=c17 -Wpedantic`),
  `mep-base-cxx-test` (the headers from C++); both in `just test` and ctest.

## Stage 2. Leaf utilities (no project dependencies)

36 units, 9.7k lines.


### `json` (534 lines)

- [x] `json.h` (534, used by 69)

### `rpc` (82 lines)

- [x] `rpc_framing.h` (82, used by 46)

### `frame` (70 lines)

- [x] `frame_activity.h` (70, used by 10)

### `platform` (238 lines)

- [x] `platform_compat.{cpp,h}` (238, used by 8) -- Windows adapters are real C functions now; the 2-argument mkdir stays C++-only (C cannot overload MSVC's)

### `path` (31 lines)

- [x] `path_util.{h,c}` (31)

### `url` (220 lines)

- [x] `url_util.h` (220, used by 5)

### `base64` (59 lines)

- [x] `base64.h` (59)

### `uint128` (103 lines)

- [ ] `uint128.h` (103) -- an operator-overloaded value type with nothing
  to convert on its own; moves with its only users (`crystal_syntax`,
  `rust_format_attr`, `rust_parse_expr`) in Stage 5

### `line` (82 lines)

- [x] `line_edit.h` (82)

### `text` (945 lines)

- [x] `text_diff.{cpp,cppm}` + `text_diff_test.cpp` (397)
- [x] `text_quality.h` + `text_quality_test.cpp` (246)
- [ ] `text_buffer_bench.cpp` (132, test/bench) -- moves with its subject (Stage 12 test pass)
- [ ] `text_crdt_bench.cpp` (170, test/bench) -- moves with its subject (Stage 12 test pass)

### `regex` (1.2k lines)

- [x] `regex.{cpp,h}` (1.2k) -- `literal_only` is never true (group_count counts from 1), so HEAD's literal-only fast path is dead code; kept identical, worth a follow-up

### `indent` (906 lines)

- [x] `indent.{cpp,h}` + `indent_test.cpp` (906)

### `spell` (657 lines)

- [x] `spell.{cpp,h}` + `spell_test.cpp` (657)

### `persist` (263 lines)

- [x] `persist.h` (263, used by 6)

### `term` (271 lines)

- [x] `term_run_timer.h` + `term_run_timer_test.cpp` (271)

### `theme` (320 lines)

- [x] `theme_recolor.h` + `theme_recolor_test.cpp` (320)

### `symbol` (327 lines)

- [x] `symbol_picker.h` (327)

### `hover` (124 lines)

- [x] `hover_highlight_lua.h` (124)

### `reference` (1.0k lines)

- [x] `reference_manager.h` (1.0k)

### `pl` (82 lines)

- [x] `pl_dialect.h` (82, used by 5)

### `m` (192 lines)

- [x] `m_dialect.h` (192)

### `web` (655 lines)

- [x] `web_theme_script.h` (353)
- [ ] `web_ladder_test.cpp` (302, test/bench) -- moves with its subject (Stage 12 test pass)

### `fold` (595 lines)

- [ ] `fold_test.cpp` (595, test/bench) -- moves with its subject (Stage 12 test pass)

### `folds` (585 lines)

- [x] `folds.h` (585) -- one deliberate difference: when duplicate-range folds merge, the earlier fold's non-manual provider tag is kept (HEAD left it to std::sort's unstable order past 16 folds); ranges, closed state and "manual" ownership are identical over 200k differential cases

### `file` (121 lines)

- [x] `file_dialog.{cpp,h}` (89)
- [x] `file_dialog_macos.mm` (32) -- now plain Objective-C `file_dialog_macos.m` (D7); not compiled here -- no macOS toolchain

### Stage 2 notes

Every unit with code in it is C. Each was checked against HEAD's C++ by
a differential test over generated inputs, besides the existing tests:
url_util 1.4k, json 200k (and its number formatting against
std::to_chars over 4M doubles), text_diff 20k, regex 309k, indent 360k,
spell 3k (against the real dictionary), folds 200k -- all identical
apart from the fold provider tag noted above. HEAD's json.h had UB
(an `inf` cast to long long before its range check); the C does not.

The tests of converted units stay C++ for now: through the shims they
are what exercises the C code, which is worth more than converting them
early. Stage 12 converts them with the shims' removal.

Process rules learned here (also in section 3): C bodies live in .c
files, never `static inline` in a header (a C++ includer would compile
them as C++); macros a C++ includer can see must not contain C casts;
a header the C++ includers relied on for transitive std includes keeps
those includes in its shim block.

## Stage 3. Codecs and containers

47 units, 585.1k lines.


### `deflate` (642 lines)

- [x] `deflate.{cpp,h}` (642, used by 9)

### `zstd` (770 lines)

- [x] `zstd_decode.{cpp,h}` (770)

### `zip` (282 lines)

- [x] `zip_archive.{cpp,h}` (282, used by 7)

### `xml` (692 lines)

- [x] `xml_doc.{cpp,h}` (692, used by 9)

### `png` (445 lines)

- [x] `png_codec.{cpp,h}` (445, used by 7) -- one deliberate difference: an IHDR bit depth other than 1/2/4/8/16 is rejected; HEAD divided by zero (and read past its row buffer) on one

### `jpeg` (1.4k lines)

- [x] `jpeg_codec.{cpp,h}` (1.1k, used by 6) -- pixel output bit-identical to HEAD on 355 baseline/progressive/restart/subsampled images; decode tables now built under once_run (HEAD's lazy init raced)
- [ ] `jpeg_encoder_test.cpp` (327, test/bench)

### `gif` (320 lines)

- [x] `gif_codec.{cpp,h}` (320) -- LZW dictionary as prefix chains instead of a vector per entry; identical output

### `bmp` (174 lines)

- [x] `bmp_codec.{cpp,h}` (174) -- a height of INT32_MIN is rejected (HEAD negated it: UB)

### `ccitt` (686 lines)

- [x] `ccitt_codec.{cpp,h}` + `ccitt_codec_test.cpp` (686) -- run tables built under once_run

### `image` (1.2k lines)

- [x] `image_procgen.{cpp,h}` + `image_procgen_test.cpp` (520)
- [x] `image_codec.{cpp,h}` + `image_codec_test.cpp` (478, used by 6)
- [x] `image_doc.{cpp,h}` (220, used by 8) -- ImageDoc reuse no longer leaks the previous pixels; Base64Decode's accumulator is unsigned (HEAD overflowed a signed int: UB)

### `wav` (120 lines)

- [x] `wav_doc.{cpp,h}` (120)

### `aac` (1.8k lines)

- [x] `aac_decoder.{cpp,h}` + `aac_decoder_test.cpp` (1.8k) -- PCM bit-identical to HEAD on ffmpeg-encoded streams (all rates, PNS/IS/MS/TNS) plus mutated units; the IMDCT scratch is per decoder instead of thread_local

### `mov` (555 lines)

- [x] `mov_container.{cpp,h}` + `mov_container_test.cpp` (555) -- writer output byte-identical; 64-bit seeks via base fs_seek

### `h264` (5.8k lines)

- [x] `h264_cabac.{cpp,h}` (694)
- [x] `h264_internal.h` (316)
- [x] `h264_mb.{cpp,h}` (1.5k)
- [x] `h264_tables.cpp` (203)
- [x] `h264_cabac_mb.cpp` (565)
- [x] `h264_deblock.cpp` (166)
- [x] `h264_slice.{cpp,h}` (477)
- [x] `h264_decoder.{cpp,h}` + `h264_decoder_test.cpp` (1.9k) -- pictures bit-identical to HEAD on ~75k decoded pictures from 24 libx264 streams (all profiles/tools, avcC and Annex B, mutated units, resets); the DPB's shared_ptr pool is explicit holder counts; h264_mb.h/h264_slice.h/h264_cabac.h now just include h264_internal.h

### `music` (111 lines)

- [x] `music_decode.{cpp,h}` + `music_decode_smoke_main.cpp` (111)

### `audio` (1.4k lines)

- [x] `audio_capture.{cpp,h}` + `audio_capture_smoke_main.cpp` + `audio_capture_test.cpp` (1.1k) -- its own mep_audio_capture library (not mep_c) so only recording code links ALSA/WASAPI/AudioQueue; WASAPI via COBJMACROS -- not compiled here (no Windows/macOS host), check on those builds
- [x] `audio_decoders.{cpp,h}` (130) -- mep_audiodec now built as C, before mep_c, which links it
- [x] `audio_capture_macos.mm` (209) -- now audio_capture_macos.m (D7) -- not compiled here, check on a macOS build

### `(data)` (568.8k lines)

- [x] `dr_flac.h` (12.6k) -- vendored C already; compiled as C now that `audio_decoders` has
- [x] `dr_mp3.h` (5.3k) -- vendored C already; compiled as C now that `audio_decoders` has
- [x] `emoji_font_data.h` (62.0k)
- [x] `font_data.h` (22.5k)
- [x] `icon_font_data.h` (90.5k)
- [x] `office_font_data.h` (137.6k)
- [x] `office_font_data_mono.h` (97.9k)
- [x] `office_font_data_serif.h` (126.4k)
- [x] `stb_vorbis.c` (5.6k) -- vendored C already; compiled as C now that `audio_decoders` has
- [x] `symbol_font_data.h` (8.5k)

## Stage 4. Process, network, VCS

48 units, 30.4k lines.


### `job` (2.0k lines)

- [x] `job.{cpp,h}` + `job_test.cpp` (1.7k, used by 9) -- job_win.inc is C now too (COM-free Win32; not compiled here, check on Windows); std::function callers go through the shim's heap closures
- [ ] `job_win_test.cpp` (267, test/bench)

### `tcp` (400 lines)

- [x] `tcp_client.{cpp,h}` (400)

### `http` (633 lines)

- [x] `http_server.{cpp,h}` (304) -- responses byte-identical to HEAD on 27 raw requests incl. traversal attempts (base gained fs_weakly_canonical)
- [x] `http_client.{cpp,h}` (329) -- one fix: an https:// reply kept its url (HEAD returned it empty, so relative links on an https page resolved against nothing); a chunk size past the end no longer wraps

### `collab` (2.5k lines)

- [x] `collab_websocket.{cpp,h}` (531) -- still compiled per target (not mep_c) since it needs OpenSSL; checked end to end: mep-collab-session-test passes against the C relay
- [x] `collab_crdt.{cpp,h}` + `collab_crdt_test.cpp` (855) -- 256k differential comparisons vs HEAD (multi-replica, shuffled delivery, snapshot/restore, bad JSON); treap priorities now splitmix64 seeded from the actor (only the tree's shape depends on them)
- [x] `collab_relay.cpp` (341) -- mep-collabd is a C program now
- [x] `collab_websocket_stub.cpp` (169) -- its query-value helper now matches the real one exactly (the C++ copy differed on a trailing "%")
- [x] `collab_session.{cpp,h}` + `collab_session_test.cpp` (527)
- [x] `collab_web_session.cpp` (127) -- folded into collab_session.c under __EMSCRIPTEN__: the browser build now uses the same multi-hunk diff as native (it had its own single-splice one), and the JS no longer frees each message twice (it _free()d what mep_collab_web_message already free()d)

### `youtube` (802 lines)

- [x] `youtube_player.{cpp,h}` + `youtube_player_test.cpp` (802) -- 120k fuzzed-JSON comparisons vs HEAD; an object-valued playabilityStatus.messages no longer reads out of bounds

### `test` (717 lines)

- [x] `test_runner.{cpp,h}` + `test_runner_test.cpp` (717) -- 389k fuzzed comparisons vs HEAD

### `project` (1.2k lines)

- [x] `project_search.{cpp,h}` + `project_search_test.cpp` (1.2k) -- output identical to HEAD over 4000 random rg argvs on a tree with nested ignore files, symlinks, binaries; base gained fs_kind and path_lexically_normal

### `workspace` (661 lines)

- [x] `workspace_git.{cpp,h}` (237)
- [ ] `workspace_test.cpp` (424, test/bench)

### `git` (12.0k lines)

- [x] `git/git.h` + `git/git_test.cpp` (1.5k, used by 14) -- ~790k differential checks vs HEAD over 23 repos (merges, renames, packs, worktree, submodule, index v3/v4, bare...); mep-git-test 575/575
- [x] `git/sha1.{cpp,h}` (131)
- [x] `git/util.{cpp,h}` (609, used by 11)
- [x] `git/config.cpp` (421)
- [x] `git/diff.cpp` (1.5k)
- [x] `git/index.cpp` (451) -- a truncated v4 name varint is now an error (HEAD read past the buffer)
- [x] `git/log.{cpp,h}` (1.0k)
- [x] `git/object.cpp` (453)
- [x] `git/odb.{cpp,h}` (548)
- [x] `git/proc.cpp` (143) -- compiled out under __EMSCRIPTEN__ (returns "could not run"), so the web build no longer needs posix_spawnp
- [x] `git/status.cpp` (585)
- [x] `git/git_job.{cpp,h}` (111)
- [x] `git/ops.{cpp,h}` (2.2k)
- [x] `git/repo.cpp` (1.0k)
- [x] `git/cli.cpp` (1.3k)

### `mail` (7.6k lines)

- [x] `mail_keychain_macos.{cpp,h}` (178) -- now mail_keychain_macos.c; syntax-checked only (no macOS here)
- [x] `mail.{cpp,h}` + `mail_test.cpp` (3.7k, used by 5) -- ~11M pure-function checks over 21 seeds/5 time zones, crypto vectors, MIME/IMAP grammar; mail_test passes; C type MailLogin (not MailSession: mail_ui.h owns that name)
- [x] `mail_crypto.{cpp,h}` (364) -- vault files byte-identical and cross-readable with HEAD both ways
- [ ] `mail_ui.h` (122)
- [x] `mail_net.{cpp,h}` (2.4k) -- fake IMAP/SMTP/HTTP servers: identical result dumps and transcripts with native OpenSSL and curl modes; own library mep_mail
- [x] `mail_imap.{cpp,h}` (784) -- covered by the same fake-server runs

### `mp4` (2.0k lines)

- [x] `mp4_demux.{cpp,h}` + `mp4_demux_test.cpp` (1.5k) -- Reader matches HEAD packet for packet on progressive/fragmented/sidx/moov-last files plus mutations; C++ ByteSource subclasses bridge to an Mp4Source function table
- [x] `mp4_player.{cpp,h}` (490) -- decoded frames and PCM identical to HEAD, with and without a seek; a C++ source factory now gets no cancel flag (the one in use ignored it)

## Stage 5. Language tooling (parsers, formatters, LSP servers) -- independent of each other, any order

> **Order decision (2026-12-08):** Stage 5 (the language tools, ~610k lines)
> is done *last*, after Stages 6-12 -- they keep building as C++ through the
> shims meanwhile. Core first.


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

- [x] `num_sparse.{cpp,h}` + `num_sparse_test.cpp` (3.0k, used by 5) -- 88,850 checks vs HEAD incl. orderings, factor/solve, spill/reload, Krylov solvers (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std

### `cad` (41.0k lines)

- [x] `cad_dual.h` (133) -- 5.2M checks (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std
- [x] `cad_fem_methods.{cpp,h}` (406) -- table + byte-identical md/org docs (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std
- [x] `cad_math.{cpp,h}` + `cad_math_test.cpp` (2.6k, used by 19) -- 9.6M checks incl. tied SVD, LM with resizing callbacks, quadrature to order 139 (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std
- [x] `cad_predicates.{cpp,h}` + `cad_predicates_test.cpp` (1.3k) -- 4.0M checks, 69k exactly-degenerate Orient3D queries (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std
- [ ] `cad_fem_docs_main.cpp` (59)
- [x] `cad_nurbs.{cpp,h}` + `cad_nurbs_test.cpp` (2.3k) -- 6.48M checks vs HEAD, 0 mismatches; HEAD RemoveKnot over-count out-of-bounds write capped at the knot multiplicity
- [x] `cad_curve.{cpp,h}` + `cad_curve_test.cpp` (1.7k, used by 5) -- 3.65M checks; C tagged union CadCurve3 with the C++ class hierarchy kept in the shim
- [x] `cad_surface.{cpp,h}` + `cad_surface_test.cpp` (3.0k) -- cad_surface.c: the ten surface families as one tagged union, C++ classes kept in the shim (cad_curve shim gained `cad::CurveFromC`). Differential vs HEAD 2.7M checks, 0 mismatches (ASan/UBSan and GCC -O2); 32 cad/fem/num targets, the three CAD live tests and the suite (158 pass / 2 known) pass
- [x] `cad_intersect.{cpp,h}` + `cad_intersect_test.cpp` (2.2k) -- C results own their branch curves (CadIntersectionBranch), the shim turns them back into shared_ptr<const Curve3>; differential vs HEAD 56M checks over every analytic-table case, the marcher, curve-curve/curve-surface hits and p-curves (0 mismatches, ASan/UBSan + -O2 gcc/clang)
- [x] `cad_mass.{cpp,h}` + `cad_mass_test.cpp` (563) -- differential vs HEAD 2.1M checks incl. null faces and NaN/diagonal tensors for PrincipalMoments (0 mismatches, ASan/UBSan + -O2 gcc); std::sort order via base/sort.c sort_like_std
- [x] `cad_topology.{cpp,h}` + `cad_topology_test.cpp` (1.6k, used by 18) -- CadModel (cap = 0 marks a borrowed table); the C++ Model keeps its storage and runs queries on a borrowed ModelCView (Vertex/Edge/CoEdge layout-compatible, geometry views made once per AddCurve/AddSurface), primitives build into a padded owned CadModel and copy back. Differential vs HEAD 678M checks incl. Get* writes and model copies (0 mismatches, ASan/UBSan + -O2 gcc/clang)
- [x] `cad_arrangement.{cpp,h}` (584) -- the shim keeps HEAD's members and a CadArrangement whose segments borrow per-curve views (Arrangement is now move-only); differential vs HEAD 23.6M checks over rectangles, grids, drilled plates, crossing circles, NURBS and rebuilds (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std
- [x] `cad_naming.{cpp,h}` (363) -- neighbour fingerprints use a C port of libstdc++'s std::hash<std::string> (names are saved in documents, so it is fixed on every platform); differential vs HEAD 23.2M checks incl. the hash on raw bytes (0 mismatches, ASan/UBSan + -O2 gcc/clang)
- [x] `cad_pcurve.{cpp,h}` (542, used by 10) -- the builders append to the CadModel's p-curve table; the shim hands them a ModelCView with that table swapped for an owned copy (coedges written in place through the view) and adds what was appended to the Model in order; differential vs HEAD 25.8M checks over primitives, faces drawn on random surfaces (seams, holes, circles, NURBS fits, fit failures) and every error path (0 mismatches, ASan/UBSan + -O2 gcc/clang)
- [x] `cad_step.h` + `cad_step_test.cpp` (637, used by 5) -- with cad_step_parse: C CadStepFile (data entities sorted by id, cad_step_file_get by binary search); the C++ StepFile/StepValue/StepEntity stay in the shim for the reader, writer and tests, ParseStepFile/WriteStepFile convert to and from the C file; StepReadOptions/Report and WriteStepShapes declared in the shim until cad_step_read/cad_step_write convert
- [x] `cad_classify.{cpp,h}` (329) -- differential vs HEAD 504k checks (ClassifyPoint at random, vertex, edge and face points; CastRay hits; PointInFace with holes and without p-curves) (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std
- [ ] `cad_sketch.{cpp,h}` + `cad_sketch_test.cpp` (2.2k, used by 7)
- [x] `cad_step_parse.cpp` (531) -- cad_step_parse.c; differential vs HEAD 625M checks over the parser test file, block.step, HEAD-written STEP of random primitives, random physical files (every value kind, complex instances, NaN/inf/subnormal reals, quotes) and 6 mutated copies of each (0 mismatches, ASan/UBSan + -O2 gcc/clang); writes byte-identical. No STEP/IGES/DXF files exist on this system (find / -xdev). HEAD bug noted for cad_step_write: FILE_NAME writes author/organisation unescaped, so an author with a quote gives an unparseable file
- [ ] `cad_step_write.cpp` (525)
- [x] `cad_tessellate.{cpp,h}` (903, used by 6) -- C CadTessellationMesh/cad_tessellate_face/body/model on a CadModel (edge samples in an IntMap, IsClosed welds through a StrMap of the quantised coordinates); the C++ mesh keeps its vectors, the shim tessellates a ModelCView into a fresh C mesh and appends it with indices offset; SignedVolume/IsClosed run on a borrowed view. Differential vs HEAD @TESS@ (0 mismatches)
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

- [x] `fem_model.{cpp,h}` (476, used by 6) -- FemModel with ARRAY members; the shim keeps HEAD's structs (layout-checked, so a C view points into its vectors). 18M checks vs HEAD incl. mutated JSON (0 mismatches, ASan/UBSan gcc+clang)
- [x] `fem_solve.{cpp,h}` (565, used by 7) -- with fem_elem (each .c includes the other's header). FemResult/FemSolveOptions (progress as fn+ctx); 33M checks vs HEAD incl. both solvers, all orderings, progress streams, result JSON (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via sort_like_std
- [x] `fem_elem.{cpp,h}` + `fem_elem_test.cpp` (2.0k, used by 6) -- every shape incl. an invalid one, quadrature degrees -1..10, B-bar, tangled/degenerate/wrong-count elements; outputs and errors left untouched exactly where HEAD left them
- [x] `fem_server.cpp` (233) -- fem_server.c; mep-fem now a C executable. HEAD and C binaries fed 3k random framed streams + CLI runs, stdout/stderr/exit byte-identical
- [x] `fem_viz.{cpp,h}` (362) -- std::map face count -> stable sort by key; 1.5M checks vs HEAD (0 mismatches, ASan/UBSan + -O2 gcc/clang); fem smoke PNG byte-identical to HEAD. HEAD UB guarded: MapColor indexed the table with (int)NaN for a NaN field value; NaN now reads as 0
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

- [x] `gfx/gl_loader.{cpp,h}` (409, used by 5) -- generated from the old declarations; pointers are gfxgl<Name> (shim: gl::<Name> references), constants a C enum; same 68-symbol request order, failure handling and pointer values as HEAD (fake-proc-address diff; no GL driver on this box to run it live)
- [x] `gfx/model_read_util.cppm` (74, used by 5) -- model_read_util.c; DirOf keeps find_last_of semantics (byte scan incl. NULs)
- [x] `gfx/native_window_handle.h` (23, used by 8)
- [x] `gfx/rasterizer.{cpp,h}` + `gfx/rasterizer_test.cpp` (544, used by 5) -- bit-identical incl. the in-place sort order (base gained sort_like_std: libstdc++'s exact introsort, for tie order)
- [x] `gfx/types.h` (315, used by 9) -- C structs Gfx* (MEP_DEFAULT keeps C++ defaults; gfx::X are aliases), C enums + the C++ enum classes (CameraProjection/LightType fields typed per language, same int layout, static_asserted); aliasing drops ADL into gfx:: -- one test call needed qualifying, no silent rebinding found
- [x] `gfx/backend.{cpp,h}` (421, used by 8) -- C ops tables + registry (backend.c), generated from the C++ interfaces with each comment carried over; NULL op = the old default body. C++ backends keep the I*Backend classes and reach the registry through cached adapters (backend_cxx.cpp, the shim TU). brep/fem/index32 smoke renders byte-identical to HEAD
- [x] `gfx/cff.{cpp,h}` + `gfx/cff_test.cpp` (1.6k) -- 53k glyph renders (16 OTF CFF tables + 32 corrupted copies) bit-identical; fixed two HEAD heap over-reads on corrupt fonts (rcurveline/rlinecurve size-2 underflow, non-monotonic INDEX offsets)
- [x] `gfx/gl_shader.{cpp,h}` (105)
- [x] `gfx/truetype.{cpp,h}` (689) -- ~15k glyph renders of six fonts bit-identical; FontInfo is one struct for both languages (base/defaults.h MEP_DEFAULT keeps the C++ default initializers)
- [x] `gfx/type1.{cpp,h}` + `gfx/type1_test.cpp` (1.0k) -- 15k glyph renders over PFB/flat/hex/corrupted variants bit-identical, every name/charstring/subr equal
- [x] `gfx/vecmath.h` (211, used by 11) -- now vecmath.c (gfx_vector3_add ...), C++ wrappers; 540k comparisons vs HEAD's inline versions bit-identical at -O0/-O2 (NaN payloads aside); base/defaults.h gained MEP_BEGIN/END_C_STRUCT_RETURNS for by-value struct returns
- [x] `gfx/audio.h` (35)
- [ ] `gfx/backend_native_internal.h` (352, used by 14) -- (C now apart from the emscripten/Win32/macOS NativeContext declarations their files still need)
- [x] `gfx/input.h` (31, used by 5)
- [x] `gfx/platform.h` (44, used by 6)
- [x] `gfx/renderer2d.h` (137, used by 6)
- [x] `gfx/renderer3d.h` (94)
- [x] `gfx/text.h` (51) -- all six facades: gfx_* C functions (backend.c), C++ wrappers keep the old signatures and defaults
- [x] `gfx/backend_native.{cpp,h}` (1.4k) -- X11 window/input/context now backend_native.c (GfxNativeContext C API in backend_native_internal.h); the set + gfx::NativeContext forwarders for the still-C++ renderers are backend_native_set.cpp (shim). Live checks (fold 69, sheet 122, latex 54, rmd 16, cpp UI) and smoke renders unchanged vs HEAD
- [x] `gfx/backend_native_audio.cpp` (1.0k) -- backend_native_audio.c, a C GfxAudioBackend owned by each backend set; ALSA lifecycle/music smokes pass on real hardware, and a push-stream scenario gives the same clock readings as HEAD to the millisecond (incl. HEAD quirk: after starvation the clock lags by the buffered silence, counted twice). CoreAudio/waveOut branches ported but not compiled here
- [x] `gfx/backend_native_model_gltf.cpp` (652) -- 726 .gltf/.glb (31 valid: external/data:-URI/GLB buffers, TRS/matrix nodes, every component type, normalized, strided, textures; 695 JSON-mutated/corrupted) bit-identical to HEAD incl. stderr and texture uploads; fixed HEAD UB: items()[i] on an object, child cycles (stack overflow), wrapped offset checks, out-of-range float->int casts (now INT_MIN / x86 truncation, as before)
- [x] `gfx/backend_native_model_iqm.cpp` (178) -- 526 files (26 valid, 500 corrupted) bit-identical to HEAD; HEAD read past its buffer for out-of-file mesh/triangle/vertex ranges -- such a file is now rejected ("has mesh data outside the file")
- [x] `gfx/backend_native_model_m3d.cpp` (395) -- 580 files (80 valid: every index/coordinate width, compressed bodies, PRVW; 500 corrupted) bit-identical to HEAD; fixed HEAD over-reads (PRVW length at EOF, a last MESH corner's index fields)
- [x] `gfx/backend_native_model_obj.cpp` (255) -- istringstream `>>` float/string semantics reproduced (3.6M extractions vs libstdc++, 0 mismatches); 526 .obj (+.mtl/.png) files (24 valid, 502 corrupted) bit-identical to HEAD
- [x] `gfx/backend_native_model_vox.cpp` (305) -- 425 files (25 valid, 400 corrupted) bit-identical to HEAD. All five loaders: gfx/model_loaders.h (C++ shim keeps gfx::Load*Model); a directory path no longer terminates via filebuf's ios_base::failure (IQM/VOX/M3D)
- [x] `gfx/backend_native_renderer2d.cpp` (897) -- backend_native_renderer2d.c: extended ops table (GfxNativeRenderer2DOps = interface ops + flush_batch/set_texture_filter); internal virtual calls dispatch through self->ops. Verified: full mep screenshots (C source + Org doc) pixel-identical to HEAD on the CPU and GL (Xvfb+llvmpipe) paths; 3D smoke renders byte-identical both paths; Windows target compiles (zig)
- [x] `gfx/backend_native_renderer3d.cpp` (1.4k) -- backend_native_renderer3d.c (GfxNativeRenderer3D + shared gizmo geometry helpers). Verified: 3D smoke renders and mep's 3D modeler pane pixel-identical to HEAD on the CPU and GL paths
- [x] `gfx/backend_native_text.cpp` (410) -- backend_native_text.c; glyph/rect arrays malloc/free (all owners are in this file). Verified: full mep screenshots (C source + Org doc) pixel-identical to HEAD on the CPU and GL (Xvfb+llvmpipe) paths; 3D smoke renders byte-identical both paths; Windows target compiles (zig)
- [x] `gfx/backend_software.cpp` (971) -- backend_software.c: the CPU 2D/3D renderers are the GL ones' ops tables with their overrides (the C++ subclasses before). Verified: full mep screenshots (C, Org, 3D model) and smoke renders pixel-identical to HEAD; test loop + live checks (fold 69, sheet 122, latex 54, rmd 16, cpp UI) pass
- [x] `gfx/backend_native_emscripten.cpp` (653) -- backend_native_emscripten.c, sharing backend_native_set.cpp with X11. No HEAD baseline (HEAD's own wasm build fails to link: posix_spawnp in the old git proc.cpp); verified by driving the built mep.html in headless Chromium over CDP: renders the start screen, `i` enters INSERT, typed text appears
- [ ] `gfx/backend_native_macos.mm` (1.0k) -- (deferred to the end: not runnable here -- Win32 compile-checks with zig, macOS not at all; already plugged into the C core through extern "C" context wrappers)
- [ ] `gfx/backend_native_win32.cpp` (1.1k) -- (deferred to the end: not runnable here -- Win32 compile-checks with zig, macOS not at all; already plugged into the C core through extern "C" context wrappers)
- [x] `gfx/native_audio_smoke_main.cpp` (86, test/bench) -- native_audio_smoke_main.c, on the new C gfx/backend_native.h (gfx_native_backend_set_new/_backends; backend_native_set.c; Win32/macOS define the same entry points); passes on a real ALSA device, as HEAD
- [ ] `gfx/native_brep_smoke_main.cpp` (206, test/bench)
- [ ] `gfx/native_fem_smoke_main.cpp` (191, test/bench)
- [x] `gfx/native_gfx_smoke_main.cpp` (183, test/bench) -- native_gfx_smoke_main.c, on the new C gfx/backend_native.h (gfx_native_backend_set_new/_backends; backend_native_set.c; Win32/macOS define the same entry points); screenshots vs HEAD 0 px, CPU and GL (with text)
- [x] `gfx/native_index32_smoke_main.cpp` (199, test/bench) -- native_index32_smoke_main.c, on the new C gfx/backend_native.h (gfx_native_backend_set_new/_backends; backend_native_set.c; Win32/macOS define the same entry points); screenshots vs HEAD 0 px, CPU and GL
- [x] `gfx/native_model_smoke_main.cpp` (100, test/bench) -- native_model_smoke_main.c, on the new C gfx/backend_native.h (gfx_native_backend_set_new/_backends; backend_native_set.c; Win32/macOS define the same entry points); screenshots vs HEAD 0 px, CPU and GL
- [x] `gfx/native_music_playback_smoke_main.cpp` (95, test/bench) -- native_music_playback_smoke_main.c, on the new C gfx/backend_native.h (gfx_native_backend_set_new/_backends; backend_native_set.c; Win32/macOS define the same entry points); passes on a real ALSA device (decode + play), as HEAD

### `view` (945 lines)

- [ ] `view_scene.{cpp,h}` + `view_scene_test.cpp` (945)

### `nafems` (391 lines)

- [ ] `nafems_examples_main.cpp` (391)

## Stage 8. Document formats

133 units, 135.6k lines.


### `math` (3.4k lines)

- [x] `math_speech.{cpp,h}` (714) -- math_speech.c (math_speak); 1,228 TeX inputs from the repo's tests/docs + stress nests and 77k mutated/generated: spoken text byte-identical to HEAD under ASan+UBSan. HEAD said a \sqrt's radicand twice per level (exponential in nested roots); the C says it once, same text
- [x] `math_tex.{cpp,h}` + `math_tex_test.cpp` (1.7k) -- math_tex.c (TexMathNode tree); the shim keeps MathNode and converts. 144k inputs: every node field (space_em bit-for-bit), MathRowClasses of every list and the full spacing table identical to HEAD; test unchanged
- [x] `math_markup.{cpp,h}` (1.0k) -- math_markup.c; 30k inputs x 17 outputs (MathML, body, StarMath, LibreOffice MathML, OMML with/without run props, text runs, plain text, needs-layout, extents bit-for-bit) identical to HEAD (gcc and clang builds); pres/mepml-convert/a11y tests pass

### `formula` (1.0k lines)

- [x] `formula.{cpp,h}` (1.0k, used by 6) -- formula.c (FormulaAst); shim keeps the shared_ptr FormulaNode tree. 232k formulas (grammar-generated, mutated, token soup): AST, error text, native/ODS serialization, shifted copies, address helpers identical to HEAD. HEAD's signed overflow on absurd addresses (8+ column letters, a shift past INT_MAX) now wraps, as it did in practice

### `html` (4.2k lines)

- [ ] `html_doc.{cpp,h}` + `html_doc_test.cpp` (4.2k, used by 8) -- (moves to Stage 9 with js_engine: DomNode/HtmlDoc is a live tree that scripts and ~900 caller lines mutate field by field and whose node identity matters, so a convert-at-the-boundary shim cannot work; its C++ callers must be rewritten against a C DomNode alongside js_engine)

### `svg` (1.7k lines)

- [ ] `svg_doc.{cpp,h}` (1.0k) -- (after html_doc: builds from a DomNode)
- [ ] `svg_raster.{cpp,h}` + `svg_raster_test.cpp` (635) -- (after html_doc: parses with ParseHtml; xml_doc would change behaviour on malformed SVG)

### `org` (11.8k lines)

- [x] `org_doc.{cpp,h}` + `org_doc_test.cpp` (7.6k) -- org_doc.c (OrgDoc* value structs, views in, Str/StrList out); the shim keeps every C++ struct and converts; the plain-data ones (OrgTableWrapPos, OrgImageLayout, OrgBlockSwitches, OrgLatexInlinePart, OrgLiteralSpan) are the C types with MEP_DEFAULT. Differential vs HEAD under ASan/UBSan (overflow check on): 123M checks over every .org on the system (2935 files, 539k lines), 3 line-mutations each, and 4k generated (half structurally plausible: headlines/planning/drawers/src+RESULTS shapes/tables/LaTeX) docs + mutations; 0 differences, planted bug caught. std::sort ties via sort_like_std, std::map iteration via insertion/sorted StrMap. org_doc_test unchanged and passes (note: its own `find(OrgHeaderArgSpecsFor(...))` reads a destroyed temporary -- pre-existing, only visible under ASan)
- [x] `org_lsp.{cpp,h}` + `org_lsp_test.cpp` (3.4k) -- org_lsp.c; shim keeps the C++ result structs, OrgLspVocabEntry is one type. 55M checks (diagnostics with and without file checks, completions/hover/definition at ~40 columns per line, symbols, folds, vocab) over all 2935 .org files + mutations + generated docs, 0 differences under ASan/UBSan, planted bug caught. HEAD defects made defined: std::stoi threw (crashing the server) on a timestamp month/day/hour/minute past INT_MAX -- now saturates and the message prints the digits as written; `atoi(...) - 1` overflowed on an INT_MIN `::line`. One justified difference: directory-listing completions come in name order (fs_list_dir) instead of readdir order
- [x] `org_lsp_server.c` (493) -- C on json.c/rpc_framing.c (mep-org-lsp links -lm). 4435 JSON-RPC sessions (131k response frames: completion/hover/definition at random and bogus positions, symbols, folds, didChange/didClose/resolve, malformed bodies, shutdown/exit) byte-identical to HEAD's binary except the directory order above; std::filesystem parent_path reproduced (2M-path probe). HEAD UB guarded: Json::as_int of an out-of-range position is INT_MIN (x86's result)
- [ ] `org_ts_test.cpp` (215, test/bench)

### `notebook` (2.4k lines)

- [x] `notebook_doc.{cpp,h}` + `notebook_doc_test.cpp` (2.4k) -- notebook_doc.c (NbDoc/NbCell/NbOutput over JsonValue; json.c gained json_copy). The C++ model structs stay in the shim (editor.cpp edits them field by field) and convert at the boundary, but only on load/save/sync. The per-frame and per-stream-chunk paths (scans, slot counts, display lines, stream appends) take views, so no outputs are copied. Differential vs HEAD under ASan/UBSan (overflow check on): ~3.2M checks over 22 real .ipynb + 136 .Rmd files, JSON-mutated and byte-mutated notebooks, synthetic notebooks, random line edits + sync, output caches, kernels, stream appends past the 256 KB cap, kernel messages; 0 differences, and a planted bug is caught. HEAD UB made defined: base64 accumulator shift overflow (masked, same bytes); out-of-range double->int (now INT_MIN, what x86 gave). Rmd live check 16/16; notebook screenshots vs HEAD 0 pixels at 3 positions

### `blend` (2.2k lines)

- [x] `blend_file.{cpp,h}` (694) -- blend_file.c (BlendFile/BlendView C API); the shim keeps blend::File/Struct/Field for the SDNA checks in blend_import_test.cpp. Verified through blend_scene below; std::map/unordered_map first-wins and upper_bound lookups reproduced with sorted tiers; float->int64 reads out of range give INT64_MIN (defensive, never reached in fuzzing), and a corrupt STRC count no longer sizes an up-front allocation
- [x] `blend_scene.{cpp,h}` (1.1k) -- blend_scene.c; shim keeps blend::Scene and converts. 10.5k inputs (the 7 fixtures, compressed and raw, plus 10.5k byte-mutated raw .blends, 3k of them extracting full scenes): ok/error text and every part/material/warning bit-identical to HEAD under ASan+UBSan (gcc; clang build incl. float-cast-overflow too). HEAD terminated (uncaught ios_base::failure) on a directory path; the C reports "not a .blend file (bad header)". mep-blend-import-test and mep-model3d-doc-test unchanged and pass
- [ ] `blend_import_test.cpp` (440, test/bench)

### `model3d` (3.4k lines)

- [ ] `model3d_doc.{cpp,h}` + `model3d_doc_test.cpp` (3.0k) -- (moves to Stage 10 with editor: Scene/MeshData/Object3D are the editor's live mutable model -- ~160 field-level edits and in-place mesh member functions in editor.cpp/main.cpp/lua_env.cpp -- so a convert-at-the-boundary shim cannot work)
- [ ] `model3d_blend_import.{cpp,h}` (379) -- (with model3d_doc: fills its Scene)

### `office` (3.8k lines)

- [x] `office_math.{cpp,h}` (257) -- `office_omml_to_tex`/`office_mathml_to_tex`; diffed vs HEAD on every element of every XML part of 77 docx/odt/rtf/pptx/odp/ods/xlsx inputs (pandoc/soffice-generated + system) and 780 mutated math XMLs, 0 differences (ASan+UBSan); xml_doc.h's xml_node gained c_node()
- [x] `office_doc.{cpp,h}` (1.7k, used by 7) -- DocFormat/DocSpan are shared C structs (MEP_DEFAULT, enum-class field); paragraph/table/image/doc stay C++ value types in the shim, converted per call. Diffed vs HEAD: 20k random span-edit sequences, load/save/reload of all inputs, random docs saved into every docx, zip helpers, 1500 mutated .docx -- 0 differences (ASan+UBSan). HEAD's SetParagraphAlignment/ListKind indexed [-1] on an empty list; the C no-ops
- [x] `office_odt.cpp` (944) -- diffed vs HEAD: load/save/reload of 21 odt inputs, ~350 docs (odt/rtf/docx-loaded + random) saved into odt originals, 1500 mutated .odt -- 0 differences (ASan+UBSan)
- [x] `office_rtf.cpp` + `office_rtf_test.cpp` (962) -- diffed vs HEAD: load/save/reload of 19 rtf inputs, every doc above saved+reloaded as RTF, 2500 mutated .rtf -- 0 differences (ASan+UBSan); mep-office-rtf-test unchanged and passing

### `sheet` (4.8k lines)

- [x] `sheet_doc.{cpp,h}` (1.1k, used by 5) -- Workbook/Sheet/Cell/SheetView/SheetFilter are one struct for both languages (C++ sees layout-identical sheet_cxx:: field types plus RAII members calling the C init/copy/free); differential vs HEAD under ASan+UBSan: ~2.96M comparisons over the corpus, LibreOffice round trips, hand-made xlsx/ods/csv edge cases and 2400 mutants (loads, evaluation, saves, reloads, random edits, view order/filters/sort/stats/find/geometry/layout, apply-order), 0 differences
- [x] `sheet_view.{cpp,h}` + `sheet_view_test.cpp` (2.9k) -- with sheet_doc; std::stable_sort ported exactly (a NaN sort key makes the comparator inconsistent); test unchanged, passes (also under ASan)
- [x] `sheet_ods.cpp` (368) -- with sheet_doc; byte-identical saves
- [x] `sheet_xlsx.cpp` (445) -- with sheet_doc; byte-identical saves, shared formulas

### `pres` (3.3k lines)

- [x] `pres_internal.h` (51) -- C header for the two .c readers/writers
- [x] `pres_doc.{cpp,h}` + `pres_doc_test.cpp` (1.2k) -- C, in mep_c; differentially tested with pres_doc/odp/pptx vs HEAD under ASan+UBSan: load (both readers on every input), save .pptx/.odp byte for byte, round trips, the editing API (insert/delete/split/maths, carets), constructors, helpers and Load/Save by path, on 17 pandoc/soffice/repo decks, 34 decks of its own writers, 37 soffice conversions of those, 18 from pres_doc_test and 3060 mutated copies: ~2.1M comparisons, 0 differences (HEAD signed-overflow UB on extreme lengths/levels and an out-of-bounds text.back() patched identically in both, see report); the C++ pres:: value types stay in the shim, converted per call; mep-pres-test unchanged and passing
- [x] `pres_odp.cpp` (941) -- see pres_doc
- [x] `pres_pptx.cpp` (1.1k) -- see pres_doc

### `pdf` (17.2k lines)

- [x] `pdf_encodings.{cpp,h}` + `pdf_encodings_test.cpp` (1.1k) -- pdf_encodings.c; 842k glyph names (tables, AGL, uniXXXX/uXXXX, size suffixes, prefix+digits, random) x 11 codes, every EncodingName/CffStandardString/ComposeAccented identical to HEAD; test unchanged
- [x] `pdf_object.{cpp,h}` + `pdf_object_test.cpp` (971, used by 10) -- pdf_object.c (PdfObj; dicts kept sorted, last duplicate key wins as std::map did); shim keeps pdfobj::Object with FromC/ToC. 6.1M parse sites over 2285+360 PDFs and mutated copies: ParseObject/ParseIndirectObject (with and without a length resolver)/TextStringToUtf8 identical to HEAD; an out-of-range Real's AsInt (UB) now gives LLONG_MIN, the x86 result
- [x] `pdf_crypt.{cpp,h}` + `pdf_crypt_test.cpp` (864, used by 6) -- pdf_crypt.c; MD5/RC4/AES block+CBC on random data, the standard security handler on every Encrypt dict of 40/128-bit RC4, AES-128/256 (mutool/pdftk) and user-password files with perturbed /V /R /Length /P /O /U, object/stream decryption: identical to HEAD
- [x] `pdf_filters.{cpp,h}` + `pdf_filters_test.cpp` (856, used by 5) -- pdf_filters.c (LZW as prefix links, same output); every stream of the corpus through DecodeStream/Flate/LZW/AHx/A85/RL/DCT/CCITT plus random predictor parms identical to HEAD. HEAD aborted (std::length_error) on an empty stream with an absurd /Columns; now an empty result, guard mirrored in the harness copy
- [x] `pdf_xref.{cpp,h}` + `pdf_xref_test.cpp` (1.1k, used by 12) -- pdf_xref.c (PdfXref; shim XrefTable owns or views one). Load/Recover/Entries/Trailer/encryption/ResolveObject/ResolveStream over 2285 PDFs + 22k mutations identical to HEAD. HEAD recursed forever on a stream whose /Length names itself (now unresolvable past 100 nested lookups) and had signed overflow on absurd xref numbers (now wraps)
- [x] `pdf_document.{cpp,h}` + `pdf_document_test.cpp` (591, used by 12) -- pdf_document.c; page lists (dicts, resources, boxes bit-for-bit, rotate), sizes and object-number lookups identical to HEAD over the same corpus and mutations
- [x] `pdf_font.{cpp,h}` + `pdf_font_test.cpp` (1.7k) -- pdf_font.c (opaque PdfFont); 13k fonts (744 Type 3, 499 composite; Type1/CFF/TrueType/standard-14) plus perturbed font dicts: widths bit-for-bit, Unicode text, Type 3 procs/matrix/resources and 190k glyph bitmaps identical to HEAD. HEAD hung on a /W range ending at INT_MAX and a /ToUnicode bfrange ending at 0xFFFFFFFF (loop counters now wide)
- [x] `pdf_annots.{cpp,h}` + `pdf_annots_test.cpp` (329) -- pdf_annots.c (PdfMarkupAnnot; pdfannots::Quad is the C PdfQuad); with links/outline/struct: 2.3k annots, 72k links, 13k outline entries, 25k structure elements over corpus + LibreOffice/Chromium tagged PDFs + annotated copies and mutations identical to HEAD
- [x] `pdf_content.{cpp,h}` + `pdf_content_test.cpp` (3.6k) -- pdf_content.c (refcounted fonts/glyphs/clips; shim Mat2D/MarkedBox/PageContentStatus are the C structs). 3000+ pages rendered (cached and uncached) pixel-identical to HEAD, plus extracted glyphs/marked boxes bit-for-bit, also on mutated content streams. HEAD crashes now guarded the same in both: an Indexed space that is its own base, a wrapped inline-image length, images over 2^28 pixels; out-of-range float->int casts take the x86 value
- [x] `pdf_outline.{cpp,h}` + `pdf_outline_test.cpp` (550) -- pdf_outline.c; see pdf_annots: outlines and ResolveDestPage on every object of the corpus identical to HEAD
- [x] `pdf_struct.{cpp,h}` (300) -- pdf_struct.c; see pdf_annots. HEAD recursed forever on an /A attribute array containing itself (now cut at depth 256)
- [x] `pdf_links.{cpp,h}` + `pdf_links_test.cpp` (314) -- pdf_links.c; see pdf_annots
- [x] `pdf_raster.{cpp,h}` (83) -- pdf_raster.c; PNG bytes and error text identical to HEAD over 410 files x 4 page/resolution cases. HEAD terminated (uncaught std::ios_failure) when given a directory; now "not a readable PDF"
- [ ] `pdf_text.{cpp,h}` + `pdf_text_test.cpp` (2.3k)
- [x] `pdf_writer.{cpp,h}` + `pdf_writer_test.cpp` (974) -- pdf_writer.c; serializer on every resolved object, FormatReal/EncodeName/EncodeLiteralString/PdfDateString on 200k random inputs, 9.8k incremental updates (adds/edits/deletes, encrypted and mutated files) byte-identical to HEAD
- [ ] `pdf_doc.{cpp,h}` (1.1k)
- [ ] `pdf_bench_main.cpp` (264, test/bench)
- [ ] `pdf_probe_main.cpp` (389, test/bench)

### `tex/gen` (26.2k lines)

- [x] `tex/gen/tex_consts.h` (931) -- enum of tc_ constants
- [x] `tex/gen/tex_gen.h` (718, used by 15) -- regenerated by tools/web2c (`just tex-gen`): struct TexEngine + tex_<name>(TexEngine *E, ...) functions, arrays indexed from their Pascal lower bound, var parameters and files by pointer, right side of an assignment with a call evaluated first (as Pascal/C++17), goto final_end a longjmp; built with -fwrapv (TeX lets integers wrap). byte-identical to HEAD on 378 documents x up to 4 passes (repo .tex, 220 org/mepml exports incl. Beamer, 137 maths fragments, 21 plain/LaTeX/e-TeX/pdfTeX/microtype/image/error/tracing stress files) + 1,520 fuzzed/hostile inputs: PDF, DVI, log, aux, every written file, terminal output, exit codes; the pdflatex/pdfetex .fmt files too
- [x] `tex/gen/tex_pool.c` (1.3k) -- tex_pool.c
- [x] `tex/gen/tex_gen_0.c` (3.6k) -- tex_gen_0.c
- [x] `tex/gen/tex_gen_1.c` (3.0k) -- tex_gen_1.c
- [x] `tex/gen/tex_gen_2.c` (4.0k) -- tex_gen_2.c
- [x] `tex/gen/tex_gen_3.c` (3.0k) -- tex_gen_3.c
- [x] `tex/gen/tex_gen_4.c` (2.7k) -- tex_gen_4.c
- [x] `tex/gen/tex_gen_5.c` (2.6k) -- tex_gen_5.c
- [x] `tex/gen/tex_gen_6.c` (3.4k) -- tex_gen_6.c
- [x] `tex/gen/tex_gen_7.c` (857) -- tex_gen_7.c

### `tex` (7.8k lines)

- [x] `tex/tex_accessors.h` (72) -- the WEB field macros as C macros over the implicit `E` (link(p), loc() ...), TEX_AT(E, arr, i) for arrays
- [x] `tex/tex_backend.{c,h}` + `tex/tex_backend_test.cpp` (338) -- tex_backend.c in mep_c, C++ shim keeps TexCommand/TexCompile...; test unchanged and passes
- [x] `tex/tex_pdf_state.h` (188) -- TexPdfState on base/ Str/array/map (ordered walks sort their keys)
- [x] `tex/tex_resolver.{c,h}` (180, used by 5) -- TexResolver; lookups identical to HEAD on synthetic ls-R/walked trees (a walk now skips an unreadable directory where std::filesystem stopped)
- [x] `tex/tex_time.h` (47) -- tex_time.c
- [x] `tex/tex_engine_members.h` (219) -- the hand-written fields; routines moved to tex_engine_routines.h (which web2c reads for the externals)
- [x] `tex/tex_runtime.{c,h}` (499) -- TexAlphaFile/TexByteFile/TexWordFile, TexEngineOptions, tex_engine_new/free (unused string/sink paths dropped)
- [x] `tex/tex_bundle.{c,h}` (274) -- bundle unpacked byte-identically, same cache directory names
- [x] `tex/tex_compile.{c,h}` (471) -- `mep-tex compile` PDFs/logs/aux/stdout identical to HEAD (fresh cache, both formats, error cases)
- [x] `tex/tex_etex.c` (762) -- byte-identical to HEAD on 378 documents x up to 4 passes (repo .tex, 220 org/mepml exports incl. Beamer, 137 maths fragments, 21 plain/LaTeX/e-TeX/pdfTeX/microtype/image/error/tracing stress files) + 1,520 fuzzed/hostile inputs: PDF, DVI, log, aux, every written file, terminal output, exit codes; the pdflatex/pdfetex .fmt files too
- [x] `tex/tex_microtype.c` (472) -- as above
- [x] `tex/tex_pdf.c` (1.5k) -- as above; \pdfmatch keeps libstdc++'s std::regex extended semantics in tex_regex.c (82k patterns: errors, matches and submatches identical to std::regex)
- [x] `tex/tex_system.c` (206) -- as above
- [x] `tex/tex_pdf_out.c` (2.5k) -- as above
- [x] `tex/tex_main.c` (137) -- tex_main.c; pdf-to-png output identical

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

- [x] `a11y_doc.{cpp,h}` (635, used by 5) -- a11y_doc.c (A11yNode tree; the shim keeps the C++ Node/Document the format readers fill and converts per call). Differential vs HEAD under ASan/UBSan (overflow check on): 60k random documents, ~2.9M checks over Read/Outline (random widths)/Check/Report x4/InlineText of every node, 0 differences; a11y test unchanged and passing
- [ ] `a11y_html.{cpp,h}` (283)
- [ ] `a11y_pdf.{cpp,h}` (270)
- [ ] `a11y_file.{cpp,h}` (117)
- [ ] `a11y_test.cpp` (683, test/bench)

### `vterm` (2.0k lines)

- [x] `vterm.{cpp,h}` + `vterm_test.cpp` + `vterm_bench.cpp` (2.0k) -- vterm.c (opaque `Vt`, scrollback as a 5000-line ring, cells hold `char ch[5]` instead of a std::string -- bench ~2x faster); C++ `VTerm` shim class. Differential vs HEAD under ASan/UBSan: every codepoint width + ~1M random chunked feeds (resizes, wide/zero-width, OSC/DSR replies, scrollback recycling), 0 differences; HEAD int overflow on long CSI digit runs / near-INT_MAX cursor params fixed (wrap / 64-bit cursor arithmetic). `:terminal` screenshot vs HEAD 0 pixels

### `gui` (5.0k lines)

- [x] `gui_embed.{cpp,h}` + `gui_embed_test.cpp` (1.7k, used by 7) -- gui_embed.c: `GuiEmbedWindow`/`GuiEmbedBackend` ops tables (NULL op = old default; a web view is a window whose ops carry `web`), opaque `GuiEmbedApp`; gui_embed_cxx.cpp is the shim (the old classes over C objects, ops tables over C++ ones, never stacked on a round trip). In mep_core, not mep_c: the backend it picks follows mep_core's MEP_GUI_EMBED_* and macOS's implementors are mep_core .mm files. Differential vs HEAD under ASan/UBSan (overflow check on): 2M SplitCommandLine, 56k FindProgram (random PATHs, symlinks), 50k LauncherTargets scripts, ProcessTree/ProcessExecutable of every live pid, 20k layered-backend runs, 600 EmbeddedApp scenarios (real children, fake backend, random op sequences, every backend/window call logged and compared), 0 differences; test unchanged and passing. Live: exec-gui xterm, scrolled, stopped (saved snapshot PNG identical), `:exec` pane -- root screenshots vs HEAD 0 pixels
- [~] `gui_embed_macos.mm` (911) -- still Objective-C++ on the shim's C++ classes; only its entry point is C (`gui_embed_create_macos_backend`, via ToC). Not compiled here -- no macOS toolchain. Converting it to .m is what is left
- [~] `gui_embed_webkit_macos.mm` (744) -- as gui_embed_macos.mm: Objective-C++ on the shim, C entry point `gui_embed_create_web_view`; not compiled here
- [x] `gui_embed_webview_x11.cpp` (254) -- gui_embed_webview_x11.c. Live `:Browser` page, `:BrowserGo`, `:BrowserBack` with the C mep-webview: URLs/titles as HEAD, screenshots vs HEAD 0 pixels (bar's reload glyph: 1 pixel, which also varies HEAD-vs-HEAD)
- [x] `gui_embed_x11.cpp` (673) -- gui_embed_x11.c; the live runs above (reparenting, clipping at the pane edge, Capture of a clipped window, the X input focus given to :Browser's page, and Ctrl-\ sent through XTEST caught by the grab: "Back in mep"), all 0 pixels vs HEAD
- [x] `gui_embed_xvfb.cpp` (735) -- gui_embed_xvfb.c (built on macOS only, as before). Checked on Linux anyway: HEAD's and the C backend each running the same xterm on their own Xvfb under ASan/UBSan -- frames after start, typing (incl. spare-keycode characters), Ctrl-U, a pointer drag and a RandR resize byte-identical, titles and close/exit the same

### `webview` (665 lines)

- [x] `webview_gtk_main.cpp` (665) -- webview_gtk_main.c (GTK/WebKitGTK are C; uses base/str + base/fs). Exercised through :Browser above

## Stage 9. JavaScript engine and JS tooling

31 units, 50.6k lines.


### `js` (50.6k lines)

- [x] `js_format_doc.{cpp,h}` (1.3k) -- js_format_doc.c (JsfDoc/JsfDocArena, jdoc_*); the doc budget sets a flag instead of throwing BudgetExceeded. See js_format
- [x] `js_lsp_vocab.{cpp,h}` (9.3k) -- generated: tools/gen_js_vocab.js now emits js_lsp_vocab.c (a static table instead of an anonymous namespace; the same edit applied to the checked-in output); the C table is byte-identical to HEAD's, all 9,269 entries; js_lsp_test 489 checks pass
- [ ] `js_lsp_dts.{cpp,h}` (1.1k)
- [x] `js_parse_parser.h` (544, used by 8) -- C: one JsParser struct for all three dialects, acorn's overridable methods through a function-pointer table (jsp_vt_base/jsx/ts); exceptions are jsp_throw/jsp_try (setjmp/longjmp: raise comes from any depth and both recovery and TS speculation catch it) with unwind handlers for what C++ destructors / catch-rethrow restored; nothing a frame allocates can leak on a throw (result arena, p->tmp, snapshot stacks). Plumbing in the new js_parse_util.c
- [x] `js_parse_expression.cpp` (1.0k) -- see js_parse
- [x] `js_parse_jsx.cpp` (398) -- see js_parse
- [x] `js_parse_regexp.cpp` (1.0k) -- see js_parse
- [x] `js_parse_statement.cpp` (1.6k) -- see js_parse
- [x] `js_parse_tokenize.cpp` (1.6k) -- see js_parse
- [x] `js_parse_ts.{cpp,h}` (1.7k) -- see js_parse; std::regex pragma matching hand-written
- [x] `js_parse_unicode.cpp` (541) -- see js_parse
- [ ] `js_engine.{cpp,h}` (8.9k)
- [x] `js_parse.{cpp,h}` + `js_parse_test.cpp` (2.1k) -- js_parse.c; JsNode/JsNodeList/JsPos/JsComment/JsToken/JsParseOptions are one struct for C and C++ (C++ sees jsparse_cxx::SV string fields, the old enum classes and the old accessors node->left(); C uses jn_left(node)), so js_lsp/js_format read the tree directly; the shim's ParseResult copies only comments/tokens/errors. Differential vs HEAD (every node, field, position, comment, token, error, offset map and the acorn JSON; 6-11 option combinations per file incl. TS/TSX/d.ts/mts, recover off, ES3/5/2015, max_depth): 35.5k unique .js/.jsx/.ts/.tsx/.mjs/.cjs/.mts/.cts files from the whole disk + 3 mutants each (526k checks, -O2), the same + 1 mutant under ASan+UBSan, 2.2k test-file inputs x 20 mutants, 140 deep-nesting/number/BOM/surrogate cases: 0 differences; a planted bug is caught. HEAD terminated (uncaught SyntaxErr) on a TS parse with recovery off (what js_format uses) and a bad `///` directive; now recorded like any escaping error (program NULL), harness copy patched the same; js_parse_test/js_format_test/js_lsp_test unchanged and pass
- [x] `js_parse_ts_expression.cpp` (1.1k) -- see js_parse
- [x] `js_parse_ts_statement.cpp` (1.2k) -- see js_parse
- [x] `js_format_internal.h` (560, used by 7) -- C (JsfPrinter, jsf_<Prettier function>); the three C++ exceptions are flags: abort (budget / unsupported node: printing stops, the result is refused as before) and bailout (ArgExpansionBailout: every frame between the throw sites and printCallArguments returns at once)
- [ ] `js_lsp_internal.h` (259)
- [x] `js_format.{cpp,h}` + `js_format_test.cpp` (1.5k) -- js_format.c; C API js_format(JsFormatOptions, JsFormatResult), the shim keeps jsfmt::Options (the C struct) / Result / Format / SetDialectForPath for lua_env and the test. Differential vs HEAD's C++ formatter on HEAD's C++ parser (ok, error, error line, text byte for byte; the file's dialect plus 2-8 random option sets per input -- width 0..200, indent 0..8, tabs, semi, quotes, bracket spacing/same line, arrow parens, trailing commas, jsx/ts/dts flips, verify off, small max_depth): the 35.5k-file corpus + 1 mutant each and the test-file inputs x 5 mutants, 208k checks at -O2, then under ASan+UBSan: 0 differences; a planted bug is caught. HEAD divided by zero (SIGFPE) for indent 0 (alignment of indented template/comment text); a 0 tab width now counts as 1 there, harness copy patched the same. js_format_test unchanged and passes
- [x] `js_format_comments.cpp` (921) -- see js_format
- [x] `js_format_expr.cpp` (1.6k) -- see js_format
- [x] `js_format_jsx.cpp` (503) -- see js_format
- [x] `js_format_print.cpp` (1.3k) -- see js_format
- [x] `js_format_ts.cpp` (598) -- see js_format
- [x] `js_format_util.cpp` (1.5k) -- see js_format
- [ ] `js_lsp.{cpp,h}` + `js_lsp_test.cpp` (2.8k)
- [ ] `js_lsp_features.cpp` (2.6k)
- [ ] `js_lsp_scope.cpp` (2.1k)
- [ ] `js_lsp_server.cpp` (780)

## Stage 10. Editor core

31 units, 114.9k lines.


### Design for Stages 10-11 (editor and main)

(Measured 2026-12-08: of main.cpp's 74.8k lines, ~40k (3,685-43,750) are
`kBuiltin*` Lua chunks that are already valid C literals; the Editor class
body is 13.1k lines of which ~9.9k are comments; main.cpp makes 1,262
`g_editor.` calls over 590 distinct methods, lua_env.cpp ~660 distinct.)

The `Editor` class is not converted in one step. Its *state* moves into a C
base struct area by area, its *methods* into per-area `.c` files; the C++
class stays as a thin shim until its last C++ caller is gone.

- **`EditorState` as a C base.** `src/editor_state.h` (C) defines
  `typedef struct EditorState {...}`; `class Editor : public EditorState`.
  A member moved into the base **keeps its C++ name** (`buffers_`, `mode_`,
  `pdfs_`), so the C++ that still says `buffers_[id]` compiles unchanged
  (Stage 12 renames the underscores away). `struct Buffer : BufferCore`
  likewise. Members not yet converted stay in the derived part, which C
  never sees.
- **Field wrappers (pattern 2) generalised** in `base/cxx_fields.h`
  (`mep_cxx::`, lifted from sheet_doc.h's `sheet_cxx::`): StrField,
  StrListField, ListField<T>, IntMapField<T>/StrMapField<T>
  (unordered_map-shaped), OrderedIntMapField<T> (std::map order),
  OwnedPtrField<T> (unique_ptr-shaped), OptField<T>, MEP_FIELD /
  MEP_ENUM_FIELD. **Map values are boxed** (`IntMap` of `Session *`,
  `buffers_` as `ARRAY(Buffer *)`): callers keep `GetXMutable()` pointers
  across inserts, which std::unordered_map nodes allowed.
- **Bridge** for C calling not-yet-converted C++: `src/editor_bridge.h` (C)
  declares `editor_<area>_<verb>()`, defined in `editor_bridge.cpp` as
  forwarders to `static_cast<Editor *>(ed)->Method()` (generated by
  `tools/gen_editor_bridge.py`). Each unit moves the definitions it owns
  into its `.c`; the bridge is empty when Stage 10 ends.
- **Methods become forwarders** in the class (`void PdfNextPage() {
  editor_pdf_next_page(this); }`); callers unchanged.
- **Callbacks**: `std::function` members become `{fn, ctx, ctx_free}`
  closures (base/closure.h), with boxing shim overloads (job.h's precedent).
  Job callbacks capturing `this` become static functions with a heap ctx.
- **Per area**: session struct to pattern 2 -> maps into EditorState
  (boxed) -> methods into `editor_<area>.c` -> Lua bindings into
  `lua_bind_<area>.c` -> drawing into `ui_<area>.c`. Stage 11 units
  interleave with Stage 10: a pane's drawing converts once its area's state
  is C.
- **Verification**, in addition to section 3: `state.dump` extended per
  area is the oracle; `tools/editor_replay_diff.py` drives a HEAD build and
  the new build through the same RPC scenarios on Xvfb and diffs state.dump,
  buffer text, written files, session JSON and screenshots (pixel-identical);
  pure helpers get in-process differential harnesses as in Stages 2-8.
- **Hazards** (see the unit notes): the frame-level `catch (std::exception)`
  in UpdateDrawFrame (main.cpp:73253) masks 31 unguarded `std::sto*` and
  `.at()` sites -- each becomes a checked parse; session-map `erase` ran
  destructors (now explicit `_free` + remove; erase-while-iterating differs
  under swap-remove); `Editor g_editor;` constructs before main();
  iteration order that leaks into output (`std::map` members, and
  unordered_map order in session JSON, decoration draw order, htmldocs id
  lists, whichkey groups) -- sort where HEAD's order was unspecified and
  record it; 27 unstable `std::sort` comparators made total; references
  into containers held across mutation (DrawPane's `const Buffer &`,
  `mepml_memo_entry_`, `DomNode *`); never put a struct with `std::`
  members inline in a C ARRAY/IntMap (SSO strings cannot be memcpy'd);
  StrField's implicit `std::string` conversion would copy every line every
  frame at the 121 `const std::string &x = ...lines[r]` sites.

### `editor` -- prep, still C++ (no behaviour change)

- [ ] `base/cxx_fields.h` + base_cxx_test additions (~700) -- sheet_cxx field types lifted to `mep_cxx::` (aliases kept) plus IntMapField/StrMapField (boxed)/OrderedIntMapField/OwnedPtrField/OptField/MEP_FIELD; sheet_doc.h, sheet_view.h, office_doc.h re-pointed, tests unchanged
- [ ] split `editor.h` (pure moves) -- pre-Editor types into `editor_types.h` (value types, Buffer, Pane, SplitNode, Tab, Workspace, Project) and `editor_sessions.h` (the *Session types)
- [ ] split `editor.cpp` (pure moves, a few files per commit; shared file-static helpers into `editor_internal.h`) -- editor_theme, editor_org_cards, editor_org, editor_org_render, editor_view, editor_layout, editor_workspace, editor_term, editor_image, editor_imgedit, editor_model3d, editor_cad, editor_html, editor_pdf, editor_music, editor_youtube, editor_office, editor_sheet, editor_orgview, editor_normal, editor_insert, editor_visual, editor_cmdline, editor_overlay, editor_fold, editor_sidebar, editor_picker, editor_complete, editor_motion, editor_syntax, editor_git, editor_collab, editor_notify, editor_fileio, editor_notebook, editor_activity, editor_lua_api -- check: exported symbol set (`nm`) identical, tests, screenshot spot set
- [ ] `state.dump` extended (agent_rpc.cpp, purely additive `areas` parameter: mode, cursor, registers, marks, search, picker, completion, folds, every session's fields) -- the oracle for every unit below
- [ ] `tools/editor_replay_diff.py` + `tools/replay/*.json` scenarios
- [ ] `buffers_` boxed (`std::vector<std::unique_ptr<Buffer>>`, 233 `buffers_[` sites)
- [ ] closures -- `prompt_native_callback_`, `confirm_native_callback_`, `html_measure_` to `{fn, ctx, ctx_free}`; std::function boxing overloads kept
- [ ] `folds.h` `Fold` from pattern 1 to pattern 2

### `editor` -- the state spine

- [ ] `editor_state.{h,c}` + `editor_bridge.{h,cpp}` + `tools/gen_editor_bridge.py` (~1.2k) -- `class Editor : public EditorState`; the ~120 scalar members into the base; editor_init/editor_free; layout static_asserts. Replay: every scenario, 0 diffs
- [ ] core value types to pattern 2 (~1k) -- CursorPos, JumpEntry, Register, PickerHlSpan, OrgCardColor/Look, ThemeColor, DiskStamp, Decoration, PaneRect, Palette, RgbaColor, Model3D*Params/*Update, every enum
- [ ] `editor_layout_state.c` (~1.5k) -- Pane, SplitNode (`ARRAY(SplitNode *)`), Tab (`OwnedPtrField<SplitNode>`), Workspace, Project + split/ComputeRects/neighbours; `projects_`, `float_node_` into EditorState. Saved layout JSON byte-identical; tab_buffer_move_live_check
- [ ] `BufferCore` (~1.5k) -- lines (StrList), filename, flags, disk stamp, undo/redo, marks, decorations (boxed), folds; `buffers_` as `ARRAY(Buffer *)`; the 46 `const std::vector<std::string> &` sites call C helpers on `lines.c()`, the 121 `const std::string &` line bindings become `auto &`/StrView. editor_{fold,reload,text_object,block_settings} tests unchanged; utf8_motion/fold live checks; mep-bench within noise

### `editor` -- leaf areas (their models are already C; any order)

Each: the session struct to pattern 2, its maps into EditorState (boxed), its methods into the named `.c`, class methods as forwarders, its Lua bindings into `lua_bind_<area>.c`.

- [ ] `editor_theme.c` (1.3k) -- differential: every built-in theme x every highlight group used in src/ + 100k random names; screenshots per theme
- [ ] `editor_notify.c` (0.4k: notifications, toasts, status)
- [ ] `editor_term.c` (1.0k incl. key encoding) -- TerminalSession holds `Vt *`, freed explicitly; `:terminal` screenshot; run_timer_live_check
- [ ] `editor_image.c` (0.6k) + `editor_imgedit.c` (0.8k) -- ImageSession owns `ImageDoc *`; replay draw/fill/select/move; saved PNG bytes identical
- [ ] `editor_media.c` (music 0.2k, video, inline video 0.2k) -- ALSA thread teardown explicit
- [ ] `editor_youtube.c` (1.9k, 2 units if needed) -- local .mp4 + recorded search JSON; teardown under ASan
- [ ] `editor_sheet.c` (1.5k) -- sheet_live_check; replay edit/sort/filter
- [ ] `editor_exec.c` (0.7k, was editor_exec.cpp) -- exec_apps_ as OrderedIntMapField; :exec / :Browser live checks
- [ ] `editor_mail.c` (3.4k, 2 units; mail_ui.h with it) -- worker tasks' shared_ptr results become refcounted ctx structs
- [ ] `editor_sidebar.c` (1.0k), `editor_picker.c` (1.4k incl. editor_file_preview), `editor_complete.c` (1.5k incl. snippets), `editor_overlay.c` (1.8k incl. org settings popup) -- picker sort tie-breaks checked; symbol_picker_live_check
- [ ] `editor_workspace.c` (2.7k, 2 units) -- session JSON byte-identical (saved_folds_ order)
- [ ] `editor_git.c` + `editor_collab.c` + `editor_activity.c` (1.0k)
- [ ] `editor_fold.c` + `editor_syntax.c` (1.8k) -- editor_fold_test unchanged
- [ ] `editor_motion.c` (2.2k) -- search, motions, text objects, jumplist, operators, undo; differential over random key strings in Normal/Visual
- [ ] `editor_insert.c` + `editor_visual.c` + `editor_cmdline.c` (2.5k)

### `editor` -- areas gated on other stages

- [ ] (after office_doc's paragraph/table/doc go pattern 2) `editor_office.c` (1.1k)
- [ ] (after pres_doc's value types go pattern 2) `editor_pres.c` (0.84k, was editor_pres.cpp)
- [ ] (after notebook_doc's model goes pattern 2) `editor_notebook.c` (1.3k) -- rmd_live_check; notebook screenshots
- [ ] (after org) `editor_orgview.c` (1.0k), `editor_org.c` (2.4k), `editor_org_render.c` (2.4k; Buffer's org caches into BufferCore), `editor_org_cards.c` (0.8k)
- [ ] (after Stage 8 mepml) `editor_mepml.c` in 2 units (~3k scan/caches/render state -- memo raw pointers become indices, std::async parse a JobTask; ~2.7k runs/presentation/terminal/gui) -- mepml live checks; screenshots
- [ ] (after pdf_doc, pdf_text) `editor_pdf.c` (1.5k) -- shared_ptr state refcounted, std::future render a JobTask, sel_quads_pages ordered; editor_reload_test
- [ ] (after Stage 9 html_doc + js_engine) `editor_html.c` (1.1k)
- [ ] `model3d_doc` + `model3d_blend_import` (moved here from Stage 8) -- Scene/MeshData/Object3D as pattern 2
- [ ] `editor_model3d.c` (1.55k, after model3d_doc)
- [ ] (after Stage 6 cad_*, Stage 7 view_scene) `editor_cad.c` (1.2k: part pane, sketcher, viewer)

### `editor` -- the dispatchers and the end of the class

- [ ] `editor_normal.c` (2.3k) -- mod1 + normal mode; after motion/insert/visual
- [ ] `editor_view.c` (1.8k) -- HandleInput dispatch, pane slots, scroll, wheel, ShutdownMedia, Tick functions
- [ ] Buffer fully C (`struct Buffer : BufferCore {}` becomes a typedef); `editor_bridge.cpp` empty and deleted
- [ ] `editor.h` only the shim; `editor_block_settings_test.cpp` (136), `editor_fold_test.cpp` (1.3k), `editor_reload_test.cpp` (545), `editor_text_object_test.cpp` (326) become C

### `lua` (bindings follow their areas)

- [ ] `lua_lsp_vocab.{cpp,h}` (1.7k)
- [ ] `lua_parse.{cpp,h}` (2.0k)
- [x] `lua_format_walk.h` (285) -- C: one lf_walk(kind, node, ...) for the templates, plus lf_first_tok/lf_last_tok and their path-copying _mut forms (in lua_format_cst.c); see lua_format
- [ ] `lua_lsp_meta.{cpp,h}` (1.1k)
- [x] `lua_format_cst.{cpp,h}` (1.4k) -- lua_format_cst.c; immutable arena-held nodes shared between trees (a C++ deep copy is a shallow copy plus a copied path to the edited token), parse errors longjmp; see lua_format
- [x] `lua_format_internal.h` (463) -- C header; templates over node types became functions taking an LfNodeKind; see lua_format
- [x] `lua_format.{cpp,h}` + `lua_format_test.cpp` (1.5k) -- lua_format.c in mep_c, C API lua_format(StrView, const LuaFormatOptions *, LuaFormatResult *); luafmt::Options is the C struct (MEP_DEFAULT), luafmt::Format a shim. Diffed vs HEAD (ok/text/error/line, byte for byte) under ASan+UBSan and at -O2: 15,243 system .lua files x 10 option sets + idempotence + 2 reflows, 6 mutants each (trivia/token insertion, deletion, byte noise, reflow), 111 embedded chunks (src/embed + 82 kBuiltin*) x the 200-combination option matrix and 20 mutants each, 137 pathological nesting/edge files x 200 combinations, 20k random programs: ~640k comparisons, 0 differences; a planted off-by-one gave 333. Work budget exhaustion longjmps out as the C++ threw. Peak memory on a 1.8 MB table file matches HEAD (1.9 GB) by freeing the trees before the self-check. mep-lua-format-test unchanged and passing
- [x] `lua_format_expr.cpp` (1.0k) -- lua_format_expr.c; see lua_format
- [ ] `lua_lsp.{cpp,h}` + `lua_lsp_test.cpp` (3.4k)
- [ ] `lua_lsp_server.cpp` (581)
- [ ] prep (C++, pure moves): lua_env.cpp splits into the LuaEnv core (~0.6k) and `lua_bind_<area>.cpp` files mirroring the editor areas, each a `luaL_Reg` array registered in kMepFuncs's original order
- [ ] `lua_env.{c,h}` core -- before the editor area units (every area calls CallRef*/UnrefFunction); C++ `LuaEnv` shim class
- [ ] `lua_bind_<area>.c` -- one per area, with or right after the area (~13k code lines in all); rule: every luaL_check*/luaL_error before any allocation (a longjmp leaks a Str)
- [ ] `lua_frame_hook_bench.cpp` (125, test/bench)

### `agent` / `mcp`

- [x] `mcp_bridge.cpp` (1.3k) -- mcp_bridge.c, the C executable mep-mcp (raw-string schemas now escaped literals; errors as bool + Str *err). HEAD and C binaries on 7000 identical stdin sessions (random/malformed MCP lines) against a fake agent socket replaying seeded canned, erroneous, split, oversized and malformed replies, plus socket discovery (env, 0/1/many .sock, no HOME, long path): stdout, stderr, exit code and every request byte identical, ~800 MB compared (ASan+UBSan); mep-mcp-live-test passes. HEAD's int cast of a reply's out-of-range id/error code (UB) now gives INT_MIN, the x86 result
- [ ] `mcp_live_test.cpp` (456, test/bench)
- [x] `agent_ui_input.{cpp,h}` (230) + `agent_ui_input_macos.mm` (94) -- agent_ui_input.c (in the mep target, beside main.cpp) + agent_ui_input_macos.m (Objective-C, untested: no macOS here). Every X call of HEAD and C recorded against a mock Xlib/XTest: 42.8k comparisons (all key names, TypeChar of every byte, mouse/scroll extremes), identical; fold_live_check passes. HEAD's window-origin + x signed overflow and abs(INT_MIN) now wrap / give the x86 result
- [ ] `agent_rpc` transport + registry (~1.5k) -- after the state spine; UiMethodHandler a closure
- [ ] `agent_rpc` editor methods (~2.3k) -- after buffer/pane/project/cad/model3d areas; agent_rpc_test unchanged
- [ ] `agent_rpc_test_harness.h` (189, test/bench)

## Stage 11. The frame loop

12 units, 77.4k lines.


### `main` -- prep, still C++

- [ ] `builtin_lua.{c,h}` (~40k: main.cpp 3,685-43,750) -- every `kBuiltin*` chunk, `kKeybindingsText`, `kDefaultMod1Bindings`, `kAboutText`, `kBuiltinSettings` moved verbatim (already valid C17); a harness hashing every chunk identical to HEAD
- [ ] split main.cpp into `ui_*.cpp` (pure moves) + `ui_state.h` (the 178 `g_*` globals) -- ui_text, ui_click, ui_menus, ui_overlays, ui_popups, ui_sidebars, ui_textures, ui_terminal, ui_media, ui_math, ui_html, ui_orgview, ui_cad, ui_imgedit, ui_model3d, ui_pres, ui_office, ui_sheet, ui_pdf, ui_pane, ui_layout, ui_input; main.cpp keeps UpdateDrawFrame, persistence, automation, headless runners, main
- [ ] DrawPane decomposed (C++, 9.0k, pixel-verified) -- DrawPaneHeader, DrawPdfContent, DrawOfficeContent, DrawSheetContent, DrawHtmlInline, and DrawTextPane split into TextPaneLayout / CollectOrgOverlays / DrawTextRows / DrawTextPostPasses; `[&]` lambdas become static functions over a `TextPaneCtx`; screenshot corpus vs HEAD, 0 pixels
- [ ] UI closures -- ClickRegion::action (151 registrations), g_ui_input_queue, menu actions become `UiAction {fn, ctx}` with ctx in a per-frame Arena; the `std::stof` try/catch sites become checked parses
- [ ] `ui_state.h` to C -- the globals get C types; C++ keeps the old names through reference aliases

### `main` -- conversion (each after the editor area it draws)

- [ ] `ui_text.c` (1.2k; after editor_theme) -- ResolveHlGroup is a hot path: frame time vs HEAD
- [ ] `ui_click.c` + `ui_menus.c` (0.9k)
- [ ] `ui_math.c` (1.2k; can go early) -- differential layout boxes over the math_tex corpus
- [ ] `ui_textures.c` (0.75k) -- eviction order as HEAD's
- [ ] `ui_terminal.c` (0.2k; after editor_term)
- [ ] `ui_imgedit.c` (0.95k; after editor_imgedit)
- [ ] `ui_media.c` (1.5k; after editor_media/editor_youtube)
- [ ] `ui_sheet.c` (1.0k; after editor_sheet)
- [ ] `ui_office.c` (1.8k; after editor_office)
- [ ] `ui_pres.c` (0.9k; after editor_pres)
- [ ] `ui_orgview.c` (1.5k; after editor_orgview)
- [ ] `ui_overlays.c` (1.3k), `ui_popups.c` (1.6k), `ui_sidebars.c` (0.6k) -- after overlay/picker/complete/sidebar
- [ ] `ui_pdf.c` (0.6k; after editor_pdf)
- [ ] `ui_html.c` (2 units: layout engine 2.5k, paint + omnibar 0.9k; after editor_html)
- [ ] `ui_cad.c` (0.85k; after editor_cad), `ui_model3d.c` (2.15k; after editor_model3d)
- [ ] `ui_pane_header.c` (0.7k)
- [ ] `ui_text_pane*.c` (5.4k in 3 units; after editor_org_render and editor_mepml)
- [ ] `ui_layout.c` (2.0k) + `ui_input.c` (1.9k)
- [ ] `main.c` (1.8k) -- frame loop, automation methods, headless runners; `editor_init` called explicitly; the frame-level exception catch goes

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
- [x] `tools/web2cpp` renamed and emitting C (done as part of `tex/gen` in Stage 8; tick here when the old emitter is gone) -- tools/web2c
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
