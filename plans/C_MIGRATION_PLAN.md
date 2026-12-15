# C migration: mep in C, one unit at a time

Goal: every source file mep owns is C. `project(mep LANGUAGES C)`, no
libstdc++/libc++ in the link, no C++ compiler in the toolchain. Convert
in dependency order and verify in batches of about ten checklist items.
Use the unoptimized native build for routine migration checks.

## Pure-C sprint handoff (2026-12-15)

The [pure-C sprint](PURE_C_SPRINT_PLAN.md) replaced the C++ editor core
and frame loop in both modes. The default TinyCC build links
`build/c-dev/mep` without a C++ compiler or runtime. The Stage 10 and 11
notes below record the earlier incremental approach. Use `src/pure_c/`
for current editor work. The remaining migration includes the following.

- [ ] Restore the mail and standalone HTML/web panes in C. Embedded HTML
      in MEPML is already available.
- [ ] Finish Stage 5, including the Rust, Crystal, C#, Scheme, Bash and
      SQL formatters. Replace the Clojure server adapter as its C port lands.
- [ ] Port the remaining C++ tests, including the four disabled editor
      tests listed in the sprint restore list, then retire the C++ toolchain.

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
are rewritten, plus their tests. The dependency order keeps the editor
usable at each verified checkpoint, with a mixed C/C++ build in between.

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
5. Review ownership, call sites, and build registration as you go. Keep
   edited items at `[~]` until a batch check covers them. Keep changes
   grouped by unit so failures can be traced to a small diff.

### Batch verification

This cadence governs routine work throughout the plan. Earlier checklist
notes document the evidence gathered for those units. Apply the stage's
broader verification requirements at its integration checkpoint.

- Use the incremental Debug tree at `build/native-dev` for routine
  migration work. Inspect one generated compile command per language
  with `ninja -C build/native-dev -t commands <target>`. Check that the
  last optimization flag is `-O0` for C and C++ (or `/Od` with MSVC).
  Recheck when the toolchain or build flags change.
  On Linux, configure it once in the project dev shell
  with the command below. On macOS, use the configuration command printed
  by `just --dry-run build-native-dev` to pick up the Homebrew LLVM flags
  and add the same Debug flag overrides. With MSVC, use Debug's `/Od`
  settings. Check the actual compile command when using a custom toolchain.

  ```sh
  cmake -S . -B build/native-dev -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_FLAGS_DEBUG="-g -O0" -DCMAKE_CXX_FLAGS_DEBUG="-g -O0"
  ```

  In the Nix dev shell, glibc's fortify flags fail under `-O0` with
  `-Werror`. Also append `-Wno-error=format-nonliteral` to both Debug
  flag overrides there. This keeps the format diagnostic visible while
  allowing the existing `vsnprintf` wrapper to compile with unfortified
  headers. For the Debug configure and build commands, run the following
  in a subshell to drop `fortify` and `fortify3` from the compiler wrapper:

  ```sh
  export NIX_HARDENING_ENABLE="$(printf '%s\n' "${NIX_HARDENING_ENABLE:-}" |
    awk '{ for (i = 1; i <= NF; i++) if ($i != "fortify" && $i != "fortify3") printf "%s ", $i }')"
  ```

- Queue about ten checklist items per build and test pass. Group ports
  that share callers, generated inputs, or tests. For large items, group
  related storage, traversal, and caller changes around a public behavior
  and fill the batch with other ready items where practical. Check earlier
  when a shared interface blocks further work or at a subsystem integration
  checkpoint. Carry the batch across pauses and progress updates.
- Keep one pending batch record with the items, remaining cutovers,
  affected targets, and test filter. Review ownership, callers, and build
  registration during edits. Apply repeatable table, wrapper, and fixture
  conversions together. Cut over callers and remove obsolete adapters in
  the same batch where the dependency order permits.
- Progress updates and session handoffs do not trigger builds. Resume from
  the pending batch record and the working diff. For a large item already
  covered by a passing baseline, queue the remaining connected changes
  before rerunning its suite. Report queued work separately and keep the
  completed count unchanged until verification passes.
- Build the affected existing test targets and changed executable entry
  points in one invocation. Reuse the configured tree, dev shell, and
  compiler cache. Ninja handles CMake regeneration and parallel scheduling.
  Limit build parallelism with `--parallel <jobs>` if memory is tight.
  Look up the CTest names once with `ctest --test-dir build/native-dev -N`
  and reuse the filter for subsequent batches in the subsystem.

  ```sh
  cmake --build build/native-dev --target <targets>
  ctest --test-dir build/native-dev -j 4 -R '<tests>' --output-on-failure
  ```

- Run each affected suite once per batch. Use a test executable directly
  when CTest does not register it. Add a focused check for a specific
  coverage gap. For example, replay an existing fixture through an uncovered
  public path or compare against a saved baseline where parity is required.
  Defer routine strict-header sweeps, sanitizers, protocol probes, and broad
  parity comparisons to integration checkpoints. If a check fails, rebuild
  the smallest affected target and rerun that check. Reuse passing results
  for paths that subsequent fixes leave untouched.
- Keep implementation details in source files where possible. Group
  unavoidable public header edits so downstream objects rebuild once.
  Keep build flags stable for cache reuse. If a batch is slow, time the
  build and tests separately and use
  `ninja -C build/native-dev -n -d explain <targets>` to identify rebuild
  fan-out. Avoid cleaning the tree or reconfiguring it between batches.
  Use one targeted search to find callers and build registrations for
  related files. Collect the batch's CMake source-list changes before
  invoking Ninja so it regenerates the build graph once.
  Build targets that share objects together. For example, the
  mepml converter CLI, conversion tests, accessibility tests, and benchmark
  share converter objects. If multiple affected targets instead compile the
  same sources with compatible settings, consider reusing a library or
  object target when the duplication is a measured bottleneck.
- Run `just test` at major stage boundaries and at the final migration
  checkpoint. That recipe builds the optimized native tree. Run
  `just build-web` at major stage boundaries affecting WebAssembly and
  again at the final checkpoint. Check platform-specific changes when
  their affected code is integrated.
- Mark verified items `[x]` after the batch passes. Report progress as
  completed items over total items and call out items awaiting their
  batch check. Nested notes and subtasks are part of their parent item.

  ```sh
  awk '/^- \[[x~ ]\]/ { total++; if (substr($0, 4, 1) == "x") done++ }
       END { printf "%d/%d\n", done, total }' plans/C_MIGRATION_PLAN.md
  ```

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

The 2026-12-10 native and web builds passed. The test recipe reached the
same nine help problems after the C-header gate passed. Running the unit loop directly gave 154 passing
targets and four failures: web ladder (local HTTP server startup), OCaml
LSP (unexpected unbound-value diagnostic), Tree-sitter (D capture), and
Git (repository-status timing). The collaboration session test was
skipped because it requires a WebSocket URL.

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

### `uint128`

- [x] `uint128.{c,h}` -- portable C17 digit accumulation, range limits, and
  division. The existing Crystal and Rust callers use the C API directly.
  Native and web builds, focused language tests, and 20,000 differential
  arithmetic cases passed.

### `line` (82 lines)

- [x] `line_edit.h` (82)

### `text` (945 lines)

- [x] `text_diff.{cpp,cppm}` + `text_diff_test.cpp` (397)
- [x] `text_quality.h` + `text_quality_test.cpp` (246)
- [x] `text_buffer_bench.cpp` (132, test/bench). The native C benchmark uses a flat array of owned C strings and retains the seeded edit stream. All 13 scenario records matched the previous executable at `-O0` for binary, ID, scenario, workload count, and repetitions. Timings now reflect the C representation.
- [x] `text_crdt_bench.cpp` (170, test/bench). The native C benchmark calls the CRDT directly and retains the seeded edit stream, convergence check, and snapshot round trip. All 17 scenario records matched the previous executable at `-O0` for binary, ID, scenario, workload count, and repetitions. Timings now reflect the native API.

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
- [x] `web_ladder_test.cpp` (302, test/bench). The driver exercises the native URL, HTTP client and loopback server, DOM, and JavaScript runtime APIs. The networking assertions, all 12 browser ladder levels, and script evaluation passed at `-O0`. The executable links without a C++ runtime.

### `fold` (595 lines)

- [x] `fold_test.cpp` (595, test/bench). The regression suite now exercises C fold normalization, shifts, anchor lookup, replacement, and line edit arithmetic directly. It passed at `-O0` and links without a C++ runtime.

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
- [x] `jpeg_encoder_test.c` (test/bench) -- the C target passed all
  round-trip checks and wrote both optional sample JPEGs.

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
- [x] `job_win_test.cpp` (267, test/bench) → `job_win_test.c` and
  `job_win_test_child.c`. Both Windows fixture roles build as C. The
  `-O0` Windows cross-build passed the pipe and live C LSP checks under
  Wine. The original and C drivers had the same two Wine failures
  (resize and PowerShell); native Windows coverage for those assertions
  remains at the platform checkpoint.
- [x] `tcp_client.{cpp,h}` (400)

### `http` (633 lines)

- [x] `http_server.{cpp,h}` (304) -- responses byte-identical to HEAD on 27 raw requests incl. traversal attempts (base gained fs_weakly_canonical)
- [x] `http_client.{cpp,h}` (329) -- one fix: an https:// reply kept its url (HEAD returned it empty, so relative links on an https page resolved against nothing); a chunk size past the end no longer wraps

### `collab` (2.5k lines)

- [x] `collab_websocket.{cpp,h}` (531) -- still compiled per target (not mep_c) since it needs OpenSSL; checked end to end: mep-collab-session-test passes against the C relay
- [x] `collab_crdt.{cpp,h}` + `collab_crdt_test.cpp` (855) -- 256k differential comparisons vs HEAD (multi-replica, shuffled delivery, snapshot/restore, bad JSON); treap priorities now splitmix64 seeded from the actor (only the tree's shape depends on them)
- [x] `collab_relay.cpp` (341) -- mep-collabd is a C program now. The collaboration integration test starts a loopback relay on an OS-assigned port and creates an isolated capability URL. Five consecutive session runs passed.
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
- [x] `workspace_test.cpp` (424, test/bench). Worktree parsing, workspace path derivation, V1 session round-trip, split and tab validation, and geometry and zoom persistence now exercise native C APIs. The Debug suite passed at `-O0` and the executable links without a C++ runtime.

### `git` (12.0k lines)

- [x] `git/git.h` + `git/git_test.cpp` (1.5k, used by 14) -- ~790k differential checks vs HEAD over 23 repos (merges, renames, packs, worktree, submodule, index v3/v4, bare...); mep-git-test 575/575
- [x] `git/sha1.{cpp,h}` (131)
- [x] `git/util.{cpp,h}` (609, used by 11)
- [x] `git/config.cpp` (421)
- [x] `git/diff.cpp` (1.5k). Inexact rename detection now reuses each side’s span counts without changing similarity scores or tie order. All 575 Git checks passed, including the checkout benchmark, with warm status at 0.375 s.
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
- [x] `mail_ui.h` (122) → C-compatible alias of the native mail pane record. C allocates and frees sessions, cancels their jobs, and clears their temporary images. The header compiled alone as strict C17, and the Debug mail suite and live lifecycle checks passed.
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

- [x] `apl_lex.{cpp,h}` (337) → `apl_lex.c` in `mep_c`, with borrowed token text
- [x] `apl_lsp_vocab.{cpp,h}` (629) → `apl_lsp_vocab.c` in `mep_c`, with static tables and C lookup and Markdown APIs
- [x] `apl_format.{cpp,h}` + `apl_format_test.cpp` (549) → `apl_format.c` in `mep_c` and `apl_format_test.c`
- [x] `apl_lsp.{cpp,h}` + `apl_lsp_test.cpp` (2.4k) → C document analysis and queries in `mep_c`, with `apl_lsp_test.c` driving the C API directly.
- [x] `apl_lsp_index.{cpp,h}` (230) → `apl_lsp_index.c` in `mep_c`
- [x] `apl_lsp_server.cpp` (710) → `apl_lsp_main.c`, `apl_lsp_cli.c`, and `apl_lsp_server.c`. The executable links without a C++ runtime.

The lexer, vocabulary, formatter, and index now expose their C APIs directly.
The unchanged suites initially passed 81 formatter and 179
language-server checks on native and WebAssembly builds. A differential probe
matched the old lexer on 30,000 generated lines, and the vocabulary probe
matched the documentation, command and control-word entries, and key mappings.
The C analyzer owns source lines, tokens, definitions, diagnostics and folds.
The analyzer suite retains all 195 checks and passes natively, in WebAssembly,
and with AddressSanitizer and UndefinedBehaviorSanitizer. Its native executable
links without a C++ runtime. The native server also links without a C++
runtime, and its C++ adapter has been removed. Live JSON-RPC comparisons
covered document lifecycle, diagnostics, every request handler, and URI
aliases. The CLI and fragmented stdio frame checks also passed.

The C formatter consumes the C lexer directly. The formatter suite first
passed unchanged through the C++ wrapper, then passed all 81 checks as C on
native, WebAssembly, and with AddressSanitizer and UndefinedBehaviorSanitizer.
A 20,000-input comparison matched the C++ formatter's output and diagnostics.
The native executable exercised `mep.format_apl` and the APL language server
returned the expected edit for a live formatting request.
The C workspace index owns file discovery, open-document overrides, and cache
invalidation. Its callbacks bridge to the current C++ analyzer. Live LSP
requests covered disk discovery, open and close, save refresh, ignored
directories, and `MEP_APL_PATH`. A C probe checked document lifetime and cache
behavior under AddressSanitizer and UndefinedBehaviorSanitizer and in
WebAssembly.

### `bash` (8.9k lines)

- [~] `bash_parse.{cpp,h}` (2.5k). Arithmetic identifier and assignment scanning now runs in `bash_parse_arith.c`. Under ASan and UBSan, 8,000 generated scripts matched the previous parser, including 20,080 reference names, ranges, and assignment flags. The same corpus matched in an exception-enabled WebAssembly build. Native Bash LSP and formatter tests passed, and 600 arithmetic-focused wire sessions matched byte for byte. The full native `just test` and `just build-web` gates passed. Line-continuation normalization, shell operator and keyword classification, conditional operators, and arithmetic-versus-subshell lookahead now run in `bash_parse_lex.c`. The previous implementation matched on 20,000 generated scripts under ASan and UBSan and again in a same-platform WebAssembly comparison. The Bash LSP and formatter suites passed, and 1,000 lexical wire sessions matched. The native editor received the syntax diagnostic for an unexpected shell token, and `just test` and `just build-web` passed. The C lexer now also handles plain-word lookahead and continuation removal, assignment and array assignment lookahead, and closing backquote scans. Single-quote boundary lookup uses the C string-view search. On native under ASan and UBSan and on WebAssembly, 36,000 scripts matched the previous implementation. Another 1,000 Bash server sessions matched byte for byte. The native editor received the expected Bash diagnostic, both focused Bash suites passed, and `just test` and `just build-web` passed. Here-document delimiter decoding and extent detection, and literal word escape removal, now run in `bash_parse_quote.c`. The previous parser matched on 52,000 scripts under ASan and UBSan and in WebAssembly, including delimiter text, quoting, body ranges, expansions, and diagnostics. The Bash LSP and formatter suites passed, 1,200 quote-focused wire sessions matched, and the live editor received the unterminated here-document warning. The full native `just test` and `just build-web` gates passed. Redirection lookahead and the word scanner now run in C as well. The scanner handles mode-specific boundaries, continuation and escape advancement, and recognition of quotes, expansions, and globs. On native under ASan and UBSan and on WebAssembly, 71,000 scripts matched the previous parser, including word parts and their ranges. Both Bash suites passed, 1,400 wire sessions matched, and the live editor received a Bash syntax diagnostic. The full native `just test` and `just build-web` gates passed. The parser now uses the C source map for line and byte-column lookup, offset recovery, and range construction. Bash range containment and touch tests also run in C. One million position cases passed under ASan and UBSan. The previous parser matched on 71,000 scripts on both native and WebAssembly, 1,000 wire sessions matched, and both native Bash suites and a live editor diagnostic passed. The full native `just test` and `just build-web` gates passed. Open compound-command tracking, nesting limits, recovery-line selection, and unexpected-token and EOF diagnostic rendering now run in C. Native ASan and UBSan and WebAssembly comparisons matched 87,008 scripts plus 12 deep-nesting cases, including recovery after the depth limit. The Bash suites, 1,200 wire comparisons, the live editor diagnostic, the full native `just test`, and `just build-web` passed. Bash parameter name scanning, length and indirect prefixes, and longest-first operator recognition now run in C. Native ASan and UBSan and WebAssembly runs matched 105,008 scripts, including parameter names and argument ranges. Both focused Bash suites, 1,500 wire comparisons, and a live editor diagnostic passed. The full native `just test` and `just build-web` gates passed. Arithmetic delimiter handling, depth tracking, and dispatch to quote and expansion readers now run in C. Native ASan and UBSan and WebAssembly matched 125,008 scripts, including 20,000 new arithmetic cases. Both Bash suites passed, 1,500 wire sessions matched, and the live editor received the arithmetic-expression diagnostic. The full native `just test` and `just build-web` gates passed. Redirection descriptor and operator consumption now runs in C, including descriptor ranges across line continuations and the cursor position before the target. Native ASan and UBSan and WebAssembly comparisons matched 87,640 scripts, including 8,640 redirection combinations. Both native Bash suites passed, and the live editor received the here-document diagnostic. The full native `just test` and `just build-web` gates passed. C recognizes list stop words and delimiters, classifies command separators, scans pipeline prefixes and their options, and chooses pipeline and and-or operators across line continuations. The AST adapter still owns node construction and exception propagation. The `-O0` Bash LSP suite and all 68 formatter checks passed. Eight live LSP documents yielded 24 byte-identical replies against the previous executable, covering compound boundaries, prefixed pipelines, and malformed input. C also identifies command forms, distinguishes arithmetic commands from subshells, validates function and named coprocess bodies, and classifies conditional operators, delimiters, and right-hand word modes. The `-O0` Bash LSP suite and 68 formatter checks passed again. Seventeen documents produced 51 byte-identical diagnostics, hover, completion, and formatting responses against the previous executable. Recursive AST construction and parser error propagation remain in C++.
- [~] `bash_format.{cpp,h}` + `bash_format_test.cpp` (2.1k). C owns source line splitting and offsets, arithmetic tokenization and spacing, arithmetic signatures, backquote unescaping, and final output joining and comment alignment. C also owns printer output buffers, indentation state, blank gaps, queued here-documents and their tab handling, and rollback of failed inline output trials. C also chooses indentation from observed whitespace, counts case-pattern indentation, checks input whitespace, and compares statement signatures and comments for formatting safety. The public C formatter driver validates input, selects parse errors, coordinates rendering and reparsing, and returns the original text on unsafe rewrites. Existing editor and LSP callers use it through the C++ compatibility wrapper. C drives `if`/`elif`/`else` and loop layout, including inline eligibility, keyword and body sequencing, and arithmetic loop headers. C also drives case pattern and body layout and simple-command element order, keeping redirection order and continuation indentation. C assembles source spans around nested word signatures and normalizes here-document signatures. C++ still supplies the AST traversal and renders child nodes. The formatter test harness now runs in C against the public C entry point. All 68 fixtures passed and four corpus CLI comparisons matched output and exit status. The `-O0` LSP suite and 68 formatter checks passed. The shared replay matched 239 wire replies byte for byte, including compound bodies, arithmetic loops, UTF-8 comment alignment, and unchanged here-document text.
  The signature batch moved statement lists, pipelines, assignments, command traversal order, and substitution framing into C. The formatter passed all 68 checks and the Bash LSP CTest passed in the incremental `-O0` build. The AST adapter still supplies command children, word spans, and recursive parses for backquotes.
  The layout batch moved indentation inference and operator-chain continuation layout into C. All 68 formatter checks and the Bash LSP CTest passed in the batched `-O0` build.
  C now lays out statement lists, conditional expressions, function headers, and redirects on compound commands. All 68 formatter checks and the Bash LSP CTest passed in the batched `-O0` build.
- [x] `bash_lsp_index.{cpp,h}` (774). C scans quoted variable references and literal `let` expressions, identifies plain literals and option letters, and recognizes known shell variables. C also interprets declaration options, identifies `read` and `mapfile` operands, and extracts POSIX mode and errexit from shebangs. C also owns the function-local name and variable-property tables, resolves local scope membership, and merges property flags. Outline, hover, and diagnostics use the C lookup. C now owns occurrence and function storage, filters associative-key reads and undefined calls, resolves scopes, sorts in source order, and selects the innermost occurrence at a position. C now records parameter expansions, arithmetic references, guarded name operands, quoted references, and indirect names. C also stores associative names and subscript ranges and classifies builtins and errexit flags. C also drives simple-command collection, including assignment prefixes, declarations, and builtin operand selection. The C++ adapter exposes AST word and assignment views. C collects compound commands, named descriptors, and guarded test operands, and walks conditional contexts to mark function definitions. The C++ adapter supplies the parser AST views and forwards its events. The `-O0` Bash LSP suite passed, and 28 replay documents yielded 168 byte-identical replies, including outline, definitions, references, conditional functions, nested locals, arrays, and name references.
- [ ] `bash_lsp.{cpp,h}` + `bash_lsp_test.cpp` (1.1k, used by 5)
- [ ] `bash_lsp_completion.cpp` (656)
- [ ] `bash_lsp_diagnostics.cpp` (633)
- [x] `bash_lsp_server.cpp` (621) → native `bash_lsp_server.c` owns the stdio loop, request routing, capabilities, full-text document sync, diagnostic publication, and lint CLI. The C++ adapter projects the existing analysis results into JSON while the analysis API is still C++. The `-O0` LSP suite passed. The wire replay yielded 173 byte-identical replies, including document updates and close, rename and unknown-method errors, and completion resolution. Seven CLI comparisons matched output and exit status.
- [x] `bash_lsp_vocab.cpp` (515) → `bash_lsp_vocab.{c,h}` in `mep_c`. Static tables and name lookup run in C, with inline vector adapters for the C++ callers. Under ASan and UBSan, all 286 vocabulary entries and 98 builtin options matched. The native suite passed 217 checks, 480 wire replies matched, and the native editor started the Bash server. The WebAssembly suite passed the same 217 checks in an exception-enabled build. Both the old and new default WebAssembly test executables abort in the C++ parser because exception catching is disabled. The full native `just test` and `just build-web` gates passed.

### `c` (37.0k lines)

- [x] `c_ast.{cpp,h}` (4.1k) → C front end and syntax parser in `mep_c` with a C++ compatibility projection. Numeric literal validation and diagnostic messages now run in `c_ast_number.c` in `mep_c`. The C++ front end still supplies tokens and source ranges. Native and WebAssembly C LSP suites passed, and 100,000 generated tokens matched the former validator under ASan and UBSan. Source splicing and physical byte positions now run in `c_ast_source.c`. The map stores one offset per physical line. Native and WebAssembly C LSP suites passed, 25,000 generated documents and 6,944,476 positions matched the former implementation under ASan and UBSan, and eight continued-line navigation and diagnostic sessions matched the previous server. Token scanning, reserved keyword and identifier classification, punctuator matching, comment extraction, and lexical diagnostics now run in `c_ast_lex.c`. The C++ token projection remains in the bridge. Native and WebAssembly LSP suites passed, and 18,000 generated documents matched the former lexer under ASan and UBSan, including all optional-output combinations. Directive classification, include targets, macro names, parameter lists, and replacement text now run in `c_ast_directive.c`. Native and WebAssembly C LSP suites passed, and a sanitizer-backed comparison matched every directive field across 18,000 generated documents. Conditional expression evaluation now runs in `c_ast_condition.c`, including tri-state logic, precedence, and bounded object-like macro substitution. Native and WebAssembly C LSP suites passed. A sanitizer-backed comparison matched 35,000 generated conditions, with separate checks for defined behavior at 64-bit arithmetic boundaries. Macro tracking, conditional arm selection, directive group links, and unmatched-group diagnostics now run in `c_ast_preprocessor.c`. The C table retains the latest preceding definition or undefinition during the source-order walk. Native and WebAssembly LSP suites passed, and 18,000 generated documents matched the former implementation's tokens, directive fields, activity flags, group links, and diagnostics under ASan and UBSan. Directive validation and per-line bracket depth now run in C as well. Native and WebAssembly C LSP suites passed, and 14,000 generated full parses matched the former ASTs, diagnostics, lexical records, and bracket depths under ASan and UBSan. Expression operator classification, cast operand checks, and string escape decoding now run in `c_ast_expression.c`. Type keywords and declaration qualifiers now use the C lexer tables. Native and WebAssembly C LSP suites passed, the 14,000-case sanitizer-backed full-parse comparison still matched, and 16 operator and escaped-literal wire sessions matched. Syntax tree node kinds, flags, positions, and scalar type attributes now share C declarations in `c_ast_fields.h`. The C implementation provides position ordering and the plain-void predicate. Native and WebAssembly C LSP suites passed, a standalone C caller passed under ASan and UBSan, and the 14,000-case full-parse comparison still matched. Syntax tree strings, declarator type strings, and child arrays now use C storage and recursive cleanup in `c_ast_node.{c,h}`. The C++ parser and language analysis access those allocations through the existing field adapters. Native and WebAssembly C LSP suites passed, a standalone C tree ownership check passed under ASan and UBSan, and 14,000 full-parse comparisons still matched. The normal parse entry point now runs source splicing, lexing, preprocessor selection, validation, and bracket-depth calculation through the C front end in `c_ast_frontend.{c,h}`. It owns the source, token and directive views, diagnostics, and depth data until projection into C++. Native and WebAssembly LSP suites passed, a standalone C front-end check passed under ASan and UBSan, and all 14,000 full-parse comparisons still matched. The recursive-descent rules for comma, assignment, conditional, and binary expressions now build nodes in `c_ast_parse_expression.c`. Cast, unary, and postfix expression parsing now also build nodes there, including compound literals, member access, subscripts, function calls, `sizeof`, alignof, and GNU labels as values. Primary expressions and macro-aware argument parsing now also run in C, including literal concatenation, parenthesized and GNU statement expressions, built-ins, and `_Generic`. Balanced-group skipping, statement resynchronization, and GNU/C23 declaration attribute handling now run in `c_ast_recovery.c`. Blocks, control flow, labels, jumps, and expression statements now run in `c_ast_parse_statement.c`. Initializer lists and designators, static assertions, and inline assembly now run in C, including GNU field and range designators. The active-token index, lookahead, and preceding-token source positions now run in `c_ast_cursor.c`. The C expression and statement parsers read it directly. Parser diagnostic ranges, error limits, tentative-parse rollback, and stable source ordering now run in `c_ast_diagnostics.c`. First-seen typedef tracking now runs in `c_ast_typedefs.c`. Struct, union, and enum parsing now runs in `c_ast_parse_tag.c`, including member-list recovery, bit widths, enumerator expressions, and tag attributes. Declarators and parameter lists now run in `c_ast_parse_declarator.c`, including nested pointers, arrays, prototypes, K&R lists, and trailing macros. Declaration specifiers and macro-type lookahead now run in `c_ast_parse_specifiers.c`, including storage flags, qualifiers, `typeof`, `_Atomic`, and inline tags. The C grammar modules now call specifier, tag, declarator, and type-name parsing directly. Cast-type and declaration lookahead also run in C. Declaration assembly, macro declarators, function definitions, and K&R parameter type attachment now run in `c_ast_parse_declaration.c`. File-scope macro detection and the translation-unit loop now run in `c_ast_parse_unit.c`. Native and WebAssembly suites passed, all 14,000 sanitizer-backed full parses matched, and 22 focused primary-expression and macro-argument wire sessions matched. Native and WebAssembly LSP suites passed, all 14,000 sanitizer-backed parses matched, and 24 focused wire sessions matched. Native and WebAssembly C LSP suites passed, and 14,000 sanitizer-backed parses matched the previous implementation, including generated operator chains, malformed expressions, and depth-limit recovery. The WebAssembly test uses the same 2 MiB stack budget as the editor. The C recovery helpers passed both LSP suites, the 14,000-case sanitizer-backed parse comparison, and 14 focused attribute and statement-recovery wire sessions. The statement parser passed the native and WebAssembly C LSP suites, the 14,000-case sanitizer-backed full-parse comparison, and 240 generated control-flow wire sessions. Native and WebAssembly suites passed after moving initializer and related grammar, the 14,000-case full-parse comparison still matched under sanitizers, and 180 generated initializer, assertion, and assembly sessions matched. Native and WebAssembly suites passed after moving the cursor, a standalone C cursor check passed under ASan and UBSan, and all 14,000 full-parse comparisons still matched. Both LSP suites passed after moving diagnostics and typedef tracking. Standalone C checks passed under ASan and UBSan, and all 14,000 full-parse comparisons matched. Native and WebAssembly C LSP suites passed after moving tags, the 14,000 sanitizer-backed full parses still matched, and 192 generated record and enum sessions matched. Native and WebAssembly C LSP suites passed after moving declarators, all 14,000 sanitizer-backed full parses matched, and 204 generated declarator sessions matched. Native and WebAssembly suites passed after moving declaration specifiers, all 14,000 sanitizer-backed full parses matched, and 216 generated specifier sessions matched. Native and WebAssembly suites, the 14,000-case sanitizer-backed comparison, and the accumulated wire corpus matched after removing the inter-module C++ callbacks. Native and WebAssembly suites passed, all 14,000 sanitizer-backed cases matched, and 168 generated declaration and function-definition sessions matched. The full front end and syntax parser run from a C17 caller without a C++ runtime. The C++ compatibility path projects frontend records and supplies a node allocator for C++ object lifetimes. Native and WebAssembly C LSP suites passed, as did a C-only ASan/UBSan full-parser smoke test, the 14,000-case sanitizer-backed comparison, and 170 generated file-scope macro sessions.
- [x] `c_format_internal.h` (833, used by 7) → C formatter internals. Source text uses the shared C string view and formatter token storage, source order, and cursor lookup now run in `c_format_token_pool.c`. The C++ bridge constructs and destroys its token objects in the C arena. Native and WebAssembly formatter and C LSP suites passed and the wire corpus matched. Under ASan and UBSan, 220,000 pool tokens retained their order, stable addresses, alignment, and destructor calls, and 12,000 complete formatter runs matched. Token text, source offsets, layout flags and measurements, and their lexical initialization now share C storage in `c_format_token_fields.{c,h}`. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 12,000 sanitizer-backed complete formatter runs matched. Token categories, formatting decisions, neighbor and delimiter links, and synthetic expression parentheses now use shared C fields and C array storage. The C++ bridges still expose typed token links. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 12,000 sanitizer-backed complete formatter runs matched. Annotated-line fields, top-level and token-owned child arrays, token-chain assembly, and recursive cleanup now run in `c_format_annotated_line.c`. The bridge allocates annotated-line objects and clears C++ token roles. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan checks verified 100,000 nested line trees and 12,000 complete formatter runs. Layout-run staging and replacement-view ownership now run in `c_format_layout_run.c`, including annotation and measurement ordering, empty runs, sink cancellation, and cleanup. Native and WebAssembly formatter and C LSP suites passed and the wire corpus matched. ASan/UBSan checks passed for 168 standalone lifecycle cases and 12,000 complete formatter runs matched. Layout style fields, LLVM defaults, and public option mapping now run in `c_format_style.c` and are shared by the formatter passes. Native and WebAssembly formatter and C LSP suites passed, and the wire corpus matched. Under ASan and UBSan, all 54 fields matched across 100,000 style configurations and 12,000 complete formatter runs matched. Tokens now own comma-separated list roles in C, including lazy allocation, comma collection, and cleanup during annotation resets and line disposal. The C++ virtual role and shared ownership were removed. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan checks covered 100,000 role lifetimes and 12,000 matching complete formatter runs. Formatter tokens now use the C record directly on both sides of the bridge, allowing the C parser to follow token links and operate on the same records. Cursor descriptions, preprocessor directive and macro-name handling, and synthetic macro EOF lifetime no longer use a C++ token adapter. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 12,000 sanitizer-backed complete formatter runs matched. Unwrapped-line parser setup now runs in `c_format_parser_setup.c`, including token inspection, parser callbacks, style routing, and parser state cleanup. The C++ bridge supplies the run consumer. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan checks passed for 5,000 C-only parser runs and 12,000 byte-identical complete formatter runs. Annotated lines now use the complete C record on both sides of the bridge. C creates and frees root and nested line objects directly, and the layout-run bridge no longer supplies allocation or token-field callbacks. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan checks passed for 100,000 C-owned annotated trees and 12,000 byte-identical complete formatter runs. Whitespace edit recording, token alignment metadata, and finalized-token preservation now run in `c_format_whitespace_runtime.c`. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan checks passed for 10,000 C-only whitespace runs and 12,000 byte-identical complete formatter runs. Source-level style setup, token initialization and cleanup, and preprocessor-run dispatch now run in C. The unused C++ lexer source and source wrapper were removed. The C++ entry bridge still catches exceptions from the remaining layout callbacks. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan checks passed for 5,000 C-only source runs without a C++ runtime and 12,000 byte-identical complete formatter runs. Annotation setup now reads and updates shared records in `c_format_annotation_setup.c`, including spacing, break decisions, split costs, measurements, declaration metadata, comment levels, and expression annotation sinks. The remaining C++ annotation parser still supplies the parse callback. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan checks passed for 10,000 C-only annotation setup runs and 12,000 byte-identical complete formatter runs. The annotation parser context stack, callback setup, token advancement, and scope handling now run in `c_format_annotation_parser.c`. The layout driver runs annotation and measurement directly in C, and the C++ annotator object was removed. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan checks passed for 10,000 real C-only annotation runs and 12,000 byte-identical complete formatter runs. The continuation indenter now runs from `c_format_continuation.c`, including token and scope transitions, break checks, overflow trial state and replay, and initializer-column placement. The C++ continuation source was removed and the line-search bridge calls the C API. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan checks passed for 10,000 C-only continuation runs and 12,000 byte-identical complete formatter runs. The final line runtime, including candidate ownership, visited-state lookup, dry-run penalty caching, and recursive child layout, now runs in `c_format_line_runtime.c`. The internal C++ header and remaining formatter bridge sources were removed. A small C++ wrapper remains for callers of the legacy `cfmt::Format` API. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan checks matched 280,000 visited-state decisions and 12,000 complete formatter runs. The native formatter test links only libc.
- [x] `c_lsp_std_names.{c,h}` (18.4k) -- the generator emits C, and the
  checked-in declaration data is byte-identical after the rename. The C
  LSP tests and a live `printf` hover passed.
- [x] `c_format.{cpp,h}` + `c_format_test.cpp` (675) → C formatter driver and C test runner. The formatter proof pass now runs in `c_format_verify.c` using the C lexer. It compares normalized comments and adjacent strings, preprocessor directive membership, and macro parameter adjacency. Native and WebAssembly formatter and C LSP suites passed, and 30,000 sanitizer-backed proof pairs matched the former decisions and diagnostics. Newline style detection, replacement merging across preprocessor runs, and replacement application now run in `c_format_replacements.c`. Native and WebAssembly formatter and C LSP suites passed, 60,000 sanitizer-backed replacement streams matched, and 64 generated multibranch formatting sessions matched. The C driver owns option defaults, branch work limits, replacement orchestration, and verification results. The test runner calls the C API directly. The C++ compatibility bridge invokes the layout passes that have their own checklist items. Native and WebAssembly formatter and C LSP tests passed, the wire corpus matched, and 4,000 randomized source and option combinations matched the former driver.
- [x] `c_format_annotator.cpp` (2.2k) → C annotation passes in `mep_c` with a C++ layout bridge. Operator precedence, literal and type classification, pointer qualifiers, function-like keywords, label strings, and line-comment classification now run in `c_format_token_traits.c`. The C++ formatter uses the C precedence values and token predicates. Native and WebAssembly formatter and C LSP suites passed, the wire comparisons matched, and 231,094 token and text cases matched under ASan and UBSan. Expression grouping, synthetic parentheses, and operator-chain links now run in `c_format_expression.c`, including unary, conditional, and member-access expressions. Native and WebAssembly formatter and C LSP suites passed, 224 focused formatting sessions matched, and 50,000 generated expression annotation streams matched under ASan and UBSan. Mandatory and permitted line-break rules now run in `c_format_break_rules.c`, including pointer alignment, ternary operators, brace style, and comment boundaries. Native and WebAssembly formatter and C LSP suites passed, the accumulated formatting wire comparisons matched, and 1,000,000 sanitizer-backed line-break decisions matched. Token spacing rules now run in `c_format_spacing.c`, including pointer alignment, casts, macro punctuation, and parentheses. Native and WebAssembly formatter and C LSP suites passed, 224 focused spacing sessions matched, and 800,000 sanitizer-backed spacing decisions matched. Split penalties and unbreakable tail lengths now run in `c_format_costs.c`. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 500,000 penalty decisions and 600,000 tail lengths matched under ASan and UBSan. Per-token layout metrics now run in `c_format_metrics.c`, including trailing comment spacing, break flags, child-line width, binding penalties, and indentation levels. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 70,000 generated layout metric streams matched under ASan and UBSan. Function declaration discovery, constructor and destructor recognition, C++ attribute detection, trailing return arrows, and wrapped return-type annotations now run in `c_format_decl_annotation.c`. Native and WebAssembly formatter and C LSP suites passed, 224 focused formatting sessions matched, and 50,000 declaration annotation streams matched under ASan and UBSan. Line-level annotation and measurement orchestration, scope-stack storage, and comment indentation now run in `c_format_annotation_pass.c`. The C++ annotating parser still performs individual token-annotation rules. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 45,000 generated scope and comment trees matched under ASan and UBSan. Annotating-parser line dispatch, preprocessor directives, imports, pragmas, and include probes now run in `c_format_directive_annotation.c`. Native and WebAssembly formatter and C LSP suites passed, 224 focused formatting sessions matched, and 60,000 directive annotation streams matched under ASan and UBSan. Token advancement, preservation of fixed annotations, transient layout reset, nesting and binding propagation, and expression-context transitions now run in `c_format_annotating_token.c`. The C++ bridge supplies token storage and the remaining token-type rules. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 100,000 generated advance and context transitions matched under ASan and UBSan. Cast recognition and classification of pointer, reference, arithmetic, and increment or decrement operators now run in C, including neighboring token annotations. Native and WebAssembly formatter and C LSP suites passed, 224 focused formatting sessions matched, and 240,000 sanitizer-backed classification decisions matched. The remaining per-token type dispatch now runs in C, including declaration name starts, deduction guides, trailing return arrows, selector names, comments, and designated initializers. The C++ annotating parser still handles delimiter grammar and specialized annotations during token consumption. Native and WebAssembly formatter and C LSP suites passed, the formatting wire comparisons matched, and 140,000 sanitizer-backed token type and context decisions matched. Template-angle matching, failed-opener caching, and protected macro parenthesis traversal now run in `c_format_scope_annotation.c`. Native and WebAssembly formatter and C LSP suites passed, 224 focused angle formatting sessions matched, and 100,000 generated angle and protected-parenthesis streams matched under ASan and UBSan. Parenthesis annotation now runs in C, including function-type detection, parameter packing, expression context, attributes, and if-initializer pointer classification. Native and WebAssembly formatter and C LSP suites passed, the delimiter and operator wire comparisons matched, and 120,000 generated parenthesis annotation streams matched under ASan and UBSan. Square-bracket and brace annotation now run in C, including attribute groups, subscripts, initializers, structured bindings, Objective-C selectors, and brace-scope transitions. Native and WebAssembly formatter and C LSP suites passed, the delimiter, lambda, and record wire comparisons matched, and 140,000 generated bracket and brace annotation streams matched under ASan and UBSan. Token consumption, conditional expressions, colon and comma classification, parameter counting, and calling-convention annotations now run in `c_format_consume_annotation.c`. The former annotator source was replaced by the C passes and `c_format_annotator_bridge.cpp`, which supplies token and context storage and C++ token roles. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 28,000 full annotation and layout snapshots matched under ASan and UBSan.
- [x] `c_format_indenter.cpp` (1.7k) → C continuation-indentation and wrapping passes with a C++ formatter bridge. Comment and string split-point selection now runs in `c_format_break_text.c`, including tab and UTF-8 widths, escape boundaries, numbered lists, documentation prefixes, and comment reflow exclusions. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 300,000 generated inputs matched all five text operations under ASan and UBSan. Overflow wrapping now runs in `c_format_token_wrap.c`, including whitespace compression, comment reflow between lines, break and overflow penalties, trailing splits, and dry-run edit suppression. The bridge supplies token-specific width measurements and applies whitespace edits. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 12,000 sanitizer-backed complete formatter runs matched the previous implementation. Continuation-level permitted and mandatory break decisions now run in `c_format_indent_break.c`. The bridge supplies lazy matching-delimiter width and newline-column calculations. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and both decisions matched for 500,000 generated continuation states under ASan and UBSan. Another 12,000 complete formatter runs matched. Newline-column alignment and matching-delimiter width measurement now run in C. Native and WebAssembly formatter and C LSP suites passed and the wire corpus matched. Under ASan and UBSan, 500,000 generated states matched both results and 12,000 complete formatter runs matched. Scope frame initialization and transitions for expression groups, delimiters, and nested blocks now run in `c_format_indent_scope.c`. The continuation state uses the C frame declaration through the existing C++ stack. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and ASan/UBSan comparisons matched every frame field across 500,000 scope sequences and all outputs across 12,000 complete formatter runs. Current-line and new-line token placement now run in `c_format_indent_place.c`, including alignment updates, penalty calculation, break propagation, and whitespace edit parameters. Native and WebAssembly formatter and C LSP suites passed and the wire corpus matched. Under ASan and UBSan, 500,000 generated placements matched in state, penalties, and edits, and 12,000 complete formatter runs matched. Post-token state updates and scope transition ordering now run in C, including operator history, nested-block tracking, continued string alignment, and the decision to allow overflow wrapping. Native and WebAssembly formatter and C LSP suites passed and the wire corpus matched. Under ASan and UBSan, 500,000 generated token advances matched all state changes and 12,000 complete formatter runs matched. Comma-separated initializer roles now use C storage, measurement, column selection, and row placement in `c_format_indent_list.c`. Native and WebAssembly formatter and C LSP suites passed and the wire corpus matched. Under ASan and UBSan, 100,000 generated lists matched size calculations, column layouts, and placement traces, including 8,822 emitted layouts, and 12,000 complete formatter runs matched. Block-comment line storage, decoration, indentation, wrapping metrics, reflow, and whitespace edit calculations now run in `c_format_block_comment.c`. Native and WebAssembly formatter and C LSP suites passed and the wire corpus matched. Under ASan and UBSan, 100,000 generated block comments matched across 550,296 lines and 822,675 whitespace edits, and 12,000 complete formatter runs matched. Line-comment grouping, prefix alignment, wrapping, reflow, and whitespace edit calculation now run in `c_format_line_comment.c`. The C pass retains the owning token for every physical row, including continuations within the first token. Native and WebAssembly formatter and C LSP suites passed and the wire corpus matched. Under ASan and UBSan, 100,000 generated sections matched across 396,636 lines and 537,044 whitespace edits, a standalone first-token continuation check passed, and 12,000 complete formatter runs matched. Overflow eligibility, string delimiters and wrapping, comment layout selection, strict versus permissive trial selection, and excess-column penalties now run in `c_format_overflow.c`. This removes the C++ breakable-token class hierarchy. Native and WebAssembly formatter and C LSP suites passed and the wire corpus matched. An ASan/UBSan C caller verified 40,000 wrapping trials and all seven supported delimiter forms, and 12,000 sanitizer-backed complete formatter runs matched. Continuation state initialization and comparison, frame stack allocation and copying, implicit-token source columns, and directive column limits now run in `c_format_indent_state.c`. The former indenter source was replaced by `c_format_indenter_bridge.cpp`, which adapts C++ formatter tokens, lines, and whitespace sinks. Native and WebAssembly formatter and C LSP suites passed and the wire corpus matched. Under ASan and UBSan, 500,000 state comparisons matched, including 83,062 expression closures, and 12,000 complete formatter runs matched.
- [x] `c_format_lexer.cpp` (870) → C lexer in `mep_c` with a compatibility projection into the C++ formatter. Raw token scanning and the shared token kinds now run in C. Native and WebAssembly formatter and C LSP suites passed, and a sanitizer-backed comparison matched 1,321,482 raw tokens across 40,000 generated sources. Keyword, directive, and known macro classification, formatting toggles, UTF-8 column widths, tab expansion, and escape lengths now run in `c_format_lex_support.c`. Native and WebAssembly formatter and C LSP suites passed, and 222 known spellings and 50,000 generated inputs matched the previous implementation under ASan and UBSan. Format-token assembly, whitespace and column recording, comment trimming, split shifts, and macro token merges now run in `c_format_lex.c`. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and an ASan/UBSan comparison matched 344,873 assembled tokens across 30,000 generated inputs.
- [x] `c_format_line_formatter.cpp` (601) → C layout, joining, and search passes in `mep_c` with a C++ indenter bridge. The line-break search now runs in `c_format_line_search.c`, including the priority queue, deterministic tie ordering, state limits, and path replay. The C++ bridge supplies layout states, their visited-set comparison, and formatting transitions. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 25,002 sanitizer-backed search comparisons matched, including the comparison fallback after 50,000 states. Indentation-level storage, reuse of untouched indentation, blank-line placement, first-token edits, and macro column limits now run in `c_format_line_layout.c`. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 1,000,000 indentation transitions, 100,000 first-token edits, and 200,000 column-limit decisions matched under ASan and UBSan. Short-line joining now runs in `c_format_line_join.c`, including merge rules, empty-block spacing, token links, and accumulated token lengths. An ASan and UBSan comparison against the prior joiner matched 300,000 sequences and 42,541 joined lines. Line traversal, join lookahead, first-token and untouched whitespace routing, nested-line placement, and token finalization now run in C. `c_format_line_bridge.cpp` supplies continuation-indenter transitions, layout-state storage, a visited set, and the dry-run penalty cache. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 12,000 generated complete formatter runs matched the former implementation under ASan and UBSan.
- [x] `c_format_parser.cpp` (1.6k) → C unwrapped-line parser in `mep_c`. Preprocessor branch reachability, alternative counts, run enumeration, and work estimation now run in `c_format_branches.c`. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 40,000 generated branch event streams matched under ASan and UBSan. Branch count estimation now saturates when the count exceeds the platform range, and the C driver checks the work budget without multiplying. A 33-level conditional regression passed on native and WebAssembly. Token traversal, lookahead, saved positions, nested macro boundaries, and line-comment continuation now run in `c_format_cursor.c`. The C++ parser supplies token metadata and applies the cursor results to its unwrapped lines. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 2,250,000 randomized cursor operations matched the former implementation under ASan and UBSan. Unwrapped-line and child-line storage, deferred directive ordering, scoped line assembly, and post-directive token breaks now run in `c_format_unwrapped.c`. The annotator consumes the C line records directly. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 30,000 randomized line assembly streams matched under ASan and UBSan. Parenthesis, bracket, and braced-list grammar now runs in `c_format_delimiters.c`, including enum breaking, nested initializers, and malformed delimiter recovery. Native and WebAssembly formatter and C LSP suites passed, the accumulated wire corpus and 224 additional delimiter formatting sessions matched, and 50,000 delimiter streams matched under ASan and UBSan. Lambda introducer, parameter, and body recognition now run in the C delimiter module, including disambiguation from subscripts and structured bindings. Native and WebAssembly formatter and C LSP suites passed, 224 additional lambda and bracket wire sessions matched, and 50,000 mixed lambda and delimiter streams matched under ASan and UBSan. Control-flow grammar for if and else, unbraced bodies, loops, switch and case labels, goto labels, and structured exception handling now runs in `c_format_statements.c`. Native and WebAssembly formatter and C LSP suites passed, 256 generated statement formatting sessions matched, and 12,000 complete unwrapped-line comparisons matched under ASan and UBSan. Brace classification, block and child-block parsing, declaration scopes, and line-level traversal now run in `c_format_blocks.c`. The C++ parser supplies token metadata. Native and WebAssembly formatter and C LSP suites passed, the wire corpus and focused statement and delimiter sessions matched, and 18,000 full parser comparisons matched under ASan and UBSan. Structural-element dispatch, inline assembly handling, module imports, statement macros, and K&R parameter detection now run in `c_format_elements.c`. Native and WebAssembly formatter and C LSP suites and the accumulated wire comparisons passed. All 24,000 generated full parser comparisons matched under ASan and UBSan. Enum, struct, and union grammar now runs in C, including declaration attributes, enum macro forms, initializer disambiguation, and record brace layout. Native and WebAssembly formatter and C LSP suites passed, 224 focused formatting sessions matched, and 28,000 full parser comparisons matched under ASan and UBSan. Directive dispatch, macro-body parsing, and attribute lookahead now run in C, including synthetic macro EOF, branch reachability, and restoration of saved lookahead positions. The C++ bridge supplies token metadata and the temporary EOF token. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 26,000 full directive and attribute parser comparisons matched under ASan and UBSan. Comment routing, directive-line attachment, token linking decisions, and run orchestration now run in `c_format_parser.c`. The former C++ parser source was removed. The formatter layout bridge supplies token access, mutations, and the run callback. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 30,000 generated full parse and comment routing comparisons matched under ASan and UBSan. A standalone C17 caller exercised the parser runtime under both sanitizers.
- [x] `c_format_whitespace.cpp` (572) → `c_format_whitespace.{c,h}` in `mep_c`. Replacement text rendering now runs in `c_format_whitespace.c`, including all five tab styles, line endings, and padding for macro continuations. Macro backslash alignment also runs in C. Native and WebAssembly formatter and C LSP suites passed, the wire corpus matched, and 100,000 generated renders and 30,000 macro alignment streams matched under ASan and UBSan. Line-break measurement, token lengths, block comment offsets, and trailing comment alignment now run in C. Native and WebAssembly formatter and C LSP suites and the wire comparisons passed again. Under ASan and UBSan, all 30,000 generated measurement streams and 30,000 generated trailing comment alignment streams matched. Chained conditional alignment, conditional scope tracking, and replacement emission now run in C, including duplicate suppression and omission of unchanged text. Native and WebAssembly formatter and C LSP suites and the wire comparisons passed again. Under ASan and UBSan, 50,000 conditional alignment streams, 900,000 scope transitions, and 30,000 replacement streams matched. C now owns change storage, stable source ordering, and the entire whitespace pass. The C++ layout bridge supplies token metadata. The former C++ whitespace source was removed from the build and repository. Native and WebAssembly formatter and C LSP suites passed again, 256 additional whitespace-focused wire sessions matched, and a standalone C17 pipeline check passed under ASan and UBSan.
- [x] `c_lsp.{cpp,h}` + `c_lsp_test.cpp` (4.4k). Folding for brace regions, conditional directives, include blocks, and comments now runs in `c_lsp_folds.c` in `mep_c`. Folding now reads the C frontend directly, and the wire server calls it without the C++ adapter. Native and WebAssembly LSP suites passed, 1,000 generated folding-range replies matched the former server after the cutover, and the fold collector passed a strict C17 caller under ASan and UBSan. Document outlines and declaration and parameter detail rendering now run in `c_lsp_symbols.c`. Native and WebAssembly tests passed, 1,000 generated document-symbol responses matched the former server, and 10,000 C-only runs verified names, details, parent links, and cleanup under ASan and UBSan. Standard and local header completion, replacement spans, directory enumeration, and case-insensitive prefix matching now run in `c_lsp_header_completion.c`. Native and WebAssembly LSP tests passed, 1,800 generated completion replies matched the previous server, and 10,000 pairs of standalone C queries passed under ASan and UBSan. Active call detection and standard-library signature rendering now run in `c_lsp_signature.c`. Native and WebAssembly suites passed, 2,000 generated signature-help replies matched the previous server, and a standalone C caller rendered and freed 6,106 standard signatures under ASan and UBSan. Quoted-include search roots, repository boundary checks, regular-file lookup, and symlink canonicalization now run in `c_lsp_include.c`. The analyzer no longer depends on `std::filesystem`. Native base and native and WebAssembly C LSP suites passed, 1,344 filesystem-backed replies matched, and 5,000 standalone C searches passed under ASan and UBSan. The same C module now owns bounded reads, header frontends, direct and nested include traversal, path deduplication, and opaque-include tracking. The C++ analyzer consumes the C frontend to collect header declarations. Native base and native and WebAssembly LSP suites passed. Across 96 generated include graphs, 192 feature responses and all diagnostic notifications matched the previous executable, and 128 C-only graph runs passed under ASan and UBSan. Macro storage, lookup, rendering, and the set of names mentioned in inactive branches and macro bodies now run in `c_lsp_macros.c`. The completion adapter preserves the former hash iteration order. Native and WebAssembly suites passed, 960 generated macro feature replies and their diagnostic notifications matched byte for byte, 2,000 signature-help replies matched, and 1,000 C-only runs passed under ASan and UBSan. Typedef chains, record and enum tag indexing, inline record discovery, and member lookup now run in `c_lsp_types.c`. The C++ analyzer still consumes enumerators to populate its ordinary symbol table. Native and WebAssembly LSP suites passed, 900 generated type and tag replies and their diagnostic notifications matched byte for byte, and 10,000 standalone C runs passed under ASan and UBSan. Global and local bindings, scope lifetime, shadowing lookup, enclosing-function lookup, and cursor-local declaration traversal now run in `c_lsp_scope.c`. The C++ analyzer still owns completion ordering. Native and WebAssembly suites passed, 1,600 nested-scope replies and all corresponding diagnostics matched byte for byte, and 1,000 standalone C scope-stack runs passed under ASan and UBSan. Ordinary symbol and label payloads, declaration and definition updates, and their storage and cleanup now run in `c_lsp_binding.c`. Native and WebAssembly suites passed, 1,600 scope replies and 192 include-graph replies matched with all corresponding diagnostics, and 1,000 standalone C binding runs passed under ASan and UBSan. Cursor word bounds, comment and literal hit testing, and member-chain parsing and type lookup now run in `c_lsp_cursor.c`. Native and WebAssembly suites passed, 1,040 generated cursor replies matched, the valid-position wire corpus matched, and 10,000 standalone C member lookups passed under ASan and UBSan. Ordinary completion now returns an empty result for stale positions beyond the current line, where the former server could throw and terminate. Reference collection, local range selection, write highlighting, and rename eligibility now run in `c_lsp_references.c`. The analyzer shares the C file-scope binding traversal. Native and WebAssembly suites passed, 1,080 focused wire replies and 1,600 nested-scope replies matched byte for byte, and 5,000 standalone C runs passed under ASan and UBSan. Signature help now uses the shared C binding lookup for local and file-scope declarations and the C macro lookup. The wire request dispatches directly to C. Native and WebAssembly suites passed, 2,900 generated signature replies matched, and 5,000 pairs of standalone C function and macro queries passed under ASan and UBSan. Definition lookup now uses a C query context that owns the document and header syntax trees, type and macro indexes, file-scope bindings, and cursor locals. The wire server dispatches all four definition aliases directly to C. Native and WebAssembly tests passed, 3,476 generated include, cursor, type, and include-graph replies matched, the valid-position transport corpus matched, and 5,000 pairs of standalone C field and macro lookups passed under ASan and UBSan. Hover now uses the same C query context for types, locals, macros, cursor ranges, and rendered documentation. The native and WebAssembly suites passed, 1,800 focused hover replies matched across all 92 standard headers and other fixtures, the transport corpus matched, and 2,000 sets of standalone C hover queries passed under ASan and UBSan. Completion now builds candidates, replacement ranges, and documentation in `c_lsp_completion.c`. Wire dispatch and serialization run in C. The C ordering pass preserves the former Linux within-scope order. Native and WebAssembly suites passed, 5,260 generated header, scope, macro, and type replies matched, the transport corpus matched, and 2,500 pairs of standalone C completion queries passed under ASan and UBSan. Diagnostic storage and stable sorting, parse errors, preprocessor checks, line length, duplicate record and enum members, and several expression checks now run in `c_lsp_diagnostics.c`. The remaining analyzer walk reads the C frontend directly. Native and WebAssembly suites passed, 720 generated diagnostic documents matched byte for byte, and the transport and include-graph comparisons matched. Switch case and default checks, label and goto checks, undeclared-name batching, unused-name checks, return checks, and discarded-expression checks now run in `c_lsp_flow_diagnostics.c`. Native and WebAssembly suites passed, 1,200 focused diagnostic documents and the transport corpus matched, and 1,000 C-only runs passed under ASan and UBSan, including a case expression at the signed integer limit. The remaining diagnostic walk now runs in `c_lsp_analyze.c`, including scopes, declaration and initializer order, reachability, expression and member typing, macro argument suppression, and format-call checks. It shares the C query context with interactive features. Native and WebAssembly suites passed, 1,200 control-flow documents and 900 format-call documents matched byte for byte, and a standalone C analyzer passed 3,000 runs under ASan and UBSan. The analyzer uses the same C ordering pass for diagnostics at matching positions. The test driver is now `c_lsp_test.c`. All 57 test cases run through the C APIs, including real temporary header resolution. The native driver links only libc and passed with ASan, UBSan, and leak detection. The WebAssembly driver passed, as did 40 standalone C17 and C++20 header probes, the wire corpus, and the live editor diagnostics smoke test. The unused C++ analysis and parser adapters and their allocator hook were removed. The strict help and dependency gates now pass. The full native `just test` and `just build-web` gates passed.
- [x] `c_lsp_server.cpp` (687) → C stdio entry point, request decoding and dispatch, shutdown state, capabilities, configuration, full-sync document store, JSON-RPC envelopes, feature and diagnostic serialization, symbol tree construction, formatting edit calculation, and shared URI encoding and decoding. Document-symbol, folding-range, formatting, references, document-highlight, prepare-rename, rename, signature-help, definition, declaration, type-definition, implementation, hover, and completion requests now dispatch directly to C. The C URI layer now derives the directory and filename used by analysis. On Linux, 50,516 path splits matched the previous implementation under ASan and UBSan, and live include lookup and completion matched across encoded, repeated-separator, and unsaved document URIs. Windows path splitting still needs runtime verification. Diagnostic publication now runs in C and the C++ server bridge has been removed. The diagnostic walker is now C. Completion and unused-variable ordering now run in `c_lsp_order.c`, which uses the former Linux GNU C++ ordering across platforms. A differential test matched 4,000 maps and 1,812,602 entries under ASan and UBSan. The native server is linked as C and its only dynamic library dependency is libc. The native editor opened a C file, launched the C-only server, and received its unused-variable diagnostic. Full native and web builds passed. The full native `just test` gate passed, including 514 strict C header checks, the strict help and dependency audits, the Git timing check, and the collaboration session over a local relay. Both C and C++ LSP suites passed on native and WebAssembly. The C server matched the old executable byte for byte in 111 wire cases and 120 generated formatting and document symbol sessions. A live fragmented initialize request also succeeded.
- [x] `c_lsp_vocab.cpp` (337) → `c_lsp_vocab.{c,h}` in `mep_c`. C owns the keyword and directive tables, standard-library documentation, declaration lookup, and header queries. The existing C++ API retains its stable vector and pointer adapters. Native and WebAssembly C LSP tests passed, 1,250 queries across 250 native sessions matched the previous server, and a strict C17 and ASan/UBSan C caller verified every generated declaration and header.

### `cobol` (4.9k lines)

- [x] `cobol_syntax.{cpp,h}` (279) → `cobol_syntax.c` in `mep_c`. The formatter and language server use the C line parser and keyword table through inline adapters. All 335 existing checks passed on native and WebAssembly, and 30,000 generated source lines and the complete keyword table matched the former C++ implementation.
- [x] `cobol_format.{cpp,h}` + `cobol_format_test.cpp` (1.5k) → C formatter in `mep_c` and C test driver. The formatter includes source classification, token scanning, scope and data-level layout, line rendering, and whitespace safety checks. Existing Lua and LSP callers use an inline C++ adapter. All 335 COBOL formatter and LSP checks passed on native and WebAssembly, the C formatter test passed under ASan and UBSan, and 1,200 fixed/free layout comparisons matched the former C++ executable.
- [x] `cobol_lsp.{cpp,h}` + `cobol_lsp_test.cpp` (2.4k) → C analysis in `mep_c`, C API in `cobol_lsp.h`, and C test driver. Tokenization, documentation parsing, source-unit parsing, declaration hierarchy, name/CALL indexes, and byte-position lookup run in `mep_c`. COPY search paths, resolution, completion candidates, and reads run in `cobol_lsp_copy.c`. The document graph and cache now run in `cobol_lsp_document.c`. All 115 existing checks passed on native and WebAssembly. Sanitizer-backed comparisons covered the lexer (20,000 cases), documentation parser (10,000), source units and indexes (4,500), COPY filesystem behavior, graph order and limits, and cache invalidation and lifetime. Name qualification, CALL target resolution, definitions, references, rename, and formatting edits now run in `cobol_lsp_nav.c` and matched the former C++ queries in sanitizer-backed comparisons. Diagnostics, document symbols, folds, and signature help now run in `cobol_lsp_report.c` and `cobol_lsp_signature.c`. A sanitizer-backed comparison matched those queries across 1,400 documents. Hover rendering and completion now run in C and matched the former C++ implementation at 690 cursor positions with sanitizers enabled. The duplicate C++ document model is gone. The 115 checks passed in the C-only test executable on native and WebAssembly, and 4,594 checks passed on native with the generated datamunge copybooks, including under ASan and UBSan. The C wire server calls the analysis API directly.
- [x] `cobol_lsp_server.cpp` (682) → `cobol_lsp_server.c`. The native server links without a C++ runtime and the temporary C++ adapter was removed. A comparison with the former server matched 28 JSON-RPC responses and notifications and 10 CLI/framing cases on native and in an ASan/UBSan build of the wire server.

### `cpp` (18.3k lines)

- [x] `cpp_format.{cpp,h}` + `cpp_format_test.cpp` (3.6k) → C formatter in `mep_c` and C test driver. Tokenization, keyword classification, and the token-equivalence guard now run in `cpp_format_lex.c` in `mep_c`. The formatter suite passed on native and WebAssembly, and a sanitizer-backed differential run over 24,000 generated inputs matched the former lexer and equivalence checks. Spacing, token-glue checks, display width, operator split precedence, and block-comment reindent now run in `cpp_format_space.c`. Sanitizer-backed comparisons matched 120,000 spacing, width, and precedence cases and 10,000 block-comment cases. The token annotation pass now runs in `cpp_format_annotate.c`, including template and bracket pairing, declarators, operators, and macro spacing. A sanitizer-backed differential run over 15,000 generated inputs matched the former annotations. Unwrapped-line building now runs in `cpp_format_lines.c` and matched the former builder in a sanitizer-backed run over 15,000 generated inputs. Trailing-comment alignment, flat rendering, and short-line joining now run in `cpp_format_comments.c` and `cpp_format_render.c`. Sanitizer-backed comparisons matched 24,000 alignment passes and 10,000 complete formatter runs. Multiline splitting and emission now run in `cpp_format_emit.c`, and `cpp_format.h` exposes the C API with an inline adapter for Lua. The C-only test passed on native, WebAssembly, and under ASan/UBSan. Another 10,000 end-to-end comparisons with randomized formatter options matched the former emitter.
- [x] `cpp_lsp_std_names.{c,h}` (968) -- the generator emits C and the
  checked-in names and count are unchanged. The C++ LSP tests and a live
  `std::vector` completion passed.
- [x] `cpp_ast_internal.h` (44) → `cpp_frontend.h`. The C entry point owns the lexer and preprocessor results, include metadata, parser tree, diagnostics, and per-line brace depth. The parser consumes preprocessed C tokens directly. A standalone C caller passed under ASan/UBSan.
- [x] `cpp_ast.{cpp,h}` (2.0k, used by 6) → C front end with C++ compatibility projection. Source splicing, byte positions, tokenization, comment extraction, lexical diagnostics, and keyword classification now run in `cpp_ast_lex.c` in `mep_c`. The C++ LSP suite passed on native and WebAssembly, and a sanitizer-backed comparison matched 26,000 generated documents covering 346,528 tokens. Directive classification and conditional-expression evaluation now run in `cpp_pp_condition.c`. The native and WebAssembly LSP suites passed, and a sanitizer-backed comparison matched 28,000 expressions and the directive keyword table. Boundary checks also covered deterministic 64-bit overflow handling. Macro argument substitution, stringizing, token pasting, variadics, and rescanning now run in `cpp_pp_expand.c`. Sanitizer-backed comparisons matched the former implementation on 16,000 expansions, and native and WebAssembly tests cover a recursion guard for argument pre-expansion. Directive parsing, include spelling, macro parameter parsing, `defined` resolution before expansion, and conditional-group state now run in `cpp_pp_directive.c`. Native and WebAssembly tests cover continued definitions, GNU variadic parameters, include spelling, active lines, conditional certainty, and matching directive ranges. The macro table, predefined values, replacement comparison, and second-pass replay now run in `cpp_pp_macros.c`. Native, WebAssembly, and sanitizer-assisted LSP runs cover caller-supplied defaults, overrides, and expansion across definitions and undefinitions. The preprocessing driver now traverses directives, tracks inactive lines, and emits diagnostics in `cpp_pp_driver.c`. Native and WebAssembly LSP tests passed, and a sanitizer-backed comparison matched the former driver on 16,000 generated documents. Include path resolution now runs in `cpp_pp_include.c`. Native and WebAssembly tests cover document-directory and include-directory precedence, ancestor fallback, and lexical normalization. The Windows path branch passed a syntax check. Node kinds, source positions, and scalar node attributes now use the C declarations in `cpp_ast_fields.h`. The parser owns AST strings and children in C. The C front end now runs directly from source through the AST and owns the result. The existing public C++ result is a compatibility projection for LSP callers. Native and WebAssembly LSP suites passed, and a sanitizer-backed comparison matched ASTs, folding depths, and diagnostics across 12,000 generated translation units. The standard-library names generator compiled and extracted a fixture symbol through the new front end.
- [x] `cpp_lsp_index.h` (238). The C lookup code reads C-owned scope and symbol arrays directly. Occurrence records and names are now owned by C, which also handles insertion, hit testing, forward binding, and cleanup. The index no longer copies the source lines. Index construction and diagnostics borrow them for the duration of their calls. Native and WebAssembly suites passed, and 100 native wire sessions covering 2,800 queries matched the previous occurrence implementation. Scope relationship lists now use C arrays and owned strings, covering symbols, child scopes, transparent namespaces, using-directives, and bases. The native and WebAssembly suites passed, and 2,500 native wire queries across 100 sessions matched the previous implementation. The scope array and records are now C-owned, including names and qualified names. Namespace reuse and applying resolved bases now run directly on the C scope array. Native and WebAssembly tests passed, 2,500 native wire queries matched the scope-list baseline, and an ASan/UBSan C harness exercised 8,192 scopes through allocation growth, hit testing, and cleanup. The C symbol array owns the symbol records and all their text. C now inserts symbols into their declaring scopes, builds missing qualified names, and updates usage counts when resolving forward references. C++ still builds symbol drafts and owns the compatibility AST. Native and WebAssembly suites passed, 6,500 native wire queries matched the previous server, and an ASan/UBSan C harness exercised 8,192 symbols through growth, lookup, forward binding, and cleanup. `CppIndexData` now owns the three arrays and diagnostic flags as one C record with a common cleanup function. C lookup and expression traversal use the live index directly. Header filename classification and occurrence read/write accounting also run in C. Native and WebAssembly suites passed, 4,000 baseline wire queries matched, and an ASan/UBSan harness verified forward binding, read-modify-write accounting, and cleanup of all index storage. C now builds macro symbols and imports header symbols, including intermediate namespaces, namespace aliases, shared class scopes, and queued base classes. Native and WebAssembly suites passed, 5,600 native wire queries matched across 100 header and macro sessions, and an ASan/UBSan C harness verified inherited lookup after freeing the header records. C now constructs source namespace, enum, enumerator, template-parameter, label, and function, lambda, and catch parameter symbols. These C entry points also record declaration occurrences. The C++ adapter still supplies AST fields and walks initializer expressions. Native and WebAssembly suites passed, and all 6,400 queries across 100 source declaration sessions matched the previous native server. C now constructs class, struct, union, variable, and field records, including base-class spelling and references, type-use accounting, and initializer-based `auto` deduction. Native and WebAssembly suites passed, and all 8,000 queries across 100 class and variable sessions matched the previous native server. C now builds functions and their scopes, including out-of-line ownership, constructor and destructor classification, signatures, and member initializer references. C also handles namespace aliases, using directives and declarations, type aliases, typedefs, and concepts. The C++ symbol draft is gone. Native and WebAssembly suites passed, and all 8,000 queries across 100 function and alias sessions matched the previous native server. The C walkers now record expression occurrences, address-taking and written type references, create block and namespace scopes, and handle label and jump binding, catch parameters, and module import flags directly. The adapters supply parsed nodes and type spellings for these operations. Native and WebAssembly suites passed, and all 8,000 queries across 100 traversal sessions matched the previous native server. Translation-unit declaration lists, class bases and bodies, enumerator initializers, function parameters and default arguments, return-type uses, constructor initializer expressions, function and lambda bodies, and variable initializer traversal now run in C. The C++ adapter supplies borrowed AST lists and fields and dispatches among the walkers. Native and WebAssembly suites passed, and 30,400 queries across 400 native sessions matched the previous server. A shared C traversal context now dispatches among declaration, statement, and expression walkers and owns read-modify-write state. The C++ adapter supplies compatibility AST fields, documentation, and parameter text. Native and WebAssembly suites passed, and 30,400 queries across 400 native sessions matched the previous server. The index and diagnostic walkers now consume the native C parser tree directly. Building an index no longer projects the tree into C++ nodes. C also reads parameter spellings and documentation from the native tree and source views. The C++ index wrapper still holds projected non-tree parse metadata for feature and diagnostic callers. Native and WebAssembly suites passed, and 30,400 queries across 400 native sessions matched the previous server. The index now owns the native frontend result and no longer projects parse metadata. Feature and diagnostic callers read native tokens, comments, directives, includes, macro values, and errors. The C++ builder still reproduces legacy macro insertion order and diagnostics stably sort borrowed error records. Native and WebAssembly suites passed. All 36,000 queries across 500 native sessions and diagnostics for 100 malformed document versions matched the previous server. The C index API now owns the frontend through cleanup and coordinates parsing, macro and header imports, declaration traversal, base resolution, and forward binding. The header compiles as strict C17 and guards its C++ shim. Existing C++ callers supply the shared header cache, platform path handling, and legacy completion ordering through the C API. A standalone ASan/UBSan C caller repeatedly built, queried, and freed the index. Native and WebAssembly suites passed, and all 36,000 queries across 500 native sessions matched the previous server.
- [x] `cpp_parse.cpp` (3.8k) → C parser and a C++ compatibility adapter. The type and signature rendering helpers now run in `cpp_ast_text.c` in `mep_c`. Native and WebAssembly LSP tests cover default arguments, variadics, pointer spelling, and trailing qualifiers. Template-name discovery, template and qualified-name lookahead, token-range spelling, declaration keyword classification, and operator precedence now run in `cpp_parse_scan.c`. Native and WebAssembly LSP suites passed. Sanitizer-backed comparisons matched the former lookahead and template-name discovery at 1,005,598 positions across 20,000 generated token streams. Declaration, cast, and lambda lookahead and balanced-delimiter and declaration recovery scans also run in C. Both LSP suites passed, and a sanitizer-backed comparison matched the former scans at 1,009,356 positions across 20,000 generated token streams. Token consumption, template closer splitting, constructor argument lookahead, and range-for detection also use the C scanner. Native and WebAssembly LSP suites passed. A separate sanitizer-backed comparison matched constructor and range-for decisions at 1,009,356 positions across 20,000 generated token streams and verified source coordinates after template closer splits. Binary, conditional, assignment, comma, throw, and yield expression parsing now runs in `cpp_parse_expr.c`, using the C++ adapter for node allocation. Native and WebAssembly LSP suites passed. An ASan/UBSan comparison matched ASTs, source ranges, and diagnostics on 12,000 generated expressions. Unary operators, C-style casts, `sizeof` and `alignof`, `delete`, and braced and designated initializers now run in the same C grammar. The adapter still handles speculative type parsing. Native and WebAssembly LSP suites passed, and a second ASan/UBSan comparison matched ASTs, source ranges, and diagnostics on 16,000 generated expressions. Allocation expressions, placement and call arguments, and postfix parsing now run in C. Reusing the expression adapter per parser preserves the WebAssembly stack budget under deep nesting. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, source ranges, and diagnostics on 20,000 generated expressions. Primary expressions now run in C, including literals, qualified-name dispatch, named casts, type queries, grouping, and unary left folds. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, source ranges, and diagnostics on 24,000 generated expressions. The WebAssembly LSP test now uses the editor’s 2 MiB stack budget, and its deep-nesting test still checks parser truncation. Qualified names, template argument spelling, and operator names now run in C. Conversion operators still call the C++ declaration-specifier parser. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, template argument lists, source ranges, and diagnostics on 26,000 generated expressions. Compound statements, branches, loops, jumps, labels, try-blocks, and statement recovery now run in `cpp_parse_stmt.c`. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, source ranges, and diagnostics on 14,000 generated statement sequences. Static assertions, catch-clause structure, module declarations, attribute handling, and requires-clause scanning now run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, source ranges, and diagnostics on 16,000 generated statement and declaration sequences. Declaration sequence traversal and recovery, namespaces and aliases, using declarations and directives, and language linkage now run in C. Native and WebAssembly LSP suites passed, and a separate ASan/UBSan run matched ASTs, source ranges, and diagnostics on 18,000 generated documents. Individual declaration dispatch and standalone or speculative macro fallback now run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, ranges, and diagnostics on 20,000 generated documents. Template declarations, concepts, and template parameter lists now run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, ranges, and diagnostics on 22,000 generated documents. Class and enum parsing now run in C, including base clauses, access defaults, and enumerator values. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, ranges, and diagnostics on 24,000 generated documents. Declaration specifiers now run in C, including type qualifiers, storage flags, fundamental and qualified types, and attribute-like macro handling. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, ranges, and diagnostics on 26,000 generated documents. Declarators and parameter lists now run in `cpp_parse_decl.c`, including pointer and reference prefixes, structured bindings, arrays, function qualifiers, and default parameters. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, ranges, and diagnostics on 28,000 generated documents. Lambdas and type-ids now run in C, including capture expressions, capture bindings, parameter lists, trailing returns, and body parsing. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, ranges, and diagnostics on 30,000 generated documents. Simple declaration assembly, constructor member initializers, function definitions, range-for bindings, and catch parameters now run in C. Native and WebAssembly LSP suites passed. ASan/UBSan comparisons matched ASTs, ranges, and diagnostics on 32,000 documents for declaration assembly and another 8,000 documents covering the final binding changes. The translation-unit driver, unmatched-brace recovery, brace depth for folding, and macro heuristics now run in C. Native and WebAssembly LSP suites passed, and ASan/UBSan comparisons matched ASTs, folding depths, and diagnostics on 10,000 generated translation units. Speculative rollback, diagnostic limits and ranges, and remaining expression dispatch now run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ASTs, folding depths, and diagnostics on 12,000 generated translation units. Parser token storage, AST allocation and ownership, and diagnostic storage now run in `cpp_parse_tree.c`. A standalone C caller passed under ASan/UBSan and verified that the tree owns its text. The native and WebAssembly LSP suites and an ASan/UBSan comparison over 12,000 translation units passed. The C++ tree projection is now in `cpp_ast.cpp`, and `cpp_parse.cpp` was removed.
- [x] `cpp_lsp.{cpp,h}` + `cpp_lsp_test.cpp` (4.0k, used by 5). Scope hit testing, member and name lookup, qualified type lookup, and alias resolution now run in `cpp_lsp_lookup.c`. Native and WebAssembly LSP tests passed, including a regression test for cyclic base scopes. An ASan/UBSan comparison matched 240,000 lookup results against the former implementation. Occurrence hit testing, identifier ranges, literal and comment position checks, documentation comment selection, and Doxygen hover formatting now run in `cpp_lsp_text.c`. Native and WebAssembly LSP suites passed, and ASan/UBSan comparisons matched 48,000 documentation formatting and selection results. Index construction and the remaining public LSP operations still use C++. Index type-base extraction, fundamental spelling checks, and source-range spelling now run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched 90,000 helper results. Return-type and parameter-list rendering now run in C, including variadic packs and default argument spelling from source. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched 50,000 rendering results. Late reference binding and pending base resolution now use the C index queries. The C++ index still owns and updates the symbol counts and scope records. Native and WebAssembly LSP suites passed, and 100 generated native wire sessions matched. Qualified-name traversal and known-type member lookup now run in C. Native and WebAssembly LSP suites passed, and 100 qualified-name and member lookup wire sessions matched. Receiver type inference and identifier-to-type resolution now run in C through AST and index views. Native and WebAssembly LSP suites passed, and 100 native receiver inference sessions matched. Included-header traversal, depth and file limits, and unresolved include tracking now run in C. Header loading and symbol insertion still use index callbacks. Native and WebAssembly LSP suites passed, an ASan/UBSan comparison matched 3,000 generated include graphs, and a live cyclic-header fixture matched wire output. Header cache ownership, nanosecond timestamp checks, file IO, and CRLF line splitting now run in C. The adapter still projects parsed header symbols. Native and WebAssembly LSP suites passed, and live wire comparison matched a cache hit, timestamp reload, deletion, and recreation. Cached headers now parse and collect declarations directly from the C frontend. Their symbols, documentation, macros, and transitive include paths are stored in C. The C++ index still imports those records into its scopes. Native and WebAssembly LSP suites passed, and 100 generated native header sessions matched the previous wire output. External header scope registration and qualified namespace creation now run in C, with the existing index supplying scope and symbol allocation. Native and WebAssembly LSP suites passed, and 100 generated native external scope sessions matched. Qualified symbol spelling and pending base storage, lifetime, and application now run in C. Native and WebAssembly LSP suites passed, and 100 mixed local and header inheritance sessions matched the previous server. Expression traversal, name resolution, and read/write classification now run in C. The C++ adapter inserts occurrences and walks lambda and statement bodies. Native and WebAssembly LSP suites passed, and 100 mixed-expression wire sessions matched. Statement traversal and block-scope placement now run in C. The C++ adapter still creates scopes and records declarations, catch parameters, and labels. Native and WebAssembly LSP suites passed, and 100 mixed-statement wire sessions matched. Declaration traversal, namespace transparency, and module import detection now run in C. The C++ adapter still builds the declaration symbol records. Native and WebAssembly LSP suites passed, and 100 mixed-declaration wire sessions matched. Local auto initializer inference and written-type reference lookup now run in C. The C++ adapter still updates symbol read counts and records occurrences. Native and WebAssembly LSP suites passed, and 100 native initializer sessions matched. Index macro spelling, macro name columns, and occurrence lengths now run in C. Macro hover and outline reuse the same definition and column helpers. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched 80,000 helper results. Tokenizer, preprocessor, cyclic-base lookup, and 51 parser acceptance cases now run directly against the C APIs in `cpp_lsp_frontend_test.c`. The C++ test driver still calls these alongside the feature and compatibility tests. The native and WebAssembly suites passed, and the C frontend tests passed standalone under ASan/UBSan and compiled as strict C17. The diagnostic regression groups now call the C index and diagnostic APIs directly, including syntax recovery, binding hygiene, local idioms, class checks, name checks, header rules, and the realistic quiet-file fixture. The syntax-recovery outline case also runs through the C outline API. Native, WebAssembly, strict C17, and standalone ASan/UBSan checks passed. Document-symbol ordering and nesting, folding, definition, references, signature help, vocabulary, and malformed or deeply nested document tests now exercise the C APIs directly. These cases passed in the native and WebAssembly suites, compiled as strict C17, and passed standalone under ASan/UBSan. The final hover and completion cases, documentation rendering, and real-header fixtures now run through the C APIs. The C suite is `cpp_lsp_test.c` with a C driver. The one compatibility-only C++ AST defaults and signature check remains in `cpp_lsp_compat_test.cpp`. `cpp_lsp.h` exposes the C feature API and guards the existing C++ adapter declarations. Native and WebAssembly suites passed, the header and C tests compiled as strict C17, and the complete C regression suite passed standalone under ASan/UBSan.
- [x] `cpp_lsp_diagnostics.cpp` (861). Parser severity mapping and the `NULL`/nullptr and line-length checks now run in `cpp_lsp_file_diagnostics.c`. The adapter supplies token and line views and receives diagnostic records. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched complete diagnostic output for 6,000 generated documents. Unresolved quoted include reporting, include guard checks, and header using-directive message rendering also run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched full diagnostics for 4,000 generated documents using real include fixtures. Name suggestion ranking for undefined names and missing members now runs in C using bounded Levenshtein distance. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched 40,000 suggestions, including ties and long names. Canonical expression spelling and side-effect analysis now run in `cpp_ast_text.c` through a tree view. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched complete diagnostics for 5,000 generated expression documents. Assignment-in-condition, duplicate-condition, self-assignment, and unused expression result checks also run in C. Native and WebAssembly LSP suites passed, and a separate ASan/UBSan comparison matched complete diagnostics across 7,000 generated documents. Empty-body and unreachable-code checks now run in the C diagnostic module. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched complete diagnostics across 8,000 generated control-flow documents. Non-virtual destructor and member initializer ordering checks now run in C, using declaration and field views. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched complete diagnostics across 5,000 generated class documents. Call arity checks now run in C for resolved functions and methods, including default arguments, variadics, and ambiguous unnamed types. The C++ collector still resolves the call target. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched complete diagnostics across 5,000 generated call documents. Undefined-name candidate filtering, deduplication, suppression threshold, and message rendering now run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched full diagnostic output for 5,000 generated documents. Missing-member filtering and reporting now run in C and share suggestion rendering with undefined-name diagnostics. The C++ adapter supplies whether each receiver class is fully visible. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched 6,000 generated documents. Unused variable and function detection now runs in C using symbol and scope views. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched complete diagnostics across 5,000 generated binding documents. Shadowing detection now runs in C, including enclosing-scope traversal and declaration order. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched complete diagnostics across 6,000 generated scope documents. AST traversal for declaration, statement, and expression diagnostics now runs in C. The adapter supplies tree views and index-dependent call, class, and constructor callbacks. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched complete diagnostics for 13,000 generated class and control-flow documents. Record ownership, parser error ranges, syntax-tree reliability classification, and stable diagnostic sorting now run in C. Native and WebAssembly LSP suites passed, and a combined ASan/UBSan run matched the original diagnostic order and contents across 30,000 generated documents. Diagnostic name counts and the constructor declaration position lookup also run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched 15,000 call, class, and binding documents. Top-level diagnostic pass ordering and reliability gating now run in C. The C++ entry point supplies views and callbacks for the existing index. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched full ordered output across 19,000 generated documents, including real include fixtures. Call target eligibility and constructor initializer scope selection now use C index queries. The C++ adapter still supplies parameter and field records. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched 10,000 generated call and class documents. The former C++ diagnostic translation unit is removed. C now collects and stably orders parse errors, supplies native index and tree data to the checks, and owns diagnostic aggregation. The existing C++ API converts the returned records. Native and WebAssembly suites passed, and 36,000 queries plus diagnostic publications across 500 native sessions matched the previous server. A standalone ASan/UBSan C caller verified destructor, member initializer order, call arity, and undefined-name diagnostics, including record ownership after freeing the index.
- [x] `cpp_lsp_features.cpp` (1.5k). Signature arity, parameter splitting, and parameter name extraction now run in `cpp_lsp_text.c`. Native and WebAssembly LSP suites passed. An ASan/UBSan comparison matched 150,000 results against the former helpers. Call argument counting and signature documentation extraction also run in C. An ASan/UBSan comparison matched 36,000 call and documentation results. Folding now runs in `cpp_lsp_fold.c` using lexer and preprocessor output directly. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched 10,000 folding results. Completion request parsing now runs in C, including context detection, qualifiers, prefixes, and replacement ranges. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched the former parser at every cursor position on 12,000 generated lines. Vocabulary completion filtering and exact lookup now use the C tables directly, and the C++ vector adapters were removed. Native and WebAssembly LSP suites passed. An ASan/UBSan comparison verified the match order for every prefix in the built-in completion tables. Document symbol collection now walks the C frontend tree directly in `cpp_lsp_symbols.c`, including macro entries, type and signature details, and parent indexes. Before migrating ordering, an ASan/UBSan comparison matched complete public outline results on 10,000 generated documents. Ordering now also runs in C. It sorts siblings by source line and remaps parent indexes when macros or declarations move. Native and WebAssembly LSP suites passed with an ordering regression test, and an ASan/UBSan run verified sibling order, parent indexes, and subtree contiguity on 10,000 generated documents. Hover and signature-help overload selection now run in C, with a C++ adapter that supplies arity from symbol details. The native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched 200,000 overload choices. Candidate discovery, signature deduplication, and fallback symbol detail rendering also run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison verified the ordered candidate lists and symbol detail text across 10,000 generated indexes. Constructor lookup for signature help now runs in the C index query code, including typedef traversal and member validation. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched constructor lookups for every symbol in 5,000 generated documents. Signature-help call-site scanning and qualified-name spelling now run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched the previous scanner and spelling at every tested cursor position across 10,000 generated documents. Symbol and macro reference collection, range sorting, and read/write classification now run in C. Native and WebAssembly LSP suites passed. An ASan/UBSan comparison matched the reference API across 50,000 cursor queries, and a live JSON-RPC check passed for references, highlights, and rename. Rename eligibility messages, hover symbol descriptions, and overload notes now render in C. The C++ adapter supplies index metadata and the external basename. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched all three rendering paths across 20,000 generated cases. Quoted include candidate enumeration and filtering now use C filesystem APIs, preserving directory order and legacy suffix matching. Native and WebAssembly LSP suites passed, an ASan/UBSan comparison matched the former filesystem loop, and live JSON-RPC completion verified labels, detail, and edit ranges. Completion candidate traversal now runs in the C index query code, including base scopes, parent scopes, prefix filtering, and name deduplication. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched ordered candidate lists for 100,000 queries on generated scope graphs with cycles. Selection of a definition for a resolved symbol and qualified completion owner lookup now run in the C index query code. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched 30,000 public definition queries. Unknown-receiver candidate discovery and its explanatory notes now run in C for hover and signature help. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched both candidate order and note text for 20,000 queries. Hover cursor classification, qualified-name spelling, and macro description rendering now run in C. Native and WebAssembly LSP suites passed, and an ASan/UBSan comparison matched both paths across 30,000 generated cases. Definition, references, highlights, and rename analysis now run in C against the native index, including include and macro lookup, literal exclusion, and rename eligibility. C++ callers use the same result adapters. The navigation header passed strict C17 compilation, native and WebAssembly suites passed, and all 36,000 queries across 500 native sessions matched the previous server. Hover lookup and rendering now run in C, including overload selection, member guesses, inherited and qualified names, includes, macros, and vocabulary fallback. Signature help reuses the C overload and arity readers. Native and WebAssembly suites passed, 37,000 queries matched across 600 native sessions, and a strict C17 and ASan/UBSan caller verified hover text ownership after index cleanup. Signature help now runs in C, including call-site resolution, constructor and overload selection, macro and standard-vocabulary signatures, guessed members, and parameter documentation. Native and WebAssembly suites passed, 36,800 queries matched across 600 native sessions, and a strict C17 and ASan/UBSan caller verified signature and parameter-documentation ownership after index cleanup. Completion request handling, scope and member lookup, vocabulary and filesystem candidates, labels and documentation, and replacement ranges now run in C. The former feature translation unit is removed. Its C++ result adapters moved to `cpp_lsp.cpp`. The native and WebAssembly suites passed, 36,900 queries matched across 600 native sessions, and a strict C17 and ASan/UBSan caller verified completion kinds, replacement ranges, and ownership after freeing the index.
- [x] `cpp_lsp_server.cpp` (856). Binary stdio setup, the read loop, message framing, and response writes now run in shared `rpc_stdio.c`, also used by the COBOL server. Both native servers matched their former wire output and exit status on normal, invalid, partial, and batched input. Split-frame handshakes also passed with stdin left open. JSON-RPC request parsing and response envelopes now run in `rpc_json.c`, with shared response writers in the COBOL server. Native before-and-after wire comparisons matched both servers, including malformed JSON, duplicate keys, absent and null IDs, and feature queries. The WebAssembly C++ LSP suite passed. Method routing and session lifecycle now run in C, including shutdown, exit, unsupported requests, and completion-item resolution. The C++ adapter still supplies document and feature handlers. The native server matched the former wire output and exit status in 75 dispatch comparisons. The document store, full-text changes, CRLF splitting, and URI-ordered iteration now run in C. The C++ analysis adapter converts stored lines at each request. Native wire output matched across 100 generated sessions covering open, change, close, configuration updates, and document queries. Settings storage, configuration decoding, and initialization capability construction now run in C. The C++ analysis adapter translates the settings into existing options. Native wire output matched across 100 generated initialization and configuration sessions, including malformed settings and out-of-range line lengths. Request position, rename text and reference option decoding now run in C over the parsed JSON values. File URI conversion uses shared C helpers also called by COBOL. Native C++ LSP wire output matched across 100 sessions with encoded paths, malformed positions, and feature queries, and the native COBOL wire smoke check passed. Compile database JSON parsing, command splitting, include flag extraction, and per-file directory selection now run in C. The C++ adapter still handles path normalization and the filesystem cache. Native wire output matched across 100 compile database fixtures with quoted flags, duplicate entries, fallback paths, and malformed files. Compile database discovery, reads, modification-time caching, and conventional include directory discovery now run in C. The adapter still supplies platform path normalization and parent extraction. A live native comparison verified reload after a nanosecond timestamp change and ancestor fallback after removal. Native and WebAssembly LSP suites passed. Diagnostic notifications, close-time clearing, and folding responses now build JSON in C. The server passes diagnostic records and stored document lines directly to the C response writers. Native and WebAssembly LSP suites passed, and wire output matched across 100 generated sessions. Document symbol responses now consume the C outline and build nested JSON directly in C. Native and WebAssembly LSP suites passed, and 500 generated document outlines matched the former wire output byte for byte. References, highlights, prepare-rename, and rename responses now build JSON directly from C reference records, including rename errors and declaration filtering. Native and WebAssembly LSP suites passed, and 3,000 feature queries matched the former wire output. Completion, hover, definition, and signature-help response formatting also runs in C. The C++ server adapter calls existing analysis entry points and supplies their results to the C response writers. Native and WebAssembly LSP suites passed, and 1,200 feature replies matched byte for byte. The executable entry point and document lifecycle now live in `cpp_lsp_server.c`. The former server source was removed. `cpp_lsp_server_analysis.cpp` still bridges platform path handling and the C++ index and feature APIs. The native server built successfully and matched wire output and exit status across 50 mixed-method sessions. Document analysis options now assemble in C, preserving configured include directory order before discovered paths. The adapter still provides platform path primitives and converts the options for the old analysis API. Native wire output matched across 60 include precedence and document options sessions. POSIX path normalization, parent extraction, and filename extraction now use C. The Windows build still uses the C++ path primitives. An ASan/UBSan comparison matched 50,000 generated POSIX path pairs, the native include wire comparison passed, and native and WebAssembly LSP suites passed. The C server now owns analysis option preparation and cleanup before calling the analysis bridge. Native and WebAssembly LSP suites passed, and 300 mixed native analysis replies matched the previous server. Windows path semantics still use the compatibility adapter. The server now builds the C index and passes native document and feature records directly to the C response writers. The C analysis bridge supersedes the former C++ analysis translation unit. The executable no longer links the C++ parser or feature adapters. It still links a small C++ compatibility module for legacy macro completion ordering and Windows path spelling. Native and WebAssembly suites passed, 36,900 queries matched across 600 native sessions, and unopened-document queries and 50 edits with configuration updates matched the previous server.
- [x] `cpp_lsp_vocab.cpp` (564) → `cpp_lsp_vocab.{c,h}` in `mep_c`. Existing C++ callers use inline compatibility adapters. Native and WebAssembly LSP suites passed. An ASan/UBSan comparison matched all curated tables, standard type members, and generated-name lookups.

### `crystal` (39.7k lines)

- [x] `crystal_lsp_stdlib.{cpp,h}` (17.3k) → C data and a C17 header. All 17,262 table rows are byte-identical, and regeneration from Crystal 1.19.1 reproduced the C file exactly. The server built at `-O0`, and both Crystal suites passed.
- [~] `crystal_syntax.{cpp,h}` (3.3k). C owns shared token, keyword, and number IDs and spellings, operator classification, and the plain keyword lookup. C++ still scans and owns tokens. UTF-8 decoding, encoding, character counting, and literal inspection also run in C. The server and both suites passed at `-O0`, and 51 parser comparisons matched the previous version, including malformed UTF-8. C now also converts binary, octal, and hexadecimal integers to decimal and checks signed and unsigned integer bounds using the shared 128-bit arithmetic. C also recognizes radix prefixes and type suffixes. The server and both suites passed at `-O0`, and 702 numeric parser comparisons matched the previous implementation. Identifier boundaries, constant capitalization, magic identifiers, and keyword-prefix exceptions now use C. Whitespace, newline runs, and continuation handling now use C. Both suites passed at `-O0`, and 151 identifier and whitespace parser comparisons matched the previous implementation. C now parses byte and Unicode escapes, including surrogate and range validation and braced escape separators. Percent literal selection, matched delimiters, and regex modifier scanning now run in C. Both suites passed at `-O0`, and 152 delimiter, escape, and regex parser comparisons matched the previous implementation. C now matches heredoc terminator lines and scans escaped and nested string and symbol array entries. Plain string spans, delimiter events, and common string escape decisions also use C. Both suites passed at `-O0`, and 124 heredoc, literal, and array parser comparisons matched the previous implementation. Fixed punctuation and longest-match operators now scan in C, including the heredoc opener and leading-dot error boundary. Both suites passed at `-O0`, and 333 operator parser comparisons matched the previous implementation. C now classifies contextual slash, sign, and colon operators, including regex, signed literal, and symbol boundaries. Operator symbols and identifier and variable tail scanning now use C. Both suites passed at `-O0`, and 240 contextual operator and symbol parser comparisons matched the previous implementation. C now scans comment boundaries, classifies doc and token comment handling, and reads source-location pragma filenames and numeric coordinates. C also recognizes macro block keywords and percent literals, retaining boundary and beginning-of-line rules. Both suites passed at `-O0`, and 61 macro and comment parser comparisons matched the previous implementation. C also recognizes identifier and setter names from UTF-8 text. Verified with the shared Crystal parser batch. Macro scanner scalar state and defaults live in C. The C++ adapter still owns delimiter and heredoc payloads. C also owns delimiter scalar state and delimiter matching. Both Crystal suites passed at `-O0`. Escaped macro control nesting and macro comment scanning now run in C. C also recognizes macro end and enum boundaries and decides when the literal scanner stops. Both Crystal suites passed at `-O0`. Macro delimiter nesting, brace restoration decisions, and ordinary character whitespace state now run in C. C also handles macro escapes, quotes, and percent-delimiter classification. Both Crystal suites passed at `-O0`. C drives the complete macro literal body loop. The lexer adapter supplies cursor primitives, keyword probes, and delimiter and heredoc payload operations. Both Crystal suites passed at `-O0`. Macro token dispatch now runs entirely in C, with token payload construction in the adapter. Both Crystal suites passed at `-O0`. Ordinary and macro heredoc opener recognition and validation now share a C scanner. C also scans octal and Unicode escapes for characters and strings. Both Crystal suites passed at `-O0`. Quoted symbol scanning and escape decoding now run in C. C also scans character literals and selects their diagnostics. Both Crystal suites passed at `-O0`. C now handles string token escape decoding, regex escapes, and continued escaped newlines. C also scans string token boundaries, including delimiter nesting, interpolation starts, and heredoc endings. Both Crystal suites passed at `-O0`. C scans numeric literal bodies, including radix prefixes, separators, exponent markers, and suffixes. C also selects numeric types, checks integer bounds, and chooses suffix diagnostics. Both Crystal suites passed at `-O0`. C now sequences comments, location pragmas, and documentation comment eligibility before token dispatch. C also classifies the leading character for ordinary token dispatch. Both Crystal suites passed at `-O0`. Sigil token scanning for instance, class, and global variables, annotation openers, and match indexes now runs in C. C also scans location pragma forms and selects their diagnostics. Both Crystal suites passed at `-O0`. C now owns cursor position, UTF-8 lookahead, backward movement, and location stack bookkeeping. C also owns and copies token spelling, string value, and documentation buffers. Both Crystal suites passed at `-O0`. C now stores token spans, character values, and flags, and applies token reset and partial-copy rules. C also owns and copies heredoc delimiter identifiers. Both Crystal suites passed at `-O0`. The macro heredoc queue and interpolation delimiter stack use C-owned arrays. C also handles macro and percent-array whitespace and lexer token skip loops. Both Crystal suites passed at `-O0`. Quoted opener and physical line dispatch now run in C. C also normalizes numeric token text directly into the token buffer. Both Crystal suites passed at `-O0`. C now drives complete identifier, constant, and keyword scanning, including suffixes and regex flag preservation. C also routes ordinary operators to heredoc, regex, symbol, number, or direct token handling. Both Crystal suites passed at `-O0`. The ordinary lexer heredoc queue now uses C-owned delimiter and item records. Both Crystal suites passed at `-O0`.
- [~] `crystal_ast.{cpp,h}` (1.0k). C owns node storage, stable allocation, cleanup, kind IDs, and kind spelling. C++ still constructs the existing node payloads. The server and both Crystal suites passed at `-O0`, 41 AST dumps matched, and a strict C17 ASan/UBSan caller verified 8,192 aligned allocations and reverse-order cleanup. C now resolves inherited start and end locations and classifies unary nodes, documentation attachment, and visibility forwarding. C also computes UTF-8 name widths and escapes AST dump strings. Both suites passed at `-O0`, and 60 source-location, visibility, and literal AST dump comparisons matched the previous parser. C now traverses and renders AST dumps, including locations, indentation, and hash and named-tuple entries. C++ still projects node fields. Both Crystal suites passed at `-O0`, and 405 parser and AST dump comparisons matched.
- [~] `crystal_parser.{cpp,h}` (6.9k). C selects binary operator precedence and associativity and drives the precedence loops. C++ supplies token movement, AST construction, and cursor rewind for signed literals. Both suites passed at `-O0`, and 405 parser and AST dump comparisons matched. The C additive precedence loop also recognizes signed-number tokens and routes them through the existing rewind behavior. C also drives prefix and range parsing and classifies range endpoints and statement terminators. Both suites passed at `-O0`, and 172 additive, prefix, and range parser comparisons matched. C now sequences ternary branches and expression lists, including the first statement separator and nested ternary associativity. C classifies postfix control flow and expression terminators. The shared Debug batch passed all 1,189 Crystal checks at `-O0`, and 35 focused parser comparisons matched. C now also selects assignment actions, identifies assignable node kinds, and classifies scope isolation for assignment values. C now drives type lookahead across input and output types, namespaced paths, and type suffixes. The shared Debug batch passed all 1,189 Crystal checks at `-O0` and matched 37 focused parser comparisons. C now validates and trims heredoc line indentation, including interpolation boundaries and short blank lines. Both Crystal suites passed at `-O0`. C assembles heredoc text and interpolation pieces before the parser adapter builds AST nodes. C also drives delimiter token sequencing and selects the unterminated literal diagnostic. C collects plain string and heredoc text directly, avoiding intermediate AST nodes for non-interpolated heredocs. The Debug literal batch passed all 1,189 Crystal checks at `-O0`. C now sequences array, tuple, named tuple, and hash elements and separators, including splats, and drives percent string and symbol array token consumption. The Debug collection batch passed all 1,189 Crystal checks at `-O0`. C now drives case and select branch sequencing and the outer case condition loop. C validates exhaustive branches, exhaustive expressions, and select clauses. The Debug branch batch passed all 1,189 Crystal checks at `-O0`. C also sequences tuple patterns, classifies when separators and underscore diagnostics, and checks constant patterns and structural equality for duplicate clauses. The Debug pattern batch passed all 1,189 Crystal checks at `-O0`. C now renders duplicate when diagnostics, including nested patterns and escaped literals. Both Crystal suites passed at `-O0`. C now also sequences if, unless, while, and until bodies, else and elsif branches, and closing end tokens. The Debug control-flow batch passed all 1,189 Crystal checks at `-O0`. C now sequences exception handler clauses, validates rescue ordering and the presence of a rescue before else, and parses rescue headers with optional bindings and type alternatives. The Debug exception batch passed all 1,189 Crystal checks at `-O0`. C now sequences declaration type parameters and checks duplicate names, multiple splats, and empty lists. C also drives class, module, and annotation declarations, including superclass parsing and statement end decisions. The Debug declaration batch passed all 1,189 Crystal checks at `-O0`. C now also drives enum and foreign library header and body sequencing, classifies members by token and keyword, and selects optional enum base types. The Debug enum and library batch passed all 1,189 Crystal checks at `-O0`. C now sequences C struct and union fields, includes, and macro members, including comma-separated field names. It also drives foreign function parameter lists, including varargs and mandatory names for top-level declarations. The Debug foreign declaration batch passed all 1,189 Crystal checks at `-O0`. C also sequences foreign function names, optional external names, return types, and signature termination, and detects duplicate parameter names. The Debug foreign signature batch passed all 1,189 Crystal checks at `-O0`. C now sequences external variable aliases and types and renders lowercase-name diagnostics. Both Crystal suites passed at `-O0`. C also drives union and bare proc input type list continuations and sequences metaclass, nilable, pointer, and static array suffixes. The Debug type grammar batch passed all 1,189 Crystal checks at `-O0`. C now sequences named and positional generic type arguments, checks whether a positional list can become proc input types, and dispatches atomic type forms. The Debug generic and atomic type batch passed all 1,189 Crystal checks at `-O0`. C now sequences parenthesized types, distinguishes grouped types from proc signatures with arrows inside or outside parentheses, and traverses namespaced path segments. The Debug grouped type and path batch passed all 1,189 Crystal checks at `-O0`. C now also sequences comma-separated union type entries in tuple types and proc pointers and argument expressions in typeof. The Debug comma-list batch passed all 1,189 Crystal checks at `-O0`. C shares argument name validation across foreign function parameters, named type arguments, named call arguments, and named tuple duplicate keys. The Debug argument name batch passed all 1,189 Crystal checks at `-O0`. C now drives named call argument continuation across commas, newlines, and closing tokens, and handles positional splat and out argument rules. The Debug call argument batch passed all 1,189 Crystal checks at `-O0`. C also drives parenthesized and command-style call argument lists, including transitions to named and block arguments. The Debug call list batch passed all 1,189 Crystal checks at `-O0`. C now classifies command-style argument starts, including operator spacing, beginless ranges, and keyword lookahead. It also selects parenthesized and command-style call entry, handles do after a space, and recognizes attached block argument prefixes. The Debug call entry batch passed all 1,189 Crystal checks at `-O0`. C now sequences explicit and shorthand block arguments, including percent methods after a dot, and classifies special receiver methods for shorthand and implicit-self calls. The Debug block argument batch passed all 1,189 Crystal checks at `-O0`. Explicit receiver calls and method declaration validation now share the C special-method classifier. C also selects receiver suffixes, newline chaining eligibility, and method assignment forms. The Debug receiver batch passed all 1,189 Crystal checks at `-O0`. C now also sequences receiver setter arguments, including parenthesized splats, and bracket receiver suffixes, including the question suffix. The Debug setter and index batch passed all 1,189 Crystal checks at `-O0`. C now sequences block parameter lists and nested destructuring, tracks splats and separator rules, and selects do or brace blocks while enforcing the existing block argument conflict. The Debug block grammar batch passed all 1,189 Crystal checks at `-O0`. C now owns block parameter name tracking across nested destructuring and shares the reserved parameter keyword rules with method declarations. C also sequences method free variables and shares unique-name tracking with block and type parameters. The Debug parameter name batch passed all 1,189 Crystal checks at `-O0`. C now classifies method and macro parameter prefixes and validates default values, splat ordering, and duplicate internal and external parameter names. The Debug method parameter batch passed all 1,189 Crystal checks at `-O0`. C now drives the shared method and macro parameter list loop, tracking defaults, splat index, separators, and block parameter termination. C also validates setter arity, setter block restrictions, and parameters after a bare splat. The Debug declared parameter batch passed all 1,189 Crystal checks at `-O0`. C now sequences method return types, forall clauses, and body entry for abstract, empty, and nonempty methods. C also drives macro body token traversal, including trim state and nested control termination. The Debug method and macro body batch passed all 1,189 Crystal checks at `-O0`. C now selects macro control forms and detects branch or end tags, with shared nested body handling for for, begin, and verbatim. C also drives macro if and unless branches, inline conditions, and closing tags. The Debug macro control batch passed all 1,189 Crystal checks at `-O0`. C now sequences macro for bindings and fresh-variable indices and recognizes macro expression splats and whitespace trim markers. The Debug macro list batch passed all 1,189 Crystal checks at `-O0`. C now parses global match indices with Int32 range checks, resolves the __DIR__ literal text, selects numeric and intrinsic type arguments, and validates offsetof operands. The Debug literal and intrinsic batch passed all 1,189 Crystal checks at `-O0`. C now sequences parenthesized size, alignment, offset, and pointer intrinsic operands and delimiters. The Debug intrinsic grammar batch passed all 1,189 Crystal checks at `-O0`. C now handles whitespace-aware colon and sign lookahead through the existing UTF-8 cursor, sequences variable declaration types and optional initializers, and distinguishes hash, tuple, and named tuple forms after the first brace-literal operand. The Debug declaration and brace literal batch passed all 1,189 Crystal checks at `-O0`. C now sequences collection type clauses, including hash key and value types, selects missing-type diagnostics for empty collections, and classifies typed brace literals. The Debug typed collection batch passed all 1,189 Crystal checks at `-O0`. C now sequences parenthesized expression lists, including empty groups and statement separators, selects the control expression value shape, and tracks yield arity. The Debug expression batch passed all 1,189 Crystal checks at `-O0`.
- [~] `crystal_format_internal.h` (482). C owns initialization and storage of scalar formatter layout state. The C++ adapter still owns AST, token, and container state. The shared Debug batch passed 1,129 formatter checks and 60 LSP checks at `-O0`. Scoped indentation, written columns, and line and continuation state updates now run in C. Both Crystal suites passed at `-O0`. C now owns the output, current-line, and last-write buffers using the shared Str implementation. Both Crystal suites passed at `-O0`. Alignment records, heredoc fixes, and comment columns also use C-owned arrays. Both Crystal suites passed at `-O0`. C now owns open documentation fence state and completed fence ranges. C also owns trailing-whitespace preservation markers and merges them from nested formatting. Both Crystal suites passed at `-O0`. C now tracks same-line hash entries and pending assignment alignment. C also owns the formatter variable scope stack and names. Nested formatting projects the scopes into the existing parser. Both Crystal suites passed at `-O0`. C owns stable heredoc queue records and their cleanup. The token adapter still copies and destroys the lexer token. C also owns the source copy borrowed by the lexer. Both Crystal suites passed at `-O0`.
- [~] `crystal_lsp_analysis.{cpp,h}` (1.2k). C converts character columns to byte offsets, constructs and compares source ranges, and selects the innermost scope containing the cursor. Both Crystal suites passed at `-O0`. Base-type normalization is shared C code used by analysis and standard-library lookup. Both Crystal suites passed at `-O0`. C classifies literal types, scans definition headers across multiline arguments and quotes, and renders type annotations through AST access callbacks. Both Crystal suites passed at `-O0`. Scope-local binding maps, closure-aware lookup, and visible binding enumeration now run in C. Enumeration preserves per-scope name order and definition-before-cursor and shadowing rules. Both Crystal suites passed at `-O0`. C now joins input, records the original parse error, and drives bounded line-blanking and missing-end recovery using one editable source buffer. Both Crystal suites passed at `-O0`. Recursive inference for collections, casts, expressions, locals, constructors, and file-defined call return types now runs in C over the existing AST and analysis records. Both Crystal suites passed at `-O0`. C stores local occurrences once, preserves parser-provided local read counts, and supports both document-order cursor inspection and ordered local reference queries. Both Crystal suites passed at `-O0`. Statement-list traversal, unreachable-code tracking, and block argument destructuring traversal run in C. Both Crystal suites passed at `-O0`. C now drives parameter binding order, including defaults, double splats, and block arguments, and determines whether the declaration has an abstract or empty body. C also calculates argument name ranges, including declarations that have separate external and internal names. Both Crystal suites passed at `-O0`. C now drives assignment and typed-declaration analysis, including visitation order and selection of local, constant, and member bindings. C also drives call traversal and propagates macro visibility through enclosing closure scopes. Both Crystal suites passed at `-O0`. C now orchestrates block parameter, destructuring, and body traversal and checks shadowing from the parent scope. C also drives method, proc, macro, and foreign-function traversal, including parameter and body scope order. Both Crystal suites passed at `-O0`. C now classifies and drives type declarations, alias traversal, and enum member collection. C also controls rescue type and body visitation and locates exception binding names in source. Both Crystal suites passed at `-O0`. C now dispatches the analysis walk by AST node kind, using adapters for node payload access and record construction. C also decodes parser warning messages and maps their locations to diagnostic ranges. Both Crystal suites passed at `-O0`. C now orders and visits fallback AST children. Nodes without source locations retain the legacy ordering adapter. C recognizes accessor macros and emits getter, setter, and backing-variable names and signatures. Both Crystal suites passed at `-O0`. C now drives record macro recognition and getter emission and shares field handling with accessor macros. C also owns the nested type owner stack and joins qualified declaration names. Both Crystal suites passed at `-O0`. C owns named occurrences and their name and owner text. Navigation and reference queries read these records in insertion order. Both Crystal suites passed at `-O0`.
- [~] `crystal_format.{cpp,h}` + `crystal_format_test.cpp` (2.4k). Unicode whitespace trimming, character-offset helpers, and both line-splitting modes now run in `crystal_format_text.c`. The shared Debug batch passed all 1,189 Crystal checks at `-O0`. C groups and computes padding for assignments, hash entries, case arms, and trailing comments. C also computes and applies the heredoc indent changes through line access callbacks. The shared Debug batch passed all 1,189 Crystal checks at `-O0`. C normalizes comments, compares whitespace-insensitive macro text, and checks source locations for the formatting proof. C also joins the final lines, honoring whitespace preservation for literals and heredocs. The shared Debug batch passed all 1,189 Crystal checks at `-O0`. C drives layout and the reparse, tree, and comment checks, with C++ callbacks for layout and AST access. Both Crystal suites passed at `-O0` (1,189 checks). The formatter fixture and CLI runner is now `crystal_format_test.c` and calls the C result API. Both suites passed at `-O0`, and six CLI inputs matched prior stdout, stderr, and exit status. C also handles newline consumption and semicolon skipping. Both Crystal suites passed at `-O0`. C now drives core whitespace skipping, continuation indentation, and comment spacing. C also normalizes comment text and classifies documentation code fences. Both Crystal suites passed at `-O0`. C now sequences comment output and following-newline consumption. C also drives final output post-processing and assembly. Both Crystal suites passed at `-O0`. Fenced documentation code extraction and comment-column measurement now run in C. C also sequences fenced code reformatting and restoration. Both Crystal suites passed at `-O0`.
- [~] `crystal_format_call.cpp` (1.9k). C drives positional argument layout, including indentation, commas, heredocs, comments, and line continuations, and sequences positional, named, and block arguments. Both Crystal suites passed at `-O0`. C also handles closing parentheses, trailing commas, named-argument separators, and block-argument punctuation. Both Crystal suites passed at `-O0`. C now drives binary operator layout, including multiline indentation and logical compound assignments. C sequences assignment value layout and numeric alignment. Both Crystal suites passed at `-O0`. C now lays out control-expression arguments and distinguishes explicit tuples from parser-synthesized tuples. C also sequences yield and multiple-assignment values. Both Crystal suites passed at `-O0`. C now decides numeric case-arm alignment and formats comma-separated arm conditions. C also drives select arm separators, inline or nested bodies, and else sequencing. Both Crystal suites passed at `-O0`. C now selects inline and nested case-arm bodies and records alignment eligibility. C also sequences case arms and chooses inline or nested else layout. Both Crystal suites passed at `-O0`. C now sequences explicit, implicit, and suffix exception handlers and their rescue, else, and ensure clauses, including rescue variable and union type layout. Both Crystal suites passed at `-O0`. C now shares proc pointer and proc literal argument-list layout, preserving their distinct token advancement rules. C also sequences return-type and proc-body layout, including inline, nested, brace, and do-block forms. Both Crystal suites passed at `-O0`. C now sequences type-parameter list layout, including splats and trailing commas, as well as annotation closing and typed declaration initializers. C also sequences class, module, enum, library, and foreign struct and union declarations. The shared Debug batch passed 1,129 formatter checks and 60 LSP checks at `-O0`. Inline assembly layout now runs in C, including section selection, separator handling, operand-list spacing, and indentation. The shared Debug batch passed 1,129 formatter checks and 60 LSP checks at `-O0`. Comma-separated field declarations, external variable aliases, type aliases and typedefs, and uninitialized declaration layout now run in C. C also handles proc pointer and inline assembly operand layout. The shared Debug batch passed 1,129 formatter checks and 60 LSP checks at `-O0`. C selects do, brace, and shorthand block layout and handles comma comments and brace body breaks. Both Crystal suites passed at `-O0`. Block parameter formatting, including splats, destructuring, and separators, now runs in C. C also handles call argument opening, redundant empty parentheses, and trailing newline decisions. Both Crystal suites passed at `-O0`. Call block placement, comma comments, and closing-parenthesis sequencing now run in C. C also sequences indexed, parenthesized, and bare setter calls. Both Crystal suites passed at `-O0`. Bracket-call closing layout now runs in C, including trailing commas, comments, shorthand blocks, optional indexing, and assignments. C also handles infix call spacing and right-operand wrapping. The shared Debug batch passed all 1,189 checks at `-O0`. Receiver and dot continuation indentation, special call names, and operator spacing classification now run in C. C also classifies bracket calls, implicit receivers, and argument unwrapping. Both Crystal suites passed at `-O0`.
- [~] `crystal_format_visit.cpp` (2.5k). C drives collection literal layout, including opening and closing delimiters, commas, comments, heredocs, and element indentation. The shared Debug batch passed 1,129 formatter checks and 60 LSP checks at `-O0`. Percent string and symbol array spacing and indentation now run in C. C also sequences hash and named tuple entry separators and alignment. Both Crystal suites passed at `-O0`. Shared type parentheses, qualified paths, and pointer suffix emission now run in C. C also handles tuple and named tuple type separators and brace spacing. The shared Debug batch passed 1,129 formatter checks and 60 LSP checks at `-O0`. Union separators, nilable suffixes, and operand continuation indentation now run in C. C also sequences conditional branches and nested block endings. Both Crystal suites passed at `-O0`. Nested body layout now runs in C, including empty bodies, indentation, and closing-line spacing. C also handles definition-parameter commas, comments, and line breaks. Both Crystal suites passed at `-O0`. Definition parameter sequencing now runs in C, including positional, splat, block, implicit block, and variadic arguments. C also handles parameter annotation spacing and line breaks. Both Crystal suites passed at `-O0`. Method definition return types, forall variables, and abstract body selection are sequenced by C. C also handles foreign function aliases and signature sequencing. Both Crystal suites passed at `-O0`. Macro body selection and empty macro termination now run in C. C also escapes macro literal backslashes for nested formatting and identifies lines whose trailing whitespace must be preserved. Both Crystal suites passed at `-O0`. Macro expression delimiters, spacing, indentation, and state restoration are sequenced by C. C also drives macro for-loop opening and ending tags. Both Crystal suites passed at `-O0`. Macro conditional branch and closing-tag sequencing now run in C. C also handles verbatim macro tags. Both Crystal suites passed at `-O0`. Macro variable argument lists share the C comma and whitespace rules used by tuple types. C also handles proc type parentheses, commas, and arrow placement. Both Crystal suites passed at `-O0`. String literal bidirectional-control escaping now runs in C. C also sequences string body and interpolation tokens. Both Crystal suites passed at `-O0`. Interpolated string and heredoc part sequencing now run in C. C also scans regex modifiers and whitespace before continuation markers. Both Crystal suites passed at `-O0`. Expression list semicolons, comments, blank lines, and next-expression indentation now run in C. C also handles multi-expression parentheses and begin/end layout. Both Crystal suites passed at `-O0`. Assignment groups and blank-line rules between declarations now use C. C also handles single-expression parenthesis layout. Both Crystal suites passed at `-O0`. Primitive literal, variable, and magic-constant formatting is dispatched by C. C also selects builtin call spellings and argument forms. Both Crystal suites passed at `-O0`. Ternary, range, and instance-variable access delimiters and spacing now run in C. C also selects control, loop, and declaration keywords and logical and splat operators. Both Crystal suites passed at `-O0`. Parameter names, restrictions, default values, and enum-member separator handling are sequenced by C. C also drives nilable, nested pointer, and static array type suffix layout. Both Crystal suites passed at `-O0`. Generic type qualification, argument parentheses, and trailing commas are sequenced by C. The shared Debug batch passed 1,129 formatter checks and 60 LSP checks at `-O0`.
- [~] `crystal_lsp.{cpp,h}` + `crystal_lsp_test.cpp` (1.8k). C owns fold selection, closing-line handling, comment runs, sorting, and deduplication in `crystal_lsp_folds.c`. The C++ adapter supplies AST children and source ranges. Both Crystal suites passed at `-O0`. C also extracts completion word and prefix bounds and validates rename spelling, including automatic instance and class sigils. Negative completion columns are clamped to the beginning of the line. Both suites passed at `-O0`. C scans signature-help call sites, extracts receiver text for signatures and completion, and splits nested signature parameters and type ancestors. Both Crystal suites passed at `-O0`. C also builds document outline rows, including classification, names, parent links, and range validation. Both suites passed at `-O0`. C selects the local or named occurrence at the cursor and matches and deduplicates named references for navigation, highlighting, and rename. Both Crystal suites passed at `-O0`. C checks named rename eligibility, narrows path selections, and adjusts replacements for getter declarations. Rename reuses one document analysis. Both suites passed at `-O0`. C now looks up standard-library types and owner ranges directly in sorted tables. A C17 check matched all 729 exact and normalized type lookups and every owner span across 13,204 methods and 3,329 constants. Both suites passed at `-O0`. C now resolves member-variable definitions and selects type sources in declaration, getter, and assignment order. C also filters and deduplicates member-variable completion candidates in source order. Both Crystal suites passed at `-O0`. C now owns shared completion filtering, deduplication, kind mapping, sort labels, and keyword enumeration. C also emits standard-library top-level types and immediate namespace members and constants. Both Crystal suites passed at `-O0`. C also renders standard-library signatures, completion documentation, and method and variable hover text. C also emits signature-help overloads and selects the active overload by parameter count. Both Crystal suites passed at `-O0`. C now parses receiver chains, classifies the initial literal or type, and drives chained method return lookup. C also selects method return types, including constructor and self-type handling. Both Crystal suites passed at `-O0`. C walks type ancestry and selects inherited methods across file, workspace, and standard-library definitions, preserving standard overloads and constructor fallback. Both Crystal suites passed at `-O0`. C now chooses type and constant targets and renders their hover text in file, workspace, and standard-library search order. C also selects named method targets using receiver, enclosing type, and top-level fallback rules. Both Crystal suites passed at `-O0`. C owns workspace definition storage, file replacement, and included-type lists. The server built and both Crystal suites passed at `-O0`. C collects workspace include declarations under their enclosing types and builds replacement records before swapping a file’s index entries. The server and both Crystal suites passed at `-O0`, and six workspace wire responses matched the previous server. C now selects file and workspace completion candidates by context and emits standard-library method candidates. C also routes completion contexts and sequences each context’s candidate sources. Both Crystal suites passed at `-O0`. C now routes hover and go-to-definition requests across local variables, methods, types, and member variables. Both Crystal suites passed at `-O0`. C now validates and emits rename edits directly from named and local occurrence stores. Reference queries share the same C occurrence selection. Both Crystal suites passed at `-O0`. The test executable entry point and parser dump CLI now run in C, with a C++ adapter for parser output and the existing fixtures. Both suites passed at `-O0`, and nine parser CLI inputs matched.
- [x] `crystal_lsp_diagnostics.cpp` (188) → removed and replaced by a C diagnostic driver. C handles warning and error ranges, unused names and macro visibility, shadow and unreachable hints, relative require resolution, and CLI rendering. C++ projects parser and analysis records and supplies filesystem probes. The Crystal server built at `-O0`, both suites passed, and 36 CLI comparisons matched the previous server. The C server now consumes raw diagnostic records for both lint output and wire notifications. Both Crystal suites passed at `-O0`, and five inputs matched in both interfaces.
- [x] `crystal_lsp_format.cpp` (40) → removed and replaced by the C formatting-edit driver. C joins the input, invokes the formatter, compares common lines, and builds the replacement and edit range. The existing Crystal LSP adapter supplies the formatter and projects the edit. The server built at `-O0`, and all 1,129 formatter and 60 LSP checks passed. The C driver now calls the C formatter API directly, and the wire server handles formatting without constructing C++ document lines. Both suites passed at `-O0`, and nine formatting requests matched the previous server.
- [x] `crystal_lsp_server.cpp` (671) → C entry point and server. C owns CLI handling, JSON-RPC, request decoding and routing, lifecycle, open documents, workspace traversal, and every result payload. The C++ analysis adapter projects rows from the existing Crystal analysis and formatter APIs. The server and both suites passed at `-O0`. The final coordinator matched 66 framed inputs and a lint case byte for byte, covering missing parameters, document changes, workspace use, and shutdown. Folding requests now stream C fold records directly into C wire serialization. Both Crystal suites passed at `-O0`, and five folding requests matched the prior server. Document symbols now flow directly from the C outline builder to C wire serialization. Both Crystal suites passed at `-O0`, and six document symbol requests matched the previous server. References and document highlights now serialize directly from the C occurrence collector. Both Crystal suites passed at `-O0`, and 18 wire responses matched the previous server. Rename and prepare-rename now serialize directly from C selection and edit records, including C error rendering. Both Crystal suites passed at `-O0`, and 15 wire responses matched. Hover and go-to-definition results now stream directly to C serialization. Both Crystal suites passed at `-O0`, and 18 wire responses matched. Signature-help labels and parameters now stream directly into C wire replies. Both Crystal suites passed at `-O0`, and nine signature-help responses matched. Completion candidates now stream into C wire serialization, and the C++ query dispatcher was removed. Both Crystal suites passed at `-O0`, and 11 completion responses matched. The C server now owns the workspace lifecycle and calls the parser bridge directly. The remaining C++ server adapter was removed. Both suites passed at `-O0`, and a workspace startup and editing transcript with five feature responses matched.

### `csharp` (64.3k lines)

- [x] `csharp_lsp_bcl.{cpp,h}` (23.9k) → generated C tables and a C-compatible header. All 1,874 type rows and 21,895 member rows are unchanged. Regeneration from .NET reference pack 10.0.10 reproduced the C file byte for byte. All 94 C# LSP checks passed at `-O0`.
- [x] `csharp_syntax_factory.{cpp,h}` (2.8k) → generated C constructors and node metadata. C assembles slots and Boolean flags for 248 constructors and owns field slots, syntax classes, inheritance, and trivia predicates. The C++ adapter preserves the existing factory signatures and allocates green nodes. Constructor names and all 321 metadata rows matched the previous generated factory. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`.
- [x] `csharp_syntax.{cpp,h}` (1.2k) → C syntax runtime in `mep_c` and a C++ compatibility shim. C serves syntax kind spellings and diagnostic messages and severities from the generated tables. C also formats diagnostic IDs, substitutes arguments, and unescapes braces. The Debug C# LSP and formatter suites passed at `-O0`. An ASan/UBSan comparison matched all 65,536 kind and error identifiers and 880 diagnostic formatting cases. C now performs UTF-8 and UTF-16 conversion, including replacement of malformed input. An ASan/UBSan comparison matched 171,072 conversions against the previous implementation. C now owns aligned arena blocks and thread-local current arena state. The existing C++ builder owners are destroyed before arena storage is freed. The Debug text and arena batch passed all 94 C# LSP checks and 325 formatter cases at `-O0`. A C17 ASan/UBSan harness verified aligned allocation, retained data, nested current arena state, overflow handling, and reuse. C now traverses green tree terminal slots in both directions, handles missing slots, derives leading and trailing trivia widths, and drives preorder enumeration with immediate list flattening. The Debug green tree traversal batch passed all 94 LSP checks and 325 formatter cases at `-O0`. C now recursively flattens syntax list builder inputs, searches list and builder node kinds, and owns builder buffers and their arena cleanup. The existing C++ builders still expose typed slots and pool handles. The Debug list builder batch passed all 94 LSP checks and 325 formatter cases at `-O0`. C now aggregates child widths and inherited flags for node and list construction and derives token widths and flags when trivia is attached or replaced. The Debug token metadata batch passed all 94 LSP checks and 325 formatter cases at `-O0`. C now copies and replaces green node slots during metadata collection and copies or appends diagnostic records. The Debug C# LSP and formatter suites passed at `-O0` with these changes. C now applies intrinsic structured-trivia, directive, and skipped-text flags during node and trivia construction. C now tracks free list builders in the arena-backed pool, preserving LIFO reuse. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. C now controls separated-list indexes, range copying and flattening, and empty, singleton, or full list creation. C now also decides when to reuse or rebuild tokens and nodes after trivia or slot replacement and classifies token kinds with fixed text. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. C now copies UTF-16 slices into the arena, classifies comment trivia, and selects canonical text for fixed-spelling tokens. The construction batch passed 94 LSP checks and 325 formatter cases at `-O0`. Green nodes now use a shared C-compatible storage layout with explicit UTF-16 slices. C allocates, initializes, and clones nodes in the arena. C++ callers use views for text and value text. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. C now constructs tokens, trivia, and slotted nodes directly, attaches diagnostics, and replaces slots and trivia without C++ construction callbacks. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. Terminal and trivia lookup, preorder traversal, builder appends, and list materialization now read the shared node and builder layouts directly in C. C++ projects the traversal output into its existing vector API. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. The final cutover moved fixed, missing, contextual, and value-bearing token construction and the shared space trivia into C. The C header compiled in a strict C17 ASan/UBSan caller that exercised allocation, token and trivia construction, slot traversal, and copy-on-write replacement. Both Debug suites passed at `-O0`, and the standalone server passed a lint smoke check.
- [~] `csharp_parser_internal.h` (629, used by 15). The shared C cursor holds token positions, counts, and checkpoint counters. Both Debug C# suites passed at `-O0`.
- [x] `csharp_syntax_facts.cpp` (2.1k) → C syntax-kind predicates and mappings, keyword lookup, fixed token spellings, kind enumeration, and Unicode character classification. C++ adapters preserve the existing callers and return types. ASan/UBSan comparisons matched all 57 kind rules and fixed spellings across all 65,536 kind values, all UTF-16 code-unit classifications, five kind enumeration orders, and keyword and identifier cases. The final Debug batch passed all 94 C# LSP checks and 325 formatter cases at `-O0`.
- [x] `csharp_directive_parser.cpp` (977) → C directive grammar and evaluation. C routes keywords, sequences conditional and region directives, parses and evaluates preprocessor expressions, parses symbol names and file arguments, validates line spans and pragma checksums, and handles placement, message trivia, and skipped-token recovery. The C++ adapter supplies the existing lexer and green-node factories and renders node trivia. An ASan/UBSan comparison matched the previous GUID validator for valid forms, prefixes, truncations, and ASCII mutations. Both Debug C# suites passed with the complete parser grammar, with 94 LSP checks and 325 formatter cases at `-O0`.
- [x] `csharp_directives.cpp` (344) → C owns persistent directive stack cells, branch and region completion, define and undef lookup, and source-order traversal of green node slots and trivia. C++ keeps the existing RAII stack and green-node adapters. All 94 C# LSP checks and 325 formatter cases passed at `-O0`. A C17 ASan/UBSan harness exercised branch isolation, retained snapshots, and completion and cleanup for a 50,000-cell region.
- [x] `csharp_doc_parser.cpp` (1.6k) → C documentation comment grammar. C drives XML elements, names, attributes, text and delimited sections, duplicate and skipped-token recovery, comment termination, and cached XML token lookup. C also drives cref forms, qualification, type arguments and suffixes, parameter lists and modifiers, operators and conversions, extension members, and trailing recovery for cref and name attributes. The C++ adapter provides lexer modes and checkpoints, green-node construction, and diagnostic rendering. The final Debug batch passed all 94 C# LSP checks and 325 formatter cases at `-O0`.
- [x] `csharp_lexer.cpp` (2.6k) → C source cursor and ordinary lexer. C drives token and trivia sequencing, scans syntax and directives, recognizes identifiers and keywords, scans and converts numeric literals, formats numeric values, and handles excluded branches, merge-conflict trivia, and bad-token recovery. C also selects token payload forms. The C++ adapter projects into green tokens and retains the standard-library binary floating-point conversion calls. The final Debug batch passed all 94 C# LSP checks and 325 formatter cases at `-O0`.
- [x] `csharp_lexer_string.cpp` (1.1k) → C string and character scanning. C drives ordinary, verbatim, raw, and interpolated literals, including prefix and suffix recognition, escape classification, delimiter spans, brace runs, expression holes and format specifiers, and diagnostic selection. The C++ adapter supplies syntax tokens, Unicode escape decoding shared with the XML lexer, and diagnostic and interpolation storage. The final Debug batch passed all 94 C# LSP checks and 325 formatter cases at `-O0`.
- [x] `csharp_lexer_xml.cpp` (1.7k) → C XML lexer. C owns name character tables, Unicode escape and XML entity decoding, documentation exteriors and leading trivia, tag and section punctuation, text and quote boundaries, and cref token scanning and recovery. The C++ adapter supplies lexer modes, green tokens and trivia, and diagnostic construction. The final Debug batch passed all 94 C# LSP checks and 325 formatter cases at `-O0`.
- [x] `csharp_parser.{cpp,h}` (621). The UTF-16/UTF-8 offset and line index and diagnostic traversal now run in C in `mep_c`. Diagnostic records use shared UTF-16 slices. C computes spans and preserves tree order, including leading and trailing trivia. The C++ adapter renders messages. C also walks flattened child slots and computes child indexes and trivia positions for the red tree. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. C now drives red-tree construction, including structured-trivia roots and main-tree token ordering. C also resolves field ranges, walks edge and adjacent tokens, and finds tokens by position. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. C now handles BOM removal, native parse-thread setup and caller-stack fallback, and tree dump generation. The C++ shim invokes the remaining C++ grammar and projects C traversal records to existing caller types. The C header compiled as strict C17, 240 syntax dumps matched byte for byte, and the shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`.
- [x] `csharp_parser_a.cpp` (2.0k) → C declaration grammar in `mep_c` with a C++ parser shim. C handles extern alias lookahead and parsing, using directive parsing and recovery, name-equals clauses, and named attribute arguments. C also constructs compilation units and file-scoped and braced namespace declarations, including recovery for missing opening braces. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. All 192 generated declaration dumps matched byte for byte. C now drives the namespace-body loop and orders externs, usings, attributes, members, and top-level statements. It decides when to flush incomplete members and when to report unexpected input. Both Debug suites passed at `-O0`, and the 192 declaration dumps still matched. C now recovers type-only members stranded by an early closing brace, moves contiguous members back into their containing type, and replaces the misplaced brace while preserving diagnostics. C dispatches grammar terminator predicates in mask order and classifies type and declaration modifiers. Both Debug suites passed at `-O0`, and 120 malformed-declaration dumps matched byte for byte. C now recognizes global attribute targets, tests attribute lookahead, constructs attribute lists and target specifiers, and rewinds when the list is a collection expression. C also constructs attributes and optional argument lists and detects malformed string arguments that terminate the list. Both Debug suites passed at `-O0`, and 126 attribute and collection-expression dumps matched byte for byte. C now consumes declaration modifiers, including contextual lookahead and scoped/ref/partial disambiguation. C also parses base lists, individual constraints including allows-ref-struct lists, and recognizes where-clause boundaries. Both Debug suites passed at `-O0`, and all 240 type declaration dumps matched byte for byte. C now sequences where clauses, inserts missing constraints, and recovers separators after allows clauses. C also parses main-type declaration headers, handles misplaced record modifiers and extension names, and selects the final node constructor. C also parses type bodies, recovers member tokens, and handles missing braces and optional semicolons. Both Debug suites passed at `-O0`, and 320 type and recovery dumps matched byte for byte. C now handles partial-declaration lookahead, member-name disambiguation, and namespace and aggregate-clause terminators. C also routes skipped namespace syntax, processes pending members, dispatches type productions, and constructs stack-failure recovery nodes. The final shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. All 758 syntax dumps matched the pre-cutover build byte for byte.
- [x] `csharp_parser_b.cpp` (2.3k) → C member grammar in `mep_c` with a C++ parser shim. C handles member and type declaration starts, property-body and field lookahead, operator classification, tree completeness, and type-parameter terminators. C also parses constructors, destructors, constructor initializers, and shared block or expression bodies with semicolon recovery. Both Debug suites passed at `-O0`, and 144 member-declaration dumps matched byte for byte. C now drives method declaration parsing, selects constraint clauses or stray initializer recovery, and requests async context for the method body. C also parses property and indexer declarations, selecting accessor or expression bodies and recovering stray generic parameters and semicolons. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. All 72 method, property, and indexer dumps matched byte for byte. C now parses accessor lists, classifies accessor keywords, and selects block, expression, or semicolon recovery for accessors. C also parses individual parameters, including modifiers, defaults, missing names, and misplaced array brackets. The shared Debug batch passed 94 LSP checks and 325 formatter cases at `-O0`. All 60 parameter and accessor dumps matched byte for byte. C now handles parameter-list delimiters, normal and fixed-buffer field declarations, and event declarations with or without accessors. C also drives shared list recovery and controls whether the first skipped token receives a diagnostic. Both Debug suites passed at `-O0`, and all 117 field, event, and recovery dumps matched byte for byte. C now parses operator declarations, combines adjacent shift tokens, and checks operator arity and diagnostic spans. C also drives conversion lookahead, explicit-interface parsing, and tuple-type recovery using the parser checkpoint adapter. Both Debug suites passed at `-O0`, and all 144 operator and conversion dumps matched byte for byte. C now dispatches nested member productions, including the retry after reinterpreting async as a modifier. C also recognizes early top-level unsafe, fixed, anonymous-delegate, and new expressions and determines when a statement is acceptable at top level. Both Debug suites passed at `-O0`, and all 120 top-level and nested member dumps matched byte for byte. C now routes top-level constructor-shaped local functions, constants, events, fixed buffers, conversions, namespaces, and types in the original parse order. C also drives typed top-level member and statement retries, invoking checkpoints for ambiguous statements, locals, and members. Both Debug suites passed at `-O0`, and all 120 top-level and nested member dumps still matched byte for byte. C now distinguishes incomplete members from properties with missing names and determines misplaced-modifier and incomplete-member diagnostic spans. C also selects async reinterpretation, property versus indexer parsing, accessor lookahead, and ref or arrow expression construction. Both Debug suites passed at `-O0`, and all 108 member-recovery dumps matched byte for byte. C now also handles checked-operator recovery, using-directive lookahead, and skipped-list trivia attachment. The final shared Debug build passed 94 LSP checks and 325 formatter cases at `-O0`. All 765 member and recovery dumps matched the pre-cutover build byte for byte.
- [x] `csharp_parser_c.cpp` (2.4k) → C variable, name, and type grammar in `mep_c` with a C++ parser shim. C drives variable declarator lists, including field context, local-function handoff, and comma recovery in for statements. C also builds constant fields, delegates, enums, and enum members, including recovery for generic enum names and missing constant expressions. Both Debug suites passed at `-O0`, and all 108 variable and declaration dumps matched byte for byte. C now parses identifier tokens and type parameters, handles contextual partial, query, and await identifiers, and constructs type-parameter lists. C also parses simple, generic, dotted, and alias-qualified names and handles invalid alias separators. Both Debug suites passed at `-O0`, and all 90 identifier and name dumps matched byte for byte. C now scans possible type arguments and resolves generic names versus relational expressions using the current name context. C also parses type-argument lists and recovers omitted types, stray variance and attributes, and missing delimiters. Both Debug suites passed at `-O0`, and all 90 generic and relational-expression dumps matched byte for byte. C now selects underlying type productions and builds ref, nullable, pointer, and array types while retaining the contextual suffix decisions. C also parses array ranks and tuples, including omitted dimensions and missing tuple elements. Both Debug suites passed at `-O0`, and all 84 composite-type dumps matched byte for byte. C now drives function pointer type construction, calling conventions, parameter modifiers, and delimiter recovery. C also disambiguates nullable suffixes from conditional expressions and checks whether pointer suffixes lead into array ranks. Both Debug suites passed at `-O0`, and all 90 function-pointer and nullable-type dumps matched byte for byte. C now scans speculative named, tuple, nullable, pointer, and array types, preserving type-versus-expression classification. C also scans function pointer conventions and parameter lists, including incomplete types. Both Debug suites passed at `-O0`, and all 354 speculative-type dumps matched byte for byte. C now makes variable-declarator recovery decisions at line breaks and distinguishes missing-equals initializers from missing commas. C also builds individual variable declarators, handles local-function handoff, and recovers C-style arrays, fixed buffers, and ref initializers. Both Debug suites passed at `-O0`, and all 144 declarator and recovery dumps matched byte for byte. C now parses member names and recognizes explicit-interface operator starts, including explicit-event recovery. C also accumulates explicit-interface qualifiers, recognizes open generic names and local functions, and selects the variable initializer production. The final Debug build passed 94 LSP checks and 325 formatter cases at `-O0`. All 987 syntax dumps matched the pre-cutover build byte for byte.
- [x] `csharp_parser_d.cpp` (2.3k) → C statement grammar in `mep_c` with a C++ parser shim. C dispatches statements and classifies definite and possible statement starts. C also routes contextual statement starts for await foreach, await using, labels, yield, query expressions, and unsafe and using disambiguation. Both Debug suites passed at `-O0`, and all 60 statement dumps matched byte for byte. C now builds blocks and drives statement lists, including switch-section stopping, skipped trivia, and Roslyn-compatible wrapping of longer method bodies. C also parses try, catch, exception filters, and finally clauses, including missing handlers and misplaced catch/finally recovery. Both Debug suites passed at `-O0`, and all 108 exception and block dumps matched byte for byte. C now parses break, continue, return, throw, goto, yield, and labeled statements, including missing embedded statements and empty yield values. C also parses if/else chains iteratively, recovers misplaced else, and parses lock statements. Both Debug suites passed at `-O0`, and all 132 conditional and jump-statement dumps matched byte for byte. C now parses for, while, do, and foreach loops, including declaration initializers, foreach deconstruction, and recovery for a mistyped for keyword. The Debug batch passed all 94 LSP checks and 325 formatter cases, and all 135 loop syntax and diagnostic dumps matched byte for byte. C now handles switch headers, labels, section lists and recovery, plus the block forms of checked, unchecked and unsafe statements. C also handles using and await using statements, including the nullable declaration versus conditional expression ambiguity. C also assembles local declaration statements, including scoped types, using declarations, and backing out on possible member modifiers. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and 87 switch, block, using, and local declaration dumps matched byte for byte. C now also drives local declarator parsing for ordinary and parenthesized declarations, including const detection, scoped types, declaration clause boundaries, and the invalid void type diagnostic. C now also parses the local-function signature and body through the shared grammar callbacks, including backtracking for ambiguous await expressions. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 138 statement, declaration, and local-function dumps matched byte for byte. C now classifies local declaration and top-level using starts and their modifiers. C also handles typed-identifier lookahead, including split member access recovery, generic types, and script-level nullable and pointer ambiguity. C also parses fixed statements and handles missing embedded statements. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 198 statement and lookahead dumps matched byte for byte. C now handles nullable field, property, and method declaration probes, including parameter syntax and conditional expression disambiguation. C also handles expression-versus-declaration lookahead for deconstruction and foreach, including scoped variables, contextual var, tuple delimiters, and foreach variable validation. C also distinguishes anonymous delegates from delegate declarations with tuple return types. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 249 statement and declaration-probe dumps matched byte for byte. C now distinguishes new expressions from declarations with the new modifier. C also parses local declaration modifiers, including chained contextual async and diagnostics on using declarations. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 303 statement, modifier, and lookahead dumps matched byte for byte. C now distinguishes statement attributes from collection expressions, including element access chains and attributed local functions with tuple return types. C also handles scoped modifier lookahead, simple and tuple variable designations, and when clauses. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 351 statement and designation dumps matched byte for byte. C now handles parenthesized expression recovery and retries malformed await declarations as async expressions. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 384 statement and recovery dumps matched byte for byte. C also owns statement entry fallback, checked expression dispatch, and parenthesized variable declaration assembly. The old source was replaced by `csharp_parser_d_shim.cpp`, which bridges shared parser state, diagnostics, and builders. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 519 statement and loop dumps matched byte for byte.
- [x] `csharp_parser_e.cpp` (1.7k) → C expression grammar in `mep_c` with a C++ parser shim. C owns expression-start classification, precedence and associativity, invalid subexpression tokens, and expression statement construction. C and the C++ parser share precedence values. C now drives the operator expansion loop, including precedence inversion, binary and range node construction, and conditional dispatch. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 450 statement and expression dumps matched byte for byte. C now handles operator lookahead and merges adjacent shift and range tokens, preserving trivia and triple-dot recovery. C also constructs conditional expressions, searches for nested collection branches, retries ambiguous conditional access, and handles interpolation diagnostics. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 480 syntax and diagnostic dumps matched byte for byte. C now drives unary subexpressions, including prefix operators, prefix ranges, await, and query and throw recovery. C also dispatches primary expressions and builds literal, this, field, ref, and predefined-type nodes. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 546 syntax and diagnostic dumps matched byte for byte. C now drives postfix invocation, indexing, member access, increment and decrement, suppression, and conditional-access dispatch, including malformed member access recovery. C also parses conditional access, including member and element bindings, dependent access chains, assignments, and trailing suppression rollback. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 584 syntax and diagnostic dumps matched byte for byte. C now handles argument and indexer list delimiters and recovery, named and ref-kind arguments, and out-declaration dispatch. C also parses typeof, sizeof, default, checked and unchecked expressions, and typed-reference intrinsics. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 628 syntax and diagnostic dumps matched byte for byte. C now scans implicit and explicitly typed parenthesized lambdas, including attributes, modifiers, and speculative default values. C also disambiguates casts and parenthesized expressions, builds named and unnamed tuples, and recovers missing tuple elements. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 668 syntax and diagnostic dumps matched byte for byte. C also handles ref assignments, declaration and throw expressions, is-pattern construction, and await, anonymous-method, and deconstruction lookahead. The old source was replaced by `csharp_parser_e_shim.cpp` for shared parser state, diagnostics, and builders. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 725 syntax and diagnostic dumps matched byte for byte.
- [x] `csharp_parser_f.cpp` (1.4k) → C expression grammar in `mep_c` with a C++ parser shim. C parses collection expression delimiters and expression, spread, and with elements. C also parses anonymous, explicit, and target-typed object creation and explicit and implicit array creation, including recovery for invalid array sizes. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 763 syntax and diagnostic dumps matched byte for byte. C now parses array, object, collection, complex-element, and with initializers, including dictionary keys and named-assignment recovery. C also parses explicit and implicit stackalloc, including recovery for invalid sizes and commas. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 801 syntax and diagnostic dumps matched byte for byte. C now parses anonymous-method bodies and modifiers, recovers missing bodies, and detects nullable-lambda ambiguity. C also builds simple and parenthesized lambdas, handles block and expression bodies, and parses parameter-list delimiters. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 835 syntax and diagnostic dumps matched byte for byte. C now handles lambda parameter starts, type lookahead, modifiers, and default values. C also classifies query clause and contextual keywords. C also distinguishes query starts from declarations, drives query body clause selection and continuation, and handles precedence diagnostics. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 867 syntax and diagnostic dumps matched byte for byte. C also parses individual query clauses, ordering lists, join-into and continuation clauses, and keyword and identifier recovery. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 889 syntax and diagnostic dumps matched byte for byte. C now also drives shared comma-separated lists, including progress guards, required elements, early aborts, trailing separators, and semicolon recovery. C also scans casts in expressions and patterns, including combinators, switch-arm guards, and collection operands. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 929 syntax and diagnostic dumps matched byte for byte. C also handles attributed and static lambda lookahead, trailing-token recovery, and error diagnostic traversal. The old source was replaced by `csharp_parser_f_shim.cpp` for shared parser state and diagnostics. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 965 syntax and diagnostic dumps matched byte for byte.
- [x] `csharp_parser_f2.cpp` (1.2k) → C pattern and interpolation grammar in `mep_c` with a C++ parser shim. C parses pattern combinators with not/and/or precedence and recovers equality and inequality operators in patterns. C also dispatches primary patterns, including missing, discard, list, slice, relational, and constant forms, with speculative type parsing. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 1,005 syntax and diagnostic dumps matched byte for byte. C now handles pattern continuations, including positional and property clauses, parenthesized constant normalization, var and declaration patterns, and type suffix lookahead. C also parses list patterns, property clauses, and subpattern labels and handles recovery boundaries in switch cases and arms. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 1,041 syntax and diagnostic dumps matched byte for byte. C now constructs switch expressions and arms, including recovery for case keywords, colons, and semicolons and a zero-width progress guard. C also converts between names, types, expressions, and patterns for is operands, switch case labels, and subpattern labels. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 1,067 syntax and diagnostic dumps matched byte for byte. C now scans tuple designations and disambiguates contextual and, or, and when tokens and potential pattern types. C now also constructs interpolation holes, alignment and format clauses, and closing braces with trivia preservation. C also assembles raw and interpolated string delimiters, text segments, and holes from scanner ranges. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 1,107 syntax and diagnostic dumps matched byte for byte. C now finds closing-delimiter indentation, dedents multiline raw text, and detects whitespace errors with preserved offsets and widths. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 1,127 syntax and diagnostic dumps matched byte for byte. C also constructs raw literal values and re-lexes quoted interpolation text through the shared lexer callback, preserving diagnostic offsets. The old source was replaced by `csharp_parser_f2_shim.cpp` for lexer and parser state, diagnostics, and builders. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and all 1,155 syntax and diagnostic dumps matched byte for byte.
- [x] `csharp_syntax_parser.cpp` (560) → C shared parser control. C drives token buffering, lookahead and checkpoints, token matching and recovery, stack and progress limits, diagnostic spans, first and last token replacement, and skipped-syntax attachment. The C++ adapter supplies lexer snapshots, green-node factories, and diagnostic storage. The final Debug batch passed all 94 C# LSP checks and 325 formatter cases at `-O0`.
- [~] `csharp_format_internal.h` (466). Shared C text helpers handle tab expansion, line breaks, indentation, and whitespace classification. The C++ formatter uses these through its existing entry points. Line, spacing, indentation, suppression, and anchor records now use a shared C-compatible layout and the syntax span type is C-compatible. A C17 header compile and both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and formatter outputs and error statuses matched for all 1,155 corpus files. The formatter now uses C for tree edge and sibling navigation with zero-width filtering, field lookup, and trivia span lookup. Token stream entries, trivia state, and line and column records are shared with C, which composes trivia deltas. A C17 header compile and both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). Output and error status matched for all 1,155 corpus files with default options and with tabs and two-column indentation. C now owns token-pair cache storage, lazy creation of original trivia entries, change tracking, and beginning/end changes. C also calculates token columns and widths from trivia, multiline token text, and tab stops. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). All 1,155 formatter outputs and error statuses matched under default and tab options. C now evaluates suppression flags for each token span and compares indentation operations using the existing ordering rules. C now owns the AVL interval storage and lookup for indentation, suppression, and anchors, preserving insertion and containment ordering. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). Outputs and error statuses matched for 1,159 corpus and repository files under default and tab options. C interval storage now also handles span deduplication for indentation, suppression, and anchors, removing redundant span sets and suppression payload allocations. C now owns indentation records, including absolute, adjusted, and lazy relative indentation and its token-anchor lookups. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and outputs and error statuses matched for all 1,159 files under default and tab settings. C now owns the formatter context, including anchor records, anchor-token deduplication, and suppression interval application and queries. C now also indexes formatter tokens and pairs region directives. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and outputs and error statuses matched for all 1,161 files under default and tab settings, including nested and unmatched regions. Formatter engine interfaces remain in progress.
- [~] `csharp_lsp_analysis.{cpp,h}` (1.4k). Declaration-kind classification and selection of the name token now run in C, including operator, namespace, and multi-field declarations. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). Modifier detection, cursor-token selection, and XML documentation traversal and Markdown rendering now run in C. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). Declaration-header spans, type and member name exclusion, write-only reference classification, and lexical scope and label lookup now run in C. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). C now owns the binder’s declarations, references, writes, and token index. Existing C++ callers read borrowed views of the C symbol rows. C discovers local function and label predeclarations, parameters, and nested variable designations in source order. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). The full binder traversal now runs in C, including query scopes, loop and catch declarations, primary constructor parameters, and assignment reference recording. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). C now computes the position context for type lookup, including import order, enclosing namespaces and types, and the current member. Source member discovery and classification also run in C, including positional record properties, field lists, and extension methods. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). C now drives the complete source declaration walk, including nested types, base lists, generic parameters, delegate Invoke rows, and top-level Program methods. C now formats source type and member rows, including signatures, parameter text, and documentation. C++ projects the completed row text and maps identifier nodes to ranges for existing callers. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). The source index now returns C-owned type and member arrays with source ranges computed in C using the parser’s existing offset index. C++ copies those rows for existing callers. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). C now joins document lines, searches the parser token array for cursor lookup, and supplies shared token value and declaration signature extraction. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). A source-analysis fixture with records, generic delegates, documentation, and local references matched 12 wire frames byte for byte against the pre-port server. The analysis entry points still use the C++ parser and project C records into C++ types for existing consumers. The C parse driver now owns UTF-16 input and its source index for both UTF-8 and UTF-16 entry points. The parser and formatter consume borrowed views. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). The C parse driver also owns the green-node arena and passes it to the parser entry point. Both Debug suites passed at `-O0`. A standalone C17 caller checked BOM removal, CRLF coordinates, parser callback allocation, and cleanup without a C++ runtime. The C tree builder now allocates positioned nodes and owns the main token index. The C builder also allocates exact child and trivia arrays in the same arena. The positioned node and trivia layouts are now shared by C and C++. C constructs the complete positioned tree directly without C++ initialization callbacks. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). The parser and analysis now use shared C readers for positioned nodes and token indexes. XML documentation reads structured trivia directly. Both Debug suites passed at `-O0`, and a standalone C17 caller built and queried a positioned tree without a C++ runtime. The C parsed-tree lifecycle assembles the positioned tree and owns its token and diagnostic arrays. C assigns diagnostic severity, formats messages with UTF-16 arguments, and frees the resulting strings. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). Analysis now uses C-owned field mappings for binding, source indexing, documentation, and lookup context. All 244 generated field IDs were checked against the existing metadata order. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). Editor requests now call a shared C document analysis entry point for binding and declaration indexing. Workspace indexing and diagnostics reuse it with one output. Both Debug suites passed at `-O0` and all 12 source-analysis wire frames matched the baseline. References, diagnostics, completion, hover, and type inference now read bindings from the C store without an eager C++ symbol copy. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases).
- [~] `csharp_format.{cpp,h}` + `csharp_format_test.cpp` (607). The C driver validates UTF-8, identifies the BOM, normalizes options, and runs the formatter on the existing deep-stack thread abstraction. C also verifies tree shape, token text and missing status, retained trivia, and ordered diagnostics. The trivia comparison skips whitespace in place and compares disabled text exactly. The C entry point also assembles successful output, restores the BOM, and returns the unchanged input with an error when validation or proof fails. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). The fixture runner, idempotence and deep-stack tests, and corpus-formatting CLI now call the C entry point from C. The Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). A CLI comparison matched output bytes, messages, and exit statuses on 1,161 paths with default and tab options, including BOM, invalid UTF-8, empty, and missing inputs. The seeded whitespace-edit algorithm, corpus CLI, and retry loop now run in C. Both Debug suites passed, and the old and new scramble tools matched output files, status messages, and debug diagnostics on 1,157 paths with two seeds. Scramble signature construction, storage, comparison, and mismatch reporting now run in C. Token collection shares the C formatter preorder walk, which follows parent and sibling links without recursion or heap storage. The shared traversal and signature changes passed the Debug suites at `-O0` (94 LSP checks and 325 formatter cases). The parser and layout callbacks, C++ compatibility entry point, and scramble syntax projection and seed hash still need conversion.
- [~] `csharp_format_engine.cpp` (1.4k). C computes line and spacing decisions, including preserve, force, single-line, and dynamic indentation rules. C also executes the anchor indentation pass and propagates changes through relative indentation blocks. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). Outputs and error statuses matched for all 1,161 files under default and tab settings. C now runs the final trivia pass and assembles formatted output from original spans and replacement trivia, including boundary changes and overlap handling. C now sequences token operation collection, pair application, anchor propagation, and final formatting through the existing rule and trivia callbacks. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and outputs and error statuses matched for all 1,161 files under default and tab settings. C now also handles token stream stepping, same-line checks, first-token-on-line lookup, and original source columns. Trivia-cache routing and the Roslyn-compatible indentation sort also run in C. The shared Debug build at `-O0` passed 94 LSP checks and all 325 formatter cases after these changes. Tree traversal for token and rule collection, indexed token stepping, and thread-safe syntax-kind classification now run in C. Both Debug suites passed after these changes (94 LSP checks and 325 formatter cases). The C++ engine adapters still need conversion.
- [~] `csharp_format_rules.cpp` (1.5k). Embedded-statement and argument-list classification, delimiter source and pair checks, and lambda and anonymous-method body classification use C syntax kinds in the shared rule facts module. The C spacing tail also handles function pointers, patterns, interpolated strings, deconstruction, index expressions, and ranges. C applies newline overrides for initializer and control-block braces, member bodies, lambdas and anonymous methods, and else, catch, and finally tokens. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). Default token-pair spacing and newline rules now run in C, with adapters supplying syntax-field identity and token navigation where needed. The shared Debug batch resumed after removing redundant comparison parentheses and passed both suites (94 LSP checks and 325 formatter cases).
- [~] `csharp_format_trivia.cpp` (1.0k). The C trivia analyzer classifies comments, whitespace, disabled text, skipped tokens, and directives, and selects the whitespace representation. C also decides whether single-line and multiline complex trivia need rewriting, including comment and directive indentation checks, and measures trivia columns and documentation-comment exteriors. The shared `-O0` batch passed 94 LSP checks and 325 formatter cases. The baseline comparison matched 1,157 files under default and tab settings. C now also applies line and column rules to compute replacement whitespace, overlays token-pair operations, selects comment and directive rules, follows conditional and matching-region context, and drives newline and indentation emission. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). The trivia rewrite loop, initial line and indentation calculations, block-comment reindentation, and documentation-comment exterior rendering now run in C. The Debug suites passed at `-O0` after these changes (94 LSP checks and 325 formatter cases). Documentation-comment text splicing, the placement of extra line breaks, and decisions to reuse or replace whitespace and complex trivia now run in C. Both Debug suites passed (94 LSP checks and 325 formatter cases).
- [x] `csharp_lsp_diagnostics.cpp` (764) → C diagnostics engine and result storage in `csharp_lsp_flow.c`, with a C++ compatibility adapter for the current parser, binder, BCL index, and callers. C classifies constant expressions and analyzes statement reachability and unreachable warning sites using the C syntax field index. C also drives the reachability pass, consults label references, and checks whether built-in declared types can accept a constant write. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). Identifier and string-use scans, structured-trivia references, and disabled-code extraction now read green nodes directly in C. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). Unused field and method selection and using-directive traversal and deduplication now run in C. Unused-namespace evidence, query-expression detection, and warning pragma collection and suppression now run in C. The diagnostics pass uses the shared C namespace index and C type parser for BCL names. The `-O0` suites passed after these changes (94 LSP checks and 325 formatter cases). Both Debug suites passed at `-O0` after these changes (94 LSP checks and 325 formatter cases). The empty-statement, self-assignment, and self-comparison pass and throw-only body detection now run in C. C also selects unused locals, catches, labels, local functions, and parameters from the existing binder. The shared `-O0` batch passed (94 LSP checks and 325 formatter cases). The C driver now sequences parsing checks, binding, lint passes, pragma filtering, and stable ordering. C also renders diagnostic messages and CLI output and determines which severities fail the command. The driver and rendering changes passed both Debug suites at `-O0` (94 LSP checks and 325 formatter cases). Diagnostic rows and strings are now C-owned, and C filters pragma-suppressed rows and orders the remainder stably. The shared Debug suites passed again (94 LSP checks and 325 formatter cases). C owns constant-write rules and unused-member hint text. The final Debug build passed 94 LSP checks and 325 formatter cases. The public `--lint` CLI matched its pre-port binary on 1,157 corpus files and a mixed-lint stdin fixture covering numeric and named pragmas. Unused-symbol and constant-write checks now read C binding rows directly, removing the per-symbol, reference, and write callbacks. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). The C diagnostics driver now owns binding for each run. Unreachable-code and same-storage checks query the C binding table directly. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). The C driver now reports syntax and lint diagnostics with final IDs, severity, ranges, and messages. C++ supplies the parsed document and copies the result for existing callers. Both Debug suites passed at `-O0`, and all 12 source-analysis wire frames matched the baseline.
- [~] `csharp_lsp_types.cpp` (1.4k). Type-name parsing, ownership, keyword aliases, and short display now run in C, with a C++ projection for existing type-model callers. The C unused-namespace pass now uses the C type parser directly for BCL names. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). C now builds and serves the BCL indexes for full and simple type names, namespaces, members, and extension methods, preserving table order among equal keys. Type lookup and diagnostics use those indexes directly. Both Debug suites passed again (94 LSP checks and 325 formatter cases). Source type full-name assembly and candidate scoring, imported BCL resolution, and direct BCL namespace membership now run in C. C also extracts generic method parameters and extension receiver types and builds the ordered visible-namespace list. The shared `-O0` Debug batch passed all 94 LSP checks and 325 formatter cases. Generic type substitution, including tuple children and type suffixes, and BCL namespace extraction now run in C. C also classifies syntax-based expression types, handles numeric literal suffixes, and chooses invocation candidates by argument count. The shared `-O0` batch passed 94 LSP checks and 325 formatter cases. Member lookup and extension receiver matching now share a C inheritance traversal with cycle detection, a 64-entry limit, and visibility checks for inherited members. C also chooses BCL base and interface names and fallback source bases. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). Source type, member, and namespace indexes now have C-owned storage and stable match order. Both Debug suites passed (94 LSP checks and 325 formatter cases). C now classifies expression inference and selects operands directly from positioned syntax, including implicit construction, access, and invocation argument counts. C also applies member visibility for protected, static, and instance access. Both Debug suites passed at `-O0`, and all 30 wire frames matched the baseline. C now selects local type-inference strategies, controls enclosing-member search order, and collects sorted child namespaces across source and BCL layers. Top-level member lookup uses the existing C owner index. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched. C indexes top-level source types by namespace and emits BCL and source candidates in their existing order with stable source deduplication. C also supplies nullable primitive and tuple lookup rules. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched. A C resolver now collects source candidates across layers, applies aliases and source ranking, and falls back to BCL lookup. C++ still builds resolved-type objects from the chosen row. Both Debug suites passed at `-O0` and all 30 baseline wire frames matched. The C member search selects the first matching source layer, suppresses duplicate declarations, and tracks names hidden by derived types. C also indexes and enumerates extension methods and applies import and receiver-parameter filtering. C++ still resolves receiver type arguments. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched. C now classifies generic and array extension receivers, matches candidate base types, and maps their type-parameter names. C++ supplies the resolved substitutions. C also maps declared generic arguments and drives the bounded collection-base search for foreach element inference. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched. C now drives recursive expression inference and chooses local, member, namespace, invocation, indexer, and fallback results. C++ supplies resolved-type storage and lookup operations. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched.
- [~] `csharp_lsp.{cpp,h}` + `csharp_lsp_test.cpp` (1.7k). C computes folding ranges for syntax blocks, imports, comments, and regions, including ordering and deduplication. C also collects document symbols with their labels, selection spans, and parent relationships. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). C validates rename identifiers and computes the single formatting edit by comparing unchanged prefix and suffix lines. The edit code calls the C formatter directly. C also collects references for bound symbols and same-file declarations, preserving declaration and write flags. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). Signature help now uses C for cursor argument detection, parameter splitting, labels, and active signature selection. C also owns completion prefix filtering, comment and string exclusion, kind mapping, deduplication, and sort keys. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). Hover Markdown, overload summaries, and receiver selection for completion and name resolution now run in C. C classifies signature-help targets, extracts their syntax fields, and filters candidates by call kind. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). C now assembles completion rows for types, namespaces, locals, and keywords. C enumerates both keyword sets, applies local scope and declaration-order rules, and finds the previous non-missing token for receiver completion. The shared Debug batch passed at `-O0` (94 LSP checks and 325 formatter cases). References and rename now query C binding records and source declarations directly, and C returns the result ranges and declaration and write flags. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases). C now classifies name sites for hover and definition and reads completion receivers directly from positioned syntax. This includes declarations, qualified and conditional access, and attribute contexts. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched. C also drives the shared hover and definition lookup order and assembles qualified names and attribute fallbacks. C++ supplies semantic lookups. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched. C now selects hover targets and formats local, declaration, and namespace hovers, including their source ranges. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched. C now chooses go-to-definition targets in local, member, and type order and computes token coordinates through the shared positioned-node range helper. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched. Signature help now runs from a native C entry point against the parsed token index and C bindings. C handles local-function signatures directly and returns the selected overload and active parameter. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched. C now drives the completion request, including cursor lookup, suppression, binding visibility, and candidate ordering. C++ supplies model lookups and projects completed rows. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched.
- [x] `csharp_lsp_server.cpp` (670) → C stdio server and serializers with a C++ feature adapter. The C entry point owns command-line dispatch, file and stdin input for lint mode, document line splitting, and stdio framing via the shared RPC runtime. C also handles request routing, shutdown, and exit state. The Debug suites passed (94 LSP checks and 325 formatter cases), and the old and new servers matched in eight CLI and wire scenarios covering all document request methods, lifecycle, malformed and partial frames, and lint status. Full-sync documents now use the shared C document store, and C handles URI-to-path decoding. The server retains its existing URI spelling for outbound locations. C also discovers and reads workspace files in native directory order under the existing limits. At `-O0`, both suites passed and the workspace wire test matched the pre-port server on cross-file definition, percent-encoded paths, CRLF text, and document lifecycle. The shared C JSON-RPC runtime now parses requests and emits response, error, and notification envelopes. C constructs the initialize capability response and serializes every reply, including diagnostics, hover, navigation, folding, text edits, completion, nested document symbols, and signature help. Both Debug suites passed. All eleven document methods produced nonempty replies that matched the pre-port server byte for byte, including workspace lookup and lifecycle, lint, help, malformed headers, and partial input. C decodes request parameters and preserves JSON IDs and completion resolve payloads. The wire batch passed again with all eleven document methods, string and null IDs, full-sync changes, workspace lookup, lint, and malformed and partial frames. Diagnostic publication and the lint CLI now consume C diagnostic rows directly, using the C-linkage grammar adapter for parsing. The `-O0` server matched 12 wire frames and five CLI fixtures against the pre-port server. The C server also handles references, highlights, prepare-rename, and rename directly. The `-O0` server matched 16 baseline wire frames byte for byte, including successful rename, invalid identifiers, and missing targets. Document symbol and folding requests now serialize C results directly. The `-O0` server matched all 16 wire frames against the pre-port server, including a nested outline and folding ranges. Formatting requests now pass the stored lines directly to the C edit builder and serializer. Both Debug suites passed at `-O0` (94 LSP checks and 325 formatter cases), and 20 wire frames matched the baseline, including changed and unchanged formatting requests. Stdio dispatch, workspace indexing coordination, full-sync lifecycle, and document-store ownership now run in C. The semantic model still uses C++ through the C-linkage feature API. The `-O0` server matched 25 baseline wire frames, including change, save, close, and unsupported-method handling. C now owns workspace declaration rows, per-file replacement, and the version used to invalidate lookup tables. The existing type model still projects workspace rows and applies its signature-based compatibility rules. Both Debug suites passed at `-O0` and all 25 wire frames matched the baseline. Workspace indexing now reads stored C lines directly and normalizes base lists and generic parameters in C. Both Debug suites passed at `-O0`, and 30 wire frames matched the baseline, including cross-file definition before and after replacing the indexed declarations. Completion and signature help now serialize C-owned result rows directly and accept document-store lines without a C++ line-vector copy. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched. Hover and definition now serialize C result fields directly. The server target has only C sources and the former C++ server adapter was removed. The target still links the C++ grammar and semantic analysis libraries. Both Debug suites passed at `-O0`, and all 30 baseline wire frames matched.

### `clojure` (8.2k lines)

- [x] `clojure_lsp_core_names.{c,h}` (1.7k) -- the generator emits C, using byte arrays for
  strings beyond the C17 literal limit. All 1,654 decoded entries match the
  original table.
  Focused tests and a live built-in hover passed.
- [~] `clojure_reader.{cpp,h}` (1.3k). The pending batch moves token
  boundaries, symbol and number validation, and byte-offset to line and
  column conversion into C. C also reads string, character, and regex
  literals and emits their diagnostics with byte ranges. C selects each
  form and dispatch macro and scans over excessive nesting and for the
  next column-zero definition during recovery. C drives top-level forms,
  collection sequencing, operand nesting and delimiter recovery. The
  adapter still constructs the tree. C selects effective reader
  conditional children and validates feature keywords, map arity, and
  duplicate keys. The `-O0` integration build passed, and the
  `mep-clojure-lsp-test` and `mep-clojure-format-test` executables passed
  all 130 checks when run directly. The pre-port and current readers
  produced identical trees and diagnostics on 2,000 seeded inputs.
  Queue the tree construction cutover before the next build of those
  targets and `mep-clojure-lsp`.
- [ ] `clojure_format.{cpp,h}` + `clojure_format_test.cpp` (760)
- [ ] `clojure_lsp_analysis.{cpp,h}` (2.1k)
- [ ] `clojure_lsp.{cpp,h}` + `clojure_lsp_test.cpp` (1.2k)
- [ ] `clojure_lsp_diagnostics.cpp` (460)
- [ ] `clojure_lsp_server.cpp` (678)

### `dart` (5.1k lines)

- [ ] `dart_lsp.{cpp,h}` + `dart_lsp_test.cpp` (4.3k)
- [ ] `dart_lsp_server.cpp` (753)

### `fish` (6.1k lines)

- [x] `fish_lsp_vocab.{c,h}` (313) -- C17 table and lookup in `mep_c`,
  with a C++ shim for the existing LSP callers. The generator emits C and
  regenerated all 135 rows with identical table text. Native ASan and UBSan
  and WebAssembly comparisons matched every row and lookup. All 405 LSP
  responses matched, the native editor started the Fish server, and the
  unchanged Fish LSP suite passed all 49 checks on both platforms.
  `just test` and `just build-web` passed.
- [x] `fish_parse.{cpp,h}` (2.0k). C handles quote and comment boundaries,
  token delimiters, and command-substitution scanning. The parser and
  error checker share the C scanner. Both Fish CTests passed at `-O0`,
  and both diagnostic commands matched across 123 scripts. C also decodes
  source bytes with byte offsets and recognizes pipes, redirections, and
  assignment names. Both Fish CTests passed at `-O0`. Token dispatch,
  string scanning, and tokenizer recovery now also run in C. Both Fish
  CTests passed at `-O0` after that change. Unescaping, Unicode
  variable-name classification, keyword recognition, tokenizer lookahead,
  parser token classification, AST storage, and the recursive grammar
  now run in `mep_c`. The grammar preserves the depth limit and reports
  overflow through the native diagnostic list. Both Fish CTests passed
  at `-O0`, and both diagnostic commands matched the previous binary for
  128 inputs, including a script above the recursion limit. Range queries
  and builtin lookup now run in C, and the formatter and LSP read the same
  native AST through C++ views without copying nodes or child lists.
  The compatibility wrappers remain for those callers. Both Fish CTests
  passed at `-O0` after the AST cutover.
- [x] `fish_format.{cpp,h}` + `fish_format_test.cpp` (894). The native
  formatter owns indentation, printing, quote removal, and output
  verification. Existing callers use the C++ shim. Both Fish CTests passed
  at `-O0` with the original formatter tests. The ported C test executable
  passed its 51 checks and matched the old CLI's output, errors, and status
  on 161 inputs at both two- and four-space indentation.
- [x] `fish_parse_errors.cpp` (504). C walks the tree and checks variable
  expansions, slices, command substitutions, pipelines, background jobs,
  builtins, and block terminators. Diagnostics now also read the native
  AST directly. The old C++ diagnostic adapter was removed. Both Fish
  CTests passed at `-O0`. Both diagnostic commands matched the previous
  implementation across 131 scripts for the checker port and 12 focused
  inputs after the native AST cutover.
- [x] `fish_lsp.{cpp,h}` + `fish_lsp_test.cpp` (1.8k). Source positions,
  plain-word decoding, syntax diagnostic ranges, and CLI diagnostic
  rendering now use C. Variable scanning and scope resolution also run in
  C, including quote and substitution handling, explicit globals, and
  local ownership. The lint rules also run in C, including the native AST
  reachability walk. Completion shares the C subcommand tables. The Fish
  LSP suite passed at `-O0`, and both diagnostic commands matched the prior
  binary on 169 inputs. The AST index walk, recursive substitutions,
  variable uses, and folding ranges now run in C. Native code also collects
  arguments, decodes function headers, and indexes statement bindings from
  `set`, `read`, and `argparse`. Both Fish suites passed at `-O0` with
  these changes. The C index now owns function, variable, statement, and
  folding records. Definition, references, and
  rename now query those records directly, including scoped binding and
  rename eligibility checks. Outline, folding, and formatting edit
  construction also run in C. Both Fish suites passed at `-O0` after
  those changes. Hover, signature help, shared cursor word scanning, and
  completion also run in C. The C++ index projection was removed. Both
  Fish suites passed at `-O0` after the cutover, and 402 live hover, signature,
  and completion responses matched the previous binary. Document lifecycle
  and diagnostic collection now run in C. Both Fish suites passed at
  `-O0` with the original tests. The C test driver also passed all 49
  checks and exercised queries on every prefix of the regression fixture.
  The server also consumes the native API, and the C++ adapter was removed.
- [x] `fish_lsp_server.cpp` (564). The executable, CLI, JSON-RPC handlers,
  and open-document state now run in C with the shared stdio transport.
  Both Fish suites passed at `-O0`. A live replay matched 1,235 protocol
  messages, including document changes, diagnostics, and query responses.
  CLI stdout, stderr, and exit statuses matched for stdin, CRLF files,
  missing paths, help, and invalid arguments.

### `fortran` (16.3k lines)

- [x] `fortran_format.{cpp,h}` + `fortran_format_test.cpp` (2.8k).
  C owns input decoding, scope recognition, indentation, continuation
  alignment, spacing, output generation, and the two-pass self-check.
  The formatter test executable and its CLI use the C API directly.
  Existing C++ callers use a compatibility wrapper. The formatter and LSP
  CTests passed at `-O0`. Fourteen CLI invocations and seven LSP formatting
  sessions matched the saved binaries byte for byte.
- [x] `fortran_lsp_vocab.{cpp,h}` (5.0k) → C table and binary lookup in `fortran_lsp_vocab.c`, with a C-compatible header. The generator now emits C, and the server and test builds use it. A standalone C17 caller matched all 977 rows byte for byte against the former C++ table and verified first-match lookup for every name. At `-O0`, all 151 Fortran LSP checks and 89 formatter checks passed.
- [x] `fortran_parse_internal.h` (23). The header and C++ statement
  adapter were removed. C owns statement metadata, speculative token
  replacement, references, entities, dummy arguments, construct
  tracking, and the source record lifecycle. Diagnostic ordering
  preserves input order for equal positions. Both Fortran
  suites passed at `-O0` and the two diagnostic commands matched across
  67 free-form, fixed-form, and preprocessed sources.
- [x] `fortran_parse.{cpp,h}` (1.6k, used by 5). C owns the reader
  pipeline, including source form, line assembly, conditional directives,
  recursive macro expansion, positioned tokens, diagnostics, and statement
  boundaries. The reader tests now inspect native records directly, and
  the unused C++ reader projection and header were removed. The LSP
  and formatter CTests passed at `-O0`, and both diagnostic commands
  matched across 16 free- and fixed-form sources for the reader cutover.
- [x] `fortran_lsp.{cpp,h}` + `fortran_lsp_test.cpp` (3.8k). C handles
  word spans, comment detection, type names, component chains, module
  source scanning, and documentation text helpers. The native module
  index calls the C scanner directly. C also collects documentation
  comments and parses Markdown, FORD, and Doxygen tags for hover and
  signature help. C also traverses symbols for the document outline and
  computes construct and comment folds. Both Fortran CTests passed at
  `-O0`, and 16 outline and folding responses matched byte for byte. C
  now selects symbols at the cursor, collects and orders references, and
  validates and produces rename edits. Both Fortran CTests passed at
  `-O0` after the reference and rename cutover. C also locates signature
  call sites and active arguments, selects overloads, and splits intrinsic
  signatures into parameters. C also generates diagnostics for syntax
  errors, labels, undeclared names, unused variables, and long lines.
  Both Fortran CTests passed at `-O0`, and both diagnostic commands
  matched across 16 inputs for the lint cutover. C now handles completion
  context, candidate ordering, case-insensitive prefix filtering, and
  intrinsic and keyword suggestions. C also enumerates lexical, module,
  USE-associated, global, and derived-member completion candidates. Native rendering also covers completion kinds and one-line
  details, and the declaration blocks shown in hover. Both Fortran suites
  passed at `-O0`, and 754 live completion and hover responses matched the
  previous binary. C++ supplies symbol and documentation views. C constructs lexical scopes and their host links, maps
  statements to scopes, and selects scopes for editor requests. C also
  binds statement references through lexical lookup, USE associations,
  submodule hosts, and local derived type components. Both Fortran
  CTests passed at `-O0`, and 231 resolution-dependent LSP responses
  matched the previous build. C now determines declaration kinds and spans,
  placeholder replacement, typed symbol updates, and USE import policy.
  C also handles special declaration statements and extracts type-bound
  procedure attributes and targets. C also follows cross-file USE aliases
  and resolves and enumerates module exports with visibility and rename
  rules. C now resolves derived types and component chains, traverses
  inherited members with override handling, and orders constructor
  components. The analyzer now stores scope, module, and type name indexes
  in C and preserves sorted iteration for completion and exports. Component
  groups, trailing documentation, and resolved references also use C
  storage. Reference names borrow the retained parser records. C renders
  declaration details, dimensions and initializers, procedure headers, and
  type-bound bindings. C selects cursor targets for hover and definition
  and renders intrinsic hover text. The C server now handles formatting
  requests directly, including minimal replacement ranges and refusal
  messages. C also builds signature labels and argument documentation
  and handles the implicit object argument for type-bound procedures.
  Diagnostic records, stable ordering, and CLI formatting now use C
  directly. Analyzer pass sequencing and USE declaration policy now run
  in C, including trailing documentation, inherited scope flags, and
  import dispatch. The analyzer also stores symbols in a C-owned table,
  including placeholder replacement, declaration updates, and cleanup.
  Both Fortran suites passed at `-O0` after the symbol cutover. C also
  owns scope records, construct and statement scope mappings, and module
  and type name indexes. The native declaration pass reads C source
  records directly. Both Fortran suites passed at `-O0` after this change,
  and 109 protocol messages matched the previous binary. The analyzer
  now retains the native source for reference resolution, linting,
  documentation, and outline queries, eliminating its C++ parser
  projection. Both Fortran suites passed at `-O0`. C now owns document creation,
  lifetime, and the sorted import table.
  A provider callback supplies module handles with explicit release
  functions. C directs declaration of program units, interface
  specifics, dummy arguments, and function results. USE associations
  now use C storage and alias construction. C also directs derived-type
  and interface declarations, constructor registration, and generic
  type-bound bindings. C also traverses typed declarations to produce
  local symbols, components, bindings, and interface specifics. Dummy
  arguments and generic specifics now use ordered C storage. C enumerates
  overloads for procedures, generics, type-bound calls, and constructors.
  C now selects hover documentation and renders generic procedure and
  binding summaries. Analyzer inputs and retained source lines use C
  string lists, shared with the reader, module index, and server. Both
  Fortran CTests passed at `-O0`.
  Document lookup, member resolution, and navigation use the native
  document API. The wire bridge uses C for
  definition, references, highlights, prepare rename, and rename. Batch
  targets are `mep-fortran-lsp`, `mep-fortran-lsp-test`, and
  `mep-fortran-format-test` with CTest filter
  `^mep-fortran-(format|lsp)-test$`. Outline and folding now use native
  document records and reach the wire serializer directly from C. Hover
  now assembles declarations, FORD comments, argument documentation, and
  declaration locations in C and passes the result directly to the wire
  serializer. Completion now renders items from the native document and
  streams them to the wire serializer in their original order. C now
  builds and selects signatures, including procedure overloads, type-bound
  calls, structure constructors, and intrinsic fallback. The server and
  both test targets built at `-O0`, and both Fortran CTests passed.
  The standalone C++ analysis adapter and header were removed. The
  tests exercise the native document and query APIs, including diagnostics,
  hover, navigation, outline, folding, formatting, completion, and
  signature help. The server and test targets built at `-O0`, and the
  Fortran LSP CTest passed. All fixtures now run in C, including cross-file
  queries, USE ONLY and renames, FORD comment forms, the search path, stale
  imports, unsaved modules, and large-module performance. The server and
  both test binaries link as C. Both Fortran CTests passed at `-O0`,
  including all 158 LSP checks.
- [x] `fortran_parse_stmt.cpp` (2.2k). C classifies fixed- and free-form
  statements, parses declarations and executable statements, gathers
  references, and builds the construct tree. The native reader collects
  those records directly. The Fortran LSP and formatter
  CTests passed at `-O0`. Both diagnostic commands matched the previous
  build across 290 fixed- and free-form sources for the dispatch cutover.
- [x] `fortran_lsp_modules.{cpp,h}` (371). C owns file discovery,
  environment and compiler search paths, open and parsed caches,
  lookup precedence, cycle guards, and recursive staleness checks.
  The native server cutover passed the Fortran LSP CTest at `-O0`.
  The old C++ module index and virtual module provider were removed.
  The existing tests now exercise the same native workspace and ownership
  paths as the server. The server and test targets built at `-O0`, and the
  Fortran LSP CTest passed after the reader and workspace adapter removal.
- [x] `fortran_lsp_server.cpp` (669). C owns CLI dispatch, framing,
  routing, session state, request parameters, document storage, stale
  refresh, URI conversion, and response serialization. The C++ adapter
  supplies analyzer handles and result views. Both targets built at
  `-O0`, CTest passed, and eight CLI cases and a 90-message feature
  replay matched the previous binary. The C entry point now also owns
  open documents and module-cache handles and runs both diagnostic
  commands. The formatter's last C++ wrapper was removed, and the
  Lua binding calls its C API. The server links as C with no C++ runtime
  dependency. Both Fortran CTests passed at `-O0`, and 40 stdio inputs
  and four CLI inputs matched the previous binary.

### `gap` (30.1k lines)

- [x] `gap_lsp_vocab.{c,h}` (25.2k) -- the original table is unchanged. The generator
  emits C when run against GAP with a fixture manual archive.
  Focused tests and a live built-in hover passed.
- [x] `gap_parse.{cpp,h}` (1.7k). C owns token scanning, comments, line
  and byte positions, scanner diagnostics, leading-dot float rescans,
  and syntax tree storage.
  C also owns lookahead, token and comment storage, diagnostic positions,
  top-level recovery scanning, and operator parsing from OR through
  exponentiation. C parses atoms, references, assignments, call
  arguments and options, indexing, and record field selectors. C also
  parses lists, ranges, records, permutations, parameter lists, local
  declarations, functions, lambdas, statements, and both file modes.
  The C++ reader adapter was removed after the command-line readers and
  editor queries adopted the native parse.
  Both GAP CTests passed at `-O0` after the full reader cutover.
  The old and new servers matched on 404 file-mode verdicts and 41
  syntax-tree dumps.
- [x] `gap_format.{cpp,h}` + `gap_format_test.cpp` (432). The formatter
  consumes native parse records and performs indentation, continuation
  layout, multiline-token handling, and syntax-error reporting in C.
  The Lua and LSP callers use the native formatter API. The formatter
  tests and CLI drivers build and link as C. Both GAP CTests and the Lua
  binding compilation passed at `-O0`. Twenty-one formatter CLI runs
  matched the previous binary, and the sample passed the token-preservation
  and idempotence check.
- [x] `gap_lsp.{cpp,h}` + `gap_lsp_test.cpp` (2.0k). Formatting errors
  and the single changed-line edit run in C, called directly by the
  wire handler. The LSP document now retains native tokens, syntax nodes,
  comments, and parser diagnostics. C handles byte positions, token
  lookup, and plain string spans. Both GAP CTests passed at `-O0` after
  this cutover. Folding, signature call-site detection, argument
  selection, and label construction now run in C. C also scans
  package-level bindings, expands binder aliases, looks up vocabulary
  and startup globals, and checks identifier spelling. Both GAP CTests
  passed at `-O0` after these changes. Binding and occurrence records,
  the token-to-occurrence index, global binding times, the scope walk,
  and the definition and record-field indexes now run in C. Both GAP
  CTests passed at `-O0` after the scope and storage cutover. Definitions,
  references, prepare rename, rename conflict checks, and quoted
  occurrence ranges use the native binding API. Syntax diagnostics,
  local and global binding warnings, stable ordering, and CLI diagnostic
  formatting now run in C. Both GAP CTests passed at `-O0` after the
  navigation and diagnostics cutovers. Document symbols, token-only
  completion scopes for unfinished expressions, completion filtering and
  presentation, and manual vocabulary hover text now run in C. Both GAP
  CTests passed at `-O0` after these changes. Document-specific hover,
  nearby comment extraction, source previews, and complete signature
  results now run in C. The native document owns source text, parse
  records, bindings, and function indexes. If several indexed functions
  share a name, lookup uses the last indexed function. Both GAP CTests
  passed at `-O0` after the document cutover. The C test now calls the
  native document API directly, preserving all 58 checks and running all
  queries on every prefix of the robustness fixture. Both GAP CTests
  passed at `-O0`; the test executable links with no C++ runtime dependency.
- [x] `gap_lsp_server.cpp` (811). C owns command dispatch, parser
  verdicts, tree and top-level dumps, and stdio framing and writes.
  C also owns package discovery, dependency scanning, the root cache,
  per-document package context, URI decoding, CLI linting, JSON-RPC
  dispatch, open-document ownership, and every response serializer.
  The executable links as C with no C++ runtime dependency. Both GAP
  CTests passed at `-O0`, and 62 stdio inputs matched the C++ server
  byte for byte, including document changes and error replies.

### `go` (42.4k lines)

- [x] `go_ast_walk.{c,h}` walks the Go AST child schema from C. The
  C++ adapter supplies the existing AST fields and vectors. Child
  identity and order matched across 840,895 nodes in 768 Go documents,
  with synthetic coverage of all 55 node kinds. Native ASan and UBSan,
  WebAssembly, and standalone C17 cursor checks passed. The Go LSP
  matched 2,802 replies and notifications across 400 Go files, and
  the formatter output and status matched across 640 files. The editor
  launched the Go server and formatted imports. `just build-native`,
  `just test`, and `just build-web` passed.
- [x] `go_lsp_vocab.{c,h}` (100) -- exact lookup, package enumeration,
  and member queries run in C in `mep_c`. Native ASan and UBSan and
  WebAssembly comparisons matched all lookups, package lists, and 1,180
  type queries. The editor launched the Go server, and live completion,
  hover, and signature replies matched. The unchanged native Go LSP suite
  passed 106 checks, and `just test` and `just build-web` passed. The full
  Go LSP suite under Node hits the same stack overflow in both WebAssembly
  versions.
- [x] `go_printer_internal.h` (19) -- C17 build-tag API with a transition
  shim for the C++ printer. The standalone C and C++ header checks passed.
- [x] `go_ast.{cpp,h}` (1.1k, used by 7) -- token spellings, precedence,
  keyword lookup, identifier checks, and Go Unicode categories now run
  through `go_token.{c,h}` and the shared C UTF-8 functions. Native ASan
  and UBSan and WebAssembly comparisons matched all 256 token values, every
  Unicode code point, and 100,000 generated strings. Formatting matched on
  300 Go files, live Unicode symbol and formatting replies matched, and
  the editor formatting check, `just test`, and `just build-web` passed.
  AST comment normalization and shared directive detection now run in
  `go_comment_text.c`. Native ASan and UBSan and WebAssembly comparisons
  matched 30,000 comment and line-table cases, and live hover documentation
  matched. AST start and end position selection now runs through
  `go_ast_bounds.{c,h}` in C, with the existing C++ nodes supplying raw
  token positions and child fields. Native ASan and UBSan and WebAssembly
  matched both bounds for 840,895 parsed nodes in 768 files, with
  synthetic coverage of all 55 node kinds and a 100,000-node chain
  resolved iteratively. A standalone C17 caller passed on both targets.
  Live LSP comparisons matched 2,802 replies and notifications, and
  640 files formatted identically. The editor opened a Go file and
  formatted its imports. `just build-native`, `just test`, and
  `just build-web` passed. `go_ast_storage.{c,h}` now allocates and owns
  parser and printer nodes through the shared C arena. The C++ adapter
  constructs and destroys the existing node types. Native ASan and
  UBSan and WebAssembly matched 840,895 nodes across 768 documents and
  verified exactly-once destruction for 20,003 objects, including move
  operations and a failed construction. Standalone C17 allocation and
  cleanup checks passed on both targets. The Go LSP matched 2,802 replies
  and notifications, and 640 files formatted identically. The editor
  opened a Go file and formatted its imports. `just build-native`,
  `just test`, and `just build-web` passed. All 19 AST pointer-list
  fields and their parser and printer builders now use
  `go_ast_list.{c,h}` for storage, growth, copying, and release. The
  C++ adapter preserves typed access and value semantics. Native ASan
  and UBSan and WebAssembly AST digests matched for 840,895 nodes in
  768 documents. Standalone C17 list checks and C++ copy, move, and
  resize checks passed on both targets. Formatting matched across
  640 files, 2,802 live LSP replies and notifications matched, and
  the editor formatted a Go buffer. `just build-native`, `just test`,
  and `just build-web` passed. AST comment, identifier, and literal
  text now use the shared C `Str` through `go_ast_text.h`. Native
  ASan and UBSan and WebAssembly AST digests matched for 849,087 nodes
  across 1,280 documents, including Unicode, CRLF, and malformed
  input. Copy, move, and overlapping assignment preserved embedded
  NUL bytes. Formatting matched across 640 files, and 4,724 live LSP
  replies and notifications matched. The editor opened a Go buffer
  and formatted imports. `just build-native`, `just test`, and
  `just build-web` passed. All 55 node kinds now use the C records in
  `go_ast_nodes.h`. Native C code constructs nodes and implements
  child-field lookup, position queries, parenthesis unwrapping,
  field counting, and comment extraction. All 248 field offsets,
  record sizes, and alignments matched between C and C++ on native
  and WebAssembly. A standalone C17 program created and queried
  every kind on both targets, with no C++ runtime in the native link.
  The AST digest matched on 849,087 nodes across 1,280 documents under
  native ASan and UBSan and on WebAssembly. The Go suites passed, 640
  files formatted identically, and 4,724 live LSP replies and
  notifications matched. The editor formatted a Go buffer, and
  `just build-native`, `just test`, and `just build-web` passed.
  Recursive parsing remains in the separate `go_parse` plan item.
- [x] `go_lsp_vocab_data.c` (28.1k) -- the Go generator emits C17.
  Three signatures longer than 4,095 bytes use NUL-terminated byte arrays.
  All 14,035 regenerated rows matched byte for byte at runtime on native
  and WebAssembly.
- [x] `go_doc_comment.{c,h}` (803) -- Go doc-comment parsing and rendering
  run in C, including lists, headings, code blocks, inline quotes, and
  link definitions. Native ASan and UBSan and WebAssembly comparisons
  matched 40,000 generated comments. Another 650 Go files formatted
  identically. The live editor doc-comment check, `just test`, and
  `just build-web` passed.
- [x] `go_parse.{c,h}` (originally 3.2k, used by 6) -- the scanner now runs in
  `go_scan.{c,h}`, including semicolon insertion, token text, numeric and
  quoted literals, comments, and lexical diagnostics. Native ASan and UBSan
  and WebAssembly comparisons matched all 65,536 two-byte inputs and 50,000
  generated inputs, including token positions and diagnostics. Rune quoting
  matched across the Unicode range. The Go server's parser results matched
  on 960 source files and mutants, the live editor formatting check passed,
  and `just test` and `just build-web` passed. Literal decoding also runs
  in C, including partial output on malformed literals. Native ASan and
  UBSan and WebAssembly comparisons matched 100,000 generated literals.
  Physical line starts and parser position queries use `go_lines.c`.
  `go_parse_state.{c,h}` owns line offsets, the AST arena until result
  transfer, diagnostic collection and sorting, error quotas, nesting
  limits, synchronization, and scanner token endpoints. Under native
  ASan and UBSan and on WebAssembly, 1,280 documents matched across
  five parser modes, covering 1,133,251 scanned tokens and 2,790,301
  nodes. Standalone C17 tests covered recovery and arena ownership
  transfer. Formatting matched across 640 files, 4,724 live LSP replies
  and notifications matched, and the editor formatted a Go buffer.
  `just build-native`, `just test`, and `just build-web` passed.
  `go_parse_expr.{c,h}` disambiguates type parameter syntax, builds
  index nodes, and recognizes type switch guards. The same five-mode
  corpus and 26 targeted documents matched on native and WebAssembly.
  The Go formatter and LSP suites passed. `go_parse_cursor.{c,h}`
  advances the scanner, collects comment groups, and assigns leading
  and trailing comments. The five-mode corpus and 31 targeted comment
  documents matched on native and WebAssembly. Formatting matched on
  all 1,311 documents, the editor formatted a Go buffer, and 4,724 live
  LSP replies and notifications matched. `just test` and the native
  and WebAssembly builds passed. `go_parse_tokens.c` handles token
  expectations, synchronization, separator recovery, identifiers,
  literals, branch statements, and import specs. Native and WebAssembly
  parser comparisons matched across the five-mode corpus and 61
  targeted documents, including repeated recovery and diagnostic
  limits. Formatting matched on all 1,341 documents, and the Go
  formatter and LSP suites, live LSP comparison, editor formatting,
  and native and WebAssembly builds passed. Primary suffixes and
  composite literals now parse in `go_parse_expr.c`, including calls,
  conversions, selectors, type assertions, indices, slices, generic
  arguments, and keyed or nested literal elements. The five-mode parser
  corpus and 86 targeted documents matched on native and WebAssembly,
  and all 1,366 documents formatted identically. The deep WebAssembly
  probe used the editor's 2 MiB linear stack and a 4 MiB Node host
  stack to match the native baseline through the nesting limit. Native
  and WebAssembly builds, `just test`, editor formatting, and 4,724
  live LSP comparisons passed.
  Unary and binary expressions, operand parentheses, right-hand side
  precedence and recovery, and channel direction reassociation now run
  in `go_parse_expr.c`. The five-mode corpus and 87 targeted documents
  matched on native and WebAssembly, including operator fields, channel
  directions, and recovery. Deep calls, indices, and composites matched
  through the nesting limit using the editor's 2 MiB linear stack and
  the default Node host stack. Formatting matched on 1,367 documents.
  Native and WebAssembly builds, Go suites, editor formatting, and 4,724
  live LSP comparisons passed.
  `go_parse_type.c` now dispatches type rules and parses qualified,
  pointer, array, slice, map, channel, parenthesized, variadic, and
  instantiated types. It also distinguishes a named array field from
  an embedded generic type. The five-mode parser corpus and 102
  targeted documents matched on native and WebAssembly, including deep
  types and malformed arguments. Formatting matched on all 1,382
  documents. Native and WebAssembly builds, Go suites, editor formatting,
  and 4,724 live LSP comparisons passed.
  `go_parse_fields.c` parses struct fields and tags, interface methods
  and embedded constraints, function signatures, and parameter-list
  delimiters. The five-mode parser corpus and 83 targeted documents
  matched on native and WebAssembly. Formatting matched on all 1,363
  documents, the standalone C field probe passed on both platforms,
  and 4,724 live LSP replies and notifications matched. Deep struct,
  interface, and function types matched through the nesting limit.
  `just test` and both builds passed.
  `go_parse_params.c` groups named and unnamed parameters, validates
  variadics, recovers missing names and constraints, and completes
  generic type specifications. Function and interface signatures now
  parse their parameter lists entirely in C. The five-mode corpus and
  172 targeted documents matched on native and WebAssembly. Formatting
  matched on 1,452 documents. Standalone C parameter probes, both builds,
  the Go suites, editor formatting, and 4,724 live LSP comparisons passed.
  `go_parse_stmt.c` parses expression and statement lists, blocks,
  assignments, range bindings, labels, sends, increments and decrements,
  `go`, `defer`, `return`, and `if`/`else`. The five-mode corpus and
  108 targeted documents matched on native and WebAssembly, including
  malformed headers, repeated diagnostics, and an `else if` chain that
  reaches the nesting limit. Formatting matched on all 1,388 documents.
  Both builds, the Go suites, editor formatting, and 4,724 live LSP
  comparisons passed.
  The statement dispatcher, `for` and `range`, expression and type
  switches, `select`, and their clauses now run in C. Local declaration
  statements still call the C++ declaration parser. The five-mode
  corpus and 113 targeted documents matched on native and WebAssembly,
  including malformed headers and clauses, nested loops, and deep
  labels. Formatting matched on 1,393 documents. Standalone C control
  flow probes passed on both platforms, and 4,724 live LSP replies and
  notifications matched. Both builds and `just test` passed.
  `go_parse.c` now parses all remaining declarations, function literals,
  and complete files and exposes owned C parse and scan results. Grammar
  recursion stays in C, with the previous C++ interface provided inline
  by `go_parse.h`. The five-mode corpus and 94 targeted documents matched
  on native and WebAssembly, including scanner spans and recovery. All
  1,374 documents matched Go 1.26.5 diagnostics and the previous mep
  formatter. The standalone C parser and scanner linked without C++ on
  both platforms, and exercised the 10,000-level nesting limit with the
  editor's WebAssembly stack and an enlarged Node host stack. The editor
  formatted a Go buffer and 4,724 live LSP comparisons matched.
  `just build-native`, `just test`, and `just build-web` passed.
- [x] `go_printer_impl.h` (originally 159) -- the shared output buffer, positions,
  whitespace queue, indentation, and build-tag offsets use
  `go_print_buffer.{c,h}`. Comment-group selection and pending node
  comments use `go_print_comments.{c,h}`. Node-size caching uses the
  native integer map in `go_print_layout.c`. Token emission, comment
  flushing, source positions, and recursion-depth state use
  `go_print_emit.{c,h}`. The internal printer header is now C17 and
  shares the native AST traversal and subtree measurement API.
- [x] `go_tabwriter.{c,h}` (257) -- column alignment, escape handling,
  padding, and streamed writes run in C in `mep_c` using the shared UTF-8
  counter. Native ASan and UBSan and WebAssembly comparisons matched
  24,576 streamed inputs. The formatter matched on 300 Go files with three
  option sets; the editor and a focused WebAssembly run produced the
  expected aligned output. `just test` and `just build-web` passed. The
  standalone formatter suite originally hit a stack limit under Node.
  The native formatter verification below now runs it with the editor's
  WebAssembly stack and an enlarged Node host stack.
- [x] `go_lsp_internal.h` (134) -- document text, logical lines, the
  parsed AST, references, and imports use the C types from
  `go_lsp_source.h`. Lexical scopes, their name tables, and symbols use
  C types from `go_lsp_scope.h`. Diagnostic storage uses
  `go_lsp_diagnostic.h`. The complete document is owned by
  `GoLspAnalysis`. The internal header was replaced by the C analysis,
  feature, navigation, and type interfaces, with inline caller wrappers
  in `go_lsp.h`.
- [x] `go_lsp_pkgdoc.{cpp,h}` (1.2k) -- go.mod parsing, GOFLAGS option
  lookup, import-prefix matching, and module-cache path escaping now run
  in `go_module.{c,h}`. Native ASan and UBSan and WebAssembly comparisons
  matched 35,000 metadata and path cases. Ten documentation and export
  queries matched across normal modules, replacements, cache, vendor,
  and alternate module files. Live hover resolved the escaped cache path
  and matched the previous reply. The Go LSP suite, `just test`, and
  `just build-web` passed. `go_pkg_index.c` now discovers and caches
  source files, selects the package, extracts declarations and imports,
  and formats export summaries and tables. All 192 documentation and
  export queries matched, along with the wire lifecycle and CLI
  comparisons. Native ASan and UBSan and WebAssembly probes passed
  for 512 index lifecycles and cache invalidation. Both builds and
  `just test` passed. `go_pkg_resolve.c` now finds modules and resolves
  imports through the main module, replacements, vendor, the module
  cache, GOROOT, and GOPATH. All 42 documentation and export queries
  matched across 14 resolution scenarios. The earlier 192 package
  queries and wire lifecycle comparison also matched. Native sanitizer
  and WebAssembly probes passed for 512 module discovery and resolution
  lifecycles. Both builds and `just test` passed. `go_pkg_doc.c` now
  handles documentation queries, unsaved-file overlays, symbol
  lookup, and Markdown rendering. All 181 focused documentation
  queries matched, as did the previous package, module resolution,
  and wire lifecycle comparisons. Native ASan and UBSan and
  WebAssembly probes passed for 512 rendering and unsaved-file
  lifecycles. Both builds and `just test` passed. `go_pkg_member.c`
  now infers external receiver types and resolves promoted fields and
  methods. All 642 focused live replies matched, including constructor
  results, chained calls, and multiline assignments. The server now
  links as a C executable. Existing C++ tests use the inline shim in
  `go_lsp_pkgdoc.h`. Native ASan and UBSan and WebAssembly probes
  passed for 512 receiver lifecycles. All 9,366 prior wire comparisons
  matched again. Both builds, isolated C and C++ header checks, and
  `just test` passed.
- [x] `go_printer.{c,h}` (originally 844) -- bounded source positions, line lookup,
  and line merging use the shared C line table. Import sorting calls that
  table directly. Native ASan and UBSan and WebAssembly comparisons matched
  30,000 source-position and comment cases and 12,000 import cases. Live
  definition positions and editor import formatting matched. Final
  tabwriter alignment, build-tag integration, whitespace trimming, and
  token-spacing decisions now run through `go_print_text.c`. Native ASan
  and UBSan and WebAssembly comparisons matched 35,000 rendering and
  numeric cases and all 65,536 token-and-next-byte pairs. Another 700 Go
  files formatted identically. The editor printed aligned columns with
  canonical numeric spellings, and `just test` and `just build-web` passed.
  `go_print_buffer.c` now writes the output and tracks byte positions,
  processes whitespace and comment boundaries, and records build-tag
  offsets. Native ASan and UBSan and WebAssembly comparisons matched
  7,250 print results across five printer configurations. CLI output
  matched across 1,582 documents, 4,724 live LSP comparisons matched,
  and standalone C buffer probes passed on both platforms. Both builds,
  `just test`, and live editor formatting passed. `go_print_comments.c`
  now selects and renders comments, including doc-comment formatting,
  directives, line comments associated with individual nodes, and
  block-comment prefixes. Native ASan and UBSan and WebAssembly matched
  8,420 print results across five configurations, including 234 new
  comment cases. CLI output matched across 1,816 documents, standalone C
  comment probes passed on both platforms, and 4,724 live LSP replies
  and notifications matched. Both builds, `just test`, and the live
  editor check passed. `go_print_emit.c` now handles token and literal
  emission, pending comments, inserted spacing, and recorded output
  lines. The five-configuration print comparison matched 8,990 results,
  CLI output matched on 1,930 documents, and standalone C emitter
  probes passed on both platforms. Both builds, `just test`, and 4,724
  live LSP comparisons passed. `go_printer.c` now runs complete AST
  printing and subtree measurement in C. `go_printer.h` provides an
  inline compatibility interface for existing C++ callers. Standalone
  C probes linked the parser and printer without C++ on native and
  WebAssembly, and verified the printer's nesting limit.
- [x] `go_printer_build.c` (451) -- modern and legacy build-tag parsing,
  normalization, rendering, and relocation run in C. Native ASan and UBSan
  and WebAssembly comparisons matched 35,000 generated cases, including
  invalid and oversized constraints. Another 450 Go files with build
  constraints formatted identically. The editor synchronized modern and
  legacy tags, and `just test` and `just build-web` passed.
- [x] `go_printer_nodes.c` (originally 1.4k) -- numeric literal normalization
  now runs in C, with unchanged AST traversal and printing callers.
  Native ASan and UBSan and WebAssembly comparisons matched 35,000
  generated number cases, including malformed input and ordinary
  unchanged numbers. `go_print_layout.c` now computes binary spacing,
  control-clause parentheses, indentation of multiline lists, and
  declaration type columns. It also canonicalizes import literals and
  caches subtree widths. Native ASan and UBSan and WebAssembly matched
  8,990 results across five print configurations. CLI output matched on
  1,930 documents, and the Go suites, live editor formatting, standalone
  C layout probes, both builds, and 4,724 live LSP comparisons passed.
  `go_print_expr.{c,h}` now traverses expressions, including calls,
  selectors, assertions, slices, operators, literals, and type nodes.
  Expression lists, multiline commas, and keyed literal alignment run
  in C.
  Native and WebAssembly comparisons matched 9,750 print results in five
  configurations, including 160 targeted expression documents. CLI
  output matched on 2,090 documents, and standalone C probes covered
  incomplete literals and depth-limit handling on both platforms.
  Both builds, `just test`, live editor formatting, and 4,724 live LSP
  comparisons passed.
  Function signatures, type parameter lists, struct fields and tags,
  and interface methods now print in C as well. Native ASan and UBSan
  and WebAssembly comparisons matched 10,365 results across five
  configurations, including 130 new signature and field documents. CLI
  output matched on 2,220 documents. Standalone C probes covered
  signatures and filtered field lists, and 4,724 live LSP replies and
  notifications matched. Both builds and `just test` passed.
  `go_printer_nodes.c` now prints statements, control flow, declarations,
  compact function bodies, and complete files. Native ASan and UBSan and
  WebAssembly comparisons matched 11,015 results across five print
  configurations, including 130 targeted statement and declaration
  documents. CLI output matched on 2,350 documents, the editor formatted
  a Go buffer, and 4,724 live LSP comparisons matched. `just build-native`,
  `just test`, and `just build-web` passed.
- [x] `go_format.{c,h}` + `go_format_test.c` (335) -- the formatter
  driver, fragment detection, indentation, surrounding whitespace, and
  post-format parse validation run in C. Native ASan and UBSan and WebAssembly comparisons
  matched 30,000 cases, including 19,399 rejections and reuse of the result
  buffer. Another 750 Go files formatted identically. The unchanged
  formatter suite, live editor and LSP checks, `just test`, and
  `just build-web` passed. The test harness subsequently moved to C. All
  20 checks passed, and its CLI matched on 300 files, stdin fragments,
  errors, and option edge cases. Parsing, import sorting, and printing now
  run directly in C, with the formatter test executable linked as C.
  Native ASan and UBSan and WebAssembly comparisons matched 2,541
  documents and 2,361 successful reformat calls using the result buffer
  as input. CLI output and diagnostics matched on the same documents.
  The full WebAssembly formatter suite passed with the editor's 2 MiB
  linear stack and a 4 MiB Node host stack. Both builds, `just test`, and
  4,724 live LSP comparisons passed.
- [x] `go_sort_imports.c` (168) -- run splitting, stable sorting,
  duplicate handling, line merges, and comment attachment and positions
  run in C, including applying import and comment positions to the AST.
  Native ASan and UBSan and WebAssembly comparisons matched 12,000
  generated import cases, including AST positions and formatted output.
  Another 600 Go source files formatted identically. The live editor
  sorted and deduplicated an import block with comments. The native
  AST comparison matched 1,292 parsed files, and WebAssembly matched
  1,293. The comparisons covered 2,952 retained imports, 16,998 comment
  groups, and the physical line tables. The old C++ caller interface
  remains inline in `go_printer.h`.
- [x] `go_lsp.{cpp,h}` + `go_lsp_test.cpp` (2.0k) -- formatting edit
  ranges and replacement text now run through `go_lsp_format.c`. Native
  ASan and UBSan and WebAssembly comparisons matched 60,000 edit cases
  and six live wire replies matched. The unchanged 106-check Go LSP suite,
  live editor check, `just test`, and `just build-web` passed.
  `go_lsp_source.c` owns source and parse results and handles position
  conversion, slicing, syntax diagnostic ranges, reference lookup,
  and predeclared and import names. Native ASan and UBSan and WebAssembly
  probes matched 65,536 position and reference cases, 1,024 documents,
  and 35,188 import names. All 4,724 live LSP replies and notifications
  matched. Both builds and `just test` passed. `go_lsp_scope.c` now owns
  the lexical scopes and name tables and handles enclosing-scope and
  ancestor lookups. Native ASan and UBSan and WebAssembly probes passed
  for scope growth, shadowing, equal-start scopes, and Unicode name
  ordering. All 4,724 live LSP replies and notifications matched again.
  The native and WebAssembly builds and `just test` passed.
  Symbols now also use C-owned storage and position-aware lookup in
  `go_lsp_scope.c`. Native ASan and UBSan and WebAssembly probes passed
  for ownership, symbol array growth, and visibility before and after
  local declarations. All 4,724 live replies and notifications matched,
  along with 1,082 focused replies covering shadowing, methods, imports,
  and rename. The native and WebAssembly builds and `just test` passed.
  Reference storage and stable source ordering, import path unquoting,
  import metadata ownership, and the import binding predicate now run
  in `go_lsp_source.c`. Native ASan and UBSan and WebAssembly probes
  passed for 16,384 references and 8,192 import cases. The live
  comparisons matched 4,724 general messages, 1,082 focused symbol
  and rename replies, and import hover and diagnostics across 96
  documents. The native and WebAssembly builds and `just test` passed.
  Diagnostic storage, stable ordering, parser-error replacement, lint
  formatting and severity checks now run in `go_lsp_diagnostic.c`.
  Host filename and build directive checks run in `go_lsp_source.c`.
  Lint output and exit status matched across 2,208 files spanning
  platform suffixes, build constraints, syntax errors, and semantic
  diagnostics. Live LSP comparisons matched again. Native ASan and
  UBSan and WebAssembly probes passed for 8,192 diagnostic records,
  parser-error replacement, lint formatting, and host filtering.
  The native and WebAssembly builds and `just test` passed.
  `go_lsp_flow.c` now handles statement termination and unreachable
  successors, missing returns in declarations and nested function
  literals, self-assignment, and branch placement. Lint output and
  exit status matched on 1,404 focused fixtures and the 2,208
  diagnostic fixtures. The live LSP comparisons matched again.
  Native ASan and UBSan and WebAssembly probes passed for 1,536
  termination cases and direct diagnostic checks. The native and
  WebAssembly builds and `just test` passed.
  `go_lsp_bind.c` now binds declarations, reads and writes, imports,
  and function labels. It generates unused-name, import, and
  standard-library member diagnostics. Native ASan and UBSan and
  WebAssembly probes passed for 256 binding and diagnostic cases.
  Lint matched on 256 focused fixtures and all 3,612 prior diagnostic
  and control-flow fixtures. The live LSP comparisons matched again.
  The native and WebAssembly builds and `just test` passed.
  `go_lsp_analysis.c` now owns the complete analyzed document and
  performs declaration, expression, and statement traversal in C.
  `go_lsp_format.c` also runs the formatter and constructs the
  replacement. The C++ implementation source was removed and callers
  retain the inline shim in `go_lsp.h`. Strict C17 and C++20 header
  checks passed. Native ASan and UBSan and WebAssembly probes passed
  for 512 complete analysis lifecycles and the formatter entry point.
  Live LSP and editor comparisons passed. Lint output and status
  matched on 768 focused resolver fixtures and all 3,868 prior fixtures.
  The native and WebAssembly builds and `just test` passed.
- [x] `go_lsp_features.cpp` (1.2k) -- navigation ranges, reference
  collection, rename validation and edit ranges, document symbols, and
  folding run in `go_lsp_navigation.c`. All 1,346 focused live replies
  matched for selector navigation, rename, outline, and folding.
  The 5,904 earlier live comparisons matched again. Native ASan and
  UBSan and WebAssembly probes passed for 512 complete query and
  cleanup lifecycles. The native and WebAssembly builds and
  `just test` passed.
  `go_lsp_types.c` now resolves receiver types, promoted members,
  standard-library signatures, and selector declarations in C.
  Declaration text also runs in C. All 962 focused replies matched for
  type-dependent completion, hover, signature help, and definition.
  The prior 7,250 live comparisons matched again. Native ASan and UBSan
  and WebAssembly probes passed for 512 type, member, and selector
  lifecycles. The native and WebAssembly builds and `just test` passed.
  Completion, hover, and signature-help responses now run in
  `go_lsp_features.c`. The prior C++ source was removed and existing
  callers use inline wrappers. All 1,154 focused replies matched across
  import and scope completion, standard-library and promoted-member
  hover, and nested and generic signature help. All 8,212 earlier
  comparisons matched again. Native ASan and UBSan and WebAssembly
  probes passed for 512 feature query and cleanup lifecycles.
  The native and WebAssembly builds and `just test` passed.
- [x] `go_lsp_server.cpp` (753) -- the wire server, document cache,
  diagnostics publishing, and CLI dispatch now run in C in
  `go_lsp_server.c`. The server uses the shared C JSON-RPC framing
  and native analysis and feature APIs. The package documentation
  item still supplies three C-callable entry points. All 9,366 previous
  live comparisons and 4,636 lint fixtures matched. The lifecycle
  comparison covered malformed JSON, CRLF, document changes and
  close, package hover, and shutdown. Eleven CLI cases also matched.
  Native ASan and UBSan passed the lifecycle and 2,500 focused live
  replies. The server source compiled with Emscripten, and the native
  and WebAssembly builds and `just test` passed.

### `haskell` (5.6k lines)

- [x] `haskell_lsp_stdlib.{c,h}` (1.4k) -- the generator emits C. The committed table
  retains the original payload.
  Focused tests and a live built-in hover passed.
- [x] `haskell_lsp.{c,h}` + `haskell_lsp_test.c` (formerly 3.6k C++ lines) --
  `haskell_lsp_lex.c` now scans tokens for the analysis and workspace
  index. Native ASan and UBSan and WebAssembly comparisons matched
  every token field across 16,384 inputs, including malformed input,
  qualified names and operators, multiline strings, and nested
  comments. All 3,330 live replies matched across 128 documents.
  The native and WebAssembly builds and `just test` passed.
  The extractor and feature code still use the C++ token adapter.
  `haskell_lsp_syntax.c` now owns the tree and native tokens and
  computes syntax diagnostics, token hit-testing, and folding.
  All 512 lint fixtures matched output and exit status, covering
  malformed layout, nested errors, deep input, and CRLF.
  All 3,330 live replies matched again. Native ASan and UBSan and
  WebAssembly probes passed for 512 parse and query lifecycles.
  Both builds and `just test` passed.
  `haskell_haddock.c` now renders inline and block markup, code spans,
  first-sentence summaries, and comment markers. Native ASan and UBSan
  and WebAssembly comparisons matched all five operations across
  16,384 inputs. All 160 documentation and outline queries, 3,330
  live replies, and 512 lint fixtures matched. Both builds and
  `just test` passed.
  `haskell_lsp_workspace.c` now handles path normalization, bounded
  workspace discovery, deduplication by real path, file reading, and
  saved-file refreshes. The C index owns declaration payloads through
  the extractor adapter and visits them in canonical path order.
  All 902 focused replies matched for cross-file lookup, symlink and
  build-directory handling, explicit index paths, and save events.
  Native ASan and UBSan and WebAssembly probes passed for 512
  workspace lifecycles. Both builds and `just test` passed.
  Windows-only path code passed a syntax check; drive and UNC paths
  were not exercised on Windows.
  `haskell_lsp_layout.c` now builds the code-token index, chunks
  declarations by layout, finds brackets and token positions, joins
  source text, attaches Haddock comments, and splits signatures into
  arguments and results. The persistent C++ token copy was removed.
  All 4,232 live replies, 160 documentation and outline queries, and
  512 lint fixtures matched. Native ASan and UBSan and WebAssembly
  probes passed for 512 layout lifecycles. Both builds and `just test`
  passed.
  `haskell_lsp_extract.c` now parses imports and module re-exports
  and extracts local bindings from equations, do binds, lambdas,
  and case alternatives, including local signatures. All 1,634
  focused live replies matched for cross-module navigation, local
  hover and references, and rename. The earlier 4,232 live replies,
  160 documentation and outline queries, and 512 lint fixtures
  matched again. Native ASan and UBSan and WebAssembly probes
  passed for 512 extraction lifecycles. Both builds and `just test`
  passed. The C extractor also recognizes function and method
  signatures, type aliases and families, foreign names, class and
  instance headers, and member boundaries. All 336 focused declaration
  outline and documentation queries and the earlier 6,538 comparison
  cases matched. `just test` and `just build-web` passed before the
  switch to batch verification.
  The C extractor now also builds data and newtype declarations, data
  families, GADT and ordinary constructors, and record fields. It
  identifies top-level equations, including operator and guarded
  definitions. The `-O0` Haskell LSP batch passed all 102 existing checks,
  and 816 declaration outline and documentation queries matched the
  baseline. The entire declaration walk now runs through
  `haskell_extract_file`, including module and pattern declarations,
  signature/equation merging, class and instance members, and the
  collection of imports, re-exports and local bindings. Both open
  documents and workspace indexing use it. The `-O0` Haskell LSP test
  passed all 102 checks, and 816 declaration queries and 1,634 live
  import, re-export, local binding and rename replies matched the
  baseline. Open documents and indexed files now retain the C
  declaration table and its name index. C++ queries borrow views of
  names, types, arguments, and documentation. The `-O0` test passed
  all 102 checks, with 902 workspace replies and 816 outline and
  documentation queries matching the baseline.
  `haskell_lsp_outline.c` now computes outline depth and summaries,
  document symbol kinds and ranges, and parent relationships from the
  C declaration table. The `-O0` Haskell test passed all 102 checks.
  All 3,330 live replies, including document symbols, and 816 outline
  and documentation queries matched the baseline.
  `haskell_lsp_docs.c` now renders project and standard-library
  declarations, member lists, and parameter and return documentation.
  The `-O0` Haskell test passed all 102 checks, and the 3,330 live
  replies and 816 outline and documentation queries matched again.
  `haskell_lsp_lookup.c` now indexes standard-library modules and
  names, resolves qualified and unqualified top-level names, applies
  import restrictions and implicit Prelude rules, and follows module
  re-exports for lookup and completion. The `-O0` test passed all 102
  checks. All 5,866 live replies matched, including the targeted
  workspace, import, re-export, local binding, and rename cases.
  Token resolution, local scope selection, definition locations,
  reference matching, and rename eligibility and validation also
  run in C. The open-document queries now use the native local
  bindings directly. All 102 Haskell checks passed at `-O0`, and
  the 5,866 live replies matched again.
  `haskell_lsp_signature.c` now finds the active application and
  builds signature help, including argument ranges and documentation.
  `haskell_lsp_complete.c` now handles completion context, candidate
  selection and ordering, deduplication, and replacement ranges.
  The `-O0` Haskell test passed all 102 checks. All 4,232 live
  replies matched across the document and workspace comparisons.
  `haskell_lsp.c` now owns document and workspace lifetimes and
  exposes the analysis API to C callers. Hover and named documentation
  use the same C engine. `haskell_lsp_compat.cpp` adapts the C results
  for existing C++ callers. The unchanged Haskell test passed all
  102 checks at `-O0`. All 4,232 live replies and 816 outline and
  documentation queries matched. A strict C17 caller linked without
  a C++ runtime and exercised hover, definitions, signature help,
  and rename.
  The test driver now calls the C API directly and retains all 113
  assertions, including the optional Datamunge fixture. The C-only
  test executable passed all 102 available checks at `-O0` and
  needed only libc at runtime. The Datamunge fixture was absent.
- [x] `haskell_lsp_server.c` (formerly 682 C++ lines) --
  JSON-RPC dispatch, document synchronization, and the lint,
  documentation, and outline commands call the C analysis API.
  The last C++ caller and compatibility shim were removed. The
  executable links only libc on Linux. The `-O0` batch matched
  5,866 live replies, 512 lint fixtures, and 816 outline and
  documentation queries. Additional comparisons covered open, change,
  save, close, and exit, document highlights, reference filtering,
  completion resolve, and command-line errors. The Haskell checkpoint
  passed `just test` (625 C headers, 102 Haskell checks) and
  `just build-web`.

### `java` (6.6k lines)

- [x] Removed `java_ast.h` (462). It declared an unimplemented
  `javaast` parser API with no repository callers or build targets.
  The Java LSP and formatter test targets built and passed after removal.
- [x] `java_format.{c,h}` + `java_format_test.c` (111) -- the
  existing pass-through formatter and its CLI test build as C17. The
  unchanged C++ test passed before the test harness port. Native ASan
  and UBSan and WebAssembly passed 66,049 byte-preservation cases.
  The C harness passed on both platforms, and the CLI, live editor,
  and LSP formatting checks matched prior behavior. `just test`
  and `just build-web` passed.
- [x] `java_gjf_javadoc.{c,h}` (formerly 1.3k C++ lines) --
  The classic Javadoc formatter's lexer, tag processing, and line
  writer run in C. The C API and its C++ adapter produced identical
  output to the previous implementation on 7,013 cases at `-O0`,
  including malformed tags, nested lists, snippets, Unicode,
  and preformatted blocks. The standalone C formatter linked
  without a C++ runtime, and the Java formatter and LSP tests passed.
  The GJF layout engine still uses the adapter.
- [x] `java_lsp_javadoc.{c,h}` (formerly 978 C++ lines) --
  The C implementation renders Javadoc and declaration pages, indexes
  Java source declarations, and searches source paths. Existing C++
  callers use compatibility adapters. All 600 rendering cases, 1,024
  source index and package cases, and 96 workspace queries matched the
  prior implementations. The Java LSP test passed all 80 checks at
  `-O0`.
- [x] `java_lsp_vocab.h` (82) -- the header now declares the generated
  C table. The unimplemented C++ lookup API had no callers and was
  removed. The generator emits C17 string chunks. With the available
  JDK 21, the emitted table compiled at `-O0` under strict C17 and
  all 4,701 per-type payloads matched the earlier generator.
- [x] `java_gjf_doc.{cpp,h}` (1.9k) --
  `java_gjf_input.c` now handles UTF-16 measurements, Java and Guava
  whitespace semantics, line boundaries, and annotated token grouping.
  `java_gjf_comments.c` now handles line wrapping, parameter comment
  rewriting, indentation, and Javadoc formatting. Removed the Javadoc
  formatter's C++ adapter after converting its last caller. All 2,633
  input cases and 4,100 comment cases in four modes matched at `-O0`.
  `java_gjf_output.c` accumulates formatted lines, tracks their token
  ranges, merges partial-format regions, and computes and applies edits.
  All 5,000 comparisons of formatted lines and partial edits matched at
  `-O0`, including overlapping regions, clipped requests, and edits
  with the same start offset. The Java LSP and formatter tests passed.
  `java_gjf_layout.c` implements the document tree, widths, token ranges,
  conditional indentation, line breaking, and output traversal. All
  7,000 comparisons of nested trees, break tags, and rendered lines
  matched at `-O0`. `java_gjf_ops.c` inserts leading and trailing
  comments, applies forced-break whitespace rules, and assembles the
  document tree. All 7,000 operation-stream and rendered-output
  comparisons matched at `-O0`. Input indexing now lives in
  `java_gjf_input.c`, including token and line ranges, position lookups,
  and comment-aware span calculations. All 2,633 expanded input
  comparisons matched at `-O0`. The C cursor handles token matching,
  draining, partial-format boundaries, and diagnostic messages and line
  numbers. The C output manages conditional blank lines and reads the
  input index directly when appending and computing edits. All 7,000
  cursor and diagnostic comparisons and 5,000 blank-line and edit
  comparisons matched at `-O0`. The native operation builder now owns
  document nodes, indents, and break tags, and writes the tree directly
  to the C output. Removed both C++ files. All 7,000 full operation and
  output comparisons matched at `-O0`, and a strict C17 link and render
  check exercised the native pipeline through partial edit generation.
  The Java stage passed `just test` and `just build-web`.
- [x] `java_lsp.{c,h}` + `java_lsp_test.c` (formerly 1.0k C++ lines) --
  Document analysis, completion, receiver and type inference,
  Javadoc hover, formatting, and diagnostic formatting use the C API.
  The unchanged C++ test passed all 80 checks before conversion, and
  the C test passed the same 80 checks at `-O0` with no C++ runtime
  dependency. All 634 live Java LSP replies matched the previous
  binary.
- [x] `java_lsp_server.c` (formerly 747 C++ lines) --
  The C server preserves JSON-RPC document sync, workspace hover,
  inherited and chained method lookup, and the lint and documentation
  commands. The Java LSP and Javadoc C++ shims were removed along
  with their last caller. The server links only libc on Linux.
  The `-O0` comparison matched 634 live replies and 96 workspace
  documentation queries, with additional protocol and CLI coverage.
  The C analysis suite passed all 80 checks.

### `julia` (17.1k lines)

- [x] `julia_lsp_vocab.{c,h}` (formerly 2.0k C++ lines) --
  The Julia 1.12.6 generator emits a C17 vocabulary table and the
  existing LSP callers use its C interface. All 1,929 generated records
  matched, the table compiled under strict C17 at `-O0`, and the Julia
  LSP test passed.
- [x] `julia_parse.h` + `julia_parse_test.c` (formerly 682 C++ lines) --
  The public C17 header exposes owned trees and diagnostics, and the
  C test exercises it directly for unit checks and tree and diagnostic
  dumps. The temporary C++ adapter was removed after the parser,
  formatter, and LSP switched to C. All 5,197 dump comparisons matched
  at `-O0` and the parser, formatter, and LSP tests passed.
- [x] `julia_format_internal.h` (formerly 260 C++ lines).
  Removed when the C driver took ownership of the formatter's
  mutable tree, buffer, and rule dispatch. The formatter object
  depends on the public C parser API.
- [x] Julia LSP package indexing (formerly `julia_lsp_packages.{cpp,h}`, 499 lines) --
  `julia_package_paths.c` resolves load paths, enclosing projects,
  development manifests, and versioned environments. It also extracts
  definition names and docstring signatures. Package reads and cache
  metadata use the C filesystem API. All 11,520 discovery comparisons
  and the text helper cases matched at `-O0`. The Julia LSP test passed.
  `julia_package_index.c` owns package rows, their strings and name
  index, and the synchronized file cache. The C cache test passed for
  concurrent lookup, file changes, stable name ordering, and retained
  packages after cache invalidation. The Julia LSP suite passed at
  `-O0`, including package hover, completion, signatures, and definitions.
  `julia_package_collect.c` walks the parsed source and collects exports,
  signatures, documentation, and definition sites. Package discovery
  calls a C source builder that parses and indexes directly, without
  running scope analysis. Both C++ package files were removed. The LSP
  suite passed at `-O0`, and 3,012 live messages matched across 167
  documents, including requests against a test package on the load path.
- [x] `julia_parse_internal.h` (formerly 291 C++ lines).
  Removed with the C++ grammar adapter. The C parser owns its
  stream state and recovers from the peek limit at the grammar entry.
- [x] `julia_format.{c,h}` + `julia_format_test.c` (formerly 1.2k C++ lines).
  The C entry point owns parse validation, refusal diagnostics, and
  token preservation checks. The Lua and LSP callers use the C API,
  and the formatter test driver is C. The 33 formatter
  checks and Julia LSP suite passed at `-O0`. All 1,716 formatter
  comparisons and 1,096 live LSP replies matched. C also matches
  Runic's format on/off directives directly in the source buffer.
  The formatter and LSP suites passed at `-O0`, and 441 directive
  comparisons matched the previous formatter.
  The mutable text buffer uses C storage and C seek, read, and
  replace operations. C also builds the mutable tree from the green
  tree and owns its shared child vectors for each formatting call.
  Its pre-pass tree normalization also runs in C, including moving
  trivia between blocks and checking block delimiters. Internal
  normalization refusals now identify the C assertion location.
  The C driver traverses the tree, tracks directive state and
  indentation, and repeats rewrites until nodes stabilize. It also
  tracks macro ancestry for the explicit-return rule without copying
  macro names. C determines rule order and calls all 25 rules directly.
  The C++ driver and private C++ headers were removed. The formatter
  object links through the C parser API. The parser migration is
  tracked separately.
  Both suites passed at `-O0`. All 7,505 formatter comparisons
  matched, including Julia Base files, plus 60 focused directive cases
  and 100 nested macro cases.
- [x] `julia_format_indent.cpp` (formerly 974 C++ lines, now in `julia_format.c`).
  Four-space indentation and multiline string and command layout now
  run in C. C also tags continuation lines in infix expressions,
  assignments, declarations, generators, and implicit tuples.
  C also normalizes block-body newlines and tags indentation for
  control flow, functions, modules, and delimited lists. The C++
  indentation source was removed. Both suites passed at `-O0`.
  All 48 focused block cases, 396 focused list cases, and 7,505
  broader formatter comparisons matched exactly.
- [x] `julia_format_passes.cpp` (formerly 1.7k C++ lines, now in `julia_format.c`).
  Hexadecimal integer padding and floating-point spelling normalization
  edit the C text buffer directly. The formatter and LSP suites passed
  at `-O0`, and 437 numeric inputs plus 4,996 broader cases matched
  the previous formatter. C also expands tabs and trims whitespace
  around comments and line endings. Both suites passed at `-O0`,
  and 132 focused whitespace inputs and 4,996 broader cases matched.
  The rules for leading, trailing, and consecutive newlines also
  run in C. Both suites passed at `-O0`, with 384 focused newline
  cases and 7,505 broader cases matching. Trailing-semicolon removal
  and comment spacing also run in C. Both suites passed at `-O0`,
  with 216 focused cases and 7,505 broader cases matching. Operator,
  assignment, anonymous function, and ternary spacing share a C rule.
  Both suites passed at `-O0`, with 261 focused spacing cases and
  7,505 broader cases matching. Keyword spacing and the rule that
  braces the right-hand side of `where` now run in C. Both suites
  passed at `-O0`, and 176 focused keyword cases and 7,505 broader
  cases matched. C now writes `in` in loops and comprehensions and
  parenthesizes infix calls used as range operands. Both suites
  passed at `-O0`, and 120 focused iterator and range cases and 7,505
  broader cases matched. Compact operator spacing and export, public,
  global, and local declaration spacing now run in C. Both suites
  passed at `-O0`, and 7,505 broader cases matched exactly. All 160
  focused cases matched output and exit status, with 16 internal
  assertion messages reporting more specific causes. Import, using,
  alias, and let-binding spacing now run in C. Both suites passed
  at `-O0`.
  The self-check now lexes and compares the input and output in C,
  including statement separators, comments, OpenMP and preprocessor
  tokens, continued strings, and equivalent END spellings. The two
  CTests passed, and five formatter wire cases matched the previous
  binary.
  Final line emission runs in C, including OpenMP prefixes, labels,
  indentation, and width fallback. The formatter and LSP CTests passed
  at `-O0`, and 28 width cases matched the previous binary.
  C now reads logical lines, including semicolon boundaries, continued
  strings, comments, OpenMP prefixes, and fypp continuation. It owns
  the physical-piece queue and joined buffers. The formatter and LSP
  CTests passed after the reader cutover. C also locates continuation
  breaks and maps them onto whitespace-reformatted text before splitting
  it back into physical lines. C now removes surplus blanks and applies
  arithmetic, relational, logical, PRINT/READ, and NAMELIST spacing.
  C also handles bracket, comma, semicolon, percent, .NOT., and
  assignment spacing. Both formatter and LSP CTests passed at
  `-O0`. C now applies spacing across statement pieces, preserves
  protected literals, recognizes declaration and USE spacing contexts,
  and rewrites construct labels and USE ONLY separators. The formatter
  and LSP CTests passed. The scope table, WHERE/FORALL and fypp scope
  recognition, and END keyword spacing now run in C. The formatter
  and LSP CTests passed at `-O0`. The two-pass driver still runs in C++. The 7,505 broader cases matched exactly, and all 128
  focused cases matched output and status, with nine assertion
  wording changes. The explicit-return rule now runs in C, including
  branch checks and handling for functions that end in loops. Both
  suites passed at `-O0`, and 90 focused cases and 7,505 broader
  cases matched exactly. List spacing and trailing-comma handling
  now run in C, and the original passes file was removed. Both
  suites passed at `-O0`, with 396 focused list cases and 7,505
  broader cases matching exactly. Indentation tagging is tracked
  in its own checklist item.
- [x] `julia_lsp_internal.h` (146).
  The compact node kinds, projected syntax nodes, and child arrays
  now live in `julia_lsp_syntax.{c,h}`. The C source buffer owns the
  joined text and line index, and `julia_lsp_navigation.{c,h}` owns the
  occurrences and their names. `julia_lsp_scope.{c,h}` owns the scopes,
  bindings, and module import lists. C also owns variable records,
  method lists, and retained document packages. The original header
  was removed. `julia_lsp_document.{c,h}` owns and frees the document,
  builds its parsed state, and dispatches feature requests.
- [x] `julia_parse_kinds.c` (formerly 109 C++ lines) --
  `julia_parse_kinds.c` now handles runtime kind lookup, flag suffixes,
  Julia-style string character iteration, and source locations. Both
  languages read the same kind and marker tables. Green-tree traversal
  and diagnostic scanning now run on C-owned storage.
  The parser, formatter, and LSP tests passed at `-O0`. Trees and
  diagnostics matched the original for all 3,001 comparison inputs.
- [x] `julia_parse_stream.c` (formerly 705 C++ lines) --
  `julia_green_tree.c` builds the flat tree directly from the stream's
  C-compatible token and range records. It also owns diagnostic messages
  and handles their stable ordering and truncation. `julia_literals.c`
  validates floating-point, character, and string literals. The parser,
  formatter, and LSP tests passed at `-O0`, and trees and diagnostics
  matched for 1,440 targeted literal inputs and 3,001 general inputs.
  `julia_parse_buffer.c` owns lookahead, output tokens, and ranges.
  It also handles token consumption, child and lookbehind queries,
  and token splitting, gluing, and remapping. Trees and diagnostics
  matched across the same inputs and 120 Julia Base and stdlib files
  at `-O0`. C computes diagnostic spans and validates and formats
  lexer errors with native character classification and quoting.
  An additional 18 targeted error inputs matched. The C stream now
  owns dispatch, diagnostics, and recovery after peek exhaustion.
  The remaining C++ grammar calls the same stream API as the native
  import and string rules. Removed the C++ stream source. All 7,563
  dump comparisons and the three Julia suites passed at `-O0`.
  A forced peek-exhaustion check passed under ASan and UBSan.
- [x] `julia_parser.cpp` (formerly 2.7k C++ lines) --
  `julia_parse_imports.c` implements `import` and `using` paths,
  aliases, lists, and error recovery against the native parse buffer.
  It calls the C expression parser for individual names and operators.
  Trees and diagnostics matched for 756 targeted import cases and 3,001
  general inputs, and all three Julia suites passed at `-O0`.
  `julia_parse_strings.c` handles string chunks, interpolation
  dispatch, triple-quoted indentation, and missing delimiters. It
  delegates interpolated expressions to the existing grammar.
  Trees and diagnostics matched on 2,366 targeted string cases and
  4,441 general and literal cases at `-O0`.
  `julia_parse_operators.c` handles precedence, associativity, operator
  chains, ranges, comparisons, and ternary expressions. It also
  handles right-associative assignment, comma tuples, declaration
  variables, and ternary assignment branches. Powers,
  juxtaposition, subtype prefixes, type declarations, lambda arrows,
  and `where` chains also run in C. Trees and diagnostics matched
  for 2,521 focused expression cases and 10,362 broader inputs.
  All three Julia suites passed at `-O0`.
  General unary operators, signed literals, and parenthesized unary
  call classification now run in C. Trees and diagnostics matched
  for 3,037 focused unary cases and 10,362 broader inputs, and all
  three Julia suites passed at `-O0`.
  C now parses bracket lists, emits nested keyword-parameter nodes,
  and recovers around generators and missing closers. Trees and
  diagnostics matched for 2,353 focused cases and 10,362 broader
  inputs, and all three Julia suites passed at `-O0`.
  Array concatenation, comprehensions, brace contents, and
  space-separated expressions now run in C. Trees and diagnostics
  matched for 1,944 focused array cases and 10,362 broader inputs,
  and all three Julia suites passed at `-O0`.
  Primary expressions, quoted identifiers, character literals,
  parenthesized forms, and string interpolation now run in C.
  Trees and diagnostics matched for 272 focused cases and 10,362
  broader inputs, and all three Julia suites passed at `-O0`.
  Macro names, `@`-prefixed symbols, and identifier checks in
  import paths now run in C. Trees and diagnostics matched for
  800 focused cases and 10,362 broader inputs, and all three Julia
  suites passed at `-O0`.
  Call chains, indexing, dotted calls and properties, transpose,
  macro arguments, and string macro suffixes now run in C. Trees
  and diagnostics matched for 720 focused cases and 10,362 broader
  inputs, and all three Julia suites passed at `-O0`.
  Reserved-word productions and function and macro signatures now
  run in C, completing the grammar migration. The C++ parser source
  was removed. Trees and diagnostics matched for 1,873 focused
  cases and 10,362 broader inputs, and all three Julia suites passed
  at `-O0`. The Linux parser and formatter tests link only libc.
  All 1,960 targeted operator cases matched at `-O0` and the three
  Julia suites passed.
  After migrating assignment, trees and diagnostics matched for
  2,017 focused cases, including the nesting limit, and 10,362
  broader inputs. All three Julia suites passed at `-O0`.
  `julia_parse_blocks.c` handles top-level statements, docstrings,
  block delimiters and recovery, `if` and `try` clauses, and `do` block
  bodies. The remaining grammar supplies expressions, arguments, and
  reserved-word productions. All 840 targeted block cases matched at
  `-O0`, and the parser, formatter, and LSP tests passed.
  The C block grammar also parses iterator lists, contextual
  `outer`, generator filters, and iterator recovery. It delegates
  operands and conditions to the expression grammar. Trees and
  diagnostics matched for 1,080 iterator cases and 10,362 broader
  inputs, and all three Julia suites passed at `-O0`.
- [x] `julia_tokenize.c` (formerly 2.0k C++ lines) --
  The IO and string character readers use C, including their different
  handling of malformed UTF-8. `julia_unicode.c` classifies and quotes
  characters and strings using Julia's Unicode tables. Comparison
  digests matched for all 1,114,112 Unicode code points and 100,000
  random byte words. Token recognition, interpolation, and operator
  lookup now run in C, and the C++ tokenizer source was removed.
  All 4,594 raw token streams matched, including Julia library files
  and targeted operator cases. The parser, formatter, and LSP tests
  passed at `-O0`.
- [x] `julia_lsp.c` + `julia_lsp_test.c` (formerly 2.5k C++ lines).
  C builds and owns the LSP syntax view from the native green tree.
  It preserves preorder, parent and child links, and error nodes
  while filtering trivia. The LSP suite passed at `-O0`, and 1,287
  live replies and notifications matched across 68 documents.
  Source position conversion, syntax-node lookup, and quoted-name
  extraction run in C. The LSP suite passed at `-O0`, and 2,148
  live replies and notifications matched across 74 documents,
  including empty input, Unicode, CRLF, and out-of-range positions.
  Docstring extraction and dedenting now run in C for local hover,
  signature help, and package indexes. The LSP suite passed at
  `-O0`, and 3,012 live messages matched across 167 documents.
  Parser diagnostic conversion, ownership, and stable ordering now
  run in C. Lowering still emits diagnostics from C++.
  The LSP suite passed at `-O0`. All 10,441 lint inputs matched in
  output and exit status, and 3,012 live messages matched across 167
  documents.
  Scope selection, binding lookup, and visible vocabulary now run in C.
  The server uses C scope tables directly for navigation and completion.
  The LSP suite passed at `-O0`. All 10,441 lint inputs and 3,012 live
  messages across 167 documents matched the previous server.
  Variable records and document package references now have C
  ownership. Navigation, hover, signature help, and completion read
  those records directly. The LSP suite passed at `-O0`, and all 10,441
  lint inputs and 3,012 live messages across 167 documents matched.
  The seven post-analysis lint rules now run in C using scope,
  variable, and syntax records plus facts recorded by the analyzer.
  The LSP suite passed at `-O0`. All 10,441 corpus inputs and seven
  focused lint inputs matched, as did 3,012 live messages across
  167 documents.
  Deferred identifier and macro reads, read and write counts, and
  occurrence ordering now run in C. The LSP suite passed at `-O0`.
  All 10,441 lint inputs and 3,012 live messages matched.
  Assignment binding and destructuring now run in C, including
  typed targets and enclosing local bindings. Expression reads still
  use an analyzer callback. The LSP suite
  passed at `-O0`, and all 10,441 lint inputs and 3,012 live messages matched.
  Assignment target collection and local prebinding now run in C,
  including nested-scope exclusions, explicit globals, and soft-scope
  warning eligibility. The LSP suite passed at `-O0`. All 10,441 lint
  inputs and 3,012 live messages matched the previous server.
  Explicit local and global declarations, including conflict detection,
  now run in C. Method bodies, expression reads, and diagnostic suppression
  still use analyzer callbacks. The LSP suite passed at `-O0`, and all
  10,441 lint inputs, seven focused cases, and 3,012 live messages matched.
  Argument binding and duplicate argument checks now run in C,
  including typed, defaulted, keyword, splatted, and destructured
  parameters. The LSP suite passed at `-O0`, and 10,441 lint inputs,
  eight focused cases, and 3,012 live messages matched.
  The suite now uses the native wire API in `julia_lsp_test.c`; the
  C++ test adapters and obsolete public C++ header were removed. All
  67 checks passed at `-O0`. The CLI and the tests share a C syntax
  error helper. All 10,441 CLI syntax-check inputs and 3,012 live
  messages matched the previous server.
  Document parsing, ownership, diagnostics, and dispatch now run in C.
  The C++ wire bridge was removed. The C document invokes C++ only for
  the remaining analysis traversal. The LSP suite passed at `-O0`.
  All 10,441 lint inputs and 3,346 live messages matched, including
  opening, replacing, and closing 167 documents.
  Call keyword handling and quote interpolation traversal now run
  in C. Nested expressions still use the analyzer's read callback.
  The LSP suite passed at `-O0`. All 10,441 lint inputs, seven focused
  cases, and 3,346 live messages matched the previous server.
  Import bindings, aliases, and module visibility from `using` now run
  in C. The LSP suite passed at `-O0`. All 10,441 lint inputs and 3,472
  live messages matched across 174 documents, including relative imports,
  macro aliases, and a package on the load path.
  Macro-call traversal, string and command interpolation reads, enum
  bindings, and dynamic-scope flags now run in C. Child statements
  still use the analyzer callback. The LSP suite passed at `-O0`.
  All 10,441 lint inputs, seven focused macro cases, and 3,472 live
  messages matched.
  Modules, `let`, loops, comprehensions, generators, and exception
  scopes now create bindings and apply their scope rules in C. Body
  and expression traversal still use analyzer callbacks. The LSP suite
  passed at `-O0`. All 10,441 lint inputs and 3,616 live messages across
  182 documents matched.
  Expression and statement dispatch, method and type traversal, static
  parameter analysis, and lowering diagnostics now run in C. The C++
  analyzer and the remaining parser adapter were removed. The parser,
  formatter, and LSP suites passed at `-O0`, and the analyzer compiled
  as strict C17. The server and test binary link only libc. All 10,441
  migration corpus inputs, 883 Julia base and standard library inputs,
  and 3,616 live messages across 182 documents matched.
- [x] `julia_lsp_features.cpp` (788).
  Syntax folding and line and block comment folding run in
  `julia_lsp_folds.c`, which supplies the wire response directly.
  The C++ fold entry point adapts those results for existing callers.
  The LSP suite passed at `-O0`, and 2,268 live replies and
  notifications matched across 114 documents.
  Formatting requests now build line edits and refusal messages
  in C from the owned document source. The formatter and LSP
  suites passed at `-O0`, and 2,532 live messages matched across
  170 documents, including range-formatting requests.
  Document symbols and shared signature text now run in C. The
  server consumes the native outline directly. The LSP suite
  passed at `-O0`, and 2,292 live messages matched across 122
  documents, including nested modules, macros, methods, and fields.
  References, highlights, prepare rename, and rename edits now run
  in C. Rename uses callbacks to the existing scope analysis for
  variable lookup and name-capture checks. The LSP suite passed at
  `-O0`, and 2,364 live messages matched across 128 documents,
  including successful renames, conflicts, keyword arguments, and Unicode.
  Go-to-definition now runs in C for local bindings, method sets,
  and indexed package exports. The LSP suite passed at `-O0`,
  and 2,370 live messages matched across 128 documents.
  Signature help now scans call sites, selects overloads from local
  methods and vocabulary rows, and splits parameter labels in C.
  The LSP suite passed at `-O0`, and 2,530 live messages matched across
  139 documents, including overloads, keyword arguments, and Unicode.
  Hover now finds local and qualified names and renders their Markdown
  in C. The LSP suite passed at `-O0`, and 2,667 live messages matched
  across 147 documents, including qualified names and method summaries.
  Completion now gathers, filters, and orders entries in C using
  the existing ordered scope bindings. Production queries consume C
  results directly. The LSP suite passed at `-O0`, and 2,884 live messages
  matched across 159 documents, including scoped, qualified, and macro
  completion requests.
- [x] `julia_lsp_server.c` (formerly 592 C++ lines) --
  The C server handles stdio framing, JSON-RPC dispatch, open documents,
  response serialization, and command-line lint and syntax checks.
  The C++ adapter supplies typed analysis results and does not serialize
  them. Removed the old C++ server. All 1,096 live replies and
  notifications and 15 CLI cases matched at `-O0`. The Julia LSP
  test passed.

### `kotlin` (2.6k lines)

- [x] `kotlin_format.{c,h}` + `kotlin_format_test.c` (111) -- the
  existing pass-through formatter and its CLI test build as C17. The
  unchanged C++ test passed before the test harness port. Native ASan
  and UBSan and WebAssembly passed 66,049 byte-preservation cases.
  The C harness passed on both platforms, and the CLI, live editor,
  and LSP formatting checks matched prior behavior. `just test`
  and `just build-web` passed.
- [x] `kotlin_psi.{c,h}` and `kotlin_types.{c,h}` (675) -- PSI storage,
  traversal, dumps, and source positions build as C17. All 65,536 type
  IDs and 3,000 tree and source fixtures matched the C++ baseline on
  native and WebAssembly, with ASan and UBSan on native. `just test` and
  `just build-web` passed. The editor launched the Kotlin LSP, which
  currently has no PSI caller.
- [x] `kotlin_lsp.{c,h}` + `kotlin_lsp_test.c` (361) -- analysis and
  its harness build as C17, with a shim for the C++ wire server.
  The unchanged C++ test passed before the harness port. The C harness
  passed on native and WebAssembly. Completion, diagnostic formatting,
  formatting, and rename matched the C++ baseline on 4,096 documents
  under native ASan and UBSan and on WebAssembly. The server matched 20
  baseline JSON-RPC messages and the existing editor launch fixture passed.
  `just test` and `just build-web` passed.
- [x] `kotlin_parse.h` (75) -- converted the declaration-only parser
  interface to C17, retaining file and script modes and the ordinary and
  ASan depth defaults. No parser implementation or callers existed for
  this header. Standalone C checks passed with Clang, GCC, and Emscripten,
  including ASan, and the C++ include check passed. `just test` and
  `just build-web` passed.
- [x] `kotlin_lex.{c,h}` (795) -- standalone lexer built into `mep_c`,
  with a C++ compatibility wrapper for `KtLex`. Token types and byte
  ranges matched the original across 105,537 inputs under native ASan
  and UBSan and on WebAssembly. The editor launched the Kotlin LSP,
  which currently has no lexer caller. `just test` and `just build-web`
  passed.
- [x] `kotlin_lsp_server.c` (550) -- native stdio and lint entry points
  use the C RPC, JSON, and Kotlin analysis APIs. The last analysis shim
  was removed. The native server links only libc. The old and new
  servers matched byte for byte on 528 fragmented input frames and
  matched all 11 CLI and exit cases, including under ASan and UBSan.
  The editor launched the C server. `just test` and `just build-web`
  passed.

### `lisp` (13.7k lines)

- [x] `lisp_format.{c,h}` + `lisp_format_test.c` (1.9k)
  - [x] `lisp_format_lex.{c,h}` owns tokenization, whitespace rules,
    and the formatter's token-preservation check. Token ranges,
    diagnostics, and final formatting matched across 17,000 inputs
    under native ASan and UBSan and on WebAssembly. The unchanged
    73-check formatter suite passed on both platforms. A live LSP
    formatting request matched the baseline, the editor launched the
    server, and `just test` and `just build-web` passed.
  - [x] `lisp_format_methods.{c,h}` owns the built-in indentation
    rules, rule parsing, and custom overrides and aliases. Formatting,
    reindentation, and line indentation matched the C++ baseline on
    19,000 inputs under native ASan and UBSan and on WebAssembly.
    Malformed overrides, including out-of-range integers, are ignored.
    The unchanged formatter suite, live formatting, `just test`, and
    `just build-web` passed.
  - [x] `lisp_format_scan.{c,h}` owns the syntax scanner, resumable
    scan state, forward sexp traversal, and display-column calculations.
    The scanner matched 92,973 positions across split buffers, and
    formatter operations matched on 19,000 inputs. Both comparisons
    passed under native ASan and UBSan and on WebAssembly. The
    unchanged 73-check formatter suite, live LSP formatting,
    `just test`, and `just build-web` passed.
  - [x] `lisp_format.c` owns indentation calculation and the formatter
    entry points. Formatting, reindentation, and line indentation
    matched across 19,000 inputs under native ASan and UBSan and on
    WebAssembly. The unchanged C++ suite passed on both platforms
    before the 73-check harness was ported. The C harness passed on
    both platforms and matched the previous CLI output and exit
    status. Live LSP formatting matched, the editor formatted and
    saved a Lisp buffer with `gf`, and `just test` and
    `just build-web` passed.
- [x] `lisp_lsp_cl_names.{c,h}` (2.0k) -- the SBCL-based generator emits C. The committed
  table retains the original payload.
  Focused tests and a live built-in hover passed.
- [x] `lisp_reader.{c,h}` (1.2k)
  - [x] `lisp_reader_tokens.{c,h}` owns standard readtable byte
    classification, numeric token recognition, and character-name
    suggestions. Trees, diagnostics, and numeric predicates matched
    across 17,000 reader inputs on native ASan and UBSan and on
    WebAssembly. Live LSP diagnostics matched, and `just test` and
    `just build-web` passed.
  - [x] `lisp_reader_scan.{c,h}` owns the structural pre-scan, nested
    block-comment scanning, line lookup, and recovery scans for
    top-level definitions and the nesting limit. Trees and diagnostics
    matched the original on 17,004 inputs, including deeply nested
    forms, under native ASan and UBSan and on WebAssembly. Live recovery,
    `just test`, and `just build-web` passed.
  - [x] `lisp_reader_atoms.{c,h}` owns string decoding, symbol-token
    scanning, escaped-colon detection, and raw name offsets. Trees and
    diagnostics matched on 17,004 inputs under native ASan and UBSan
    and on WebAssembly. Live LSP output for escape handling matched,
    and `just test` and `just build-web` passed.
  - [x] `lisp_reader_tree.{c,h}` owns nodes, child links, roots,
    comments, diagnostics, and their cleanup. The reader now builds
    directly into C storage and copies the result for C++ callers.
    Trees and diagnostics matched on 17,004 inputs under native ASan
    and UBSan and on WebAssembly. Live LSP output, `just test`,
    and `just build-web` passed.
  - [x] `lisp_reader.c` owns reader state and form parsing. Syntax
    trees, comments, diagnostics, and ranges matched on 17,004
    inputs under native ASan and UBSan and on WebAssembly. Oversized
    radix arguments use the existing invalid-radix diagnostic.
    The unchanged Lisp LSP suite, live diagnostics, `just test`,
    and `just build-web` passed.
- [x] `lisp_indent.{c,h}` (99) -- line indentation and whole-buffer
  reindentation use the C formatter. The editor passes borrowed line
  views to the C entry point. Results matched across 6,000 inputs
  under native ASan and UBSan and on WebAssembly. The unchanged Lisp
  LSP tests passed. The editor inserted and saved the expected Lisp
  indentation on Enter. `just test` and `just build-web` passed.
- [x] `lisp_lsp_library.{c,h}` (formerly 1.1k C++ lines)
  - [x] `lisp_lsp_library_doc.{c,h}` handles Markdown and signature
    extraction for library docstrings. Outputs matched on 20,000
    inputs under native ASan and UBSan and on WebAssembly. Live
    project-library hover and signature help matched. `just test`
    and `just build-web` passed.
  - [x] `lisp_lsp_library_asd.{c,h}` extracts system definitions,
    dependencies, and nested source components using the C reader.
    Results matched on 9,000 fixtures under native ASan
    and UBSan and on WebAssembly. Live nested-module discovery,
    `just test`, and `just build-web` passed.
  - [x] `lisp_lsp_library_source.{c,h}` indexes packages, exports,
    definitions, accessors, and type and documentation metadata from
    the C reader. All indexed fields matched on 10,000 fixtures under
    native ASan and UBSan and on WebAssembly. Live library hover and
    signature help, `just test`, and `just build-web` passed.
  - [x] `lisp_lsp_library_scan.{c,h}` owns bounded ASDF directory
    traversal, immediate build-directory discovery, and environment
    path-list parsing. 2,352 walks matched path order and remaining
    budgets under native ASan and UBSan and on WebAssembly. Live
    library lookup, `just test`, and `just build-web` passed.
  - [x] `lisp_lsp_library_discover.{c,h}` owns project-root lookup,
    candidate ordering and deduplication, build-directory fallback,
    and registry lookup. 158 project and build cases and three registry
    queries matched under native ASan and UBSan and on WebAssembly.
    Live project and recursive registry lookup, `just test`, and
    `just build-web` passed.
  - [x] `lisp_lsp_library_cache.{c,h}` owns the directory-scan cache
    and file stamps. File reads use the C filesystem helpers. Native
    ASan and UBSan and WebAssembly checks covered hits, refreshes,
    scan keys, and stamps, with concurrent native callers. Live
    source and ASDF changes refreshed correctly. `just test` and
    `just build-web` passed.
  - [x] Indexed source and ASDF system cache keys, locking, payloads, and
    entry lifetimes run in C. Native ASan and UBSan checks covered
    8,000 concurrent replacements and retained entries. Native and
    WebAssembly checks covered independent ASDF results, CRLF input,
    and refresh after edits and removal.
  - [x] `lisp_lsp_library_view.{c,h}` owns merged package, nickname,
    definition and source-file lookup. Package precedence, definition
    order, symbol order, and file ownership matched 4,000 fixtures
    under native ASan and UBSan and on WebAssembly. Live library lookup
    and refresh, `just test`, and `just build-web` passed.
  - [x] Merged-view cache keys, locking, eviction, and lifetime
    management now run in C. Ordered-key and eviction checks passed
    under native ASan and UBSan and on WebAssembly, including
    8,000 concurrent replacements on native. Live source and ASDF
    refresh, `just test`, and `just build-web` passed.
  - [x] `lisp_lsp_library_select.{c,h}` owns source selection,
    ordered dependency traversal, package fallback, and project,
    registry, and build precedence. File order and system ownership
    matched 4,000 fixtures under native ASan and UBSan and on
    WebAssembly. Live lookup and refresh, `just test`, and
    `just build-web` passed.
  - [x] `lisp_lsp_library_path.{c,h}` handles ASDF component paths,
    lexical normalization, and merged-view directory keys. 25,000
    path cases matched the C++ filesystem results under native ASan
    and UBSan and on WebAssembly. Windows runtime parity remains
    unverified.
  - [x] `lisp_lsp_library.{c,h}` selects and merges retained C source
    snapshots. The C++ LSP reads the C payloads through the temporary
    library shim. Native ASan and UBSan and WebAssembly checks covered
    cache hits, refreshed definitions, and records retained through
    replacement and eviction. All 1,554 Lisp LSP checks passed on
    native and WebAssembly. Live discovery, hover, signature help,
    and refresh passed. `just test` and `just build-web` passed.
- [x] `lisp_lsp.{cpp,h}` + `lisp_lsp_test.cpp` (6.3k) — the analyzer
  runs in `mep_c`. The C++ test and compatibility adapters remain
  for the test and wire migration passes.
  - [x] `lisp_lsp_cl_lookup.c`, `lisp_lsp_lambda.c`, and
    `lisp_lsp_features.c` own standard-symbol lookup and role matching,
    lambda-list shapes and parameter splitting, and reader-feature
    classification. The C++ analyzer borrows its existing reader nodes
    into the C helpers. Native ASan and UBSan and WebAssembly checks
    covered all 978 standard declarations and 12,000 generated
    lambda lists and feature expressions. 1,682 live LSP replies and
    their accompanying notifications matched over 240 documents.
    All 1,554 Lisp LSP checks passed on native and WebAssembly.
    `just test` and `just build-web` passed.
  - [x] `lisp_lsp_document.{c,h}` owns the document outline, folding
    ranges, and formatting edit calculation. The wire handlers use
    the C results directly. Native ASan and UBSan and WebAssembly
    comparisons matched 9,001 documents. Another 3,602 live replies
    and their notifications matched over 1,200 documents. The 1,554
    Lisp LSP checks passed on native and WebAssembly, and both
    `just test` and `just build-web` passed.
  - [x] `lisp_lsp_package.{c,h}` determines package and readtable
    context and collects ASDF systems, package-local nicknames, and
    package references from the C reader tree. The analyzer uses
    the C package state and acquires the C library directly.
    Native ASan and UBSan and WebAssembly comparisons matched 10,001
    documents. 6,636 live LSP replies and their accompanying
    notifications matched over 1,290 documents, including competing
    package uses and local nicknames in a three-system ASDF project.
    All 1,554 Lisp LSP checks passed on native and WebAssembly.
    `just test` and `just build-web` passed.
  - [x] `lisp_lsp_scope.{c,h}` owns lexical scopes, occurrences, and
    binding use counts. Lexical and global lookup, late resolution,
    cursor binding selection, and reference matching run in C. The
    C++ walker records forms and supplies their binding metadata.
    41,954 live replies and their accompanying notifications matched
    over 600 documents under native ASan and UBSan, including navigation
    and rename. All 1,554 Lisp LSP checks passed on native and
    WebAssembly. `just test` and `just build-web` passed.
  - [x] `lisp_lsp_call.{c,h}` checks argument counts, keyword pairs,
    accepted keywords, and the `IF`, assignment, and `EQ` diagnostics.
    Standard operator call shapes and spelling suggestions run in C.
    Native ASan and UBSan and WebAssembly runs matched diagnostics on
    12,825 documents. Another 1,802 live replies and their diagnostic
    notifications matched over 1,800 documents under native sanitizers.
    All 1,554 Lisp LSP checks passed on native and WebAssembly.
    `just test` and `just build-web` passed.
  - [x] `lisp_lsp_definition_index.{c,h}` discovers global bindings,
    attaches methods, derives class accessors and structure functions,
    tracks dynamic definitions, and detects redefinitions by package
    and namespace. The C++ walker consumes the C definition index.
    Missing `DEFINE-MODIFY-MACRO` lambda lists now yield a diagnostic
    and preserve navigation to the partial definition. Native ASan
    and UBSan and WebAssembly matched indexed fields and diagnostics
    across 5,001 documents.
    Another 26,402 live replies and diagnostic notifications matched
    under native ASan and UBSan across 2,200 documents. All 1,557 Lisp
    LSP checks passed on native and WebAssembly. `just test` and
    `just build-web` passed.
  - [x] `lisp_lsp_local.{c,h}` walks lexical binding forms, local
    function definitions, declarations, and tagbodies. It preserves
    parallel and sequential initialization and the recursive visibility
    of LABELS. The C++ walker supplies the remaining binding and
    expression callbacks. Native ASan and UBSan and WebAssembly
    matched local scopes, binding fields, occurrences, and diagnostics
    on 5,001 documents. Native sanitizer runs matched 56,356 live
    LSP replies and their notifications across 1,800 documents. All
    1,557 Lisp LSP checks passed on native and WebAssembly, along with
    `just test` and `just build-web`.
  - [x] The C local walker also binds lambda lists and walks lambdas,
    method specializers, and LOOP. It preserves default-expression
    scope, macro destructuring, reader-feature handling, and LOOP's
    binding and expression passes. Native ASan and UBSan and
    WebAssembly matched scopes, binding fields, occurrences, and
    diagnostics on 5,001 documents. Native sanitizers also matched
    59,956 live LSP replies and notifications across 2,100 documents.
    All 1,557 Lisp LSP checks passed on native and WebAssembly.
    `just test` and `just build-web` passed.
  - [x] `lisp_lsp_expression.{c,h}` walks quoted data, quasiquote,
    reader features, read-time forms, generalized assignment places,
    and class and structure bodies. Symbol uses, unresolved names,
    macro-argument mentions, and read-time ranges are recorded in C.
    Native ASan and UBSan and WebAssembly matched expression
    occurrences, scopes, unresolved names, and diagnostics across
    5,001 documents. Native sanitizers matched 61,156 live LSP replies
    and their notifications across 2,200 documents. All 1,557 Lisp
    LSP checks passed on native and WebAssembly. `just test` and
    `just build-web` passed.
  - [x] `lisp_lsp_form.{c,h}` dispatches ordinary calls, macros, and
    special forms. It preserves local operator shadowing, evaluation
    order, and scope for condition handlers, restart clauses,
    assignments, and binding macros. The C++ adapter supplies
    binding creation and metadata. Live LSP comparisons matched
    133,162 replies and their notifications across 8,200 documents,
    including 88,758 replies under native ASan and UBSan. Indexed
    scopes, occurrences, unresolved names, and diagnostics matched
    on 5,001 documents under native sanitizers and WebAssembly.
    All 1,557 Lisp LSP checks passed on native and WebAssembly,
    `just test` and `just build-web` passed, and the editor launched
    the updated server when opening a Lisp file.
  - [x] `lisp_lsp_binding.{c,h}` owns binding records and scope-walker
    state, including declaration updates, occurrence collection,
    late resolution, and diagnostics emitted during the walk. Live
    LSP comparisons matched 147,564
    replies and notifications across 9,400 documents, including
    95,958 replies under native ASan and UBSan. Binding metadata, scope
    state, and diagnostics matched across 5,001 documents under those
    sanitizers and on WebAssembly. All 1,557 Lisp LSP checks passed
    on native and WebAssembly. `just test` and `just build-web` passed.
  - [x] `lisp_lsp_diagnostics.{c,h}` produces the document's sorted
    diagnostics from the C reader and binding index. It preserves the
    custom-readtable and naming-convention filters, unused and ignored
    binding warnings, and unresolved-name suggestions. Diagnostic
    ranges, codes, severity, wording, and order matched across 5,001
    documents, including malformed input, under native ASan and
    UBSan and on WebAssembly. All 147,564 live LSP replies and
    notifications across 9,400 documents also matched with and
    without sanitizers. All 1,557 Lisp LSP checks passed on native
    and WebAssembly. `just test` and `just build-web` passed, the
    editor launched the updated server, and a lint comparison
    matched output and exit status.
  - [x] `lisp_lsp_rename.{c,h}` owns document references, rename
    preparation, replacement validation, and rename edit ranges.
    Rename analyzes the document once per request. Results matched
    at 21,000 positions across 1,500 documents under native ASan
    and UBSan and WebAssembly, including malformed input and escaped,
    qualified, and multiline names. The live comparison matched
    147,564 replies and notifications across 9,400 documents,
    including 41,954 replies under native sanitizers. All 1,557 Lisp
    LSP checks passed on native and WebAssembly. `just build-native`,
    `just test`, and `just build-web` passed, and the editor launched
    the updated server.
  - [x] `lisp_lsp_signature.{c,h}` finds the enclosing operator for
    signature help and keyword completion, counts typed arguments,
    and selects the active lambda-list parameter. Signature labels,
    documentation, and active parameters matched at 24,000 cursor
    positions under native ASan and UBSan and on WebAssembly.
    Hover, completion, signature help, and definition now use C
    bindings and scope records directly. The combined changes matched
    154,320 live LSP replies and notifications. All 1,557 Lisp LSP
    checks passed on native and WebAssembly. `just build-native`,
    `just test`, and `just build-web` passed, and the editor launched
    the updated server.
  - [x] `lisp_lsp_library_query.{c,h}` resolves package prefixes,
    local nicknames, and inherited exports. It selects methods using
    constructor and variable-initializer inference, superclass
    search, and source-order tie breaking for document mentions.
    Hover, completion, definition, and signature results matched
    across 1,200 project documents under native ASan and UBSan and
    on WebAssembly. Live LSP comparisons matched 160,322 replies
    and notifications, including 52,910 under native sanitizers.
    All 1,557 Lisp LSP checks passed on native and WebAssembly.
    `just build-native`, `just test`, and `just build-web` passed,
    and the editor launched the updated server.
  - [x] `lisp_lsp_hover.{c,h}` owns the complete hover request.
    It selects and describes lexical bindings, Common Lisp names,
    and LOOP and lambda-list vocabulary. `lisp_lsp_library_hover.{c,h}`
    renders library symbols, package prefixes, inherited methods,
    constructors, and source notes. A differential probe matched
    3,340 cases under native ASan and UBSan and on WebAssembly.
    Live LSP comparisons matched 160,322 replies and notifications,
    including 80,512 under native sanitizers. All 1,557 Lisp LSP
    checks passed on native and WebAssembly. `just build-native`,
    `just test`, and `just build-web` passed, and the editor launched
    the updated server.
  - [x] `lisp_lsp_definition.{c,h}` resolves local and project-library
    locations, including the method selected at a call. The full
    signature request now runs in `lisp_lsp_signature.c`. It looks
    up local, library, and Common Lisp signatures, chooses documented
    overloads, and supplies lambda lists to keyword completion.
    Results matched across 1,200 library documents and 24,000 cursor
    positions under native ASan and UBSan and on WebAssembly. Live
    comparisons matched 160,322 replies and notifications, including
    98,514 under native sanitizers. All 1,557 Lisp LSP checks passed
    on native and WebAssembly. `just build-native`, `just test`, and
    `just build-web` passed, and the editor launched the updated server.
  - [x] `lisp_lsp_completion.{c,h}` owns candidate generation,
    ordering, deduplication, replacement ranges, and display text.
    The lint formatter also runs in C. `lisp_lsp.h` exposes the C
    analyzer APIs with the old C++ signatures backed by
    `lisp_lsp_cxx.cpp`. Completion fields and order matched at
    24,000 cursor positions under native ASan and UBSan and on
    WebAssembly. Live comparisons matched 160,322 replies and
    notifications, including 98,514 under native sanitizers.
    The analyzer smoke test linked and passed in C17 on native
    and WebAssembly. The C++ Lisp LSP suite passed all 1,557 checks
    on both targets, and lint output and exit status matched for
    file and standard-input requests. `just build-native`, `just test`,
    and `just build-web` passed, and the editor launched the updated
    server.
- [x] `lisp_lsp_server.c` replaces the C++ stdio server and linter.
  The native executable links as C with no C++ runtime dependency.
  It uses the shared framing, JSON-RPC, document store, and URI
  helpers. Parsed payloads matched across 163,924 replies and
  notifications, including 97,162 under native ASan and UBSan.
  Another 23 streamed messages and 13 CLI, lint, and exit cases
  matched both with and without sanitizers. JSON object member order
  follows the shared C serializer. `just build-native`, `just test`,
  and `just build-web` passed, and the editor launched the updated server.
- [x] `lisp_lsp_vocab.{c,h}` (461) -- six immutable C17 prose tables
  and exact-name lookups. All 230 entries, table order, lookup
  precedence, and misses matched the C++ baseline under native ASan and
  UBSan and on WebAssembly. The unchanged Lisp LSP tests passed all
  1,554 checks. Live hover and completion matched the previous server,
  the editor launched it, and `just test` and `just build-web` passed.

### `maxima` (12.1k lines)

- [x] `maxima_ast.{cpp,h}` (1.6k)
  - [x] `maxima_lex.c` owns tokenization, lexical diagnostics, and the
    built-in operator table. The Maxima LSP and formatter tests passed.
    The grammar checker matched byte for byte across 517 corpus paths.
    ASan and UBSan passed a differential test over 4,000 generated inputs,
    comparing token text and ranges, comments, and diagnostics.
  - [x] `maxima_operators.c` scans declarations and loaded packages and
    supplies the effective operator table. The Maxima LSP and formatter
    tests passed, and the checker matched byte for byte across 517 corpus
    paths. A standalone C17 ASan and UBSan check covered binding powers,
    duplicate package loads, and a truncated `matchfix` declaration.
  - [x] `maxima_parser.c` owns Pratt parsing, the AST, and recovery.
    The grammar checker links with the C compiler and matched across
    517 corpus paths. All 6,001 differential parser cases matched under
    ASan and UBSan, including recovery after the nesting limit. The LSP
    and formatter tests, live LSP diagnostics, and web C archive build
    passed. The legacy C++ reader adapter was removed once production and
    reader tests used the C API directly.
- [x] `maxima_lsp_builtin_names.{c,h}` (5.7k) -- the generator emits C. The committed table
  retains the original payload.
  Focused tests and a live built-in hover passed.
- [x] `maxima_format.{cpp,h}` + `maxima_format_test.cpp` (1.4k)
  - [x] The formatter reads the C AST directly. `maxima_format_source.c`
    handles source-line splitting and the post-format token and comment
    check. The formatter tests and web C archive build passed. Differential
    runs under ASan and UBSan matched 517 corpus files at two widths and
    1,600 generated inputs.
  - [x] `maxima_format_comments.c` normalizes comments and attaches them
    to statements or AST nodes, preserving blank-line gaps. The formatter
    tests and web C archive build passed. Differential runs under ASan
    and UBSan matched 517 corpus files at two widths and 1,600 generated
    inputs byte for byte.
  - [x] `maxima_format.c` prints the layout, the Lua binding calls its C
    API directly, and `maxima_format_test.c` builds and links as C.
    The formatter tests and web C archive build passed. Output matched
    byte for byte under ASan and UBSan for 517 corpus files at two widths
    and 1,600 generated inputs.
- [x] Maxima LSP analysis and tests (formerly `maxima_lsp.{cpp,h}` and
  `maxima_lsp_test.cpp`)
  - [x] `maxima_lsp_position.c` finds names, operators, and open calls
    at the cursor. Signature help reads the C lexer directly. Native LSP
    tests and the web C archive build passed. The previous binary matched
    12,366 JSON-RPC messages across 517 corpus files.
  - [x] `maxima_lsp_folds.c` reads statements, nodes, and comments from
    the C AST directly. Native LSP tests, the web C archive build, and
    the 517-file JSON-RPC differential passed.
  - [x] Diagnostics and cross-file definition read C lexer tokens.
    Package and definition-invalidation checks and file argument detection
    run in C. Native LSP tests, the web C archive build, and the 517-file
    JSON-RPC differential passed. A live fixture matched diagnostics and
    definitions for `load`, `batch`, and `batchload`.
  - [x] Signature overload and parameter splitting run in C. All 2,846
    built-in signatures and 20,000 generated strings matched the former
    splitters. Native LSP tests and the web C archive build passed.
  - [x] The scope walker and all analysis entry points read the native
    C AST. Diagnostics reuse the parser's probe tokens, and the reader
    tests exercise the C lexer and parser directly. The C++ reader
    adapter was removed. Native core build, LSP and formatter tests,
    the web C archive build, and the focused ASan and UBSan run passed.
    All 12,366 JSON-RPC messages matched across 517 corpus files.
  - [x] `maxima_lsp_index.c` owns scopes, bindings, and identifier
    occurrences. It resolves forward references, tracks reads and writes,
    and finds definitions and occurrences by source position. The native
    tests, focused ASan and UBSan run, web C archive build, and 517-file
    JSON-RPC comparison passed.
  - [x] `maxima_lsp_walker.c` walks the AST, populates the scope index,
    and records scope diagnostics with index-owned messages. Native LSP
    tests, ASan and UBSan, and the web C archive build passed. The previous
    server matched on 12,366 messages across 517 corpus files and 5,234
    messages across 144 scope fixtures.
  - [x] `maxima_lsp_diagnostics.c` collects and sorts reader, scope,
    arity, unknown-call and missing-file diagnostics. File diagnostics and
    cross-file definition share the C filesystem lookup. Native LSP tests,
    ASan and UBSan, the web C archive, and both JSON-RPC comparisons
    passed. Linux file fixtures covered relative and absolute paths,
    spaces, symlinks and missing targets.
  - [x] `maxima_lsp_navigation.c` resolves definitions and gathers ordered,
    deduplicated references. `maxima_lsp_signature.c` selects local or manual
    signatures and the active argument. Native LSP tests, ASan and UBSan,
    the web C archive build, and both JSON-RPC comparisons passed.
  - [x] `maxima_lsp_presentation.c` implements hover, completion and
    document outlines. Native LSP tests, ASan and UBSan, the web C archive
    build, and both JSON-RPC comparisons passed. A focused fixture also
    matched completion order, binding descriptions, package operators,
    and banner section nesting.
  - [x] `maxima_lsp_test.c` exercises the C APIs directly, and the C++
    adapter was removed. The native C test and the ASan and UBSan build
    passed. The Emscripten test target compiled and linked. The native
    server still matched all 17,600 decoded JSON-RPC corpus and scope
    messages and the separate lifecycle fixture.
- [x] `maxima_lsp_server.c` -- the production executable links with the C
  compiler and calls the C analysis directly. Native LSP tests passed.
  All 17,600 decoded JSON-RPC messages matched across the corpus and scope
  fixtures. The ASan and UBSan lifecycle fixture matched document changes,
  file definitions, unsupported methods, malformed JSON, truncated frames,
  and shutdown and EOF status. JSON object keys follow the C serializer's
  insertion order.
- [x] `maxima_lsp_vocab.{c,h}` (235) -- the four prose tables retain their
  original payload and order. Built-in and protected-name lookup and
  one-edit suggestions also run in C. Native LSP tests and the web C
  archive build passed. The previous binary matched 12,366 JSON-RPC
  messages across 517 corpus files. The suggestions matched a reference
  Levenshtein implementation for 2,846 exact names and 1,353 queries.

### `nim` (2.5k lines)

- [x] `nim_format.{c,h}` + `nim_format_test.c` preserve the existing
  pass-through behavior. The Lua binding and LSP call the C API.
  Native formatter and LSP tests passed, and the Emscripten formatter
  test compiled and linked. The command-line output matched on 976
  Nim files plus binary, stdin, and missing-file cases.
- [x] `nim_parse.h` exposes C token, lexer and AST records. The old parser
  declarations had no implementation in this checkout.
- [x] `nim_lex.c` builds into the native and web C archives.
  - [x] `nim_ident.c` owns style-insensitive interning. Restored the
    missing special-word table from the installed Nim 2.2.10 sources
    and the lexer's ordinary comment span storage. Against the original
    lexer with the same two build fixes, 20,000 interning calls and token
    and diagnostic digests across 976 files matched. The interning
    harness passed ASan and UBSan, and the web C archive built.
  - [x] `nim_number.c` scans numeric literals and reports suffix, range,
    and overflow diagnostics. Token values, offsets, warnings, and errors
    matched across 976 Nim files and 6,570 generated numeric cases.
    The generated fixture also matched under ASan and UBSan. Native
    formatter and LSP tests and the web C archive build passed.
  - [x] `nim_literal.c` scans string and character literals, decodes
    escapes, and tracks line starts across CRLF and multiline strings.
    Literal bytes, token fields and diagnostics matched across 976
    Nim corpus files and 2,960 focused cases. The focused cases also
    matched under ASan and UBSan. Native formatter and LSP tests and
    the web C archive build passed.
  - [x] Final C lexer preserves token dispatch, operator precedence,
    indentation, comments and compiler/nimpretty modes. Native tests
    passed. Compared both modes across 976 Nim files and 3,411 focused
    inputs, including full token fields, diagnostics, formatting text,
    and comment spans. The focused inputs and a standalone C token-array
    test passed under ASan and UBSan.
- [x] `nim_lsp.{c,h}` + `nim_lsp_test.c` preserve document-word
  completion and formatter edits. The native C test passed 36 checks,
  and the Emscripten test compiled and linked.
- [x] `nim_lsp_server.c` builds and links as C. It preserves the
  existing capabilities and empty responses for features without an
  implementation. Compared 7,808 decoded messages across 976 Nim files
  and 391 lifecycle messages across 17 focused documents. The lifecycle
  and CLI checks also matched under ASan and UBSan, including lint stdin,
  unreadable files, and exit status.

### `nix` (9.7k lines)

- [x] `nix_format_internal.h` (250) was removed. The formatter's
  private interfaces are C headers for syntax, parsing, and printing.
- [x] `nix_parse_tables.{c,h}`: the generator emits C and checks both
  files. The six original table payloads are unchanged. Native LSP and
  formatter tests, the web C archive build, and a standalone C table
  check under ASan and UBSan passed.
- [x] `nix_format.{cpp,h}` and `nix_format_test.cpp` were migrated to
  `nix_format.{c,h}` and `nix_format_test.c`. Lua and the Nix server
  call the C formatter directly. Native and WebAssembly formatter tests,
  native LSP tests, and Lua and LSP integration checks passed. The web
  stack budget accommodates the formatter's existing recursion limits.
  Results matched in 1,950 corpus comparisons and 3,010 focused
  comparisons under ASan and UBSan.
- [x] `nix_format_layout.{c,h}` implements spacing normalization, group
  splitting, compaction, priority layout, indentation and rendering.
  The pretty-printer now supplies this document directly.
  Native formatter and LSP tests and the web C archive build passed.
  Formatter results matched 650 source files at three widths, and
  5,000 generated layout documents matched under ASan and UBSan.
- [x] `nix_format_parse.cpp` (2.2k) was replaced by the C reader in
  `nix_format_parse.{c,h}`. The C reader owns grammar rules, backtracking,
  interpolation, operator reductions, and parse diagnostics. String
  normalization reads and returns the syntax tree's C string nodes.
  Native tests and the web C archive passed. The C reader matched 1,950
  formatter corpus comparisons, 4,310 depth comparisons, and 3,010
  focused comparisons under ASan and UBSan.
  - [x] `nix_format_trivia.c` reads whitespace, comments and language
    annotations, and assigns leading and trailing trivia.
    `nix_format_token.c` owns token spellings, guarded operators,
    identifiers, numbers, and angle-bracket paths. Native tests, the
    web C archive, and 1,950 formatter comparisons passed. Both output
    and strict IR matched on 540 focused cases under ASan and UBSan.
    Malformed Unicode separator bytes are now rejected as syntax instead
    of being skipped or causing an out-of-range exception.
  - [x] `nix_format_string.c` scans path, URI and string text, normalizes
    string lines and indentation, and converts eligible indented strings
    to double-quoted strings. The reader still parses interpolation
    expressions. Native tests and the web C archive passed. The formatter
    matched 1,950 corpus comparisons. It also matched 2,040 focused
    comparisons under ASan and UBSan, including strict IR and malformed
    literals.
  - [x] `nix_format_expr.c` parses formatter operator precedence,
    associativity, application, and member tests, including backtracking.
    The reader supplies annotated tokens and builds the existing syntax
    nodes. Native tests and the web C archive passed. Results matched in
    1,950 corpus comparisons and 970 operator comparisons, with ASan and
    UBSan enabled for the operator cases.
  - [x] `nix_format_syntax.c` provides immutable arena-backed trivia
    shared by the reader and pretty-printer, and splits comment words
    for formatting verification. Token and string text use C views into
    the parse result's owned source and arena. Native tests and the web
    C archive passed. Results matched in 1,950 corpus comparisons and
    3,010 focused comparisons under ASan and UBSan.
  - [x] The formatter's syntax nodes and child arrays use C structs
    allocated in the parse arena. The pretty-printer reads the same tree,
    and comment rewrites copy affected nodes into the layout arena.
    Native tests and the web C archive passed. Output matched in 1,950
    corpus comparisons, and 3,010 focused comparisons matched under ASan
    and UBSan.
  - [x] `nix_format_verify.c` compares syntax and comment words and
    measures tree depth without recursion. Boundary token lookup and
    annotation rewrites run in `nix_format_syntax.c`. Both parsed trees
    are depth-checked before recursive verification. Native tests and the
    web C archive passed. Results matched in 1,950 corpus comparisons,
    4,310 depth comparisons, and 3,010 focused comparisons under ASan
    and UBSan.
- [x] `nix_format_pretty.cpp` (810) was replaced by
  `nix_format_pretty.{c,h}`. The C printer applies nixfmt's grouping,
  indentation, comment placement, and flattening rules over the C syntax
  tree. Native tests and the web C archive passed. Output matched in 1,950
  corpus comparisons. Under ASan and UBSan, 480 corpus IR dumps and
  3,010 focused comparisons matched the baseline.
  - [x] The pretty-printer constructs C layout documents in an arena.
    Concatenation, nesting, compaction and IR serialization run in C.
    The formatter passes the same document to normalization and rendering,
    and the C++ layout adapter was removed. Native tests, the web C archive
    build and 1,950 formatter comparisons passed. Under ASan and UBSan,
    IR dumps matched on 240 files in both modes, and formatting outcomes
    matched on 120 malformed inputs.
- [x] `nix_parse.{cpp,h}` (2.0k) was migrated to `nix_parse.{c,h}`.
  C owns the semantic stack, remaining grammar reductions, literal
  construction, diagnostics, and the parse result. The server calls the
  C API directly. Native checks and the web C archive passed. Full parse
  results matched on 2,050 inputs in both pipe modes under ASan and UBSan
  after releasing the source buffer. A further 480 literal and path cases
  matched in both modes. The server matched 1,900 parse and 600 lint runs.
  - [x] `nix_parse_lexer.{c,h}` owns token matching, scanner states,
    source locations, decoded string text, comments, and lexer diagnostics.
    The parser consumes the C token stream directly. Native tests and
    the web C archive passed. Token streams matched 3,555 inputs in both
    pipe-operator modes under ASan and UBSan. The server matched 1,900
    parser results and 600 lint runs.
  - [x] `nix_parse_driver.c` owns the shift/reduce loop, parser locations,
    lookahead, and token insertion or deletion during error recovery.
    Semantic reductions receive the same RHS locations from the C driver.
    Full trees, diagnostics, comments, and recovery status matched on
    1,450 inputs in both pipe modes under ASan and UBSan. The server
    matched 1,900 parse results and 600 lint runs. Native tests and the
    web C archive passed.
  - [x] `nix_parse_semantic.c` records bindings, merges nested attribute
    sets, resolves inherited attribute indexes, and detects duplicate
    attributes and formals. It also computes Nix's byte-based line and
    column positions. Full parse results matched on 2,050 inputs in both
    pipe modes under ASan and UBSan, including 600 generated binding and
    formal cases. Native tests, server comparisons, and the web C
    archive passed.
  - [x] `nix_parse_ast.{c,h}` owns arena-backed nodes, child lists, and
    text for the Nix language-server parser. The parser builds these
    nodes directly, and the language server reads them in place.
    Reachable trees, diagnostics, comments, and recovery status matched
    on 1,450 inputs in both pipe modes under ASan and UBSan. The server
    matched 1,900 parse results and 600 lint runs. Native tests and the
    web C archive passed.
  - [x] `nix_parse_driver.c` computes shift/reduce actions, probes
    recovery, and formats syntax expectations. Explicit-action flags
    are generated with the tables. Native tests and the web C archive
    build passed. The former server matched 1,900 parser results and
    600 lint runs on malformed inputs.
- [x] The analysis modules below replace `nix_lsp.{cpp,h}`.
  `nix_lsp_test.c` exercises the C APIs directly and preserves all 98
  checks. The suite passed natively, under ASan and UBSan, and on
  WebAssembly with Node. The native test links without a C++ runtime.
  - [x] `nix_lsp_resolve.{c,h}` builds and owns the scope, definition,
    declaration-site, and use indexes. The LSP queries read the C index
    directly. The server matched 6,423 protocol requests across 71
    documents with the resolver under ASan and UBSan, plus 1,900 parse
    checks and 600 lint runs. Native tests and the web C archive passed.
  - [x] `nix_lsp_navigation.{c,h}` implements tree traversal, variable
    and declaration lookup, references, rename preparation, and rename
    validation and edits. Native tests and the web C archive passed.
    The server matched 7,509 protocol requests across 71 documents with
    the resolver and navigation code under ASan and UBSan.
  - [x] `nix_lsp_outline.{c,h}` implements document symbols and folding
    ranges. Shared byte position, range slicing, and display-line helpers
    live in `nix_lsp_text.{c,h}`. Native tests and the web C archive passed.
    The server matched 1,031 outline-focused requests across 515 documents
    and 7,509 mixed requests under ASan and UBSan.
  - [x] `nix_lsp_diagnostics.{c,h}` builds diagnostics and lint output.
    `nix_lsp_format.{c,h}` produces the single changed-lines edit and
    formatter errors. The server matched 1,043 formatting requests across
    521 documents and their diagnostics under ASan and UBSan. Native
    checks, 1,900 parse comparisons, 600 lint comparisons, and the web C
    archive passed.
  - [x] `nix_lsp_navigation.c` now resolves definitions and statically
    known attribute paths. `nix_lsp_signature.{c,h}` implements signature
    help, builtin labels, and attached comment extraction. Native checks
    and the web C archive passed. The server matched 2,116 focused requests
    across 18 documents and 7,509 mixed requests with the changed modules
    under ASan and UBSan.
  - [x] `nix_lsp_inspect.{c,h}` implements completion and hover, including
    scope ordering, replacement columns, attribute previews, and Markdown.
    `nix_lsp_document.{c,h}` owns analyzed documents and implements the
    parser and undefined-name check used by `--nix-check`. Native tests
    and the web C archive passed. The server matched 2,965 focused
    requests and 7,509 mixed requests under ASan and UBSan, plus 1,900
    `--nix-check` and 600 `--lint` results in the native build.
- [x] `nix_lsp_builtins.{c,h}`: the generator emits C, and the C
  lookup replaces the C++ name map. The checked-in Nix 2.31.5 records
  are unchanged. Regeneration with the installed Nix 2.35.6 compiled
  separately. All checked-in names resolved under ASan and UBSan.
- [x] `nix_lsp_server.c` replaces the C++ wire server. The executable
  links as C and directly uses the C analysis APIs. Under ASan and UBSan
  it matched 11,517 requests across the mixed, focused, and formatting
  suites and 17 lifecycle and framing streams. The native executable
  matched 2,500 CLI results and has no C++ runtime dependency.
  - [x] `nix_lsp_cli.{c,h}` implements option handling, file and stdin
    input, lint output, and `--nix-check` output. `nix_lsp_docs.{c,h}`
    loads and caches builtin Markdown. The native executable matched
    2,500 corpus CLI results and 80 argument and input cases. Under
    ASan and UBSan, it matched 7,509 protocol requests and builtin-doc
    responses with valid, malformed, failed, and missing Nix commands.

### `objc` (5.9k lines)

- [x] `objc_lsp.{cpp,h}` + `objc_lsp_test.cpp` (5.1k) -- replaced by the C analysis and test sources
  - [x] `objc_lsp_lex.{c,h}` scans tokens, tracks byte positions, indexes
    significant tokens, and matches bracket pairs. It matched the old
    lexer on 5,157 inputs under ASan and UBSan. The server matched 6,593
    protocol requests across 51 documents. All 194 available native checks
    passed and the web C archive built. The optional DataMunge fixture
    was absent.
  - [x] `objc_lsp_doc.{c,h}` extracts comment bodies and renders
    documentation and summaries. `objc_lsp_syntax.{c,h}` owns parser
    setup and walks the tree for missing tokens and syntax errors.
    The doc functions matched 7,117 inputs, and the server matched
    6,593 requests and their notifications, under ASan and UBSan.
    Native checks passed. The WebAssembly suite passed 182 checks
    with the workspace fixtures preloaded and native-tool checks skipped.
  - [x] `objc_lsp_stream.{c,h}` implements position-to-token queries,
    declaration comment attachment, comment-free token text, and folding
    ranges for brackets, declarations, comments, and imports. It uses the
    C lexer's token and bracket index directly. Under ASan and UBSan the
    server matched 6,593 mixed requests and 10,234 focused requests.
    The native suite passed 194 checks and WebAssembly passed 182 with
    workspace fixtures preloaded.
  - [x] `objc_lsp_document.{c,h}` owns analyzed documents, header
    references, workspace setup, and the embedded Foundation vocabulary.
    Sanitized comparisons verified that open documents retain their
    imported declarations across cache replacement. The native base
    and Objective-C suites passed 51,077 and 194 checks. WebAssembly
    passed 182 checks with stack overflow detection enabled after
    reducing the shared file reader's stack buffer.
  - [x] The C syntax module owns analysis source text, line views, byte
    offsets, lexer records, and the syntax tree. Analysis reads the C
    tokens directly. Sanitized comparisons matched 1,660 targeted
    position requests on CRLF, UTF-8, empty, and malformed documents,
    plus the mixed, cross-file, and focused declaration corpora.
    Native and fixture-preloaded WebAssembly passed 194 and 182 checks.
  - [x] `objc_lsp_expr.{c,h}` implements reserved and qualifier lookups,
    type and generic element names, and message receiver, cast, and
    selector syntax. It reads the C token index and asks the workspace
    index whether an identifier names a class. Under ASan and UBSan,
    6,593 mixed and 12,154 expression-focused requests matched. Native
    and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_index.{c,h}` owns the per-file name and container
    indexes and walks inherited members in declaration order, preferring
    documented declarations and suppressing duplicate selectors. Under
    ASan and UBSan, 6,593 mixed requests, 990 cross-file member requests,
    and eight documentation commands matched the previous server.
    Native and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_workspace.{c,h}` discovers workspace files with the
    directory exclusions and scan limits, deduplicates symlink targets,
    and resolves imports and configured include directories. The base
    directory reader supports bounded enumeration. Under ASan and UBSan,
    7,583 protocol requests and 32 documentation and workspace cases
    matched. The native base and Objective-C suites and WebAssembly passed.
  - [x] The C workspace module also walks transitive and companion
    headers, deduplicates real paths, and owns the parsed-header cache and
    its invalidation. Header interpretation still calls the declaration
    extractor. Sanitized comparisons matched 6,593 protocol requests,
    990 cross-file requests, 32 workspace and documentation cases, and
    focused import-depth, symlink, mtime, and save-invalidation cases.
    Native and fixture-preloaded WebAssembly passed 194 and 182 checks.
  - [x] C owns the workspace declaration index and walks the document,
    imported headers, indexed files in path order, and built-ins.
    Saving through an alias updates the original index entry, and a file
    rewritten in Octave is removed. Sanitized comparisons matched the
    mixed and cross-file protocol corpora, workspace and documentation
    cases, and focused index removal and reinsertion. Native and
    fixture-preloaded WebAssembly passed 194 and 182 checks.
  - [x] Objective-C formatting now joins and formats source, computes
    edits, and serializes them in C on the CLI and server paths. Workspace
    and formatter paths use C lexical normalization on POSIX and
    WebAssembly. The Windows drive-relative and UNC normalization
    adapter still uses C++. Sanitized comparisons matched 17 path
    spellings, four formatter filename cases, 13 formatting requests,
    and the 51-document protocol corpus. Native and fixture-preloaded
    WebAssembly passed 194 and 182 checks, respectively.
  - [x] `objc_lsp_decl.{c,h}` extracts preprocessor imports and documented
    macros, parses class, category, and protocol headers, and skips matched
    brackets when finding declaration boundaries. Under ASan and UBSan,
    6,593 mixed requests and 12,585 declaration-focused requests matched.
    Native and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_decl.c` parses method, property, and instance-variable
    declarations, including selectors, parameter types and positions,
    block properties, and trailing attributes. Under ASan and UBSan,
    6,593 mixed requests and 11,753 member-focused requests matched.
    Native and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_decl.c` also scans C declaration boundaries and parses
    function return types, parameters, and variable declarators. Under
    ASan and UBSan, 6,593 mixed requests and 10,407 declarator-focused
    requests matched. Native and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_decl.c` recognizes typedefs, aggregate and enum macros,
    and extracts enum constants and struct or union fields. Under ASan
    and UBSan, 6,593 mixed and 12,088 aggregate-focused requests matched.
    Native and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_extract.{c,h}` drives declaration and member traversal
    and assembles declarations, imports, and locals from the C parsers.
    Under ASan and UBSan, 6,593 mixed, 990 cross-file,
    and 62,473 focused declaration, member, aggregate, and local requests
    matched. Native and fixture-preloaded WebAssembly passed 194 and
    182 checks, respectively.
  - [x] Analysis uses the declarations, parameters, imports, local
    scopes, and lookup index owned by the C extraction result directly.
    The C++ declaration records and conversion pass are gone. Native
    and fixture-preloaded WebAssembly passed 194 and 182 checks.
    Sanitized comparisons matched the mixed, cross-file, and focused
    declaration corpora, including header cache replacement.
  - [x] `objc_lsp_decl.c` owns local declaration records, resolves
    lexical scopes and shadowing, and tracks initializer positions used
    for type inference. Under ASan and UBSan, 6,593 mixed requests and
    15,640 scope-focused requests matched, including rename requests.
    Native and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_type.{c,h}` evaluates expression types, including
    literals, casts, initializer inference, generic subscripts, and
    message results. It uses the declaration index for named lookups.
    Under ASan and UBSan, 6,593 mixed and 24,242 inference-focused
    requests matched. Native and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_query.{c,h}` walks named and inherited declarations
    and implements the type inference and navigation callbacks in C.
    Sanitized comparisons matched 58,852 focused inference, resolution,
    navigation, signature, and completion requests, plus the mixed,
    workspace, and position corpora. Native and fixture-preloaded
    WebAssembly passed 194 and 182 checks.
  - [x] The C query layer also owns completion and signature candidate
    collection, documentation and hover lookup, and outline, symbol,
    and fold assembly. Native and fixture-preloaded WebAssembly passed
    194 and 182 checks. Sanitized comparisons matched 58,852 focused
    feature requests, the mixed and cross-file corpora, and 25 CLI cases.
  - [x] `objc_lsp_signature.{c,h}` selects method and function signatures,
    renders their labels and documentation, and tracks the active argument.
    The C expression scanner locates the enclosing message for signature
    help, completion, and navigation. Under ASan and UBSan, 6,593 mixed
    requests and 6,404 signature-focused requests matched. Native and
    fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_completion.{c,h}` builds completion lists for directives,
    Objective-C keywords, members, selectors, locals, and globals. It
    owns prefix filtering, replacement columns, deduplication, and item
    limits. Under ASan and UBSan, 6,593 mixed and 3,469 completion-focused
    requests matched. Native and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_navigation.{c,h}` deduplicates definitions, compares
    resolved targets, collects references, and validates and prepares
    rename edits.
    Under ASan and UBSan, 6,593 mixed, 11,338 navigation-focused, and
    1,484 cross-file requests matched. Native and fixture-preloaded
    WebAssembly checks passed.
  - [x] `objc_lsp_navigation.c` also resolves selector declarations and
    messages, member expressions, locals, and global names. Hover and
    navigation share this resolver. Under ASan and UBSan, 6,593 mixed,
    13,399 hover and navigation-focused, and 1,484 cross-file requests
    matched. Native and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_presentation.{c,h}` renders hover and documentation,
    ranks and deduplicates documentation results, and builds outline rows
    and document-symbol trees. Under ASan and UBSan, 8,077 protocol
    requests and 39 documentation and outline commands matched. Native
    and fixture-preloaded WebAssembly checks passed.
  - [x] `objc_lsp_format_edits.{c,h}` converts clang-format output into
    line replacement, insertion, and deletion edits. Native tests and the
    web build passed. Thirteen formatting requests matched under ASan
    and UBSan, and a direct check covered an empty original line list.
  - [x] `objc_lsp_clang_diagnostics.{c,h}` parses captured clang output,
    computes diagnostic ranges and tags, and formats CLI diagnostics.
    Native tests and the web build passed. Real and synthetic clang lint
    output and LSP publication matched under ASan and UBSan. Direct
    checks covered empty input and oversized coordinates.
  - [x] `objc_lsp_tools.{c,h}` discovers external tools, quotes shell
    arguments, captures command output, and runs clang-format with the
    document filename and temporary-file cleanup. Native checks and the
    WebAssembly build passed. Under ASan and UBSan, 13 formatting requests,
    missing and failing formatter cases, and clang lint output matched.
  - [x] `objc_lsp_tools.c` runs clang lint and constructs Objective-C run
    commands with runtime and include flags. Twelve run commands, real
    and synthetic lint output, and diagnostic publication matched under
    ASan and UBSan. Native tests and the WebAssembly build passed.
  - [x] `objc_lsp_test.c` runs the full analysis regression suite through
    the C interfaces, including completion, hover, signature help,
    navigation, rename, and the run command. The C test executable passed
    194 checks natively and under ASan and UBSan, and 182 in WebAssembly.
    A synthetic binding exercised the optional large-workspace branch
    under sanitizers for 231 checks. The real binding was unavailable.

- [x] `objc_lsp_server.cpp` (783) -- removed after migrating the server to C
  - [x] `objc_lsp_transport.{c,h}` owns the entry point, CLI option
    dispatch, stdio framing, and JSON-RPC replies and notifications.
    Under ASan and UBSan, 6,593 protocol requests, ten framing and
    lifecycle streams, and eight CLI option cases matched. Native tests passed.
  - [x] The C transport also parses incoming JSON-RPC messages, routes
    methods, publishes capabilities, and handles shutdown and exit.
    Under ASan and UBSan, 6,593 requests, ten lifecycle and framing streams,
    eight CLI option cases, and clang diagnostics publication matched.
    Native tests passed.
  - [x] `objc_lsp_server_documents.{c,h}` owns the open-document store,
    URI conversion, and line splitting. Under ASan and UBSan, 8,077
    protocol requests and five URI and lifecycle streams matched. An
    empty change for an unopened URI now initializes an empty document
    and publishes diagnostics safely. Native tests passed.
  - [x] The C document module publishes diagnostics, preserving analysis
    warnings alongside clang diagnostics and clearing the list on close.
    Under ASan and UBSan, 6,593 protocol requests, five document lifecycle
    streams, and real and synthetic clang diagnostic cases matched the
    pre-migration executable. All 194 native checks passed.
  - [x] The C transport extracts typed request fields, including workspace
    roots, full-text changes, reference options, and rename arguments.
    `objc_lsp_server_responses.{c,h}` writes all feature responses directly
    into C JSON values. Under ASan and UBSan, the 51-document corpus,
    workspace and lifecycle streams, 13 formatting requests, and targeted
    rename and malformed parameter cases matched the previous executable.
    All 194 native checks passed.
  - [x] `objc_lsp_cli.{c,h}` handles documentation, outline, lint, format,
    run, and run-command operations, including input, output, argument
    quoting, and exit status. A narrow C ABI calls the remaining C++
    analysis and path handling. ASan and UBSan comparisons matched 25 CLI
    cases covering file and stdin input, tool invocation, argument
    quoting, and exit codes. Eight more documentation commands,
    diagnostic cases, and the 51-document protocol corpus also matched.
  - [x] The C server owns source lines, paths, and analysis handles and
    routes open, change, save, close, format, and queries. Lint results
    live only for the publication that consumes them. ASan and UBSan
    comparisons matched 951 messages across 256 interleaved documents,
    the 51-document corpus, and focused lifecycle, workspace, formatting,
    and diagnostic cases. All 194 native checks passed. The C++ file
    now contains the remaining adapters to the C++ analysis API.
  - [x] Server feature requests and CLI documentation and outline now
    consume the C query results directly. The C server serializes
    completion, hover, navigation, rename, signature help, symbols, and
    folds without constructing C++ result records. Sanitized comparisons
    matched the mixed and focused protocol corpora, including rename
    errors, and 25 CLI cases. Native and fixture-preloaded WebAssembly
    passed 194 and 182 checks.
  - [x] Clang invocation, diagnostic parsing, CLI lint output, and server
    diagnostic publication share the C lint implementation. Sanitized
    comparisons matched real and synthetic clang output, Objective-C++
    flags, parser fallback after changes, close notifications, and the
    51-document corpus. Native and fixture-preloaded WebAssembly passed
    194 and 182 checks.
  - [x] The server and CLI now own C analysis handles directly.
    Sanitized comparisons matched the mixed, cross-file, and focused
    protocol corpora, interleaved document lifecycles, and 25 CLI cases.
  - [x] Run-command path decomposition, tool invocation, and cache path
    construction are in C. The 64-bit libstdc++ build reuses the C hash
    and links as C with libc as its only dynamic dependency. Other
    standard libraries retain a cache-key shim, and Windows retains
    its path normalization shim. Sanitized comparisons matched 180
    command and cache-key cases. Native and WebAssembly passed 194
    and 182 checks.
- [x] `objc_lsp_platform.cpp` -- removed. Windows path resolution now
  uses the shared C Win32 helper. The existing libstdc++ and libc++ hash
  selection also applies to Windows when the ABI checks pass. The C
  fallback uses word-sized FNV-1a, matching the Microsoft STL hash
  algorithm. Other unrecognized libraries may rebuild older cached
  executables under the new key. Linux CTest passed at `-O0`, fallback
  hash vectors passed on 32-bit and 64-bit Windows executables under
  Wine. The libc++ Windows lexical path implementation matched the
  former adapter on 3,904 cases under Wine, including trailing dot
  segments, drive-relative paths, UNC paths, and extended-length paths.
  The Win32 branch also matched all 3,904 cases against the Microsoft
  STL lexical normalization routines compiled into a Wine probe with
  `GetFullPathNameW` as the absolute-path reference.
  - [x] The 64-bit libc++ build can use a C cache-key implementation.
    Both short-input ABI variants matched the libc++ reference across
    327,760 byte strings each. A C server build also matched 88 full
    run commands against the libc++ compatibility build.

### `ocaml` (7.3k lines)

- [x] `ocaml_format.{cpp,h}` + `ocaml_format_test.cpp` (1.6k) --
  formatter and test executable now build as C. Lua and LSP call the C
  API directly, and LSP signature help uses the C lexer. 447 formatter
  CLI runs, 11,934 LSP requests and 17 server CLI cases matched the
  previous output. Native passed 428 formatter and 217 LSP checks.
  WebAssembly passed 139 formatter and 133 LSP checks.
  - [x] `ocaml_lex.{c,h}` implements tokenization for the formatter and
    signature types, preserving byte offsets and error lines. Native
    formatter tests passed 428 checks across 144 installed stdlib
    sources with no refusals. Sanitized lexer and type-splitting
    comparisons matched 10,353 inputs.
  - [x] `ocaml_format_spacing.{c,h}` groups tokens into layout lines,
    computes spacing, and compares token streams and comments before
    accepting a format. Sanitized comparisons matched 2,092 formatter
    and equivalence cases, including two option sets for each of 144
    stdlib files, and 11,934 protocol requests. Native formatter and
    LSP suites passed 428 and 217 checks. WebAssembly passed 139 and 133.
  - [x] `ocaml_format_render.{c,h}` renders tokens and multiline comments,
    computes UTF-8 display columns, and chooses long-line breaks from
    indentation's binding and body markers. Sanitized comparisons
    matched 2,092 formatting and token-equivalence cases, including
    two option sets for all 144 stdlib files, and 11,934 protocol
    requests. Native and WebAssembly formatter and LSP suites passed.
  - [x] `ocaml_format_indent.{c,h}` and `ocaml_format_core.{c,h}` run
    the indentation state machine, iterative line breaking, fixed-point
    check and token safety check. Sanitized comparisons matched 2,092 formatter and token
    equivalence cases, 11,934 protocol requests across 54 documents,
    and 17 CLI cases. Native formatter and LSP suites passed 428 and
    217 checks. WebAssembly suites passed 139 and 133 checks.
- [x] `ocaml_lsp_internal.h` (197) -- removed. The C analysis API
  uses the C document, query, index and result types directly.
- [x] `ocaml_lsp.{cpp,h}` + `ocaml_lsp_test.cpp` (2.6k) --
  analysis and the test harness now compile and link as C. The server
  and tests call the C analysis API directly, and the remaining C++
  compatibility files were removed. The port retained all 225 native
  checks and all 141 fallback checks. The C test passed 225 checks
  with ASan and UBSan and 141 in WebAssembly. The native test
  executable has no C++ runtime dependency.
  - [x] `ocaml_lsp_call.{c,h}` identifies qualified calls and arguments
    at the cursor, constructs signatures from types or binding
    parameters, attaches docs, and selects the active parameter.
    The analysis bridge still resolves symbols. With ASan and UBSan
    on the C call code, 35,847 mixed requests and a separate run of
    12,444 requests with signature help at every cursor position
    matched the previous build. Native passed 218 checks and
    WebAssembly passed 134.
  - [x] `ocaml_lsp_edits.{c,h}` computes whole-document and range
    formatting edits, including changed-line bounds and refusal
    messages. The existing C++ API converts the C edits for callers.
    With ASan and UBSan on the C edit code, 48,049 protocol requests
    across 205 documents and 43 CLI cases matched the previous build,
    including ranges beyond document boundaries, CRLF, and empty files.
    Native passed 218 checks and WebAssembly passed 134.
  - [x] `ocaml_lsp_syntax.{c,h}` collects tree-sitter syntax diagnostics
    and folding ranges. With ASan and UBSan on the C syntax code, 54,571
    requests over 229 documents and 48 CLI cases matched the previous
    build, including missing tokens, multiline errors, and comment
    folds. Native passed 218 checks and WebAssembly passed 134.
  - [x] `ocaml_lsp_bindings.{c,h}` indexes local bindings, references,
    scoped opens and record/label puns, and resolves references to
    their local definitions. The document retains this C index for queries.
    With ASan and UBSan on the C walker, 148,043 requests across 259
    documents and 53 CLI cases matched byte for byte. Native passed
    218 checks and WebAssembly passed 134.
  - [x] The document keeps C-owned local bindings, references and opens
    throughout its lifetime. Local lookup and rename edit generation
    run in C, including label and field pun expansion. With ASan and
    UBSan on the local index, edit generation and analysis caller,
    193,223 requests across 259 documents and 53 CLI cases matched
    byte for byte. Native passed 218 checks and WebAssembly passed 134.
  - [x] `ocaml_lsp_target.{c,h}` classifies cursor identifiers, extracts
    module qualifiers, and finds local definitions and labelled
    arguments. With
    ASan and UBSan on the C classifier, 230,079 requests across 277
    documents and 56 CLI cases matched the previous build byte for byte.
    Native passed 218 checks and WebAssembly passed 134.
  - [x] `ocaml_lsp_outline.{c,h}` builds document symbols and their
    nesting, classifies completion items and renders their details,
    and finds declarations and matching implementation items in the
    module tree. It borrows the existing C++ module model. With ASan and
    UBSan on this C code, 230,733 requests across 278 documents and 56
    CLI cases matched the previous build, including navigation between
    paired interfaces and implementations. Native passed 218 checks and
    WebAssembly passed 134.
  - [x] `ocaml_lsp_document.{c,h}` owns the source, line views, parse
    tree, and local index. It computes byte offsets, discovers include
    directories from CMD headers, and identifies completion prefixes
    and qualifiers. With
    ASan and UBSan on the C document code, 106,541 requests across 280
    documents and 56 CLI cases matched the previous build, including
    CRLF and both forms of CMD include flags. Native passed 218 checks
    and WebAssembly passed 134.
  - [x] `ocaml_lsp_cache.{c,h}` owns indexed file and builtin modules,
    reloads changed files, and enumerates workspace and standard-library
    module names. Cache replacement and reset tests cover retained
    indexes held by existing callers. Native and sanitized native runs
    passed 224 checks, and WebAssembly passed 140. The sanitized server
    matched 106,541 requests across 280 documents and 56 CLI cases.
  - [x] Scoped queries in `ocaml_lsp_resolve.c` resolve names through
    local modules, active opens and Stdlib in their original order,
    including nested opens and shadowing. Native passed 224 checks
    and WebAssembly passed 140.
    With ASan and UBSan on the C resolver, 116,652 requests across 304
    documents and 60 CLI cases matched the previous build byte for byte.
  - [x] `ocaml_lsp_diagnostics.{c,h}` combines syntax and semantic
    diagnostics, preserves their stable ordering, and formats CLI
    messages. The C rules cover unused locals, deprecations, and
    unresolved qualified names in modules with known exports. With
    ASan and UBSan on the new code, 117,166 requests across 305
    documents and 60 CLI cases matched the previous build. Native
    passed 224 checks and WebAssembly passed 140.
  - [x] `ocaml_lsp_completion.{c,h}` selects, ranks, filters and
    deduplicates completions, including scoped names, qualified exports,
    interface documentation, fallback names and the 600-item limit.
    Native passed 224 checks and WebAssembly passed 140. With ASan and
    UBSan on the C completion code, 117,968 requests across 307
    documents and 60 CLI cases matched byte for byte. Bindings with
    identical scope starts use the base library's libstdc++ sort order
    on all targets, which may differ from the former libc++ order.
  - [x] Cursor target resolution, hover Markdown, and named
    documentation queries use the C resolver and renderer. With ASan and
    UBSan on the C target code, 117,968 requests across 307 documents,
    60 CLI cases and 80 installed-stdlib documentation queries matched
    byte for byte. Native passed 224 checks and WebAssembly passed 140.
  - [x] `ocaml_lsp_navigation.{c,h}` computes definitions, declarations
    and references from C targets. It pairs interfaces and
    implementations, follows module aliases, and preserves reference
    order. Rename uses the C cursor classification directly. With
    ASan and UBSan on the C navigation code, 118,441 requests across
    308 documents and 60 CLI cases matched byte for byte. Native
    passed 224 checks and WebAssembly passed 140.
  - [x] Signature help resolves local bindings, interface signatures,
    and qualified or opened names in C. The C++ API translates the
    result into its public types. With ASan and UBSan on the C call
    code, 118,441 mixed requests and 34,152 requests in a separate
    cursor-by-cursor signature run matched across 308 documents, along
    with 60 CLI cases. Native passed 224 checks and WebAssembly
    passed 140.
  - [x] `ocaml_lsp_query.{c,h}` connects query operations directly to the
    C-owned document and module cache. Queries retain loaded roots, and
    a document retains its interface across cache invalidation. The
    duplicate C++ index and cache views were removed. Native and
    sanitized native runs passed 225 checks, WebAssembly passed 141,
    and the sanitized server matched 118,441 requests across 308
    documents and 60 CLI cases byte for byte.
  - [x] `ocaml_lsp_analysis.{c,h}` provides C entry points for document
    queries and owns query cleanup. A C-only
    executable linked and exercised diagnostics, signature help,
    definitions, references, outlines and rename under ASan and UBSan.
    Native passed 225 checks, WebAssembly passed 141, and the
    sanitized server matched 118,441 requests and 60 CLI cases.
- [x] `ocaml_lsp_index.cpp` (1.3k) -- the C index builds declarations,
  nested module trees, signatures, functors, classes and includes.
  File stamps and module names
  come from the C load-path code, and file reads use the C base API.
  With ASan and UBSan on the C index and load-path code, 30,654 protocol
  requests across 138 documents, 31 CLI cases and 72 installed-stdlib
  documentation queries matched byte for byte. Native passed 218
  checks and WebAssembly passed 134.
  - [x] `ocaml_lsp_source.{c,h}` owns parser construction, tree-sitter
    field and token queries, dotted paths, declaration whitespace,
    nested comment stripping, and doc comment dedenting. Sanitized
    comparisons with the vocabulary port matched 11,934 requests over
    54 documents and 17 CLI cases. Native passed 217 checks with the
    installed stdlib and 133 with fallback only. WebAssembly passed 133.
  - [x] `ocaml_lsp_loadpath.{c,h}` discovers workspace and library roots,
    caches directory indexes, pairs implementations with interfaces, and
    lists visible compilation units. Native passed 218 checks and
    WebAssembly passed 134. With ASan and UBSan on the C load-path code,
    13,536 protocol requests and 18 CLI cases matched the previous build.
    A second comparison with workspace shadowing, interface precedence,
    opam, explicit libraries, and an installed stdlib fixture matched
    14,301 requests and 15 CLI cases.
  - [x] `ocaml_lsp_declaration.{c,h}` extracts binding names, heads,
    parameters and type text, reads deprecation attributes, indexes
    constructor and field details, and attaches declaration and
    member docs. With ASan and UBSan on the C declaration code,
    18,837 LSP requests over 84 documents, 22 CLI cases, and 72
    installed-stdlib documentation queries matched the previous build.
    Native passed 218 checks and WebAssembly passed 134.
  - [x] `ocaml_lsp_resolve.{c,h}` resolves paths, aliases, module types,
    includes and shadowed items in C. The bridge retains the existing
    C++ model objects for each query. With ASan and UBSan on the C
    resolver, 23,679 LSP requests over 108 documents and 26 CLI cases
    matched the previous build byte for byte. Fixtures included nested
    aliases, module-type includes, shadowing and cycles. Native passed
    218 checks and WebAssembly passed 134.
- [x] `ocaml_lsp_odoc.cpp` (468) -- removed. Analysis and tests call
  the C renderer and signature splitter directly. Signature-help
  parameter docs are parsed and matched in C, including duplicate
  named tags and positional arguments. With ASan and UBSan on the
  C renderer, 13,536 protocol requests across 60 documents and 18 CLI
  cases matched byte for byte. Native passed 218 checks and WebAssembly
  passed 134.
  - [x] `ocaml_lsp_type.{c,h}` splits top-level arrows, extracts labels,
    and handles quantified type prefixes using the C lexer. Native
    analysis passed 217 checks. Sanitized comparisons matched 11,934
    protocol requests and 17 CLI cases.
  - [x] `ocaml_lsp_odoc.{c,h}` renders inline markup, references, code
    blocks, lists, tags, summaries, and item documentation in C.
    Sanitized comparisons matched 10,099 Markdown and summary inputs,
    24 installed-stdlib documentation queries, 11,934 protocol requests,
    and 17 fallback CLI cases. Native passed 217 checks and WebAssembly
    passed 133.
- [x] `ocaml_lsp_vocab.cpp` (488) -- replaced by `ocaml_lsp_vocab.{c,h}`
  for keywords, rename validation, and the seven embedded fallback
  interfaces. Native, WebAssembly, and protocol comparisons passed.
- [x] `ocaml_lsp_server.cpp` (658) -- replaced by `ocaml_lsp_server.c`
  using C JSON, RPC framing, document storage and analysis APIs. The
  native executable links as C with no C++ runtime dependency.
  Sanitized comparisons matched 118,441 requests, 60 CLI cases, and
  11 transport cases including fragmented input, malformed frames,
  JSON IDs, document changes and exit status. Out-of-range coordinates
  now explicitly use INT_MIN, matching the previous Linux behavior.
  - [x] The server owns C analysis documents and consumes C results
    directly. `ocaml_lsp_cli.{c,h}` runs lint and documentation modes in C,
    and the executable no longer links the compatibility adapter.
    ASan and UBSan comparisons matched 118,441 requests through the
    existing JSON-RPC transport and 72 CLI cases. Native analysis
    passed 225 checks and WebAssembly passed 141.

### `octave` (10.5k lines)

- [x] `octave_lsp_vocab.{c,h}` (formerly 1.8k C++ lines).
  The vocabulary and generator emit strict C17. All 1,763 existing rows
  matched, and 115,581 lookup probes passed under ASan and UBSan. Lookup
  rejects embedded NULs without reading past a table entry. The Octave
  LSP suite passed at `-O0`. Regeneration from the installed Octave
  produced strict C17 and omitted the existing `datamunge` row, which
  was retained in the migrated table to preserve behavior.
- [x] `octave_parse.{cpp,h}` (formerly 3.2k C++ lines).
  Keyword and end-token recognition, literal and identifier scanning,
  comments, continuation matching, and string decoding now run in
  `octave_lex_patterns.{c,h}`. The existing lexer handles contextual
  token emission and parser feedback. The C code compiled as strict
  C17, and the Octave formatter and LSP suites passed at `-O0`.
  Tokens, comments, AST nodes, and diagnostic fields matched for 1,051
  installed Octave files and 1,658 generated inputs.
  Cursor advancement, CRLF and synthetic-column handling, and
  command-argument boundary detection now run in C. The formatter
  and LSP suites passed at `-O0`. All 2,709 earlier dumps and 416
  focused command-syntax dumps matched.
  Comment collection and continuation handling now run in C,
  including nested blocks, lone carriage returns, and source ranges.
  The Octave formatter and LSP suites passed at `-O0`. All 3,221
  token, comment, AST, and diagnostic dumps matched.
  Lexer mode, delimiter, object-index, and function-name stacks
  now use C storage. Operator selection, command transitions, and
  synthetic separators use C decisions. Formatter and LSP suites
  passed at `-O0`, and all 3,749 parser dumps matched.
  Contextual keyword and identifier classification now runs in C,
  including index `end`, class sections, and command-name eligibility.
  The parser shares the C feedback record. Both Octave suites passed at
  `-O0`, and 4,021 parser dumps matched.
  Token kinds, byte and line spans, synthetic positions, and command
  argument accumulation now use C records. The parser still stores
  tokens in its C++ vector. Both Octave suites passed at `-O0`, and
  all 4,021 parser dumps matched.
  The remaining lexer dispatch, source buffer, and token emission now
  live in `octave_lexer.{c,h}`. The C++ parser adapter collects owned C
  tokens and preserves on-demand feedback. The lexer compiled as strict
  C17, both Octave suites passed at `-O0`, and all 4,021 dumps matched.
  Operator precedence and assignment-target validation now run in C,
  including constant and empty targets, named targets, and tilde checks.
  The parser still builds the expression nodes. Both Octave suites
  passed at `-O0`, and 4,356 dumps matched, including 335 focused
  expression inputs.
  AST node and child storage, construction, and cloning now run in C.
  The C++ consumers retain indexed access while expression validation
  reads the native tree directly. Both Octave suites passed at `-O0`;
  all 4,356 dumps matched with ASan and UBSan during tree copying,
  movement, and destruction.
  Token storage, decoded text, EOF duplication, and cloning now use
  the C token buffer. The parser, formatter, and LSP access that buffer
  directly through a C++ owner. Both Octave suites passed at `-O0`,
  and all 4,356 dumps matched with ASan and UBSan.
  Function scope storage, duplicate-name checks, and command-versus-
  variable validation now run in C. The Octave formatter and LSP
  suites passed at `-O0`. All 4,406 dumps matched under ASan and UBSan,
  including 50 focused scope cases.
  The recursive-descent grammar now runs in `octave_parser.{c,h}` in
  `mep_c`, with explicit error returns that preserve partial results.
  The formatter and LSP call the C API directly. The former
  `octave_parse.{cpp,h}` ownership adapter was removed. Both suites passed at `-O0`, and all 4,450
  token, comment, AST, and diagnostic dumps matched under ASan and
  UBSan, including the nesting limit. The C API linked and ran
  without a C++ runtime.
- [x] `octave_format.{c,h}` + `octave_format_test.c` (formerly 1.7k C++ lines).
  The C formatter in `mep_c` handles source preparation, tokenization,
  AST-based layout, output, tree-shape validation, and convergence.
  The editor and LSP use the C++ shim in the public header.
  The formatter's 33 checks and the LSP suite passed at `-O0`.
  The C test executable links only libc. All 19,644 ASan and UBSan
  comparisons matched formatted bytes, diagnostics, and exit status
  across 4,911 inputs and four option sets.
- [x] Octave LSP analysis modules and `octave_lsp_test.c` (formerly 3.0k C++ lines).
  `octave_lsp_help.c` extracts function and script documentation
  and renders Texinfo using borrowed source lines. The LSP suite
  passed at `-O0` and 108 documentation CLI comparisons matched
  across line endings, comment styles, and function and script layouts.
  `octave_lsp_syntax.c` builds source text and line offsets, parses
  original and repaired buffers, decodes file URIs, and serves the
  parser-check CLI. The LSP suite passed at `-O0`. All 2,504 live
  replies and notifications and 466 parser-check CLI cases matched.
  `octave_lsp_scope.c` walks the native AST to collect function
  scopes, occurrences, duplicate case labels, and unreachable
  statements. It also resolves variable ownership across nested
  and anonymous scopes. The LSP suite passed at `-O0`, and 2,408
  live replies and notifications matched across 54 documents.
  Native diagnostic rules now report syntax errors, unused locals,
  unreachable code, and duplicate cases. The native range helpers
  also serve editor queries. The LSP suite passed at `-O0`, and 437
  lint cases and 2,504 live messages matched, including diagnostics
  whose ranges start at the same position.
  `octave_lsp_navigation.c` resolves local definitions and references,
  computes rename ranges, and validates requested names. The LSP suite
  passed at `-O0`, and 3,233 live replies and notifications matched
  across 55 documents, including incomplete syntax and invalid renames.
  Function signature rendering, document outlines, folding, and
  formatting edits now run in C. Both Octave suites passed at
  `-O0`, and 1,471 live replies and notifications matched across
  289 installed and generated documents.
  `octave_lsp_paths.c` collects literal load-path and import entries,
  enumerates nested packages, and locates qualified files and class
  methods. The LSP suite passed at `-O0`. All 60 documentation CLI
  cases and 1,206 live replies and notifications matched.
  `octave_lsp_class.c` builds class outlines, renders class help
  and signatures, and resolves and enumerates inherited members.
  It borrows outlines from the existing file cache. The LSP suite
  passed at `-O0`, and 55 documentation CLI cases and 190 live
  messages matched, including multiple inheritance and cycles.
  `octave_lsp_docs.c` now owns the external file cache, including
  native syntax, scope indexes, and class outlines. It refreshes
  entries on modification and retains outlines during inheritance
  traversal. The LSP suite passed at `-O0`. All 170 documentation
  CLI cases and 11 live cache lifecycle messages matched, including
  file replacement, deletion, and recreation.
  Qualified lookup, explicit and wildcard imports, package ambiguity,
  method discovery, and documentation Markdown now run in C.
  The LSP suite passed at `-O0`. All 948 live messages matched across
  direct, imported, ambiguous, and unresolved names.
  `octave_lsp_types.c` now infers receiver types from assignments,
  constructors, and documented output classes. It also supplies
  package and class members and handles unknown receivers. The LSP
  suite passed at `-O0`, and 1,784 live messages matched.
  `octave_lsp_signature.c` now locates calls, selects local, imported,
  or built-in signatures, and computes the active parameter. The LSP
  suite passed at `-O0`, and 507 dedicated signature-help messages
  and 1,784 messages covering member queries matched.
  Completion and hover now run against a C-owned document and
  syntax tree. The wire server uses those native results directly.
  Both Octave suites passed at `-O0`, and 4,288 live replies and
  notifications matched.
  The C analysis test retains all 130 checks and links only libc.
  All checks passed at `-O0` and under ASan and UBSan.
- [x] `octave_lsp_server.c` (formerly 683 C++ lines).
  `octave_lsp_cli.c` runs lint, documentation, parser checks, and
  argument handling directly against the native analysis APIs. The
  LSP suite passed at `-O0`. All 170 documentation cases and 74
  additional CLI argument, output, and exit-status cases matched.
  The stdio server uses the shared C JSON-RPC framing and JSON
  library. It owns native documents and emits native analysis
  results. The C++ server and adapter were removed. The server
  links only libc. Both Octave suites passed at `-O0`, and all
  4,288 live messages and 11 transport cases matched, including
  fragmented framing, malformed requests, and exit status. The
  transport cases also passed under ASan and UBSan.

### `pascal` (5.8k lines)

- [x] `pascal_format.{cpp,h}` + `pascal_format_test.cpp` (1.3k).
  `pascal_lexer.c` provides native tokens, reserved-word recognition,
  and lexical diagnostics. The formatter and LSP use it through their
  existing interface. Both suites passed at `-O0`, and 743 token and
  diagnostic dumps matched under ASan and UBSan.
  Layout and rendering now run in `pascal_format.c`, including
  conditional directive branches and token preservation checks. Both
  Pascal suites passed at `-O0`, and 2,220 formatter comparisons matched
  across three indentation widths. The C test driver passed all 88
  checks and links only libc on Linux. The two CLI modes matched the
  previous driver in 1,482 comparisons, including stdin.
- [x] `pascal_lsp.{cpp,h}` + `pascal_lsp_test.cpp` (3.8k).
  Documentation rendering and first-sentence extraction run in
  `pascal_lsp_doc.c`. Parser diagnostics and full-document and range
  formatting edits run in `pascal_lsp_syntax.c`. Both Pascal suites
  passed at `-O0`; 100 formatting replies and 50 open-document
  diagnostic notifications matched the previous server. Folding ranges,
  token line indexing, and cursor token lookup also run in C. The LSP
  suite passed at `-O0` and 520 folding and hover replies matched.
  Declaration extraction and document queries now share the native
  lexer tokens and code-token indices. Both Pascal suites passed.
  Declaration block and delimiter scanning, signature token spans, and
  preceding doc-comment collection now run in `pascal_lsp_decl.c`. The
  LSP suite passed at `-O0`, and both fixture outlines matched.
  Declaration keyword classification and grouped parameter parsing
  also run in C. The LSP suite passed, and 72 signature-help replies
  matched the previous server. Declaration kinds and their completion
  and symbol mappings, parameter display text, and nominal type name
  normalization now use C. Both Pascal suites passed at `-O0`.
  Field-list and enumeration-value extraction now use C. The LSP
  suite passed at `-O0`, and 72 generated outlines matched. Property
  and routine headers now parse in C, including indexed properties,
  qualified method names, return types, and trailing directives. The
  LSP suite passed at `-O0`, and 48 generated outlines matched. Routine
  frames and local declarations now use owned C records, and lookup of
  the innermost frame or visible local runs in C. Both Pascal suites
  passed at `-O0`. Delimiter matching, overload argument counting, and
  signature-help call-site scanning now run in C. The LSP suite passed.
  Workspace file discovery and search-path splitting run in C with
  the existing scan order, exclusions, and limits. The LSP suite passed
  at `-O0`, and 16 workspace documentation comparisons matched.
  POSIX workspace path normalization and file identity use C, and
  indexed source files use the shared C reader. Both Pascal suites
  passed at `-O0`, and 32 path-spelling comparisons matched. Run-command
  assembly, shell quoting, and compiler and cache selection now run in
  C. The C++ caller still supplies platform path components and the
  existing cache hash. The LSP suite and 36 command comparisons passed.
  Declaration lookup by name and container now uses C indexes with
  insertion-ordered matches. The LSP suite passed at `-O0`, and 40
  documentation comparisons matched. Completion cursor analysis,
  replacement ranges, duplicate filtering, and rename identifier
  validation now use C. The LSP suite passed at `-O0`, and 156
  completion replies matched. Type-section and type-header scanning
  now run in C, including aliases, inheritance, helpers, and interface
  GUIDs. The LSP suite and 36 generated outline comparisons passed.
  Variable and constant sections now scan declarations, directives,
  and literal types in C. Both Pascal suites passed at `-O0`, and
  54 generated variable and constant outlines matched. Class-member
  dispatch and record variant tags and branch bounds now use C. The
  LSP suite passed at `-O0`, and 18 generated variant outlines matched.
  Unit headers, section and routine-body dispatch, and parameter and
  local scope bookkeeping now run in C. Both Pascal suites passed at
  `-O0`, and 32 generated unit and routine outlines matched. The
  full declaration walk and scope extraction are now in
  `pascal_lsp_extract.c`. Document analysis and workspace indexing
  share the C entry point. Both Pascal suites passed at `-O0`, and 74
  outlines matched. The resolver now reads the owned native declaration
  records directly, including parameters and ancestor lists. Both
  Pascal suites passed with the duplicate C++ records removed. Type
  lookup, alias expansion, indexed element types, and member lookup
  across units, ancestors, and helpers now run in C. The LSP suite
  passed at `-O0`, and 471 feature replies matched. Name binding,
  receiver and postfix expression typing, and overload arity checks
  now run in C. Both Pascal suites passed at `-O0`, and 704 feature
  replies matched. Definition lookup, declaration and body pairing,
  reference collection, and rename target validation now run in C.
  Both Pascal suites passed at `-O0`, and 856 navigation replies matched.
  Completion candidate assembly, hover Markdown, and signature help
  now produce native results. Both Pascal suites passed at `-O0`,
  and 861 interactive replies matched. Documentation lookup, outline
  rows, and document symbol hierarchy now run in C. Both Pascal suites
  passed at `-O0`, and 58 documentation and outline comparisons matched.
  Document and file analysis now use C-owned text, token indexes,
  parse trees, declarations, and scopes. The embedded System file is
  initialized in C. Both Pascal suites passed at `-O0`, and 624
  document replies matched. Workspace index ownership, replacement,
  reload, and query file ordering now run in C. Both Pascal suites
  passed at `-O0`, and 36 workspace queries matched. Native query entry
  points now handle document positions, workspace context, rename edits,
  and diagnostic formatting. Both suites passed at `-O0`, and a C-only
  definition and rename driver passed. The native test driver now runs
  all 121 checks in C, including the 99,011-line fixture and malformed
  input queries. Both Pascal suites passed at `-O0`. The public header
  exposes the C query API, and the native test driver links no C++
  runtime.
- [x] `pascal_lsp_server.cpp` (764). Stdio transport, workspace and
  open-document lifecycle, every LSP response, and all CLI modes now
  run in `pascal_lsp_server.c` and `pascal_lsp_cli.c`. The temporary C++
  adapter was removed. Both Pascal suites passed at `-O0`. The C server
  matched 1,267 request replies and lifecycle notifications, seven
  transport cases, and 37 CLI cases against the former binary. The
  earlier run-command and formatter comparison matched 69 cases. The
  Linux executable links libc and libm. The server, CLI, run-command,
  workspace, and Windows path sources cross-compiled for Windows.

### `perl` (5.1k lines)

- [x] `perl_format.{cpp,h}` + `perl_format_test.cpp` (795). The formatter
  and test driver now run in C. The formatter verifies tree-sitter leaves
  in lockstep and retains a C++ shim for editor and LSP callers. Both
  Perl suites passed at `-O0`, including 96 formatter checks, and 872
  CLI comparisons matched. The format test links only libc on Linux.
- [x] `perl_lsp.{cpp,h}` + `perl_lsp_test.cpp` (3.6k). Syntax diagnostics,
  folding, and full-document and range formatting edits run in C. Both
  Perl suites passed at `-O0`, and 216 folding and formatting replies
  plus 72 open-document diagnostics matched the previous server. POD
  rendering, summaries, heading names, return package recognition, and
  usage parameter extraction now run in C. Both Perl suites passed
  at `-O0`, and 128 documentation and outline comparisons matched.
  Workspace discovery, search paths, path normalization, and source
  filtering now run in C. Perl and Pascal share the native file walker.
  All four suites passed at `-O0`; 36 Perl workspace queries and the
  prior Pascal server comparison matched. Package and base-name scanning,
  subroutine parameter and return inference, and constant names and
  selection ranges now run in C. Both Perl suites passed at `-O0`,
  and 96 declaration CLI comparisons matched.
  Declaration traversal, package scope ranges, import collection, and
  attachment of comments and POD now populate an owned C declaration
  table. The C++ query layer consumes it through an adapter. Both Perl
  suites passed at `-O0`, and 920 outline and documentation comparisons
  matched, including duplicate POD headings.
  Per-file name, package, and container indexes and enclosing
  declaration lookup now run in C. The C analyzer also gathers scoped
  assignments and selects the nearest eligible assignment for type
  inference. Both Perl suites passed at `-O0`, and 400 live feature
  replies matched the previous server.
  Workspace index ownership, path deduplication, file ordering,
  inherited-member search, and function resolution now run in C.
  Queries read the native declaration records directly. Both Perl
  suites passed at `-O0`, and 20 workspace CLI queries plus 316 live
  feature replies matched, including symlink aliases and cyclic bases.
  Expression, variable, and receiver type inference now run in C,
  including quoted and multiline chains, scoped assignments, and
  inherited return types. Both Perl suites passed at `-O0`, and 884
  live feature replies matched the previous server byte for byte.
  Cursor classification, declaration resolution, lexical variable
  lookup, occurrence traversal, and rename-name validation now run
  in C. Both Perl suites passed at `-O0`, and 2,460 live navigation,
  reference, highlight, and rename replies matched byte for byte.
  Documentation lookup and Markdown output now run in C, including
  method queries, package disambiguation, and inherited member lists.
  Both Perl suites passed at `-O0`, and 729 documentation CLI queries
  matched the previous server byte for byte.
  Completion, hover rendering, and signature help now run in C.
  Candidate ordering, package limits, and variable scope are preserved.
  Both Perl suites passed at `-O0`. All 386 completion replies and 950
  hover and signature-help replies matched the previous server.
  The C API now owns analyzed documents and returns outline, symbol,
  navigation, rename, and diagnostic results. The optional Perl
  checker runs in C and matched ten lint invocations with checking
  enabled and disabled. Both Perl suites passed at `-O0`. A strict
  C17 query harness linked only libc on Linux. The C test runner now
  calls the native API directly and passed all 146 existing checks
  at `-O0`, including the 89,005-line fixture and incomplete-input
  cases. The test links only libc on Linux. The server conversion
  removed the temporary result-conversion adapter.
- [x] `perl_lsp_server.cpp` (738) → native stdio server and CLI. All
  editor requests, document lifecycle, and optional checker
  diagnostics dispatch directly to C. Both Perl suites passed at
  `-O0`. All 55 CLI cases and 344 wire messages matched byte for byte,
  and fragmented stdio initialize, shutdown, and exit passed.
  The server links only libc on Linux.

### `php` (5.7k lines)

- [x] `php_format.{cpp,h}` + `php_format_test.cpp` (1.5k). The shared
  lexer and keyword classification run in C, including PHP and HTML
  modes, heredocs, interpolation, and contextual names. Both PHP
  suites passed at `-O0`. All 8,004 token comparisons matched.
  Operator classification, adjacent-token spacing, and the final
  token-equivalence check now run in C. Both PHP suites passed at
  `-O0`, and all 752 formatter comparisons matched byte for byte.
  Indentation, alignment, comment shifting, and output now run in C.
  Both PHP suites passed at `-O0`, including all 156 formatter checks
  and the 90,000-line fixture. All 1,052 formatter comparisons matched
  byte for byte. The C test links only libc on Linux. The editor and
  server still use a temporary C++ adapter.
- [x] `php_lsp.{cpp,h}` + `php_lsp_test.cpp` (3.4k). Syntax tree
  parsing, syntax diagnostics, optional `php -l`, folding, and
  formatting edit generation now run in C. Both PHP suites passed at
  `-O0`, and 1,512 live messages matched the previous server byte for
  byte with linting enabled and disabled.
  Workspace discovery, source reads, and path deduplication now run
  in C using the shared file walker. PHPDoc tag parsing, summaries,
  and Markdown rendering also run in C. Both PHP suites passed at
  `-O0`, and 291 documentation, outline, and workspace CLI results
  matched, including symlink aliases and excluded directories.
  Declaration token navigation, signature slices, attached PHPDoc,
  grouped imports, return types, and parameter scanning now run in C.
  Both PHP suites passed at `-O0`, and all 264 declaration and
  documentation comparisons matched.
  The native extractor now owns namespace regions, imports, class
  and trait bases, functions, methods, properties, and constants.
  The C++ query layer uses a conversion adapter. Both PHP suites
  passed at `-O0`. All 192 focused declaration and scope cases and
  the 555 earlier CLI comparisons matched.
  Workspace index ownership, declaration lookup, namespace and
  import resolution, and inherited-member lookup now run in C.
  The C++ queries read native records directly. Both PHP suites passed
  at `-O0`, and 2,664 live feature replies matched byte for byte,
  including import aliases, inherited traits, and cyclic bases.
  PHPDoc and declared type interpretation, member type inference,
  cursor token lookup, bracket matching, and receiver-chain boundaries
  now run in C. Both PHP suites passed at `-O0`, and 3,440 focused
  type and receiver replies matched the previous server byte for byte.
  Expression chains and local variable inference now run in C, including
  assignments, foreach bindings, catch variables, and function parameters.
  Both PHP suites passed at `-O0` and 6,104 live replies matched the
  previous server byte for byte.
  Local definition ranges, reference scans, rename target selection,
  and rename spelling validation now run in C. Both PHP suites passed
  at `-O0`.
  Token-to-declaration resolution for hover, signature help, and
  definitions now runs in C. Both PHP suites passed at `-O0`, and
  all 2,664 lookup and inheritance replies matched the baseline.
  Signature help now detects calls, resolves constructors, and builds
  labels and active-parameter documentation in C. Both PHP suites passed
  at `-O0`.
  Hover markdown, inferred variable descriptions, and definition results
  now run in C. Both PHP suites passed at `-O0`, and all 3,440 type
  and receiver replies matched the baseline.
  Outline rows and document symbol records now use C for display names,
  kinds, summaries, and signature truncation. Both PHP suites passed at
  `-O0`, and all 291 documentation, outline, and workspace results
  matched the baseline.
  Rename now produces native text edits using the formatter’s edit type.
  Diagnostic presentation and exit status classification also run in C.
  Both PHP suites passed at `-O0`.
  C now owns document construction, source and line views, tokens, the
  parse tree, declarations, and cleanup. Both PHP suites passed at
  `-O0`, and 1,512 diagnostic, folding, and formatting messages matched.
  Member, variable, and global completion now build results in C.
  Both PHP suites passed at `-O0`, and all 6,104 type, receiver, lookup,
  and inheritance replies matched the baseline.
  Documentation lookup, inherited member traversal, result ordering,
  and rendering now run in C. Both PHP suites passed at `-O0`.
  The C document API now exposes editor queries, including workspace
  shadowing, outline rows, and symbols. The current server and tests
  use it through the C++ adapter. Both PHP suites passed at `-O0`.
  The analysis suite now runs directly against the C document API, and
  the C++ adapter was removed. All 103 analysis checks and the PHP
  formatter suite passed at `-O0`. The analysis test links only libc
  on Linux.
- [x] `php_lsp_server.cpp` (737)
  Wire handlers for definitions, references, highlights, prepare rename,
  and signature help now consume the C document API directly. Both PHP
  suites passed at `-O0`, and all 2,664 lookup and inheritance replies
  matched the baseline.
  The remaining wire handlers and CLI modes now also use native C
  analysis, and the server target dropped the C++ analysis and formatter
  adapters. Both PHP suites passed at `-O0`. All 4,952 live replies and
  291 CLI results matched the baseline.
  CLI argument handling, input, and output now run in C. Both PHP suites
  passed at `-O0`, along with 291 documentation and outline comparisons
  and 31 focused CLI comparisons covering exit codes, stdout, and stderr.
  The stdio server now uses the C JSON-RPC and framing APIs. The C++
  source was removed and the C executable links only libc on Linux.
  Both PHP suites passed at `-O0`. All 7,616 wire messages matched
  byte for byte and all 291 CLI comparisons matched the baseline.

### `prolog` (5.7k lines)

- [x] `prolog_lsp_builtins.{c,h}` (1.1k) -- the checked-in table is unchanged. The generator
  emits strict C17 from a fixture; SWI-Prolog was unavailable for regeneration.
  Focused tests and a live built-in hover passed.
- [x] `prolog_lsp.{cpp,h}` + `prolog_lsp_test.cpp` (3.9k)
  Atom quoting, predicate indicators, and PlDoc mode parsing now run in C.
  All 83 available Prolog LSP checks passed at `-O0`.
  Syntax-tree traversal, operator views, and cursor node lookup now run
  in C. The Prolog LSP suite passed at `-O0`.
  Callable terms, predicate indicators, clause heads and bodies, module
  qualification, and comma-term traversal now use C. The Prolog LSP
  suite passed at `-O0`.
  Predicate occurrence traversal now runs in C, including DCG calls,
  qualified goals, predicate indicators, and meta-predicate closures.
  The Prolog LSP suite passed at `-O0`.
  PlDoc Markdown rendering, summaries, and argument documentation now
  run in C. The Prolog LSP suite passed at `-O0`.
  PlDoc comment extraction, module headers, and multiline mode scanning
  now run in C. The Prolog LSP suite passed at `-O0`, and 21 outline and
  documentation CLI comparisons matched the baseline.
  C now owns the parsed tree, joined source, line offsets, and parser
  lifecycle. The Prolog LSP suite passed at `-O0`.
  Signature help now finds the active call and counts its arguments in C.
  The Prolog LSP suite passed at `-O0`.
  Parameter spans, argument documentation lookup, and folds for clauses
  and import groups now run in C. The Prolog LSP suite passed at `-O0`.
  Tree-sitter syntax errors and singleton variable warnings now run in C.
  The Prolog LSP suite passed at `-O0`, and eight lint comparisons
  matched the baseline.
  Prolog workspace discovery now uses the shared C scanner for search-path
  precedence, directory exclusions, and symlink deduplication. The Prolog
  LSP suite passed at `-O0`.
  Cursor occurrence lookup and document references now run in C.
  Variable definitions and hover counts share the native clause scan.
  The Prolog LSP suite passed at `-O0`.
  Directive recognition and import specifier parsing now run in C,
  including library terms and slash-separated paths. The Prolog LSP
  suite passed at `-O0`.
  Import candidate paths, library matching, and source reads now use C
  workspace and filesystem helpers. The Prolog LSP suite passed at `-O0`.
  Built-in predicate and module indexes now initialize and resolve
  lookups in C. The Prolog LSP suite passed at `-O0`.
  Rename spelling, built-in help rendering, and CLI diagnostic formatting
  now run in C. The Prolog LSP suite passed at `-O0`.
  Per-file predicate lookup by name and arity, PlDoc association, exports,
  and discontiguous declarations now use C maps. The Prolog LSP suite
  passed at `-O0`.
  Clause extraction, predicate grouping, and declaration tracking now
  run in C. The Prolog LSP suite passed at `-O0`.
  The declaration index now retains native PlDoc blocks and matches
  adjacent comments to predicates in C. The Prolog LSP suite passed
  at `-O0`.
  Predicate signatures and hover Markdown now select PlDoc modes and
  render predicate metadata in C. The Prolog LSP suite passed at `-O0`.
  Completion prefix and replacement ranges, library and module contexts,
  and variable candidates now use C. The Prolog LSP suite passed at `-O0`.
  The declaration extractor builds predicate, import, export, directive,
  and PlDoc records in C. Existing queries read them through an adapter.
  The Prolog LSP suite passed at `-O0`.
  Discontiguous-clause warnings now read the native declaration table
  directly. The Prolog LSP suite passed at `-O0`.
  Predicate queries now read the C-owned records and clause spans directly.
  The Prolog LSP suite passed at `-O0`.
  Import, export, directive, and module queries now also read the native
  declaration table directly. The Prolog LSP suite passed at `-O0`.
  Outline rows and document symbols now use C for stable declaration
  ordering, display fields, and nested clause ranges. The Prolog LSP
  suite passed at `-O0`, and all three fixture outlines matched.
  Documentation query parsing and combined predicate and built-in help
  rendering now run in C. The Prolog LSP suite passed at `-O0`.
  The workspace index and parsed library cache now own C file records.
  C handles file replacement, sorted iteration, and open-document
  shadowing. The Prolog LSP suite passed at `-O0`.
  The document lifecycle now runs in C, with one owner for source, tree,
  path identity, and declarations. The Prolog LSP suite passed at `-O0`.
  Import lookup and predicate resolution now run in C, including
  qualified clauses, selective imports, and built-in precedence.
  The Prolog LSP suite passed at `-O0`.
  Documentation lookup, module help, and stable arity ordering now
  run in C. The Prolog LSP suite passed at `-O0`.
  Definition locations, rename targets, and rename edit construction now
  run in C. The Prolog LSP suite passed at `-O0`.
  Hover now builds variable, import, module, predicate, and built-in
  results in C. The Prolog LSP suite passed at `-O0`.
  Signature help now resolves arities, selects the active signature,
  and builds labels and parameter documentation in C. The Prolog LSP
  suite passed at `-O0`.
  Completion candidate collection, deduplication, and result construction
  now run in C. The Prolog LSP suite passed at `-O0`.
  SWI-Prolog discovery, library enumeration, checker execution, and
  diagnostic merging now run in C. The Prolog LSP suite passed at
  `-O0`. Three diagnostic integration comparisons matched using a stub
  executable. SWI-Prolog itself was unavailable.
  The C test exercises the native analysis APIs directly and passed all
  83 available checks at `-O0`. The C++ analysis adapter and test were
  removed. The optional SWI-Prolog and external datamunge checks were
  skipped because those dependencies were unavailable.
- [x] `prolog_lsp_server.cpp` (704) → C stdio server and CLI. The
  `-O0` build matched 1,604 JSON-RPC messages and 22 CLI cases against
  the previous executable. The server and test link only libc on Linux.

### `python` (18.0k lines)

- [x] `python_ast.{cpp,h}` (2.9k). The lexer now produces tokens,
  lexical diagnostics, comments, and continuation depth in C. The
  Python LSP suite passed at `-O0`, and 12,000 lexer comparisons matched
  the previous implementation.
  String display decoding, interpolation scanning, and syntax-tree
  storage, cleanup, and position shifting now use C. The Python LSP
  and formatter suites passed at `-O0`, and 12,000 syntax-tree and
  diagnostic digests matched the previous parser.
  Simple statements, import parsing, and line and block recovery now
  run in C through the shared parser cursor. All three Python suites
  passed at `-O0`,
  and 12,000 syntax-tree and diagnostic comparisons matched again
  with inputs covering imports, scope declarations, and legacy syntax.
  Operator precedence, conditional and named expressions, lambdas,
  yields, attribute access, calls, slicing, and comprehension clauses now
  run in C. All three suites passed at `-O0`. A further 12,000 syntax-tree
  and diagnostic comparisons matched, including recursion-limit cases.
  Atom and collection displays, parameter lists, assignment targets, and
  assignment rules now run in C. All three suites passed at `-O0`, and
  12,000 syntax-tree and diagnostic comparisons matched.
  Compound statements, adjacent strings, interpolation subparses, and
  diagnostic ordering now run in C. The C++ analysis and tests call the
  native parser through a header adapter. All three suites passed at
  `-O0`, and 12,000 syntax-tree and diagnostic comparisons matched,
  including multiline compound statements and nested interpolations.
- [x] `python_doc_format.{cpp,h}` + `python_doc_format_test.cpp` (398).
  The formatter, Lua and editor calls, and test use the C API. The
  `-O0` formatter suite passed, and 12,000 comparisons matched the
  previous implementation.
- [x] `python_format.{cpp,h}` + `python_format_test.cpp` (2.9k).
  Formatter tokenization, literal and comment normalization, and
  indentation-only text rewriting now run in C. All three Python
  suites passed at `-O0`. Formatting and indentation-only results,
  including error text and line numbers, matched on 12,000 inputs.
  Bracket roles, spacing, and token-equivalence checks now use C.
  All three Python suites passed at `-O0`. Formatting and reindentation
  matched the prior implementation on 12,000 inputs, including
  annotated defaults, slices, soft keywords, and lambda commas.
  Line splitting, rendering, the formatter driver, and the test suite
  now run in C. The C test links only libc on Linux. The editor and
  Lua callers compiled with the native header, all three Python suites
  passed at `-O0`, and the complete formatter and reindentation output
  matched the C++ baseline on 12,000 inputs.
- [x] `python_lsp.{cpp,h}` + `python_lsp_test.cpp` (5.5k). Cursor
  lookup for names, formatted-string expressions, and attribute
  receivers now traverses the shared syntax tree in C. The Python LSP
  suite passed at `-O0`.
  Folding and import-target lookup now consume the native parser result
  directly. Call-site scanning, signature parameter splitting, docstring
  presentation, and several diagnostic predicates also run in C.
  All three Python suites passed at `-O0`, and 1,331 wire messages matched
  the previous server byte for byte.
  Document symbols, source-span and signature labels, and the
  syntax-tree diagnostic walker now run in C. The three Python suites
  passed at `-O0`. The previous 1,331-message corpus still matched,
  alongside 422 messages from 140 diagnostic and symbol documents.
  Scope and binding tables, visible-name ordering, outer declarations,
  read resolution, assignment targets, unpacking provenance, and basic
  type inference now use C. The remaining C++ analysis updates those
  tables through the native API and shared field views. All three Python
  suites passed at `-O0`, and both wire corpora still matched.
  Class discovery, local inheritance, methods, properties, and field
  collection now run in C. Expression analysis now records reads,
  attribute uses, lambda and comprehension scopes, walrus bindings, and
  annotation forward references in C. All three Python suites
  passed at `-O0`, and both wire corpora again matched byte for byte.
  Statement collection now runs in C, including function and class
  declarations, imports, conditional bindings, pattern captures, and
  exports. The three Python suites passed at `-O0`. An expanded corpus
  matched 562 diagnostic, symbol, and semantic-token messages over
  140 documents, including nested scopes and comprehension bindings.
  Shared analysis initialization, semantic-token classification and
  wire encoding, and reference collection now run in C. Reference
  requests still use the C++ receiver-type lookup for attributes.
  All three Python suites passed at `-O0`, and both the 1,331-message
  and 562-message corpora matched byte for byte. Receiver-type lookup
  and qualified-name inference now have C implementations wired into
  the existing entry points. Go-to-definition now resolves local
  bindings, inherited attributes, and sibling imports in C. These
  changes passed all three Python suites at `-O0` and matched both
  saved wire corpora. Sibling-module discovery for import completion
  now runs in C. The analyzer now owns the native parser result and
  reads diagnostics, string and comment spans, keywords, and call tokens
  directly from it. Signature help now resolves constructors, methods,
  imported callables, builtins, and active parameters in C. Hover now
  resolves bindings, class members, and vocabulary and formats the
  response in C. All three Python suites passed at `-O0`. The 562-message
  corpus matched, and the 1,331-message corpus matched byte for byte
  in an isolated directory with a sibling-module fixture. In shared
  `/tmp`, the earlier server listed an unrelated module through Python
  introspection while the C port listed it as a sibling.
  Completion context now computes prefix and replacement range, receiver,
  and import and declaration context in C. Negative cursor columns are
  clamped for the source slice. Candidate ordering, deduplication,
  filtering, and lookup now run in C, with callback adapters for external
  modules and members. All three Python suites passed at `-O0` and both
  saved wire corpora matched under the same isolated comparison setup.
  Scope diagnostics, syntax and style diagnostic assembly, and stable
  ordering and deduplication now run in C. Qualified-name, reference,
  and definition requests now also resolve the cursor and its scope in C.
  All three Python suites passed at `-O0` and both saved wire corpora
  matched. `python_lsp.c` owns the native document lifecycle and
  `python_lsp.h` exposes the C API. The old C++ API lives in
  `python_lsp_compat.cpp` and the unchanged C++ test exercises it, as
  specified for this conversion pass. The public header passed strict
  C17 compilation, all three Python suites passed at `-O0`, and 1,893
  protocol messages matched across the two saved corpora.
- [x] `python_lsp_server.cpp` (1.5k). C response builders cover diagnostics,
  completion, hover, symbols, folds, signature help, semantic tokens,
  references, and highlights. These requests now use the C builders
  through the existing dispatcher. The server built at `-O0`, and all
  1,893 messages in the two saved corpora matched byte for byte.
  Interpreter selection, virtual-environment lookup, subprocess capture,
  and POSIX timeout handling now run in C. Embedded script output parsing
  and per-interpreter result caches now run in C, including completion,
  hover, return metadata, and definition fallback. The server built at
  `-O0` and both saved corpora matched. `python_lsp_server.c` now owns
  dispatch, document sync, settings and rename, on the shared C RPC
  transport. Both saved corpora (1,893 messages) and 60 extra sessions
  covering lifecycle, malformed input, interpreter fallback and exit
  status matched byte for byte. All three Python suites passed at
  `-O0`. The Linux binary links only libc. Windows runtime is untested.
- [x] `python_lsp_vocab.cpp` (4.8k). Tables and lookup now live in C.
  The table rows are unchanged, and the Python LSP suite passed at
  `-O0`. Existing C++ callers borrow table rows through spans.

### `r` (11.5k lines)

- [x] `r_format.{cpp,h}` + `r_format_test.cpp` (2.0k). The lexer,
  grammar, tree, width-driven printer, and token-equivalence check run in
  C. The header adapts the C result for existing C++ callers. The
  original C++ suite passed against the C formatter at `-O0`. The
  migrated C suite also passed and links as a C executable.
- [x] `r_lsp_parse.{cpp,h}` (1.4k). Lexer, recursive-descent parser,
  ranges and syntax tree ownership run in C. The C++ adapter keeps
  the existing AST and token API. Both R suites passed at `-O0` and
  2,037 protocol messages matched. Complete trees, ranges, diagnostics
  and comments matched the original parser across 6,005 documents.
- [x] `r_lsp.{cpp,h}` + `r_lsp_test.cpp` (3.8k). Outline symbols and
  folds now use the native R AST, including section nesting, S4/R6
  declarations, and comment regions. Completion and signature help
  now share C cursor context, bracket tracking, formal splitting, and
  active parameter selection. Both R suites passed at `-O0` and 2,037
  protocol messages matched the baseline. Roxygen and trailing-semicolon
  diagnostics now use native comments, syntax nodes and tokens. Scope
  creation, binding collection, lexical lookup, visible-name ordering,
  and checks for calls that introduce unknown names now run in C.
  Both R suites passed at `-O0`, and 2,037 protocol messages matched.
  Name-use storage, reference queries, and definition lookup for local
  bindings and sourced files now run in C. The C diagnostic collector
  aggregates unknown names, edit-distance suggestions, assignment-style
  hints, and unused bindings. Both R suites passed at `-O0` and 2,037
  protocol messages matched, including the navigation changes. Expression
  and flow checks for conditions, unreachable statements, namespace
  exports, comparisons, sequence bounds, and shadowing now run in C.
  The native analysis visitor now walks the tree for call arguments,
  nonstandard evaluation, loop context, and function scopes. Signature
  rendering and hover now use the native data, including default values,
  roxygen text, and installed-help metadata. Completion candidate
  collection, filtering, ordering and deduplication now use native
  analysis, and `r_lsp.c` provides the document API and diagnostic
  ordering. The C++ source is a compatibility adapter. The public
  header passed strict C17, both R suites passed at `-O0`, and the
  final analysis build matched 2,037 wire messages byte for byte.
- [x] `r_lsp_base_names.cpp` (2.8k). The generator now emits C and reproduced all 2,782 names in order. The R LSP suite passed at `-O0`.
- [x] `r_lsp_help.{cpp,h}` (271). Installed help, project environment
  discovery, and bounded subprocess capture now run in C. The C++
  adapter still serves the R server. The `-O0` build and a 242-message
  comparison using installed R matched. Windows runtime remains untested.
- [x] `r_lsp_vocab.cpp` (636). The 459 table rows and indexed lookup now live in C, with the existing C++ API as a shim. The R LSP suite passed at `-O0`.
- [x] `r_lsp_server.cpp` (580). Dispatch, full-sync documents, response
  encoding, and installed-help caching now use C over the shared RPC
  transport. Both R suites passed at `-O0`. The 2,279 protocol messages
  and 48 additional lifecycle sessions matched, including malformed
  frames and exit status. The Linux executable links only libc.

### `ruby` (6.7k lines)

- [x] `ruby_format.{cpp,h}` + `ruby_format_test.cpp` (913). Spacing,
  indentation, protected-text checks, and the test driver run in C.
  A header adapter preserves the existing C++ API. The original
  formatter suite passed against the C port at `-O0`. The migrated C
  suite and the Ruby LSP suite also passed.
- [x] `ruby_lsp_internal.h` (223). Removed the C++ internal model and
  index adapters. C owns parsed files, their cached indexes, builtin
  definitions, and the merged world. Both Ruby suites passed at `-O0`.
- [x] `ruby_lsp.{cpp,h}` + `ruby_lsp_test.cpp` (2.8k). Document
  analysis, diagnostics, completion, inference, hover, signature help,
  navigation, formatting, and the existing suite run in C. The C test
  driver and server link only libc on Linux. Both Ruby suites passed at
  `-O0`. The native server matched its baseline on 70 protocol messages
  and six CLI invocations, with 12 additional documentation lookups
  checked during the port.
- [x] `ruby_lsp_index.cpp` (1.2k). Parser setup, parameter and signature
  handling, YARD attachment, syntax-tree definition extraction, load
  paths, require resolution, merged symbol lookup, and the disk cache
  run in C. The C++ adapter preserves the analysis caller API and
  shared ownership of its file indexes. Built the Ruby server and ran
  the Ruby LSP and formatter suites at `-O0` on Linux.
- [x] `ruby_lsp_vocab.cpp` (550). Builtin tables, parameters, YARD
  documentation, qualified names, and include lists are built in C.
  A compatibility adapter exposes them to the existing C++ file index.
  The Ruby LSP suite passed at `-O0`.
- [x] `ruby_lsp_yard.cpp` (374). Comment parsing, nested overloads,
  type selection, summaries, and Markdown rendering run in C. The Ruby
  LSP suite passed at `-O0`, including the YARD edge cases.
- [x] `ruby_lsp_server.cpp` (647). Stdio framing, routing, document
  lifecycle, JSON responses, and CLI argument handling run in C.
  The server calls the C analysis directly and links only libc on Linux.
  At `-O0`, it matched its prior binary byte for byte on 70 protocol
  messages and six CLI invocations. Both Ruby suites passed.

### `rust` (65.5k lines)

- [x] `rust_lex.{cpp,h}` (2.4k, used by 7) → C scanner, token cooking, and owned stream API in `rust_lex_stream.h`. C owns UTF-8 and keyword classification, literal validation, comment and name tokens, shebang and frontmatter, operator joining and spacing, delimiter recovery and partner indexes, and diagnostics. The C++ entry point projects the C stream into existing token views. Native Rust parser, formatter, and LSP suites passed together at `-O0`. A C17 caller linked libc only and verified recovery, partner symmetry, and cleanup. The previous lexer matched tokens, comments, ranges, diagnostics, and partner indexes byte for byte on 16,000 generated inputs in all four editions.
- [x] `rust_lsp_vocab.{cpp,h}` + `rust_lsp_vocab_test.cpp` (779).
  Canonicalization, item and member lookups, trait and prelude queries,
  and the vocabulary suite run in C. The existing C++ suite passed
  against the C implementation at `-O0`, then passed as a C executable.
- [x] `rust_lsp_index.{cpp,h}` (1.4k) → C declaration extraction, Cargo manifest and target handling, workspace traversal, and indexed-file cache. The extractor reads the C lexer stream and owns items, parameter text, documentation, module paths, and import records. Workspace storage includes package deduplication, generation tracking, and path-ordered file replacement. C++ projects records for the existing LSP consumers and provides platform path adapters. The combined native Rust parser, formatter, and LSP suites passed at `-O0`. All records matched the former extractor byte for byte across 2,500 generated documents. A standalone C17 caller verified wildcard members, cyclic local dependencies, directory and symlink skips, path ordering, file replacement, and workspace reset without a C++ runtime.
- [x] `rust_lsp_vocab_data.cpp` (23.8k). The table and generator output
  are C. Table values and ordering were preserved, and both versions
  of the vocabulary suite passed.
- [~] `rust_parse_internal.h` (739, used by 10). Snapshot cursor counters and expected-token bit storage use shared C records. C advances the cursor, checks the work budget, bounds lookahead, and tracks expected-token membership. Expected-token IDs, iteration order, and spellings also use C. The shared native Rust parser, formatter, and LSP batch passed at `-O0` with the type selection, or-pattern, AST kind, and item-list changes. Focused parses verified nested modules, associated types, leading or-pattern separators, and diagnostic handling for trailing separators and unexpected tokens.
- [~] `rust_parse.{cpp,h}` + `rust_parse_test.cpp` (1.8k, used by 5). Token lookahead predicates and compound punctuation splitting run in `rust_parse_token.c`. The C++ parser still advances the cursor and builds the AST.
- [x] `rust_parse_attr.cpp` (144) → C attribute grammar in `rust_parse_attr.c`. C handles bracketed and unsafe attributes, inner and outer attribute lists, doc-comment selection, and forbidden-inner diagnostics. The bridge supplies parser primitives and AST projection. The native Rust parser, formatter, and LSP suites passed together at `-O0`. Focused parser invocations verified accepted attributes, the forbidden-after-outer-doc diagnostic, and recovery from a malformed unsafe attribute.
- [~] `rust_parse_expr.cpp` (3.4k). Operator lookup, precedence, associativity, and continuation checks now run in C with shared operator IDs. Statement resynchronization and conflict-marker detection also run in C. The recursive expression parser still builds nodes in C++.
- [~] `rust_parse_generics.cpp` (424). Generic parameter dispatch, list continuation, qualified-path disambiguation, and mistyped const detection now run in C. C++ still builds parameter and where-clause nodes.
- [~] `rust_parse_item.cpp` (2.8k). Delimited token-tree lookahead and module and associated-item list sequencing now run in C. Individual item grammar and node construction still use C++.
- [~] `rust_parse_pat.cpp` (1.3k). C sequences or-pattern alternatives, including leading and trailing separators and the branch for colon recovery. Individual patterns and node construction still use C++.
- [~] `rust_parse_path.cpp` (789). Path-segment sequencing and token predicates for generic arguments and const-argument recovery now run in C. C++ still builds path nodes and parses individual segments and arguments.
- [~] `rust_parse_stmt.cpp` (842). Block statement sequencing runs in C. The bridge still parses and recovers individual statements and builds block nodes. The shared `-O0` parser, formatter, and LSP batch passed with the expression operator, generic parameter, and path changes. Focused cases covered nested paths, operator precedence, const generics, and mistyped const recovery.
- [~] `rust_parse_ty.cpp` (1.2k). C selects type forms in grammar order and handles Rust 2015 dyn-bound disambiguation. The C++ adapter supplies cursor probes and constructs AST nodes.
- [~] `rust_ast.{cpp,h}` (1.7k). Node arena allocation and reverse-order cleanup now use C and the shared base arena. Node kind IDs, diagnostic names, operator spellings, and statement completeness predicates also use C. The C++ adapter still constructs and destroys existing node types.
- [~] `rust_format_internal.h` (1.2k, used by 21). Indentation and layout shape calculations use C records for visual and block indentation, comment width, checked width changes, and indentation text.
- [x] `rust_format_parse_stubs.cpp` (53) → removed obsolete weak parser fallback. The editor and both Rust formatter consumers build the real parser. Their generated commands contained no stub objects, and the native formatter and LSP suites passed in the preceding batch.
- [~] `rust_format.{cpp,h}` + `rust_format_test.cpp` (595). C normalizes the source, computes diagnostic line numbers, scans the formatted output for trailing whitespace and newlines, and wraps and unwraps nested code blocks with edition-sensitive indentation and width checks. C++ supplies skipped ranges, invokes nested formatting, and exposes the public API. The Rust parser, formatter, and LSP suites passed in one `-O0` batch. C also reads edition hints and Cargo manifest edition settings, including workspace inheritance. The three suites passed again, and six automatic-edition CLI cases matched explicit editions. C also searches parent directories for Cargo and formatter configuration and applies the width, tab spacing, and edition overrides. C++ supplies filesystem operations. All three Rust suites passed at `-O0`, and a C17 caller verified header precedence, workspace inheritance, checkout boundaries, and formatter overrides. C now sequences parsing, skip-attribute passthrough, and rewriting, and owns snippet rejection and work-budget policy. The Rust parser, formatter, and LSP suites passed together at `-O0` after the sequencing change.
- [x] `rust_format_attr.cpp` (665) → C meta path, value, and list parsing, literal validation, attribute grouping, comment spacing, and derive rendering. C sequences doc, derive, and regular attribute rewrites through the existing AST arena and formatter adapters. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [x] `rust_format_chains.cpp` (660) → C chain prefix traversal, try-operator cleanup, post-comment detection, root extension, final-child overflow and fallback rules, and output joining. C++ projects AST nodes into chain items and supplies individual rewrites and comment classification. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [~] `rust_format_check.cpp` (652). Token-level comma, ABI and derive checks, canonical token comparison, and whitespace-normalized comment multiset validation now run in C. C also assembles the canonical stream, applying token rewrites, preserving source offsets, and splitting punctuation and field-access floats. Span lookup, delimiter pair removal, where-clause comma removal, match-arm pipe removal, and visibility normalization also run in C. The C++ AST walk still drives those rules. The native Rust parser, formatter, and LSP suites passed together at `-O0`.
- [x] `rust_format_closures.cpp` (376) → C block rules, body rewrite sequencing, declaration spelling, parameter shapes, and return-type placement. C checks when trailing closures can retry inline and when multiline conditions need braces. C++ projects the AST and calls the existing expression, block, and list rewriters. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [x] `rust_format_comment.cpp` (1.8k) → C character and line classification, comment-aware search and slicing, content preservation checks, grouped comment layout, Markdown line and fence handling, and string wrapping. C++ adapts configuration, source spans, and the remaining Markdown list and formatter callbacks. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [~] `rust_format_expr.cpp` (1.6k). The C core classifies simple expressions, nested calls, and overflow candidates, preserves modern continued string literals, and scans for macro trailing commas. C++ projects AST nodes and performs expression rewrites. The Rust parser, formatter, and LSP suites passed together at `-O0`. Parenthesis layout now runs in C, including nested parentheses, width calculations, and multiline comment placement. C also selects inline and next-line layouts for index expressions and preserves rewrite fallback behavior. All three Rust suites passed at `-O0`, and 375 parenthesis and index CLI comparisons matched the previous formatter. Assignment right-hand-side width, retry selection, overflow fallback, and unary, borrow, and generator spelling and unary layout now run in C. The three Rust suites passed at `-O0`, and 176 assignment and unary formatter comparisons matched the previous implementation. C now chooses and renders empty, comment-only, and single-expression block layouts. C also handles unsafe-block prefix comments and their layout budgets. The three Rust suites passed at `-O0`, and 135 block formatter comparisons matched the previous implementation. C now handles empty struct literals, field and update width budgets, trailing-comma policy, and wrapping fields and inner attributes. C also handles field alignment, shorthand fields, and the indented fallback for field values. The three Rust suites passed at `-O0`, and 168 struct formatter comparisons matched the previous implementation. C now budgets and renders compact if-else branches and places the else keyword and adjacent comments. C also decides when braces move to the next line and assembles conditions with surrounding comments. The three Rust suites passed at `-O0`, and 192 control-flow formatter comparisons matched the previous implementation. C now sequences control-flow body and else-branch layout, including width limits and the order of else-comment rewriting. Control-header, pattern, and condition-retry width calculations now use C. The three Rust suites passed at `-O0`, and 144 focused control-flow formatter comparisons matched the previous implementation. C now selects tuple and macro comma policy and handles raw-string fallback. The shared C comment scanner and width checker now test rewrite fit without a C++ copy of the filtered code. Range spelling and spacing now use C, including trailing-dot floats and adjacent open ranges. All three Rust suites passed at `-O0`, and 108 range, literal, and tuple formatter comparisons matched the previous implementation. C now sequences compact and multiline try and generator blocks and computes typed-try and fallback widths. C now sequences expression skip, semicolon budgeting, rewriting, comment recovery, and attribute attachment. The three Rust suites passed at `-O0`, and 120 prefixed-block formatter comparisons matched the previous implementation. C now also routes all expression kinds to their rewrite operations. Individual AST-dependent rewrites still use C++. The three Rust suites passed at `-O0`, and 12 fixture formatter comparisons matched the previous implementation. C now selects block-expression layout paths and sequences const-block operands, including inner-attribute preservation. C also renders jump keywords and raw labels. All three Rust suites passed at `-O0`, and 72 block and jump formatter comparisons matched the previous implementation.
- [x] `rust_format_imports.{cpp,h}` (806) → C use-tree comparison, normalization rules, deduplication, rendering, and visitor emission. C computes nested list width and layout, preserves deferred child errors, and renders paths and statements. C++ projects the AST, stores the resulting use trees, and retains the existing stable sort for lists over 20 entries to preserve their comparison behavior. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [ ] `rust_format_items.cpp` (2.6k)
- [x] `rust_format_lists.cpp` (648) → C list layout, source itemization, and rendering. C owns tactic selection, separators, item and comment breaks, attachment, comment shape and alignment, and final output assembly. The C++ adapter supplies existing snippet and comment rewriters, propagates rewrite errors, and builds caller-facing struct-literal configuration. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [x] `rust_format_macros.cpp` (1.1k) → C invocation delimiter and fallback policy, macro argument classification and separators, macro arm token trees, metavariable masking and restoration, and definition and arm rendering. C++ supplies individual AST parse attempts, the special lazy-static parser, and nested body rewrites. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [x] `rust_format_matches.cpp` (518) → C match and arm layout. C owns condition and pattern budgets, guard and body rewrite attempts, comma placement, arrow comment selection, block flattening, leading-pipe spans, and outer expression assembly. C++ supplies AST projections and invokes the shared list, expression, attribute, and comment rewriters. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [x] `rust_format_missed_spans.cpp` (287) → C formatting for skipped spans. C dispatches comment and code slices, trims trailing whitespace, applies blank-line limits, and chooses same-line comment, newline, and indentation placement. The visitor supplies snippet lookup and existing comment and indentation rendering. Native Rust parser, formatter, and LSP suites passed together at `-O0`.
- [x] `rust_format_overflow.cpp` (601) → C call shape budgets, last-argument width and fallback rules, special macro layout, list tactic selection, and delimiter rendering. C++ adapts the AST and invokes individual argument and list rewrites. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [x] `rust_format_pairs.cpp` (284) → C paired-expression layout. C flattens binary chains, computes width budgets, renders horizontal and multiline layouts, places separators, and preserves layout fallback. The C++ adapter supplies operand rewrites and the existing comment-aware fit check. The combined native Rust parser, formatter, and LSP suites passed at `-O0`. Checked formatting of binary and let chains was idempotent at widths 45 and 120.
- [x] `rust_format_patterns.cpp` (464) → C short-pattern and overflow tests, tuple comma decisions, struct rest placement, range separators, field layout, and binding assembly. C sequences binding modifiers and subpatterns through the existing comment-preserving joiner. C++ retains AST dispatch and calls shared rewriters. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [x] `rust_format_stmt.cpp` (84) → statement formatting in C. Statement dispatch, last-expression rules, semicolon width and emission, and the comment recovery sequence run in C. C++ adapts existing AST records and rewrite results. The combined native parser, formatter, and LSP suites passed at `-O0` with the statement, missed-span, and text utility changes.
- [x] `rust_format_stubs.cpp` (225) → removed obsolete weak formatter fallback. Generated editor, formatter-test, and LSP-test commands use the real formatter and contain no stub objects.
- [x] `rust_format_types.cpp` (985) → C bounds layout, qualified paths, function types, generic parameters, pointer and reference spelling, delimited types, trait qualifiers, associated constraints, and where-predicate assembly. C++ supplies AST dispatch and the existing type and comment rewrite callbacks. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [~] `rust_format_utils.cpp` (837). C owns Unicode trimming and width, line selection and fit, whitespace cleanup and indentation normalization, path and modifier spelling, span search offsets, skip attribute rules, and block and expression traversal decisions. The Rust parser, formatter, and LSP suites passed at `-O0`, including after moving skip attributes, expression traversal, and trailing semicolon eligibility. C also computes statement and generic parameter ranges, filters attributes, merges skip-name set modes, and iterates source lines. All three Rust suites passed at `-O0` with these additions. C++ retains the AST and container adapters and several smaller utilities.
- [~] `rust_format_visitor.cpp` (759). C handles rewrite fallback text, empty statement policy, skipped ranges, output line counts, and blank-line traversal. C also drives opening- and closing-brace layout, trailing comments, temporary unindentation, and block statement sequencing, including import groups and redundant item semicolons. C also handles tail and macro semicolon rules and renders module headers, empty inline modules, and external module declarations. AST visits and individual comment rewrites remain in C++. The Rust parser, formatter, and LSP suites passed together at `-O0`.
- [x] `rust_format_reorder.cpp` (491) → C item reorder policy, natural name comparison, stable declaration permutations, and import rewrite staging. C preserves blank lines and skip boundaries, carries comments with modules and extern crates, and controls normalization, comment attachment, sorting, and rewrite budgets for import groups. The C++ adapter supplies AST and visitor operations, including the existing use-tree sorter. The Rust parser, formatter, and LSP suites passed at `-O0`.
- [ ] `rust_lsp.{cpp,h}` + `rust_lsp_test.cpp` (2.9k)
- [ ] `rust_lsp_server.cpp` (752)

### `scheme` (12.4k lines)

- [ ] `scheme_format.{cpp,h}` + `scheme_format_test.cpp` (1.7k)
- [x] `scheme_lsp_names.{c,h}` (5.7k) -- Guile regenerates the C table byte for byte.
  Focused tests and a live built-in hover passed.
- [ ] `scheme_reader.{cpp,h}` (1.4k)
- [ ] `scheme_lsp.{cpp,h}` + `scheme_lsp_test.cpp` (3.0k)
- [ ] `scheme_lsp_server.cpp` (671)

### `sql` (10.5k lines)

- [~] `sql_ast.h` (365, used by 5). Statement boundary, diagnostic location, and inclusive type span records now use C-compatible declarations. The parser and formatter share the statement boundary representation directly. C++ still owns the syntax tree and diagnostic messages. Both SQL suites passed at `-O0`, and the shared AST header compiled from a standalone strict C17 caller. Statement, expression, FROM item, constraint, and ALTER action kind IDs now share C declarations with unchanged values. The formatter consumes statement kinds directly. Both SQL suites passed and a strict C17 kind caller compiled and ran. Expression, FROM-item, and statement scalar fields now use shared C records and initializers. Both suites passed and a standalone strict C17 caller verified the default kinds, absent token markers, and flags. Names, windows, CTEs, result columns, query cores, column definitions, table constraints, and UPSERTs now also use C scalar records and initializers. Both SQL suites passed, and a standalone strict C17 caller verified the added defaults. AST names and declared and CAST type strings now own C Str buffers populated directly by C. The C++ field adapter preserves copy and move semantics. Both SQL suites passed, and a standalone ownership check verified independent copies, buffer transfer on move, embedded NULs, and direct C writes. Individually owned expression, SELECT, WITH, window, column, and statement nodes now use the C allocator, with C++ destructors for nested ownership. Virtual-table module argument ranges use the shared C token-pair record. Both SQL suites passed and 1,000 nested allocation and cleanup iterations passed under ASan and UBSan. Expression child lists now use C-compatible pointer arrays, including arguments, window expressions, VALUES rows, grouping, and statement and column expressions. Both suites passed, a strict C17 array caller compiled and ran, and 4,096 nested nodes passed sanitizer-backed growth, move, and cleanup checks. Parse source and diagnostic messages now use C-owned strings. The C parser renders syntax messages directly into the diagnostic buffer. Both suites passed and 288 parser comparisons matched, including embedded NUL and non-UTF-8 source bytes. Token, statement-range, and type-span arrays now use C storage and are filled directly by C. Both suites passed and a standalone strict C17 executable linked without C++ and verified script scanning, growth, and cleanup. AST name lists now use C-allocated contiguous storage with C++ field lifetimes and deep-copy semantics. Both suites passed, and ASan/UBSan verified growth, independent copies, moves, and cleanup for 2,048 names. Remaining AST collections now use the same C allocator, including statements, diagnostics, table definitions, SELECT cores, trigger bodies, and nested VALUES rows. Both suites passed, and a sanitizer-backed ownership check verified growth, moves, and cleanup of 2,048 nested statement and diagnostic records.
- [x] `sql_format.{cpp,h}` + `sql_format_test.cpp` (1.4k). Formatter self-checking compares streams through the C lexer. Operand, call-parenthesis, and inter-token spacing rules run in C. C now owns output and line buffers, indentation and column accounting, blank-line emission, and verbatim virtual-table arguments. C++ still selects AST-aware layouts. Both SQL suites passed at `-O0`, and all 720 formatter comparisons matched across three option sets. The writer batch passed both suites and matched 240 additional formatter outputs, including module arguments with preserved whitespace. C now also scans significant tokens, matches parentheses, finds top-level commas and logical operators, and measures flat layouts with comment break rules. Both SQL suites passed and 750 additional formatter comparisons matched. C also locates query clause heads and bodies and finds nested CASE boundaries and arms. Both suites passed and 243 additional formatter comparisons matched. C now also sequences expression and comma-list layout, including comment attachment, nested query breaks, logical splits, and CASE formatting. The shared Debug suites passed and 900 additional formatter comparisons matched. C now drives query layout, including WITH bodies, join conditions, compound queries, and list versus expression layout. Both SQL suites passed and 240 additional query formatter comparisons matched. C now also lays out CREATE TABLE and CREATE VIEW, including grouped constraints, column alignment, comments, and CREATE TABLE AS queries. Both SQL suites passed and 216 additional DDL formatter comparisons matched. C now drives statement layout dispatch, EXPLAIN prefixes, trigger bodies, and virtual-table module arguments. Both suites passed and 162 additional statement formatter comparisons matched. C now also sequences script validation, shell-line grouping, blank-line retention, safety checks, and final output assembly. C++ supplies the existing parser and projects its records. Both suites passed and 1,275 additional whole-script formatter comparisons matched. Final token emission, comment line breaks, keyword case, and statement chunk traversal now run in C. The shared Debug build passed all 381 SQL LSP checks and 32 formatter checks at `-O0`, and all 1,350 final token-rendering comparisons matched.
- [x] `sql_lex.cpp` (623) → C token kinds, scanner, contextual keyword handling, dequoting, case conversion, and source line index calculations. The shared C lexer token record and C-owned line-start array are used by existing C++ callers. The C lexer also computes byte ranges from that array in one call. The shared `-O0` build passed all 381 SQL LSP checks and 32 formatter checks. A differential run matched token kinds, spans, dequoting, case conversion, and line positions for 10,000 generated inputs, including arbitrary bytes.
- [~] `sql_lsp.h` + `sql_lsp_test.cpp` (925, used by 5). Schema kinds, range and flag fields, and column history now use C records. The server caches own C schema arrays and strings, and the adapters project them into existing C++ analysis calls. Both unchanged SQL test drivers passed at `-O0`, all 39 CLI and stdio comparisons matched, and workspace completion matched byte for byte.
- [~] `sql_parse.cpp` (2.0k). The SQLite statement boundary state machine, identifier and literal token classification, infix precedence selection, numeric separator diagnostics, and dot-command line recognition run in C. Recursive grammar and AST construction remain in C++. The shared `-O0` build passed 381 SQL LSP checks and 32 formatter checks, and 2,506 script chunk and diagnostic outputs matched the previous implementation. C now also owns significant-token storage, lookahead, token movement, and syntax message rendering and classification. The shared Debug suites passed again, and an additional 1,808 chunk and diagnostic comparisons matched, including incomplete input, action errors, comments, and embedded NUL bytes. C now also handles dot-command masking and lexical settlement checks with a callback for incomplete grammar, and consumes EXPLAIN QUERY PLAN and IS [NOT] DISTINCT FROM prefixes. Both Debug SQL suites passed, and all 700 chunk and lint CLI comparisons matched. C now also consumes statement terminators, transaction modifiers, existence clauses, PRAGMA values, and balanced virtual-table arguments. Both SQL suites passed and 1,056 chunk and lint comparisons matched. C now also selects column and constraint boundaries, consumes type names and numeric parameters, trims generated-column type suffixes, and parses conflict, sort order, deferral, and foreign-key action clauses. Both SQL suites passed and 384 additional chunk and lint comparisons matched. C now validates CREATE TABLE options and chooses syntax versus action errors, consumes trigger timing and event headers, and parses index hints. Both SQL suites passed and 264 additional chunk and lint comparisons matched. C now parses join operators and validates join modifiers, and consumes window frame bounds, exclusions, and NULLS sort modifiers. Both SQL suites passed and 580 additional chunk and lint comparisons matched. The Pratt infix loop now runs in C and advances ordinary binary and COLLATE operators. The C++ adapter assembles AST nodes and handles equality-specific grammar, with exceptions contained at callback boundaries. Both SQL suites passed and 2,400 additional chunk and lint comparisons matched. C now also consumes equality and predicate operators, selects unary precedence, and classifies register diagnostics. C++ still parses predicate operands and constructs their nodes. Both suites passed and 960 additional chunk and lint comparisons matched. C now consumes qualified object and column names, decorated name-list entries, and function ORDER BY and FILTER prefixes. Both SQL suites passed and 702 additional chunk and lint comparisons matched. C now sequences SELECT clauses and consumes alias and qualified star forms. The adapter builds clause AST records and contains exceptions at the callback boundary. Both suites passed and 384 additional chunk and lint comparisons matched. C now sequences VALUES rows and consumes compound operators and CTE materialization prefixes. It also constructs delayed compound ORDER BY and LIMIT diagnostics. Both suites passed and 360 additional chunk and lint comparisons matched. C now sequences UPDATE and DELETE tails, including trigger-specific restrictions, and parses conflict modifiers and UPSERT action prefixes. Both suites passed and 282 additional chunk and lint comparisons matched. C now drives UPSERT target and action sequencing, chained conflict clauses, and terminal RETURNING. The bridge builds clause AST nodes. Both suites passed and 400 additional chunk and lint comparisons matched. C now parses ALTER TABLE action prefixes, rename and drop names, and nullability changes, and advances table-constraint separators. Both suites passed and 324 additional chunk and lint comparisons matched. C now drives INSERT and REPLACE statement sequencing, including targets, column lists, source selection, DEFAULT VALUES, and UPSERT and RETURNING dispatch. Both suites passed and 480 additional chunk and lint comparisons matched. C now also drives UPDATE and DELETE targets, index hints, the SET and FROM clauses, and the transition to the shared tail. Both suites passed and 368 additional chunk and lint comparisons matched. C now drives trigger WHEN and body parsing, dispatches the allowed body commands, and consumes separators and END. Both suites passed and 288 additional chunk and lint comparisons matched. C now parses common CREATE headers, including TEMP, UNIQUE, VIRTUAL, existence clauses, and qualified object names. Both suites passed and 800 additional chunk and lint comparisons matched. C now parses DROP headers, PRAGMA assignment delimiters, and transaction and savepoint statement syntax. Both suites passed and 648 additional chunk and lint comparisons matched. C now sequences ATTACH, DETACH, VACUUM, REINDEX, and ANALYZE, including optional database names and expression clauses. Both suites passed and 294 additional chunk and lint comparisons matched. C now drives window clause sequencing, including base windows, partition and order lists, frame boundaries, and exclusions. Both suites passed and 216 additional chunk and lint comparisons matched. C now drives function-call syntax, including star and DISTINCT/ALL modifiers, arguments, ORDER BY, FILTER, and inline or named OVER clauses. Both suites passed and 450 additional chunk and lint comparisons matched. C now sequences CASE, CAST, EXISTS, RAISE, and parenthesized expression and query forms. Both suites passed and 504 additional chunk and lint comparisons matched. C now drives predicate operand syntax, including IN lists and queries, qualified IN table and function names, BETWEEN separators, and LIKE ESCAPE. Both suites passed and 408 additional chunk and lint comparisons matched. C now sequences FROM items, including grouped sources, subqueries, table functions, aliases, index hints, and ON and USING clauses. Both suites passed and 630 additional chunk and lint comparisons matched. C now drives column constraints, including defaults, nullability, keys, CHECK, REFERENCES, collations, and generated expressions. Both suites passed and 792 additional chunk and lint comparisons matched. C now parses table-level named constraints, primary and unique keys, checks, foreign keys, and deferral clauses. Both suites passed and 360 additional chunk and lint comparisons matched. C now drives CREATE TABLE, CREATE VIEW, and CREATE INDEX body sequencing. Both suites passed and 360 additional chunk and lint comparisons matched. C now selects statement dispatch, parses PRAGMA headers, and consumes WITH RECURSIVE prefixes. Both suites passed and 360 additional chunk and lint comparisons matched. C now also drives the complete CTE list, including names, optional column lists, query delimiters, and separators. Both suites passed and 384 additional chunk and lint comparisons matched. C now also drives compound SELECT core sequencing and delayed ORDER BY and LIMIT failure ordering. Both suites passed and 640 additional chunk and lint comparisons matched. C now drives lexical script scanning and per-chunk statement sequencing, including semicolon skipping and recovery dispatch. Both suites passed and 1,500 additional chunk and lint comparisons matched. C now drives identifier and decorated name lists and SET assignment lists, including tuple delimiters and separators. Both suites passed and 306 additional chunk and lint comparisons matched. C now drives expression and sort lists, including separators, sort modifiers, and item commit order. Both suites passed and 300 additional chunk and lint comparisons matched. C now drives result-column and FROM-source lists, including alias sequencing, joins, and item commit order. Both suites passed and 252 additional chunk and lint comparisons matched. C now drives virtual-table USING names and module argument lists, and consumes qualified trigger targets and FOR EACH ROW. Both suites passed and 552 additional chunk and lint comparisons matched. C now also assembles type spelling and strips generated-column suffixes before projection. Both suites passed and 324 additional parser and formatter comparisons matched. C now selects primary expression forms, including unary, literals, variables, structured expressions, function calls, qualified references, and columns. Both suites passed and 450 additional chunk and lint comparisons matched. C now parses named window definition lists, explicit aliases on assignment targets, and basic name forms. Both suites passed and 600 additional chunk and lint comparisons matched. C now consumes ALTER TABLE headers and CHECK suffixes and selects the query branch after WITH. Both suites passed and 474 additional chunk and lint comparisons matched.
- [~] `sql_lsp_index.h` (78). Occurrence records, storage, and deduplication run in C. Token and occurrence lookup use the C lexer records directly. Targets now use shared C kinds and scalar fields, C-backed strings, and a C-allocated list. C interns target keys and owns function call records and their names. Both SQL suites passed and a strict C17 executable verified lookup boundaries and duplicate occurrences. Source range lookup now shares the C line index and byte-range type. Both suites passed and a standalone C17 caller verified empty lines, UTF-8 byte offsets, and independent line-index copies. Both suites also passed with the target and call changes, and a standalone C17 caller verified stable target IDs and cleanup after 1,024 call records.
- [x] `sql_lsp_names.cpp` (804) → generated C tables and a C-compatible header. A standalone C17 build matched all 216 function rows and 66 PRAGMA rows byte for byte against the former C++ tables. The shared Debug build used `-O0` and passed all 381 SQL LSP checks and 32 formatter checks.
- [~] `sql_lsp_server.cpp` (877). C splits document lines for the wire and lint paths, preserving CRLF handling and the final empty line. The adapter still owns the document strings and RPC handling. Both SQL suites and the shared document symbol and formatting wire comparison passed at `-O0`. C now selects request and notification actions and tracks shutdown, exit status, and the run flag. C also selects CLI modes, validates required operands, and extracts the database argument. The shared Debug batch passed all 381 SQL LSP checks and 32 formatter checks at `-O0`. All 17 CLI and stdio sessions matched the previous binary, covering every request route and shutdown behavior. Database path expansion and incoming file URI decoding now use C, including quoted paths, home expansion, and resolution relative to the document. C also checks cache stamps and handles retry state and SQLite schema errors. Both SQL suites passed at `-O0`, and 22 database CLI and stdio sessions matched the previous binary, including quoted and relative paths, cached reads, missing and invalid files, and a missing SQLite executable. The dedicated C server core now launches SQLite and captures schema output. C++ still decodes the JSON rows and owns the schema records. Both Debug suites passed and the 22 database comparisons matched again. The server now uses the shared C stdio loop, JSON-RPC receive path, and reply, error, and notification envelopes. Both Debug suites passed and all 39 CLI and wire comparison sessions matched. The C server core now builds initialize capabilities and decodes SQLite schema rows. The adapter projects those rows into existing schema objects. C also traverses workspace directories, applies file filters and limits, and passes eligible paths to the schema index adapter. The shared Debug build passed both SQL suites at `-O0`. All 39 CLI and wire sessions matched, and a workspace completion comparison confirmed the same results for nested, excluded, and oversized files. Hover, folds, locations, highlights, rename targets, and text edits now use C JSON payload builders. C also builds completion, document symbol, signature help, and diagnostic payloads. C++ still projects analysis results and owns the document and workspace stores. Both Debug suites passed at `-O0`. All 39 CLI and wire sessions, 30 document symbol and formatting responses, and the workspace completion comparison matched. Incoming RPC request fields now use C decoding, including document updates, cursor positions, reference options, and formatting defaults. Completion resolve copies the original C JSON value. The server now uses the shared C open-document store and projects lines once per feature invocation. The workspace and database schema object stores still use C++ ownership. At `-O0`, both SQL suites passed, along with 39 CLI and stdio sessions, 30 document symbol and formatting responses, and the workspace completion comparison. The C workspace store now owns URI keys and schema payload lifetimes, and visits files in URI order with decoded origin names. The schema payloads still use C++ records. C also owns the database cache keys, metadata, diagnostics, and schema payload lifetimes. C performs cache refresh and SQLite execution and invokes the C++ schema parser through a callback. Both Debug suites passed at `-O0`, all 39 CLI and stdio comparisons matched, and workspace completion matched byte for byte. The executable entry point, CLI mode dispatch, file input, exit status aggregation, and token listing now run in C. The C++ adapter still handles feature orchestration and projects lint, chunk, and description analysis. Both Debug suites and all 39 CLI and stdio comparisons passed. C now runs the request loop, open/change/save/close lifecycle, diagnostics notification, and reply and error handling. The adapter supplies schema indexing, diagnostics, and feature analysis callbacks. Both Debug suites and all CLI and wire comparisons passed. C now renders the chunk listing from projected parser records and writes description output. Both Debug suites passed, all 39 CLI and stdio sessions matched, and 24 targeted chunk, lint, and token comparisons matched. The C core now reads workspace files, constructs their source URIs, and writes lint diagnostics. The workspace scanner and CLI share a C stream reader. Session setup and teardown now run from the C entry point in `sql_lsp_server.c`, with the server core registered in `mep_c`. The remaining analysis adapters live in `sql_lsp_server_bridge.cpp` and keep the entry partially migrated. Both Debug suites, all 39 CLI and stdio sessions, 30 document symbol and formatting responses, and workspace completion matched at `-O0`. The SQLite JSON adapter now assembles schema SQL directly in C and passes it to the parser bridge. The shared Debug batch passed both SQL suites at `-O0`, matched all 22 database CLI and stdio sessions, and matched workspace completion. Both caches now store typed C schema arrays inline and free them directly during replacement and shutdown. The remaining bridge converts analysis results to and from those records. Both Debug SQL suites, all 39 CLI and stdio sessions, and workspace completion matched.
- [~] `sql_lsp_analysis.cpp` (1.7k). C provides system-table and table-function vocabulary, occurrence storage and lookup, and token lookup. Virtual-table schema extraction now scans module arguments and owns column records in C, including hidden FTS columns and external-content fallback. Other schema extraction and semantic resolution still use C++. Both SQL suites passed, a strict C17 executable verified the index helpers, and 210 virtual-table lint comparisons matched. Schema lookup now uses a C name map that preserves local, database, and workspace precedence. C also recognizes virtual-table shadow names and decides column visibility across ALTER operations. Both suites passed and 126 additional schema lint comparisons matched. C now locates database header paths and assembles schema SQL for parsing. The adapter projects the header result and uses the existing AST to build schema objects. C now selects ALTER TABLE column insertions, marks dropped or renamed columns, and identifies the source of inherited type and constraint metadata. Both SQL suites passed, and all 36 ALTER TABLE lint comparisons matched. C now indexes declared schema names by stable array index, selects unique columns across redeclarations, and extracts stored statement text from token spans. C also classifies complete and incomplete schema declarations, and selects result-column names and declaration tokens from aliases, column references, or source spans. Both Debug suites passed at `-O0`. All 36 schema declaration comparisons and 22 database CLI and stdio sessions matched, as did workspace completion. C selects view wildcard sources, matches qualifiers, and tracks whether the source column list is known. C now resolves qualified and unqualified columns within each scope, including merged join columns, duplicate targets, and implicit rowid. Both SQL suites, all 70 scope and view lint comparisons, the database sessions, and workspace completion matched. C now selects NATURAL join shared names and USING targets and decides when a USING column is missing. Merged join names now stay in C maps through resolver and wildcard lookup, with copy and cleanup handled by the shared schema name index. Both SQL suites passed at `-O0`, and all 81 join lint comparisons and 17 CLI and stdio sessions matched. C maps now store CTE names, result aliases, and named windows within each scope. C also tracks CTE declaration order separately so duplicate declarations retain their diagnostics. C also tracks CTE references, excludes recursive self-references from usage counts, formats CTE width errors, and checks VALUES and compound SELECT result widths. Both SQL suites passed at `-O0`, and all 36 CTE, alias, window, and width comparisons and 17 CLI and stdio sessions matched. C now checks function existence and arity, classifies aggregate and window calls, and renders function, aggregate, and NULL comparison diagnostics. C also walks argument expressions for forbidden aggregates through AST callbacks and reuses one diagnostic buffer. Both SQL suites passed at `-O0`, and all 60 function and expression lint comparisons and 17 CLI and stdio sessions matched. C now matches INSERT, UPDATE, and UPSERT write targets, decides when a target column is missing, counts insertable columns across schema history, and renders INSERT count errors. C also matches foreign-key columns and selects PRAGMA arguments that reference tables. Both Debug suites passed at `-O0`, and all 36 write-target and schema diagnostic comparisons and 17 CLI and stdio sessions matched. C now checks duplicate CREATE TABLE column names, matches trigger and ALTER column references, classifies DROP object labels, and renders view-width diagnostics. C also drives top-level statement traversal, skips broken statements, and decides when to report an unknown table. Both SQL suites passed at `-O0`. All 45 DDL and table resolver comparisons and 39 CLI and stdio sessions matched.
- [~] `sql_lsp_features.cpp` (1.2k). C scans incomplete completion scopes, collecting source and alias tokens, CTE names and columns, statement ranges, and name-token classification. C++ projects the names and renders completion items. Both SQL suites passed and 22 completion requests matched the previous server byte for byte. C now finds active calls, counts arguments, splits vocabulary signatures into parameter spans, and selects the active signature. Both SQL suites passed and 24 signature-help requests matched byte for byte. C now discovers statement, nested delimiter, trigger body, and comment folds using lexical records and the shared line index. Both suites passed and 32 folding requests matched byte for byte. C now selects and orders reference and rename occurrences, fills missing declarations, and quotes SQL identifiers for edits. Both suites passed and 28 reference and rename requests matched byte for byte. C now renders type and function hover text, including type spelling, SQLite affinity, and INTEGER PRIMARY KEY rowid notes. Both suites passed and 46 hover requests matched byte for byte. C now computes the single formatting edit, including common-line trimming and end-of-document handling. C also renders document symbol labels and details and selects their kinds and selection tokens. The shared Debug batch passed all 381 SQL LSP checks and 32 formatter checks at `-O0`. All 30 document symbol and formatting wire responses matched the previous executable byte for byte, including CRLF and a formatting error. C now renders lint diagnostics and selects which severities fail a lint invocation. Both Debug suites and the targeted CLI comparisons passed. C now sorts and deduplicates diagnostics and selects the token to highlight for incomplete input. The shared Debug batch passed both SQL suites at `-O0` and matched all 70 scope and view lint comparisons.
- [x] `sql_lsp_vocab.cpp` (532) → C keyword documentation, aliases, lookup, arity checks, prose wrapping, and description rendering. C++ projects schema records. Keyword classification calls the shared C scanner directly. The shared `-O0` build passed all 381 SQL LSP checks and 32 formatter checks. All 1,427 CLI description comparisons matched the prior binary, including descriptions from a SQLite schema.

### `swift` (5.9k lines)

- [x] `swift_format.{c,h}` + `swift_format_test.c` (1.3k) -- lexer and formatter in C (`mep_c`); a C++ shim (`swiftfmt::`) stays for swift_lsp.cpp and mep-swift-lsp until they convert. `mep.format_swift` moved to lua_bind_format.c. Differential vs the HEAD C++ (renamed): 459 corpus files (2 repo + 457 system .swift), mutants and 3,000 generated inputs, 5 indent settings each plus full token streams (kind, offset, view, line/col): 75k cases under ASan+UBSan, 294k each under clang -O2 and gcc -O2, 185k more under ASan, 0 mismatches; a planted gap bug was caught (56 mismatches). Lua binding old vs new in one Lua state: 3,016 probes (widths/specs of wrong types and out of range, metatable spec, missing/garbage args via pcall, corpus) identical. C test: 114 checks; its `--format`/`--check` CLI output matched the C++ test on 200 files. Strict C17 clean with gcc and clang.
- [ ] `swift_lsp.{cpp,h}` + `swift_lsp_test.cpp` (3.8k)
- [ ] `swift_lsp_server.cpp` (754)

### `tcl` (8.2k lines)

- [x] `tcl_format_internal.h` (85) → C node, parser state, and arena records with a C++ parser shim. C owns every node and its text, children, and literal-block lines. C also looks up literal contents and compares syntax trees. The header compiled standalone as strict C17, a C-only caller verified tree behavior and cleanup after 4,096 additional nodes, and both Tcl suites passed at `-O0`.
- [x] `tcl_lsp_vocab.{cpp,h}` (442) → C table and C-compatible header. The generator and build use `tcl_lsp_vocab.c`. A standalone C17 caller matched all 366 rows byte for byte against the former C++ table. At `-O0`, all 97 Tcl LSP checks and 154 formatter checks passed.
- [x] `tcl_parse.{cpp,h}` (1.8k) → C scanner and grammar in `tcl_parse_scan.c`, with a C++ compatibility adapter for existing callers. C parses commands, scripts, expressions, substitutions, numbers, and lists, and owns token collection, literal decoding, and diagnostic construction. The shared Debug build passed all 97 Tcl LSP checks and 154 formatter checks at `-O0`. Results matched the previous implementation on 10,000 script and expression inputs and 1,500 list and escape inputs, including arbitrary bytes and malformed inputs.
- [x] `tcl_format.{cpp,h}` + `tcl_format_test.cpp` (726) → C entry point, driver, and printer in `mep_c`, with the existing C++ call preserved as an inline wrapper. The grammar is covered by its own checklist item. The unchanged Tcl suites passed all 251 checks at `-O0` and 113 driver and 231 printer comparisons matched. A strict C17 caller exercised default options, newline normalization, UTF-8 refusal, and result cleanup through the public C API.
- [x] `tcl_format_parse.cpp` (1.4k) → C lexer, expression, word, list, script, and builtin argument grammar in `mep_c`. C owns parser state, diagnostics, and argument rewriting, including eval, expr, proc, apply, and dict filter. The C++ grammar bridge was removed. All 251 Tcl checks passed at `-O0`, all 115 final source and builtin comparisons matched, and the strict C17 public formatter caller linked and ran without C++.
- [x] `tcl_lsp.{cpp,h}` + `tcl_lsp_test.cpp` (3.1k) → C analysis, document snapshots, and workspace loading in `mep_c`. The C++ shim projects results and preserves legacy ordering for ties and builtin completions. The unchanged tests passed, and a strict C17 client created and freed a snapshot and generated a parse report without linking C++. C maps byte offsets to positions and ranges, selects the innermost scope, extracts and deduplicates fold ranges, and computes formatter edits through the C formatter. The adapter preserves the existing fold order for equal start lines. C also handles namespace-qualified name candidates, rename name checks, command-start detection, variable and constructor spellings, usage parameter groups, arity rules, Tcl 9 subcommand exceptions, and file URI decoding. C scans completion contexts, collects and labels all completion candidates, filters and deduplicates labels, collects fallback source words, and selects the active signature argument. C owns the namespace registry, procedure and detached scopes, region ranges, and scope variable tables, ordered enumeration, read/write sites, parameters, and namespace and instance links. The same records serve lint, completion, hover, and reference lookup. All 2,384 nested-scope and 1,959 variable protocol inputs matched the prior server. C owns command and outline symbol records, selects the innermost hover and signature commands, and resolves object-class assignments at the cursor. C indexes procedure definitions and call sites, resolves namespace precedence, and supplies the call spans used by references and rename. C selects missing-dollar argument positions, checks prior definitions and unused-variable mentions, filters deferred arity checks, and renders their diagnostics. C discovers Tcl workspace files, scans literal source and auto_path references, and manages the modification-time cache. C owns cached procedure and class records and resolves cross-file names, inheritance, constructor fallback, and method deduplication. Live workspace lookups matched before and after a cached file changed, and all 33 focused cross-file documentation comparisons matched. C owns local procedure and class metadata, including parameters, source ranges, superclasses, and documentation. The workspace loader projects those C records into its cache. C handles indexed builtin lookup, ensemble prefix resolution, and manual text rendering. C resolves hover targets and builds builtin, procedure, variable, class, and method-fallback hover text. C resolves signature targets across local procedures, builtins, and workspace files and constructs signature labels, parameters, and active-argument results. C drives command lint dispatch and the final unused-variable pass. C assembles definition and reference sites and rename ranges, retaining namespace prefixes in edits. The adapter retains legacy builtin completion and variable-reference ordering. All 1,336 vocabulary documentation lookups matched. C owns diagnostic records, syntax-error span clamping and deduplication, deferred arity records and suppression sets, and CLI diagnostic rendering. The adapter keeps the existing diagnostic sort. C traverses command words and nested substitutions, decodes literals, computes quoted and braced content spans, and recognizes single substitutions. C drives recursive script and expression traversal, records substitutions and folds, and emits parse reports with the existing depth limit and escaping. C applies command actions, variable updates, namespace and detached scope transitions, and substitution fallback. C applies procedure and class declaration actions and builds the procedure index after traversal. A standalone C17 caller exercised analysis and procedure resolution without a C++ callback. C plans argument traversal for if, while, for, foreach, lmap, try, dict, switch, tcltest, and commands that define, use, or link variables. C also routes namespace, eval, time, uplevel, after, catch, and expr arguments, including detached scripts and ensemble extensions. All 72 focused routing comparisons matched. The switch list scanner selects executable body spans and recognizes fallthrough markers. C extracts parameter declarations and default labels, class superclasses and instance variables, qualified names, and adjacent documentation comments. C dispatches proc, method, class, constructor, destructor, TclOO definition, and apply lambda forms. All 42 declaration dispatch comparisons and 72 declaration extraction comparisons matched the prior server. All 162 focused switch and variable-command comparisons matched the prior server. All 352 focused control-flow comparisons, 304 parse reports, and 90 focused traversal comparisons matched the prior server. All 72 focused lint procedures and 508 additional lint inputs matched the previous server. The shared Debug batch passed all 251 Tcl checks at `-O0` and matched the previous server on 621 protocol inputs and 17 CLI cases.
- [x] `tcl_lsp_server.cpp` (723) → C stdio server, response serializers, and CLI. C owns JSON-RPC decoding, document lifecycle, request parameters, capabilities, diagnostics notifications, response shapes, line splitting, workspace and environment search-path selection, and CLI file handling and documentation rendering. The C++ wire adapter projects the existing Tcl analysis and formatter APIs. The Debug build passed all 251 Tcl checks at `-O0` and matched the previous server on 621 protocol inputs and 17 CLI cases.

### `vb` (5.4k lines)

- [x] `vb_format.{cpp,h}` + `vb_format_test.cpp` (1.7k). The lexer, keyword lookup, layout rules, and complete formatting driver run in C in `mep_c`. The existing C++ adapter preserves the calling API. At `-O0`, the formatter and LSP suites passed and all 12,000 formatter outputs matched the baseline. The test driver now calls the C API directly and passes as a C executable in the VB batch.
- [x] `vb_lsp.{cpp,h}` + `vb_lsp_test.cpp` (2.9k). The native C engine owns documents, indexing, declarations, expression resolution, documentation, all queries, formatting edits, and run-project generation. The C test driver passed 86 checks at `-O0`, including fixture and prefix robustness tests, and links only to libc on native Linux. The formatter suite passed in the same batch.
- [x] `vb_lsp_server.cpp` (759). The server and CLI are C and use shared framing and JSON-RPC. The Debug executable links only to libc on Linux. Both VB suites passed at `-O0`. The baseline comparison matched 26 LSP messages, premature exit, and 15 CLI cases including generated project contents. The former C++ analysis adapter had no remaining callers and was removed.

### `zig` (31.8k lines)

- [x] `zig_ast.{cpp,h}` (2.7k). The C17 AST query layer owns token and node bounds, source spans, diagnostic rendering, full record decoding, modifiers, captures, and parameter iteration. The C++ adapter projects results for the existing parser, formatter, and checker. Both Zig suites passed at `-O0`, and a strict C17 client exercised the native AST directly with libc as its only dynamic dependency.
- [x] `zig_lsp_vocab.h` (45) -- C17 types and lookup declarations with a
  C++ shim for the existing Zig checker. Standalone C and C++ header checks passed.
- [x] `zig_check.{cpp,h}` (2.5k). Primitive classification and string-token escape decoding moved into C. C also owns diagnostic messages and notes, diagnostic-code selection, result scopes, bindings, and identifier references. The checker projects the C result into its existing C++ shape. Both Zig suites passed at `-O0`, and the standalone checker emitted byte-identical diagnostic output for the existing 256-call builtin fixture. Internal scope frames, local names, and namespace declaration lookup now use C arrays, strings, and maps. The namespace record preserves the latest declaration node and first binding. Duplicate container members, tests, decltests, and error-set fields now use C name tracking in first-seen order. Both Zig suites passed at `-O0`. A standalone probe matched the baseline byte for byte across 781 diagnostic, note, scope, binding, and reference records. C now selects builtin handling, checks arity and placement, validates import paths, and classifies comptime expressions. Default result-location fields are explicitly initialized. Both Zig suites passed at `-O0`, and the expanded comparison matched all 809 records. Scope walking for unused declarations, pointless discards, never-mutated locals, shadowing, and duplicate labels now runs in C. C also validates integer primitive widths and leading zeros, and resolves ordinary identifiers and named tests through the scope chain. Reference side effects, ambiguity, mutable capture, and expired local address checks run in C. Both Zig suites passed at `-O0`; all 858 expanded checker records matched the baseline. Break and continue target lookup, defer and namespace boundaries, label use, and branch operand rules moved to C. No-return and assignment-target classification now read the shared C AST view. Both Zig suites passed at `-O0`, and all 906 expanded comparison records matched the baseline. Statement sequence traversal, grouped-statement unwrapping, and unreachable-code tracking now run in C. The existing statement callbacks remain in C++ and return a failure status at the C boundary. C also reads the operand lists and result locations for common unary, binary, access, slice, and type expressions. Both Zig suites passed at `-O0`, and all 946 expanded comparison records matched the baseline. C now derives checker diagnostic positions and result-scope spans directly from the shared AST. Quoted identifier equality and test and library name validation run in C. Switch-prong validation, duplicate and invalid prong diagnostics, and reference-payload detection now run in C. Both Zig suites passed at `-O0`, and all 988 comparison records matched the baseline. C now decodes and validates global variable, function type, and function declaration modifiers and orders declaration operand checks. Function parameter iteration and classification use the C AST records, including anytype, varargs, unnamed parameters, and discarded names. Both Zig suites passed at `-O0`, and all 1,022 comparison records matched the baseline. C now validates struct, tuple, union, and enum fields using native AST records. Field checks preserve the order of type, alignment, initializer, and modifier diagnostics. C also classifies container kinds and members, and the checker reads container records directly from the C AST. Both Zig suites passed at `-O0`, and all 1,073 comparison records matched the baseline. C now decodes captures across conditionals, loops, and switch prongs, and classifies for-range inputs and reference restrictions from native AST records. If, while, and switch visitors use native AST records, and C recognizes switches over the captured error. Both Zig suites passed at `-O0`, and all 1,118 comparison records matched the baseline. All checker AST reads now use a borrowed C view, including blocks, calls, initializers, assembly, variable declarations, and destructuring. Both Zig suites passed at `-O0`, and all 1,161 comparison records matched the baseline. Local-variable and destructuring target classification, modifier restrictions, and comptime diagnostics now use C rules. The checker exposes native input and result records through a C-callable entry point, which the Zig suite now exercises directly. The traversal still builds as C++. Both Zig suites passed at `-O0`, and all 1,189 comparison records matched the baseline. Namespace member indexing, binding registration, primitive and outer-scope shadowing, duplicate reporting, and duplicate error-set checking now run in C. The Zig suites and all 1,189 comparison records passed again. The recursive checker now returns explicit success or scope-failure status in place of exceptions, retaining the container-member recovery boundaries. Both Zig suites passed at `-O0`, and all 1,215 comparison records matched, including nested hard-error suppression and sibling recovery. Traversal now uses C AST fields and slices directly, with explicit function-scope restoration. Both Zig suites passed at `-O0`, and all 1,215 checker output records matched the baseline. Statement and scope visitors use named callbacks. Identifier and diagnostic text uses C string views and arena storage, and notes use C records. Both Zig suites passed at `-O0`, and the 1,215-record comparison matched again. The complete recursive checker now builds as C17 in `mep_c`. The C++ header retains the result adapter. Both Zig suites passed at `-O0` and all 1,215 checker records matched the baseline. The Zig server and LSP test now link as C, and the server has no C++ runtime dependency.
- [x] `zig_format.{cpp,h}` + `zig_format_test.cpp` (3.6k). The formatter driver, AST renderer, layout probes, token and comment verification, and standalone regression driver run in C17. The editor uses a thin C++ result adapter. Both Zig suites passed at `-O0`, the 26 formatter checks ran in the C executable, and five driver cases and seven server formatting requests matched their respective baselines.
- [x] `zig_lsp_vocab_data.c` (18.6k) -- the generator emits C and the
  tables and exact bytewise lookup build in `mep_c`. All 18,414 vocabulary
  rows and 128 builtin rows and lookups matched on native with ASan and
  UBSan and on WebAssembly. The checker emitted the same 229 diagnostics
  across 256 builtin calls. The editor started the Zig server, the Zig LSP
  suite passed on native and WebAssembly, and `just test` and
  `just build-web` passed.
- [x] `zig_parse.cpp` (2.7k). Token collection, Zig and ZON grammar, diagnostics, recovery, and AST construction run in C17 in `mep_c`. The C++ entry point owns the existing C++ AST representation and copies the C result into it. Both Zig formatter and LSP suites passed together at `-O0`.
- [x] `zig_tokenizer.cpp` (743). The tokenizer state machine and token tables are C17 in `mep_c`. C++ callers use compatibility wrappers. The Zig formatting and LSP suites passed together at `-O0`.
- [x] `zig_lsp.{cpp,h}` + `zig_lsp_test.cpp` (361) → C document storage, completion, diagnostic text helpers, and formatting edit preparation. The unused C++ analysis API was retired and the C test drives the same analysis as the server. Both Zig suites passed at `-O0`. Lint CLI behavior matched the baseline. The formatter call still uses its C++ adapter.
- [x] `zig_lsp_server.cpp` (550) → C17 server and CLI. C owns stdio, JSON-RPC, document storage, dispatch, completion and formatting responses. The formatter and lint analysis are called through C entry points. Both Zig suites passed at `-O0`, and full protocol and CLI transcripts matched the previous binary.

### `language_ui` (16.2k lines)

- [x] `language_ui_apl.h` (454) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_cobol.h` (479) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_cpp.h` (251) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_csharp.h` (1.9k) → The C builtin Lua catalog assembles the Lua chunk and both embedded REPL files. The native editor built at `-O0`, and all 97,224 assembled bytes matched the former wrapper.
- [x] `language_ui_document.h` (242) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_fortran.h` (1.6k) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_go.h` (606) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_guile.h` (593) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_java.h` (1.3k) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_javascript.h` (1.2k) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_julia.h` (541) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_lua.h` (699) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_ocaml.h` (568) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_octave.h` (744) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_perl.h` (555) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_php.h` (515) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_ruby.h` (655) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_rust.h` (596) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_sql.h` (1.1k) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_swift.h` (537) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_tcl.h` (653) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.
- [x] `language_ui_vb.h` (534) → The C builtin Lua catalog exports the unchanged embedded chunk. The native editor built at `-O0`, and the C exports matched all 21 source chunks byte for byte.

### `treesitter` (10.3k lines)

- [x] `treesitter_queries.h` (3.8k) → `treesitter_queries.c` and its C API. The native runtime looks up grammar names and embedded highlight queries in C. All 44 aliases matched the query files byte for byte under ASan and UBSan. The live editor loaded the CSS grammar and returned eight highlight captures.
- [x] `treesitter_structure_queries.h` (26) → `treesitter_structure_queries.c` and its C API for compiled-in outline lookup. All 121 aliases matched the query files byte for byte under ASan and UBSan. A 170-case comparison of highlighting and outline output matched on native and WebAssembly, and the live editor found the C function `main`. The full native `just test` and `just build-web` gates passed.
- [x] `treesitter.{cpp,h}` + `treesitter_test.cpp` (6.5k). The compiled-in highlight and fold catalogs, Markdown inline query selection, and TypeScript and TSX query layering now run in `treesitter_queries.c`. A 172-case comparison matched highlighting, row highlighting, folds, and outlines on native and WebAssembly, and the live editor returned TSX captures and folds. The full native `just test` and `just build-web` gates passed. A standalone C caller passed 2,400 threaded query-byte comparisons under ASan and UBSan. Fold and outline query cursor execution, row normalization, outline deduplication, and nesting now run in `treesitter_extract.c`. A standalone C caller passed 10,000 cases under ASan and UBSan. Native and WebAssembly matched the previous implementation on 772 cases, and the live editor returned C outline entries and TSX folds. The full native `just test` and `just build-web` gates passed. Parsing, highlight query execution, predicate evaluation, caches, and the test driver still use C++. Incremental edit region and byte-to-point calculations now run in C for both parse and row caches. The full Tree-sitter suite passed at `-O0`. Query predicate evaluation and capture extraction now run in C for highlighting and outlines. Regex predicates still use the existing ECMAScript regex cache through a callback. The full Tree-sitter suite passed at `-O0`. The per-key parse registry, cached source and tree ownership, parsing, and reparse budget now run in C. The existing caller lock still synchronizes registry access. The full Tree-sitter suite passed at `-O0`. The compiled query cache now runs in C with the same language and query-address identity and cached failure behavior. The full Tree-sitter suite passed at `-O0`. Incremental highlighting now computes and merges affected rows in C, including Markdown paragraph expansion and previous-row mapping. The full Tree-sitter suite passed at `-O0`. Markdown inline query traversal, included-range parsing, and capture collection now run in C. The full Tree-sitter suite passed at `-O0`. C now owns the row-cache registry, in-use key tracking, and buffer eviction order. The adapter retains the row payload and its destruction. The Tree-sitter suite passed at `-O0`. The row source and filetype snapshots, copied tree ownership, cache match decisions, and incremental edit application moved into C. Dynamic grammar path lookup, native module resolution, and success and miss caching now run in C. The shared Tree-sitter suite passed at `-O0`, and a Linux loader probe resolved a fixture through the explicit parser path. Mepml code-block traversal and body row extraction now run in C. C also drives the incremental row update, including when to rebuild, which rows carry over, and which ranges to replace. The adapter still owns the row vectors used by editor consumers. The shared Tree-sitter suite passed at `-O0`, including tagged and untagged mepml code-block range checks. The background highlighter now uses a C scheduler for pending-job ownership, busy-key matching, per-key cost, and result generation. The worker converts the job to existing C++ highlight inputs at the call boundary. Worker startup, waiting, dispatch, and shutdown now use the C thread, mutex, and condition APIs. If native thread startup fails, the caller highlights synchronously. The shared Tree-sitter suite passed at `-O0`, and a C worker probe verified pending-job replacement, busy-key ownership, generation, and clean shutdown. C now owns the background result registry, source text, line count, and notification flag. It retains the eight most recently published results. The adapter still provides shared ownership for editor row vectors. The shared cache lock, worker thread identity, and highlight timing use the C base APIs. The shared Tree-sitter suite passed at `-O0`, and a C probe verified result eviction, text transfer, notification consumption, and cleanup. Grammar availability, whole-text highlighting, and row highlighting now share the C resolver for built-in and dynamic grammars, compiled queries, and Markdown inline layering. C also drives block and inline capture collection, predicate dispatch, and capture ordering for both highlighting paths. The shared Tree-sitter suite passed at `-O0`. The shared incremental parse registry and the fold, outline, and mepml code-block entry-point logic now run in C. Cache cleanup is registered before the background worker is constructed so worker shutdown joins first. Regex predicates and compiled-pattern caching now run in C using the shared regex engine in byte mode. A differential probe agreed with the former ECMAScript matcher for 130 query patterns across 2,514 inputs. The shared Tree-sitter suite passed at `-O0` with the parse registry and extraction changes. Whole-text highlighting and grammar availability now have C entry points. The Lua capture binding consumes C spans directly. Incremental row span storage, row reuse, and replacement now run in C. The synchronous Lua decoration binding reads native rows directly. The C++ compatibility projection rebuilds on a changed generation for remaining callers. The Tree-sitter suite passed and the Lua binding compiled at `-O0`. The shared row-cache registry, generation lookup, busy protection, eviction, and cleanup now run in C. The C++ adapter attaches a compatibility projection only for callers that need it. Background job processing, answer selection, refcounted row snapshots, and wakeups now run in C, with the Lua buffer binding consuming native answers. The Tree-sitter suite passed and the Lua binding compiled at `-O0`. The mepml decoration path now reads native document and fenced-code rows directly, resolving capture strings only on a cache miss. The syntax benchmark and incremental comparison tests now use the native row API. The C++ row projection was removed. The full Tree-sitter suite passed and the Lua binding and syntax benchmark compiled at `-O0`. The editor and Lua fold, outline, and code-block callers and the syntax benchmark use C result arrays. The C++ Tree-sitter adapter is now built only for the Tree-sitter tests. The suite passed and the changed editor, Lua, fold-test, and benchmark objects compiled at `-O0`. The remaining fixtures and test driver now build as C, preserving all 57 test cases and 1,148 capture expectations. The C++ implementation and test source were removed. The public header compiled as strict C17, the full C Tree-sitter suite passed at `-O0`, and the Linux test binary links only libdl and libc.

## Stage 6. Numerics, CAD and FEM

102 units, 74.4k lines.


### `num` (3.0k lines)

- [x] `num_sparse.{cpp,h}` + `num_sparse_test.cpp` (3.0k, used by 5) -- 88,850 checks vs HEAD incl. orderings, factor/solve, spill/reload, Krylov solvers (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std

### `cad` (41.0k lines)

- [x] `cad_dual.h` (133) -- 5.2M checks (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std
- [x] `cad_fem_methods.{cpp,h}` (406) -- table + byte-identical md/org docs (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std
- [x] `cad_math.{cpp,h}` + `cad_math_test.cpp` (2.6k, used by 19) -- 9.6M checks incl. tied SVD, LM with resizing callbacks, quadrature to order 139 (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std
- [x] `cad_predicates.{cpp,h}` + `cad_predicates_test.cpp` (1.3k) -- 4.0M checks, 69k exactly-degenerate Orient3D queries (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via base/sort.c sort_like_std
  - Perf (2026-12-10): the exact paths allocated nothing per operation in C++ terms but one CadExpansion + buffer each in the first C port (7.9G xcalloc + 3.4G xrealloc on one degenerate fem.mesh, 366s vs HEAD's 250s). Now raw-array arithmetic (sum with a negate flag instead of a negated copy, in-place distillation, ping-pong product buffers) over a per-call bump arena with a stack first block; same operations in the same order, so bit-identical components (fuzzed against the previous C: 500k cases incl. a tiny-arena build, 0 mismatches). That fem.mesh, alone, gcc -O2: 112s (HEAD 253s); the whole tetrahedralisation of its 26.8k nodes 86s.
- [x] `cad_fem_docs_main.cpp` (59) -- cad_fem_docs_main.c (base/fs + the C method table). Outputs vs HEAD's binary identical in scratch roots (plain, no root argument, missing files, reversed/missing markers, empty file); planted bug caught. HEAD threw an uncaught std::ios_failure (abort) when a target was a directory -- C reads it as empty and reports the missing block
- [x] `cad_nurbs.{cpp,h}` + `cad_nurbs_test.cpp` (2.3k) -- 6.48M checks vs HEAD, 0 mismatches; HEAD RemoveKnot over-count out-of-bounds write capped at the knot multiplicity. Later (found through a mutated IGES file): an interior NaN knot hung HEAD in two multiplicity scans (NaN equals nothing, so the run never advanced) -- cad_nurbs_validate_knots now refuses it ("knot N is not a number") and cad_nurbs_interior_knots steps over it; harness HEAD copies patched the same way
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
- [x] `cad_sketch.{cpp,h}` + `cad_sketch_test.cpp` (2.2k, used by 7) -- shared-struct pattern (sheet_doc.h): CadSketchPoint/Entity/Constraint *are* the C++ SketchPoint/Entity/Constraint, fields spelled per language by CAD_SKETCH_FIELD (C++: value-semantic `cad_cxx::PodVecField<T>` over CadInts/CadDoubles/CadBools, written to move to base/cxx_fields.h; HEAD's enum classes; HEAD defaults via CAD_SKETCH_INIT), so the editor/agent RPC/cad_doc keep editing entities in place and std::vector<bool> scalar_fixed became a bool array; Sketch keeps its tables in a CadSketch (Points()/Entities()/Constraints() are const vector-shaped views; cad_constraint.cpp binds them with `const auto &`), only SketchPlane stays C++ (its face is the C++ EntityName) and is converted for WorldCurve/attach/reattach. Differential vs HEAD 187M checks over 6.3k random sketches x up to 65 ops (every Add*, constraints, removals incl. the origin, in-place edits of kinds/points/scalars/knots/scalar_fixed, copies/moves/Restore with colliding ids), Curve/WorldCurve/CentrePoint/Radius, 551k extracted profiles (polygons, slots, washers), planes from random normals and attached to/reattached on primitive faces, names (0 mismatches, ASan/UBSan + -O2 gcc/clang). HEAD bugs: AddLine's two AddPoint calls were unsequenced function arguments (gcc numbered end before start; clang, the tree's compiler, start first) -- C fixes clang's order, harness copy patched for gcc; Radius read points[0..1] of an arc unchecked (UB with fewer than 2 points) -- C returns false there, harness skips it
- [x] `cad_step_parse.cpp` (531) -- cad_step_parse.c; differential vs HEAD 625M checks over the parser test file, block.step, HEAD-written STEP of random primitives, random physical files (every value kind, complex instances, NaN/inf/subnormal reals, quotes) and 6 mutated copies of each (0 mismatches, ASan/UBSan + -O2 gcc/clang); writes byte-identical. No STEP/IGES/DXF files exist on this system (find / -xdev). HEAD bug noted for cad_step_write: FILE_NAME writes author/organisation unescaped, so an author with a quote gives an unparseable file
- [x] `cad_step_write.cpp` (525) -- cad_step_write.c behind `cad_write_step_shapes` (C options as StrViews; the shim's WriteStepShapes runs it on one ModelCView); differential vs HEAD 210k writes, 525 MB of STEP compared byte for byte (primitives, holed boxes, faces moved onto every surface family incl. rational NURBS/extrusion/revolution/ruled/offset, edges onto random curves, flipped edges/coedges/faces, void-shell bodies, body names, random options; empty/unknown/shell-less body lists) (0 mismatches, ASan/UBSan + -O2 gcc/clang). KNOWN PRE-EXISTING BUG, kept byte for byte: FILE_DESCRIPTION/FILE_NAME/FILE_SCHEMA strings, the product name and body names are quoted unescaped, so an apostrophe (author "O'Brien") gives an unparseable file. A null curve/surface (HEAD dereferenced it) now fails with the "could not be written" error; a body name holding a NUL byte is cut there (ModelCView names are C strings)
- [x] `cad_tessellate.{cpp,h}` (903, used by 6) -- C CadTessellationMesh/cad_tessellate_face/body/model on a CadModel (edge samples in an IntMap, IsClosed welds through a StrMap of the quantised coordinates); the C++ mesh keeps its vectors, the shim tessellates a ModelCView into a fresh C mesh and appends it with indices offset; SignedVolume/IsClosed run on a borrowed view. Differential vs HEAD 45.8M checks over 2,130 random models (primitives, holed box tops, with and without p-curves, edges reversed or moved a turn off their domain, flipped coedges/faces, dropped p-curves, bogus loop ids) tessellated 8.5k times by face/body/model under random options into non-empty meshes, plus IsClosed/SignedVolume of damaged meshes (0 mismatches, ASan/UBSan + -O2 gcc/clang); the three CAD live tests pass. HEAD UB made defined (found by cad_fem_api's harness): five (int)ceil sites (sample counts, the face grid, the triangle-budget root) take x86's INT_MIN for NaN/out-of-range values, which the clamps pin
- [x] `cad_validate.{cpp,h}` (594, used by 6) -- C CadValidationReport/CadValidationOptions, cad_validate/cad_validate_body on one ModelCView; the C++ report keeps HEAD's vectors (OfCategory hands out pointers into them), Summary formats in C; std::map edge order via sorted signed ids; differential vs HEAD 34.5k validations of 11.5k models, 331k diagnostics (the step-writer models plus every dangling reference, emptied/duplicated loops, flipped is_outer, with and without p-curves, random options) reaching all 17 categories, reports compared field by field incl. Summary (0 mismatches, ASan/UBSan + -O2 gcc/clang)
- [x] `cad_boolean.{cpp,h}` + `cad_boolean_test.cpp` (1.6k) -- C on CadModels (intersection branches/p-curves in a curve pool, breaks keyed by curve pointer in an IntMap, stitch maps keyed by quantised-coordinate bytes in StrMaps, std::sort via sort_like_std); CopyBodyInto builds through Model::BuildInC, BooleanOperation through the new Model::EditInC (an owned copy of `out` whose geometry tables borrow the views, written back afterwards, since BuildAllPCurves runs over all of `out`); the report goes in and out (HEAD adds to its counters and keeps a stale error on success). Differential vs HEAD ~15M checks over 8.8k random cases (boxes/cylinders/tori/spheres crossing, drilled, nested, disjoint, coincident; one or two input models; union/intersection/difference with random options; filled outputs, reused reports, chained results, CopyBodyInto with every flag and bogus ids) compared entity by entity (0 mismatches, ASan/UBSan + -O2 gcc/clang; planted bug caught). HEAD UB: CopyBody's two copy_vertex calls were unsequenced AddEdge arguments -- C takes clang's order (start first), harness copy patched for gcc. Difference: one curve object added at two indices now keys as two curves in the split harmonisation (C views are per index)
- [x] `cad_constraint.{cpp,h}` (1.2k) -- C on the CadSketch every Sketch holds (CadSketchParameters, CadSketchDiagnosis with free directions as a CadMatN; LM through cad_levenberg_marquardt); SketchParameters/SketchDiagnosis stay C++ in the shim (Owner is the C struct). Differential vs HEAD ~90M checks over 64k random sketches (structured polygons with every constraint kind + random junk ops) x Solve/Diagnose/Drag/UpdateReferenceDimensions/Evaluate/ResidualCount/parameter queries under random options (0 mismatches, ASan/UBSan + -O2 gcc/clang; planted bug caught). HEAD UB: PointOnObject on an ellipse read points[0] unchecked -- C refuses an ellipse with no points
- [x] `cad_drawing.{cpp,h}` (429) -- C view on one ModelCView; std::map silhouette order via a stable sort of (welded a, b, triangle). Kept byte for byte: HEAD's default Interval is [0,0], so the view extent and every projected triangle box include the origin; SVG lines go through a 256-byte snprintf buffer (cut there). Differential vs HEAD 5.9M checks over 18k views (primitives, several bodies, drilled boolean blocks; random directions incl. zero and up parallel; pieces, bias, silhouettes, tessellation options; empty/unknown body lists) compared field by field and as SVG, plus 3k hand-made views with NaN/huge values (0 mismatches, ASan/UBSan + -O2 gcc/clang; planted bugs caught). A missing edge id (HEAD dereferenced null) is skipped
- [x] `cad_exchange.h` + `cad_exchange_test.cpp` (597, used by 5) -- with the three units below: C writers over a CadModel (the shim reads a ModelCView), cad_read_stl into a CadTessellationMesh, DXF on the CadSketch every Sketch holds, IGES on an owned model copy (Model::EditInC: p-curves are built over all of it). Differential vs HEAD ~220M checks (0 mismatches, ASan/UBSan + -O2 gcc/clang; four planted bugs caught): ~3k random models (primitives, drilled boolean blocks, several bodies, empty/unknown/duplicate body lists, names long/NUL/quoted, tessellation options) written as STL ascii/binary, OBJ and glTF and compared byte for byte (~10k writes, over 500 MB); ReadStl of every output and of mutated copies (hostile number tokens, truncation, counts); DXF of random sketches (every kind, cw arcs, dangling points, short point/scalar lists via Restore) byte for byte and read back, plus mutated and random DXF; IGES generated from the models (every curve/surface mapping, continuation lines, D exponents, labels) and mutated incl. hostile counts/pointers, read into empty and pre-filled models; every real STL/OBJ/glTF/GLB file on the system (2,336, find / -xdev; no DXF/IGES exist) through all three readers, as-is and mutated
- [x] `cad_modify.{cpp,h}` + `cad_modify_test.cpp` (1.2k) -- C on CadModels; the shim runs each operation into a fresh Model (EditInC, so a p-curve failure still hands back what was built) that replaces `out` only when the C emptied its output (HEAD leaves `out` alone on OffsetBody/DraftFaces early refusals). Differential vs HEAD 13.1M checks over 13k operations (Rebuild with plane/curved/null/unknown replacements, Offset, Draft, Shell open/sealed) on boxes, boolean-built polyhedra, cylinders/spheres and damaged models (flips, dropped/bogus faces, dangling coedges/edges/vertices, two-shell bodies), into empty and pre-filled outputs (0 mismatches, ASan/UBSan + -O2 gcc/clang; planted bug caught). HEAD UB: ShellBody's copy_edge passed two copy_vertex calls as unsequenced AddEdge arguments -- C takes clang's order (start first), harness copy patched for gcc; null dereferences on dangling ids (an edge of the shell in Rebuild's emit loop, loops/coedges/edges/vertices/curves in ShellBody's copies) -- C skips them or copies CAD_NO_ENTITY / a null curve, harness copy patched the same way. Fixed 2026-12-10: copy_edge/copy_surface (and 11 similar sites in cad_boolean/cad_pattern/cad_feature) passed an uninitialised local to cad_curve3_copy/cad_surface_copy, which free their dst first -- a double free under clang -O2 that the gcc and ASan runs missed; the locals are now zeroed.
- [x] `cad_step_read.cpp` (737) -- cad_step_read.c on the C CadStepFile (cad_read_step_text parses in C); ReadStepShapes/ReadStepText now inline in the cad_step.h shim, reading on an owned model copy (EditInC). Differential vs HEAD 37.6M checks over 21k reads (0 mismatches, ASan/UBSan + -O2 gcc/clang; planted bug caught): STEP written from random models (primitives, holed boxes, faces moved onto every surface family, edges onto random curves, flips, void shells, names), token mutations (numbers, references, senses, every type renamed onto every other spelling the reader knows), appended SHELL_BASED_SURFACE_MODEL / BREP_WITH_VOIDS / ORIENTED_CLOSED_SHELL / cone, torus, ellipse records and simple and complex (rational) B-spline curves and surfaces with hostile multiplicities and degrees, into empty and pre-filled models under random options incl. require_valid. HEAD UB/hangs, matched to clang and the harness copy patched: the degree conversion (int)double (x86 INT_MIN); Create's degree + 1 overflow for a degree of INT_MAX (C refuses a degree >= the control count first, as Create would); a corrupt 64-bit multiplicity looped without bound (C stops once the knots outnumber what the control points can take, where Create would refuse); a periodic edge's start normalised at most 2^20 turns. A hand-built StepFile is read by its map keys
- [x] `cad_exchange_dxf.cpp` (326) -- LWPOLYLINE vertices read in one pass (HEAD rescanned the groups per vertex, quadratic); skipped kinds named in std::map byte order. HEAD UB: the closed flag was (int)double of the 70 group -- C takes x86's INT_MIN for NaN/out of range, harness copy patched
- [x] `cad_exchange_iges.cpp` (480) -- HOSTILE COUNTS (noted in the file): a count past its record's fields only reads defaults, so each loop stops after 64 such passes and a NURBS whose arrays reach further than that is refused (HEAD built without bound: 2^31 warnings, coedge cycles through negative isoparametric counts, gigabyte knot vectors); HEAD's `last + 1`/`count + degree + 1`/`count_u * count_v` int overflows and its negative-grid std::vector throw (terminate) become refusals. Harness HEAD copy given the same limits, which bit only on corrupted counts (0 hits on unmutated files). Body labels with a NUL byte are cut there (C model names)
- [x] `cad_exchange_mesh.cpp` (293) -- ascii STL vertices scanned through a NUL placed just past what sscanf can read (HEAD's sscanf measured the rest of the file on every vertex: quadratic); glTF min/max from an empty Box3d as HEAD
- [x] `cad_feature.{cpp,h}` + `cad_feature_test.cpp` (3.7k) -- C CadFeature/CadFeatureTree (features, results and per-feature CadModel steps; rebuild from the first dirty feature in C) and the extrude/revolve/loft/sweep/blend/edge-naming constructions on CadSketch (plane included) and CadModels. Feature/FeatureResult stay C++ in the shim (a Feature's Sketch keeps its plane outside its CadSketch); FeatureTree mirrors the C tree's features (handed out by reference and edited in place, written back into C before each Rebuild), results and resulting Model; constructions read SketchView/ProfileView/ModelCView and append through Model::EditInC. New cad_model_copy (cad_topology). Differential vs HEAD 13.9M checks (0 mismatches, ASan/UBSan + -O2 gcc/clang; planted bug caught): 1,515 standalone SelectProfile/Extrude/Revolve/Loft/Sweep constructions of random sketches (rectangles, polygons, circles, slots, ellipses, spline sides, Ls, holes, junk, construction axes, random planes) into empty and pre-filled models; 1,083 random trees (every kind/combine/end, suppressed, dangling sketch/axis/spine/section ids) over 2,673 rebuilds incl. GetMutable edits (numbers, ends, combines, sketches, profile index), removals, MarkDirty, copies/moves; 1,941 BlendEdge/BlendEdges on tree results and drilled/notched boxes with capture/resolve of the edges by face pair. nafems examples byte-identical, le10.mepcad screenshot 0 px vs HEAD. HEAD's StitchBlend dereferenced dangling coedge/vertex/edge/curve/surface ids unchecked -- C skips the coedge or maps to CAD_NO_ENTITY / a null geometry entry
- [x] `cad_pattern.{cpp,h}` + `cad_pattern_test.cpp` (958) -- C on CadModels (std::map id maps became arrays indexed by id; generators fill CadMat4s); shim reads ModelCViews, builds through EditInC. Differential vs HEAD 0.91M checks over 940 ops (0 mismatches, ASan/UBSan + -O2 gcc/clang; planted bug caught): every generator under random/zero/negative arguments, Reflection, SketchPlacements on random sketches and point lists, TransformBody of boxes/cylinders/spheres/tori/drilled blocks through translations, rotations, reflections, (singular) scalings and random affine maps into empty and pre-filled models, PatternBody Separate/Merge with and without skip_coincident. HEAD UB: TransformBody's map_edge passed map_curve and two map_vertex calls as unsequenced AddEdge arguments -- C takes clang's order (curve, start, end), harness copy patched for gcc; a dangling curve/surface/vertex id was dereferenced -- C maps it to a null entry / CAD_NO_ENTITY
- [x] `cad_assembly.{cpp,h}` + `cad_assembly_test.cpp` (2.1k) -- cad_assembly.c: CadQuat/CadPlacement/CadDatum/CadMateEnd/CadMate/CadAssembly (parts own a copied CadModel; feature trees and sub-assemblies are borrowed, a tree part rebuilding through an optional hook); the solve runs on cad_dual + cad_levenberg_marquardt. Only the test is a C++ caller: the shim keeps HEAD's value types and an Assembly of C++ mirrors (parts with their Model, instances and mates edited in place) written into the CadAssembly, sub-assemblies included, before each call and read back after; a tree part rebuilds through FeatureTree::Rebuild and reads its C tree. Differential vs HEAD ~10M checks (0 mismatches, ASan/UBSan + -O2 gcc/clang; planted bug caught): quaternions/placements, every datum constructor over every face/edge/vertex id (and bogus ones) of random moved boxes/cylinders, captures, ~1.2k random assemblies of model/tree/sub-assembly parts (nested 2 deep, null trees/subs, bogus part and instance ids) with random mates of every kind (random, face/edge-derived and named datums) through Solve/SolveDeep/Flatten, in-place instance and mate edits, mate add/remove, tree edits + RebuildParts (incl. failing rebuilds), ResolveNamedMates and copies. No assembly UI exists in mep, so no assembly screenshot
- [x] `cad_doc.{cpp,h}` + `cad_doc_test.cpp` (1.0k) -- cad_doc.c (CadDoc: title, notes, CadFeatureTree; cad_doc_write/read/version, cad_doc_write_sketch/read_sketch on json.c). The editor edits CadDocument's FeatureTree in place, so CadDocument stays a C++ struct in the shim: writing converts the tree's features for the C writer, reading reads a CadDoc and replays it into the FeatureTree the way HEAD did (AddSketch + GetMutable suppression / AddFeature). Differential vs HEAD ~2.9M checks (0 mismatches, ASan/UBSan + -O2 gcc/clang; planted bug caught): random restored sketches (every kind, odd ids/numbers, attached planes) and documents written byte-identically and read back, 200k JSON- and byte-mutated documents/sketches read (errors, partial trees, next ids compared), the repo's .mepcad files read/rewritten. nafems examples byte-identical, le10/shot .mepcad screenshots 0 px vs HEAD, three CAD live tests pass. HEAD UB made defined: a 2- or 3-member *object* where a point was expected passed the size check and indexed an empty array (C refuses it with the same message; harness copy patched); out-of-range numeric ids/versions cast to int give INT_MIN as x86 did. (The tracked examples/nafems/*.mepcad were written by an older number formatter and do not re-save byte-identically under HEAD either.)
- [x] `cad_fem_api.{cpp,h}` + `cad_fem_api_test.cpp` (2.7k) -- cad_fem_api.c (JSON method dispatch over the C cad/fem kernel) in mep_c; agent_rpc/lua_env/main keep the old C++ API through the shim in cad_fem_api.h. Differential vs HEAD: 430 seeds x 150 random and mutated requests (~64k calls over all 34 methods: bad params, missing/dangling ids, odd numbers, NaN/negative sizes, files written into scratch dirs and digested), responses and files byte for byte, 0 mismatches (clang -O2 228 seeds, ASan/UBSan 80, gcc -O2 122; planted bug caught). Seeds that time out do so identically on both sides: bisected ones are slow HEAD algorithms, not hangs (part.mass with chord_tolerance -1 spends hours in the tessellator's Delaunay cavity loop, which is bounded; fem.modal 209 s; fem.mesh size -1 253 s). Bug caught in the conversion by the harness: an array_free whose argument expression was evaluated more than once (the macro repeats it), fixed. HEAD harness copies patched: unsequenced copy_vertex AddEdge arguments in cad_modify/cad_step_read (clang order, for gcc), and the UB below in fem_mesh_surface/fem_mesh_size/cad_tessellate. The three CAD live tests: cad_live_test and cad_fem_api_live_test pass; cad_sketch_live_test's mouse step fails on today's Xvfb setup with HEAD's test and mep as well, so the cause is the environment
- [x] `cad_fem_api_live_test.cpp` (303, test/bench) -- cad_fem_api_live_test.c, converted with agent_rpc_test_harness (Stage 10's `agent` group; evidence there): passes, 129 request frames identical
- [x] `cad_live_test.cpp` (203, test/bench) -- cad_live_test.c, converted with agent_rpc_test_harness (Stage 10's `agent` group; evidence there): passes, 35 request frames identical
- [x] `cad_sketch_live_test.cpp` (342, test/bench) -- cad_sketch_live_test.c, converted with agent_rpc_test_harness (Stage 10's `agent` group; evidence there). Its keyboard-and-mouse section's mouse step fails on Xvfb for the old test too (same CHECK, same output); the 29 request frames up to it are identical, the rest of that section is unexercised on both

### `fem` (30.4k lines)

- [x] `fem_model.{cpp,h}` (476, used by 6) -- FemModel with ARRAY members; the shim keeps HEAD's structs (layout-checked, so a C view points into its vectors). 18M checks vs HEAD incl. mutated JSON (0 mismatches, ASan/UBSan gcc+clang)
- [x] `fem_solve.{cpp,h}` (565, used by 7) -- with fem_elem (each .c includes the other's header). FemResult/FemSolveOptions (progress as fn+ctx); 33M checks vs HEAD incl. both solvers, all orderings, progress streams, result JSON (0 mismatches, ASan/UBSan + -O2 gcc/clang); std::sort order via sort_like_std
- [x] `fem_elem.{cpp,h}` + `fem_elem_test.cpp` (2.0k, used by 6) -- every shape incl. an invalid one, quadrature degrees -1..10, B-bar, tangled/degenerate/wrong-count elements; outputs and errors left untouched exactly where HEAD left them
- [x] `fem_server.cpp` (233) -- fem_server.c; mep-fem now a C executable. HEAD and C binaries fed 3k random framed streams + CLI runs, stdout/stderr/exit byte-identical
- [x] `fem_viz.{cpp,h}` (362) -- std::map face count -> stable sort by key; 1.5M checks vs HEAD (0 mismatches, ASan/UBSan + -O2 gcc/clang); fem smoke PNG byte-identical to HEAD. HEAD UB guarded: MapColor indexed the table with (int)NaN for a NaN field value; NaN now reads as 0
- [x] `fem_mesh.h` + `fem_mesh_test.cpp` (1.4k, used by 9) -- C API over `const CadModel *` (the shim passes cad::ModelCView); HEAD structs kept in the shim, element/provenance structs layout-checked, every mesh/report copied in and back out so untouched stays untouched; SizingField a shim class over FemSizingField. Mesh lifecycles live in fem_mesh_size.c
- [x] `fem_mesh_curved.cpp` (434) -- with fem_mesh_surface: 11.4M checks vs HEAD incl. raised/mutated/inverted meshes (0 mismatches, ASan/UBSan + -O2 gcc/clang)
- [x] `fem_mesh_surface.cpp` (793) -- boxes/plates/cylinders/spheres/tori and boolean bodies, bogus surfaces/p-curves; HEAD's default cad::Interval is [0,0], not empty, and the C keeps that. HEAD UB made defined (found by cad_fem_api's harness): (int) of a NaN/out-of-range bucket or step quotient takes x86's INT_MIN (then clamped), and the weld key's llround + offset wraps instead of overflowing
- [x] `fem_mesh_sweep.cpp` (648) -- with fem_mesh_volume: ~8M checks incl. 440 end-to-end MeshBody/MeshSweep runs (0 mismatches, ASan/UBSan + -O2 gcc/clang)
- [x] `fem_mesh_volume.cpp` (1.4k) -- std::map iteration -> stable sort + grouping keeping which duplicate wins; Delaunay on degenerate/cospherical/duplicate point sets; damaged meshes through every check. Known predicate limitation, shared with HEAD: with coordinate differences that overflow (|x| near 1e308, inf/NaN) cad_orient3d loses antisymmetry, so in_sphere's all-zero tie-break can be reached; targeted differential coverage of that branch and the collinear-ghost branch added (femG), 0 mismatches
  - Perf (2026-12-10): improve_by_flipping's uses_of() copied each face/edge run into an Ints (16.6s on long degenerate rings); it now returns a view (UseRun) into the sorted Use array, both ends by binary search, same order.
- [x] `fem_study.{cpp,h}` + `fem_study_test.cpp` (1.3k, used by 11) -- C structs mirror HEAD; shim keeps HEAD structs with study_detail::ToC/FromC (AnalysisModelC for later units); std::map<int,T> -> key-ordered NodeMap. 29.8M checks vs HEAD incl. Tri6/Quad4 boundaries, rebuilt/changed models, ambiguous/lost names (0 mismatches, ASan/UBSan + -O2 gcc/clang)
- [x] `fem_assemble.{cpp,h}` + `fem_assemble_test.cpp` (1.2k) -- pattern from node adjacency (same rows as HEAD's sets); 1.2M checks incl. MPCs/rigid links, both MPC methods, failing paths (0 mismatches). HEAD UB not exercised: Find/AssembleStiffness on a pattern whose Build failed
- [x] `fem_contact.{cpp,h}` (134) -- with fem_map and fem_plastic: 37.7M checks vs HEAD (0 mismatches, ASan/UBSan + -O2 gcc/clang)
- [x] `fem_map.{cpp,h}` (384) -- grid as dense cell lists in element order; inside/near/far targets, wrong counts, bad nodes
- [x] `fem_mesh_size.cpp` (530) -- on cad_tessellate's C API; 1.36M checks (sizing build, At inside/outside/NaN, Refine/Smooth, copies; 0 mismatches). HEAD UB made defined (found by cad_fem_api's harness): (int)ceil of a NaN/infinite step count takes x86's INT_MIN, which the clamps pin
- [x] `fem_plastic.{cpp,h}` (289) -- return map and both tangents over loading/unloading histories incl. NaN strains; the shim's hot-path view skips the material name
- [x] `fem_thermal.{cpp,h}` + `fem_thermal_test.cpp` (1.8k) -- 3.26M checks vs HEAD: steady (both solvers, all orderings) and transient (theta, fixed/adaptive steps, samples) over every element/facet shape incl. HEAD-meshed Tri3/Tri6/Quad4 faces, every error path and partially filled results (0 mismatches, ASan/UBSan + -O2 gcc/clang)
- [x] `fem_probe.{cpp,h}` (360) -- 1.43M checks (points/paths/histories, CSV/org tables with hostile names and values; 0 mismatches). HEAD UB guarded: HistoryTable with fewer rows than times (C emits the time alone); fem_map now clamps a NaN/inf bucket quotient before converting it to int (HEAD converted first)
- [x] `fem_static.{cpp,h}` + `fem_static_test.cpp` (932, used by 5) -- with fem_result (each .c includes the other's header): 38.4M checks vs HEAD over HEAD-meshed bodies and lattice models of every 3D shape, all solvers/orderings/MPC methods/recovery methods, near-null spaces, every error path (0 mismatches, ASan/UBSan + -O2 gcc/clang). HEAD UB guarded: the strain-energy loop read past the displacements for a load on a node the model lacks; C skips it as the assembly does
- [x] `fem_modal.{cpp,h}` + `fem_modal_test.cpp` (1.5k) -- 3.1M checks: consistent/lumped mass, Lanczos with shifts, Sturm check, free-free models, buckling (0 mismatches). HEAD quirk kept: final eigenvalues read unsorted `values[j]` while shapes use the sorted order
- [x] `fem_nonlinear.{cpp,h}` + `fem_nonlinear_test.cpp` (1.6k) -- 645k checks: Newton with cuts/line search/MPCs, contact planes, arc length incl. stalls (0 mismatches); the line-search 0.5 boundary is only weakly covered (a planted change there went unseen; a second plant was caught)
- [x] `fem_result.{cpp,h}` + `fem_result_test.cpp` (1.8k, used by 5) -- scalar fields as FEM_SCALAR_* (FEM_FIELD_* is fem_viz's); invariants, safety factors, SampleField over all fields incl. invalid ones
- [x] `fem_adapt.{cpp,h}` + `fem_adapt_test.cpp` (1.1k) -- 3.7M checks: error estimates, refinement plans, adaptive solves over 0-3 cycles incl. failures at each stage and untouched outputs (0 mismatches)
- [x] `fem_animate.{cpp,h}` (224) -- 37.2M checks vs HEAD incl. doctored modal results, both cycle modes, resampling with NaN/disordered times (0 mismatches, ASan/UBSan + -O2 gcc/clang). HEAD UB guarded: SampleAt read outside its arrays when the upper-bound search ran off either end (NaN query or disordered times); C returns the end value
- [x] `fem_render.{cpp,h}` + `fem_render_test.cpp` (1.4k) -- 552k checks (surfaces, sections, isosurfaces, vector plots over HEAD-meshed and lattice models of every shape, mutated models, stale outputs; every array bitwise; 0 mismatches); std::map boundary order via stable sort
- [x] `fem_movie.{cpp,h}` + `fem_movie_test.cpp` (1.7k) -- 22M pixels and 1.9 MB of MOV/JPEG/PNG output compared byte for byte (0 mismatches), incl. write failures. HEAD UB guarded: FillTriangle/DrawLine cast NaN or out-of-range doubles to int; C maps those to INT_MIN as x86 HEAD actually did
- [x] `fem_couple_test.cpp` (527, test/bench) -- fem_couple_test.c, a C executable (links m). Output byte-identical to the C++ binary (26 checks) at `-O0`; clean under ASan+UBSan
- [x] `fem_mesh_compare_test.cpp` (394, test/bench) -- fem_mesh_compare_test.c. No Gmsh here: against a fake gmsh writing a msh22 file (and failing for algorithm 4), stdout, the STEP files, the .msh files and the gmsh arguments were byte-identical to the C++ binary; usage path identical; clean under ASan+UBSan
- [x] `fem_nafems_test.cpp` (3.5k, test/bench) -- fem_nafems_test.c. All 179 output lines (every printed frequency, stress and error) byte-identical to the C++ binary, 427 checks pass at `-O0`; clean and the same output under ASan+UBSan
- [x] `fem_report_test.cpp` (555, test/bench) -- fem_report_test.c. Output byte-identical (589 checks); clean under ASan+UBSan
- [x] `fem_static_compare_test.cpp` (334, test/bench) -- fem_static_compare_test.c. No CalculiX here: against a fake ccx (keeps the .inp, writes a .dat, fails one run), the three .inp files, the .dat parsing, stdout and the error path were identical to the C++ binary apart from `__FILE__`; clean under ASan+UBSan
- [x] `fem_test.cpp` (685, test/bench) -- fem_test.c. Output byte-identical (1533 checks); clean under ASan+UBSan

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
- [x] `gfx/backend_native_internal.h` (352, used by 14) -- fully C: the C++ shim (gfx::NativeContext + std::function forwarders for the Win32/macOS files) is gone; gfx_native_context_new / gfx_native_platform_new / gfx_native_input_new are now declared for every platform (each platform file defines them and backend_native_set.c builds the set from them on X11, the browser, Windows and macOS alike; set_on_software and the CPU-renderer declarations stay X11/browser-only). No C++ includer is left. Passes tools/check_c_headers.py. Linux unaffected: a Debug -O0 tree (build/c-agent-ii) builds everything incl. mep-amalgam; mep-gfx-native-integration-smoke passes on Xvfb+llvmpipe; tools/replay/editor-modal.json with --screenshot-all matches the pre-change binary at every checkpoint (GL/Mesa); the `just build-web`-style Release wasm tree (build/c-agent-ii-web) builds and links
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
- [x] `gfx/backend_native_macos.mm` (1.0k) -- now `gfx/backend_native_macos.m`, plain Objective-C, still manual reference counting (the .mm was built without -fobjc-arc; ARC would change ownership), CMake `enable_language(OBJC)` in place of OBJCXX; the set comes from backend_native_set.c (same construction order as the old C++ struct; no on_software hook, as before). **Syntax-checked against stub framework headers only; not compiled with the real SDK and not runtime-tested on macOS.** Mapping: NativeContext -> struct GfxNativeContext (calloc'd; Objective-C pointers are plain MRC fields); std::deque queues -> the same 32-entry drop-when-full ring as backend_native.c; std::function flush -> fn/user/free_user (previous user freed on replace, as the shared_ptr deleter did); steady_clock -> time_monotonic_ns; sleep_for -> nanosleep loop; WakeWatcher's std::atomic<bool> -> C11 atomic_bool (exchange/store, same order); the function-local `static bench_activity = CFBridgingRetain(...)` -> a NULL-checked static (still once per process); GetClipboardText's std::string(UTF8String) -> xstrndup to the first NUL; SetClipboardText's text.c_str() -> a NUL-terminated copy (ends at an embedded NUL, as before); set_keyboard_focus_proxy NULL (the C++ class left the default no-op). Review checklist (against the .mm line by line): key table (all 65 kVK codes), flagsChanged device bits (8), Ctrl-Tab performKeyEquivalent, Ctrl+Cmd window drag, Ctrl-click = right button incl. its release, other-button 2 only, precise-scroll /12, every responder/delegate method (MepGLView 18, MepWindow 3, MepWindowDelegate 5, MepAppDelegate 1), title-bar style mask logic and frame preservation, fullscreen title-bar trip, zoom without animation, InitWindow order (app, policy, bench activity, Dock icon, delegate, menu, finishLaunching, window, view, delegate, pixel format attrs, context, center/front, setView/current/update, GL load, swap interval, handle, activate), CloseWindow order, WaitEvents (no fd / already readable / armed watcher), event pump dropping wake events, every platform and input op. Evidence: clang 21 `-x objective-c -fobjc-runtime=macosx-14.0 -fblocks -std=gnu17` (Linux target + glibc for libc: the darwin target cannot use glibc's headers) with mep_c's strict -W set and -Werror, against stub Cocoa/Foundation/AppKit/dispatch/dlfcn headers transcribed from the macOS 14 SDK (scratchpad macstubs-gfx/check.sh), with BOOL as signed char and as bool: clean; backend_native_set.c clean under the same macOS defines. The same stubs pass HEAD's .mm (as Objective-C++, gnu++20, libstdc++, NS_OPTIONS as CF_OPTIONS expands in C++), and a planted misspelt selector / class method is caught; -fobjc-arc rejects the file (the bridged-cast rule), as it would have rejected the .mm
- [x] `gfx/backend_native_win32.cpp` (1.1k) -- now `gfx/backend_native_win32.c` (set from backend_native_set.c, as X11). **Built with zig/mingw and run under wine here; not built with MSVC (D2) and not run on a real Windows machine.** Mapping: NativeContext -> struct GfxNativeContext (calloc; defaults exit_key NONE, frame_deadline -1, events_this_frame true, title bar hidden, cursor DEFAULT); std::deque -> 32-entry drop-when-full ring; std::function flush -> fn/user/free_user; steady_clock -> time_monotonic_ns (QPC); sleep_for(duration<double>) -> Sleep(ceil ms) repeated until the deadline; Utf8ToWide/WideToUtf8 -> malloc'd buffers (title buffer freed after CreateWindowExW, which copies it); wglGetProcAddress/GetProcAddress results stored into typed pointers by memcpy (ISO C has no function<->object pointer cast); the function-local `static HMODULE opengl32` -> load-once static; IDC_* as MAKEINTRESOURCEW at the call; the LoadImage/DrawText/GetObject/near/far #undefs dropped (they guarded C++ member names only). Review checklist (every Win32 call, handler and lifetime mapped line by line): messages WM_NCCREATE (GWLP_USERDATA attach; earlier messages to DefWindowProc), WM_NCCALCSIZE (hidden title bar: top inset only when zoomed), WM_NCHITTEST (top/corner resize targets from the side-frame width), WM_CLOSE, WM_ERASEBKGND, WM_KEYDOWN/WM_SYSKEYDOWN (sided Shift via MapVirtualKeyW(MAPVK_VSC_TO_VK_EX), Ctrl/Alt via the extended bit, numpad Enter, repeat = down while down, exit key; SYS* on to DefWindowProc), WM_KEYUP/WM_SYSKEYUP, WM_CHAR (GetKeyState Ctrl/Alt/Win suppression, surrogate pairing, unpaired-low drop, BS/LF/CR/ESC/DEL filter, Tab kept), WM_SYSCHAR swallowed, WM_SYSCOMMAND SC_KEYMENU (unless lParam VK_SPACE), WM_KILLFOCUS (release all, focus_lost, capture count 0), WM_CAPTURECHANGED, L/R/M button down/up (SetCapture on first, ReleaseCapture on last), WM_MOUSEMOVE, WM_MOUSEWHEEL/WM_MOUSEHWHEEL (/WHEEL_DELTA), WM_SETCURSOR (HTCLIENT only); calls RegisterClassExW (ERROR_CLASS_ALREADY_EXISTS tolerated), the bootstrap window (class, CreateWindowExW, GetDC, ChoosePixelFormat/SetPixelFormat, wglCreateContext/MakeCurrent, the three ARB/EXT pointers, MakeCurrent(NULL), wglDeleteContext, ReleaseDC, DestroyWindow, UnregisterClassW), SetProcessDpiAwarenessContext(-4) via LoadLibraryW/GetProcAddress/FreeLibrary(user32), AdjustWindowRectEx (+top=0 with no caption), CreateWindowExW(lpParam=ctx), wglChoosePixelFormatARB attribs (17 values) else ChoosePixelFormat, DescribePixelFormat, SetPixelFormat, wglCreateContextAttribsARB 3.3 core, wglMakeCurrent, gfxgl_load_functions with the 0/1/2/3/-1 sentinel check and the opengl32.dll export fallback, wglSwapIntervalEXT(1), ShowWindow/UpdateWindow/SetForegroundWindow/SetFocus, PeekMessageW/TranslateMessage/DispatchMessageW/WM_QUIT, MsgWaitForMultipleObjects(min(ms, 4e9)), SwapBuffers, GetClientRect, IsZoomed, ShowWindow(SW_MAXIMIZE), Get/SetWindowLongPtrW (style, ex-style, caption toggling incl. while fullscreen), SetWindowPos flags, Get/SetWindowPlacement, MonitorFromWindow/GetMonitorInfoW, Open/Empty/Get/SetClipboardData/CloseClipboard, GlobalAlloc/Lock/Unlock/Free, Multi/WideChar conversions, LoadCursorW/SetCursor, SystemParametersInfoW(SPI_GETKEYBOARDDELAY/SPEED) and their conversions; lifetimes: bootstrap objects all destroyed before the real window; CloseWindow releases context (current cleared first), DC, window, class, in that order; cursors are shared system images (never destroyed); the clipboard owns the HGLOBAL after a successful SetClipboardData, else it is freed; opengl32.dll stays loaded for the process; the context/platform/input objects live for the process (as `new GfxNativeBackendSet` did). Evidence: `zig cc -target x86_64-windows-gnu` with mep_c's strict -W set and -Werror: clean (backend_native_win32.c, backend_native_set.c). Linked to a PE executable with zig/lld and the mingw import libs (opengl32 user32 gdi32 winmm bcrypt) together with the gfx renderers, codecs and base. Run under wine 11 (wow64) on Xvfb with Mesa llvmpipe, against HEAD's backend_native_win32.cpp built the same way (zig c++ -c, with backend_cxx.cpp and HEAD's internal header): native_gfx_smoke (2D, text, 3D, render-texture readback, flipped draw) passes and its screenshots are byte-identical old vs new; an input/platform differential harness (scratchpad w32src/input_diff_main.c: 3000 random steps of posted WM_KEY*/WM_SYSKEY*/WM_CHAR (incl. surrogates and control units)/WM_SYSCHAR/WM_SYSCOMMAND/mouse buttons/moves/wheels/WM_KILLFOCUS, each pump dumping every key/mouse/queue/wheel/focus state; then exit key, clipboard round trips incl. invalid UTF-8 and an embedded NUL, title bar on/off, fullscreen with a title-bar change inside it, maximize, all four cursors, repeat rate, 20 fps pacing, WM_CLOSE, CloseWindow) printed 3026 identical lines old vs new. Untested: MSVC, real Windows (real keyboards, IMEs/dead keys, DPI changes across monitors, a real GPU driver's WGL)
- [x] `gfx/native_audio_smoke_main.cpp` (86, test/bench) -- native_audio_smoke_main.c, on the new C gfx/backend_native.h (gfx_native_backend_set_new/_backends; backend_native_set.c; Win32/macOS define the same entry points); passes on a real ALSA device, as HEAD
- [x] `gfx/native_brep_smoke_main.cpp` (206, test/bench) -- native_brep_smoke_main.c, straight on the C CAD kernel (cad_make_*, cad_build_all_pcurves, cad_tessellate_body); stdout and screenshots vs HEAD byte-identical, CPU and GL
- [x] `gfx/native_fem_smoke_main.cpp` (191, test/bench) -- native_fem_smoke_main.c, straight on the C FEM units (fem_make_box_mesh, fem_solve, fem_build_result_mesh); stdout and screenshots vs HEAD byte-identical, CPU and GL
- [x] `gfx/native_gfx_smoke_main.cpp` (183, test/bench) -- native_gfx_smoke_main.c, on the new C gfx/backend_native.h (gfx_native_backend_set_new/_backends; backend_native_set.c; Win32/macOS define the same entry points); screenshots vs HEAD 0 px, CPU and GL (with text)
- [x] `gfx/native_index32_smoke_main.cpp` (199, test/bench) -- native_index32_smoke_main.c, on the new C gfx/backend_native.h (gfx_native_backend_set_new/_backends; backend_native_set.c; Win32/macOS define the same entry points); screenshots vs HEAD 0 px, CPU and GL
- [x] `gfx/native_model_smoke_main.cpp` (100, test/bench) -- native_model_smoke_main.c, on the new C gfx/backend_native.h (gfx_native_backend_set_new/_backends; backend_native_set.c; Win32/macOS define the same entry points); screenshots vs HEAD 0 px, CPU and GL
- [x] `gfx/native_music_playback_smoke_main.cpp` (95, test/bench) -- native_music_playback_smoke_main.c, on the new C gfx/backend_native.h (gfx_native_backend_set_new/_backends; backend_native_set.c; Win32/macOS define the same entry points); passes on a real ALSA device (decode + play), as HEAD

### `view` (945 lines)

- [x] `view_scene.{cpp,h}` + `view_scene_test.cpp` (945) -- view_scene.c; the shim keeps view::Scene a C++ value (its items are fem::RenderMesh, converted at fem_render.h's boundary, and main.cpp hands `&item.mesh` on): queries run the C on a borrowed view, builders run it into a scratch scene and move the new items back. Random op sequences vs HEAD bitwise equal (NaN payloads aside), gcc+clang, ASan+UBSan and -O2; the 3D viewer pane pixel-identical to HEAD, CPU and GL

### `nafems` (391 lines)

- [x] `nafems_examples_main.cpp` (391) -- nafems_examples_main.c, a C executable on cad_sketch/cad_feature/cad_doc (links m on UNIX). Output files and stdout byte-identical to HEAD's in a scratch root; HEAD vs new identical on 7 argument/directory edge cases (extra args, trailing slash, missing/read-only dir, directory in place of a file, existing longer file); gcc+clang ASan/UBSan clean; planted bug caught

## Stage 8. Document formats

133 units, 135.6k lines.


### `math` (3.4k lines)

- [x] `math_speech.{cpp,h}` (714) -- math_speech.c (math_speak); 1,228 TeX inputs from the repo's tests/docs + stress nests and 77k mutated/generated: spoken text byte-identical to HEAD under ASan+UBSan. HEAD said a \sqrt's radicand twice per level (exponential in nested roots); the C says it once, same text
- [x] `math_tex.{cpp,h}` + `math_tex_test.cpp` (1.7k) -- math_tex.c (TexMathNode tree); the shim keeps MathNode and converts. 144k inputs: every node field (space_em bit-for-bit), MathRowClasses of every list and the full spacing table identical to HEAD; test unchanged
- [x] `math_markup.{cpp,h}` (1.0k) -- math_markup.c; 30k inputs x 17 outputs (MathML, body, StarMath, LibreOffice MathML, OMML with/without run props, text runs, plain text, needs-layout, extents bit-for-bit) identical to HEAD (gcc and clang builds); pres/mepml-convert/a11y tests pass

### `formula` (1.0k lines)

- [x] `formula.{cpp,h}` (1.0k, used by 6) -- formula.c (FormulaAst); shim keeps the shared_ptr FormulaNode tree. 232k formulas (grammar-generated, mutated, token soup): AST, error text, native/ODS serialization, shifted copies, address helpers identical to HEAD. HEAD's signed overflow on absurd addresses (8+ column letters, a shift past INT_MAX) now wraps, as it did in practice

### `html` (4.2k lines)

- [x] `html_doc.{cpp,h}` + `html_doc_test.cpp` (4.2k, used by 8) -- html_doc.c (parse, DOM lifecycle, resources, media, a11y) + html_css.c (selectors, cascade) + html_doc_internal.h. One struct for both languages: DomNode/HtmlDoc/ComputedStyle/CanvasCommand are C structs whose fields C++ sees through the new shared base/cxx_fields.h wrappers (mep_cxx::StrField, StrListField, ListField<T>, OwnedPtr<T>, OwnedPtrList<T> for unique_ptr children, UMapField) and the old enum classes, with C++ ctors/dtors/operator new calling the C init/free (xmalloc), so node identity, parent pointers and detached-node ownership are unchanged and main.cpp/editor.cpp compile untouched. attrs and every CSS declaration map are a new base/umap.h UMap that reproduces libstdc++ unordered_map<string,string> iteration order exactly (hash, prime rehash policy, bucket-front insertion; checked against std::unordered_map over 3.5M random insert/erase/copy/clear ops), because outerHTML and custom-property resolution observe that order; istream `>> double` (num_get) reproduced for rgb(). Differential vs HEAD (every node field, attrs in order, every ComputedStyle field bitwise, scripts/script_info, a11y tree, querySelector[All] from root and random scopes, radio groups, random lockstep mutations through the C++ wrappers + recascade under changed @media, fragment/reparse, local and fake-remote resource folding, media, matchMedia/IsHtmlPath/gradients): 46.8k unique .html/.htm/.xhtml/.svg files from the whole disk + 1 mutant each (11.1M checks, -O2), 3k files + mutants and 400 generated CSS-heavy documents under ASan+UBSan (overflow check on), 0 differences; planted bug caught. HEAD defects made defined (harness copy patched the same): `transition: transform .` looped forever (strtod stuck on a lone '.'); matchMedia of a query shorter than 4 bytes without "media" threw std::out_of_range (now an empty query); :nth-child `(index-b)*a` and <font size=+2147483647> int overflow wrap as x86 did; a presentational width past long's range (static_cast<long>) gives LONG_MIN as x86 did. Only difference: attribute/declaration order on non-libstdc++ platforms (wasm/macOS libc++) is now libstdc++'s order rather than libc++'s. Caller edits: a11y_html.cpp/doc_export.cpp `?: ""` -> std::string() (a StrField can't meet a literal in ?:), doc_export's WalkOdtBlockChildren takes `decltype(DomNode::children)`; js_engine.cpp got temporary edits (js_event_state is now a void* + free fn, a few ?: and refs) until it converts. html_doc_test unchanged and passes; HTML pane screenshots (examples/web, software renderer) identical to HEAD

### `svg` (1.7k lines)

- [x] `svg_doc.{cpp,h}` (1.0k) -- svg_doc.c, on html_doc.h's shared DomNode. SvgPaint/SvgShape/SvgDisplayList/SvgSubpath are one struct for both languages (MEP_HTML_FIELD: mep_cxx::ListField/StrField and the old Kind enum class for C++, C++ special members calling svg_shape_init/assign/free), so the HTML pane and svg_raster callers compile unchanged. Differential vs HEAD (SvgIntrinsicSize; BuildSvgDisplayList of every <svg> at its own size and two random sizes with a random currentColor, every shape field bitwise; ParseSvgPathData + TriangulateSvgPolygon + ParseCssColor on every attribute): 21,453 .svg/.html files from the whole disk + 1 mutant each (6.48M checks, -O2) and 800 generated hostile SVGs (NaN/inf/negative/percent lengths, broken paths, bad colours, style sheets, use/symbol, nested svg); 1,499 files + mutants and 300 generated under ASan+UBSan (overflow check on); 0 differences, planted bug caught. HEAD defect made defined (harness copy patched the same): a number straight after Z (`M1 1Z5 5`) looped forever -- path parsing now stops there, as SVG's error handling says. C translation slips the harness caught and fixed: HEAD's `<= 0` early returns let NaN rect/circle/viewBox sizes through (the C had `> 0`); `tri_cross` must be inline (2x slower otherwise). Note: inkscape's examples/filters.svg takes ~40s per display list in HEAD and C alike (ear-clipping), pre-existing. Pane screenshots (inline SVG page, .svg file) identical to HEAD; base/umap.c gained libstdc++'s small-size linear lookup (order test rerun, 3.5M ops ok)
- [x] `svg_raster.{cpp,h}` + `svg_raster_test.cpp` (635) -- svg_raster.c (still parses with ParseHtml, filled with gfx/rasterizer.c, text by gfx/truetype.c); the shim keeps namespace svg_raster's functions (vectors/strings converted per call). LooksLikeSvg, Dimensions, Rasterize (pixels hashed) and RasterizeText for every text shape compared in the same harness runs (a third of the corpus files and every generated one rasterized): 0 differences. svg_raster_test unchanged and passes

### `org` (11.8k lines)

- [x] `org_doc.{cpp,h}` + `org_doc_test.cpp` (7.6k) -- org_doc.c (OrgDoc* value structs, views in, Str/StrList out); the shim keeps every C++ struct and converts; the plain-data ones (OrgTableWrapPos, OrgImageLayout, OrgBlockSwitches, OrgLatexInlinePart, OrgLiteralSpan) are the C types with MEP_DEFAULT. Differential vs HEAD under ASan/UBSan (overflow check on): 123M checks over every .org on the system (2935 files, 539k lines), 3 line-mutations each, and 4k generated (half structurally plausible: headlines/planning/drawers/src+RESULTS shapes/tables/LaTeX) docs + mutations; 0 differences, planted bug caught. std::sort ties via sort_like_std, std::map iteration via insertion/sorted StrMap. org_doc_test unchanged and passes (note: its own `find(OrgHeaderArgSpecsFor(...))` reads a destroyed temporary -- pre-existing, only visible under ASan)
- [x] `org_lsp.{cpp,h}` + `org_lsp_test.cpp` (3.4k) -- org_lsp.c; shim keeps the C++ result structs, OrgLspVocabEntry is one type. 55M checks (diagnostics with and without file checks, completions/hover/definition at ~40 columns per line, symbols, folds, vocab) over all 2935 .org files + mutations + generated docs, 0 differences under ASan/UBSan, planted bug caught. HEAD defects made defined: std::stoi threw (crashing the server) on a timestamp month/day/hour/minute past INT_MAX -- now saturates and the message prints the digits as written; `atoi(...) - 1` overflowed on an INT_MIN `::line`. One justified difference: directory-listing completions come in name order (fs_list_dir) instead of readdir order
- [x] `org_lsp_server.c` (493) -- C on json.c/rpc_framing.c (mep-org-lsp links -lm). 4435 JSON-RPC sessions (131k response frames: completion/hover/definition at random and bogus positions, symbols, folds, didChange/didClose/resolve, malformed bodies, shutdown/exit) byte-identical to HEAD's binary except the directory order above; std::filesystem parent_path reproduced (2M-path probe). HEAD UB guarded: Json::as_int of an out-of-range position is INT_MIN (x86's result)
- [x] `org_ts_test.cpp` (215, test/bench). The C17 regression runner invokes the native outline, link, and literal-span APIs directly and enumerates the repository corpus with the C filesystem library. The focused fixture and all 208 Org files passed at `-O0` with zero disagreements. The executable has no C++ runtime dependency.

### `notebook` (2.4k lines)

- [x] `notebook_doc.{cpp,h}` + `notebook_doc_test.cpp` (2.4k) -- notebook_doc.c (NbDoc/NbCell/NbOutput over JsonValue; json.c gained json_copy). The C++ model structs stay in the shim (editor.cpp edits them field by field) and convert at the boundary, but only on load/save/sync. The per-frame and per-stream-chunk paths (scans, slot counts, display lines, stream appends) take views, so no outputs are copied. Differential vs HEAD under ASan/UBSan (overflow check on): ~3.2M checks over 22 real .ipynb + 136 .Rmd files, JSON-mutated and byte-mutated notebooks, synthetic notebooks, random line edits + sync, output caches, kernels, stream appends past the 256 KB cap, kernel messages; 0 differences, and a planted bug is caught. HEAD UB made defined: base64 accumulator shift overflow (masked, same bytes); out-of-range double->int (now INT_MIN, what x86 gave). Rmd live check 16/16; notebook screenshots vs HEAD 0 pixels at 3 positions

### `blend` (2.2k lines)

- [x] `blend_file.{cpp,h}` (694) -- blend_file.c (BlendFile/BlendView C API); the shim keeps blend::File/Struct/Field for the SDNA checks in blend_import_test.cpp. Verified through blend_scene below; std::map/unordered_map first-wins and upper_bound lookups reproduced with sorted tiers; float->int64 reads out of range give INT64_MIN (defensive, never reached in fuzzing), and a corrupt STRC count no longer sizes an up-front allocation
- [x] `blend_scene.{cpp,h}` (1.1k) -- blend_scene.c; shim keeps blend::Scene and converts. 10.5k inputs (the 7 fixtures, compressed and raw, plus 10.5k byte-mutated raw .blends, 3k of them extracting full scenes): ok/error text and every part/material/warning bit-identical to HEAD under ASan+UBSan (gcc; clang build incl. float-cast-overflow too). HEAD terminated (uncaught ios_base::failure) on a directory path; the C reports "not a .blend file (bad header)". mep-blend-import-test and mep-model3d-doc-test unchanged and pass
- [x] `blend_import_test.cpp` (440, test/bench). The C regression suite uses native Blender and zstd APIs for fixture decoding, SDNA, transforms, winding, materials, and corrupted-input cases. The suite passed at `-O0` and links without a C++ runtime.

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
- [x] `pdf_text.{cpp,h}` + `pdf_text_test.cpp` (2.3k) -- pdf_text.c (PdfTextBox/PdfGlyphRow/PdfTextHit, PdfSearchIndex); shim keeps GlyphBox/GlyphRow/PdfTextMatch and converts per call, PdfTextRectPt/PdfHighlightRect are the C structs. std::sort ties via sort_like_std, nth_element via the new base/sort.h nth_element_like_std (libstdc++'s introselect; matters with NaN heights). Differential vs HEAD under ASan+UBSan: 4.8k pages (2285+360+50+gen PDFs, mutated copies), 2.2M glyphs, 80k selections, 3.1M search hits, ~950k checks over extracted text, glyph boxes, rows (4 rotations + 45), row/rows/glyph joins, selection ranges/rects, search + match rects; plus 3.4k synthetic pages (sub/superscripts, accents, lists, NaN/inf geometry) -- 0 differences, planted bug caught. HEAD hung forever on a NaN/infinite glyph coordinate (dominant-baseline and modal loops never advanced; now a run of its own) and cast a NaN/huge list indent to int (now INT_MIN, x86's value); both guarded identically in the harness copy; test unchanged
- [x] `pdf_writer.{cpp,h}` + `pdf_writer_test.cpp` (974) -- pdf_writer.c; serializer on every resolved object, FormatReal/EncodeName/EncodeLiteralString/PdfDateString on 200k random inputs, 9.8k incremental updates (adds/edits/deletes, encrypted and mutated files) byte-identical to HEAD
- [x] `pdf_doc.{cpp,h}` (1.1k) -- pdf_doc.c (opaque PdfFile; PdfAnnotOverlay/PdfDescribedRegion, results in pdf_text/pdf_links/pdf_outline/pdf_annots C lists). editor/main only read the facade's types, so convert-at-the-boundary: class PdfDoc + PdfTextMatch/PdfOutlineItem/PdfLinkAnnot/PdfTextRow/PdfAnnotDraw/PdfDescribedBox stay in the shim; PdfTextRectPt/PdfHighlightRect/PdfAnnotRect/PdfGlyphBox are the C structs; RenderPage renders straight into the caller's vector (pdf_file_render_size + _render_page_into). Differential vs HEAD under ASan+UBSan: 5.7k docs (corpora + 1-2 mutations each), 16k pages, 65k renders pixel-identical, 3.6M glyphs, 3M search hits, 556 annots with random pending/edits/deletes, every API (outline, links, annots, overlays, described boxes, accessibility, selection quads/text, page text, glyph rows, device<->point, failed loads keeping the previous doc, moves, incremental annotation saves byte-identical at a fixed clock) -- ~694k checks, 0 differences, planted bug caught. PDFs in a real mep (software renderer, incl. search highlights) 0 pixels vs HEAD; tools/pdf_live_check.py 38/38 (fixtures made with mep-tex standing in for pdflatex; `rotated` needs a package the bundle lacks)
- [x] `pdf_bench_main.cpp` (264, test/bench). The C executable discovers or accepts fixtures and benchmarks native PDF rasterization, warm and cold zoom, glyph extraction, row assembly, and text scanning. At `-O0`, the default entry list and all 14 scenario IDs, workload counts, and repetition counts matched the previous executable for the tagged and two-column fixtures. The executable has no C++ runtime dependency.
- [x] `pdf_probe_main.cpp` (389, test/bench) -- pdf_probe_main.c, a C executable. Every command (info/text both orders/glyphs/rows/select/render PNG/fonts/quality/search, bad options, missing/unreadable/directory paths) on 623 files: 10,228 runs with stdout, stderr, exit code and PNG bytes identical to HEAD's binary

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

- [x] `mepml_element.h` (90) -- mepml_element.c (MepmlElement, MepmlElementPaths with HEAD's intern keys and ids); the shim keeps Element/ElementPaths and converts per call. Verified with mepml_style and mepml_doc below
- [x] `mepml_style.{cpp,h}` + `mepml_style_test.cpp` (2.2k) -- mepml_style.c; sheets are refcounted C MepmlSheets and the shim's Sheet keeps the one it was parsed from (`c_sheet`), so a Cascade hands its C sheets over without converting them (mepml_style_cxx.h). ~330k focused checks (sheet parses incl. the default and mutations, every property x value direct/var()/inherited, Compute/ComputeAll/Matches over random paths and media) plus the mepml_doc differential below, 0 differences; test unchanged and passing
- [x] `mepml_doc.{cpp,h}` + `mepml_doc_test.cpp` (10.7k, used by 8) -- split by section into mepml_doc.c (lifecycle, inline parser), _parse.c, _files.c (imports/includes/commands), _highlight.c, _style.c (export styles, generated content), _html.c, _present.c, with mepml_doc_internal.h. Not a live model (callers read a parse result and pass its std::vectors to their own functions), so the C++ types stay in the shim (mepml_doc_cxx.h) and convert per call -- each call converting only what its C function reads (header / citations cited / sheets / blocks), so the exporters' per-block calls stay linear. Differential vs HEAD through the shim under ASan/UBSan (-fno-sanitize-recover, overflow check on) and at -O2: every repo .mepml/.mepss, fake imports/includes/sheets, ~40k mutated and random documents, ~490M comparisons over every function (Parse both modes, Highlight+paths+block nodes+contexts, tree JSON, HTML/slides/fragments with all option variants, ParseWithImports, ParseForExport x8 tag sets, ExpandCommands, include sync/write-back, presentation pages x4 widths, renders, export looks/CSS/styler, every line-level helper, style cascade), 0 differences; a planted bug is caught. HEAD crashes/hangs given defined behaviour: FenceWithOption with an empty name looped forever (returns the fence), IncludeSyncEdits(synced=nullptr) dereferenced null (no record), ResolveCodeRunSource on a block not in the document threw out_of_range (resolves on), RenderToc with a heading level < 1 threw length_error (no indent). mepml tests, convert/a11y tests and the mepml/latex/reference live checks pass. Cost: editor parse+highlight ~1.5x HEAD (the C is about as fast; the conversion back is the rest), single-call helpers on a whole document (BlockLabels, ExportHidden ...) pay one conversion
- [x] `mepml_a11y.{cpp,h}` (427). The accessibility builder reads the native mepml document and owns the C result tree, including HTML blocks, formulas, nested lists and sections, captions, bibliography, and code results. The C++ header retains the result adapter. At `-O0` the CLI built and the accessibility suite passed with its optional TeX round trip skipped. Read, outline, and check reports for `test.mepml` matched the prior CLI byte for byte across 718 lines.
- [x] `mepml_convert.h` + `mepml_convert_test.cpp` (1.1k, used by 7) -- now only the C++ face of mepml_export.h, mepml_import.h and mepml_convert_format.h: every function an inline shim (an error string left as it was unless the C says why, *mepml replaced only on success, as before). The mep-mepml-convert-objects library is gone: the converters are in mep_c. mepml_convert_test.cpp passes unchanged through the shim (it becomes C with the other tests, section 3).
- [x] `mepml_format.{cpp,h}` + `mepml_format_test.cpp` (991) -- mepml_format.c; the shim keeps FormatDocument/DocumentSignature. Differential vs HEAD (ASan/UBSan and -O2): ~535k comparisons of FormatDocument at 8 widths (incl. 1, negative, 100000), reformatting its output, and DocumentSignature, over the repo .mepml files, the test's inputs and ~95k mutated/random documents, 0 differences; planted bug caught; test unchanged and passing
- [x] `mepml_lsp.{cpp,h}` + `mepml_lsp_test.cpp` (3.0k) -- mepml_lsp.c (C names MepmlLspOpts/Diag/Item ...; the shim keeps every MepmlLsp*/MepssLsp* type and function). std::filesystem/ifstream reads replicated (stat, libstdc++'s parent_path/extension rules, getline splitting), parse caches keyed on lines, path and file mtimes. Differential vs HEAD: 175M checks of every analysis at in- and out-of-range positions over the repo .mepml/.mepss under 3 option sets plus mutated documents and sheets (ASan/UBSan and -O2), 0 differences; HEAD throws the parser never triggers made defined (hover on a field with no value, a negative code-action column); test unchanged and passing
- [x] `mepml_lsp_server.cpp` (600) -- mepml_lsp_server.c, shaped like org_lsp_server.c; mep-mepml-lsp is a C executable now. 3.8k scripted sessions (every request kind, random/out-of-range positions, id kinds, malformed JSON, a bad frame, no shutdown) byte-identical to HEAD's server on stdout and exit code; an out-of-int-range position (UB in HEAD, aborts under UBSan) gives INT_MIN, what x86 gave
- [x] `mepml_slides.cpp` (1.9k) -- mepml_slides.c + mepml_slides.h (mepml_write_pptx/_odp, a C math-picture renderer with a ctx); mepml_convert.h keeps WritePptx/WriteOdp/SetMathPictureRenderer as inline wrappers, the std::function renderer behind a C trampoline. Differential vs HEAD (ASan/UBSan and -O2): ~229k comparisons of the written .pptx/.odp bytes, return values and errors over the repo .mepml, mepml_convert_test's decks, a styled deck and ~60k mutated/random decks (Parse and ParseForExport, 4 renderer modes, real/missing/huge-header PNG and JPEG pictures, relative/absent base dirs, unwritable paths), ~67k decks written, 0 differences; planted bug caught. HEAD UB made defined: `px_h * 16` int overflow for a picture over 2^27 px high (wraps, as x86 did); HEAD throws that cannot happen (substr(1) of an empty box colour, citations.at() of a cited key with no citation) given defined results
- [x] `mepml_export.cpp` (3.1k) -- now C: mepml_export.c (format dispatch, LaTeX/Beamer and HTML glue over doc_export.c, the build directory, Post command and picture copies, std::filesystem's absolute/parent_path/stem/lexically_normal/create_directories/equivalent/copy_file reproduced), mepml_export_text.c (Markdown, Org, plain text), mepml_export_rtf.c (RTF and the custom properties every office package carries), mepml_export_docx.c and mepml_export_odt.c; API in mepml_export.h, shared helpers in mepml_export_internal.h. mepml_convert.h's export functions are inline shims over it (an error string is left as it was unless the C says why, as before). Where the C++ evaluated `a + b` with side effects in both (a figure's relationship id, then its caption's links) the C keeps clang's left-to-right order, the tree's compiler. Verified against the previous mep-mepml: 498 documents (the repo's .mepml files and 489 imports of its HTML, Org, Markdown and RTF files) plus mutants exported to md/org/txt/html/tex/odt/rtf/docx -- 15,936 runs byte for byte including copied pictures, stdout/stderr and exit codes; 246 `mep-mepml build` runs with //? Build:/Post: headers (absolute, nested, ./x/../y, a file in the way, failing Post) comparing whole output trees; a Sanitize build (ASan+UBSan+LSan) on 2,934 md/org/txt runs, nothing reported; a clang -O3 Release build on 7,968 runs of all eight formats, 0 differences. The convert and accessibility suites passed at -O0, and check_c_headers passed.
- [x] `mepml_import.cpp` (5.0k) -- now C and deleted: mepml_import_html.c, mepml_import_md.c, mepml_import_org.c, mepml_import_office_xml.c (DOCX and ODT read directly, and the office_doc model fallback), mepml_import.c (one file by extension), over the shared runs-of-formatted-text layer mepml_import_common.c (mepml_import_internal.h) and the C writer/assembler that was already there (mepml_import_text.c, mepml_import_office.c, mepml_import_rtf.c); API in mepml_import.h. Verified against the previous mep-mepml: `convert X out.mepml` over 706 HTML, 560 Markdown, 706 Org, 501 RTF, 503 DOCX and 513 ODT files (the repo's own pages and notes plus the old exporter's output of 498 documents, and some system .docx/.odt) with 2-4 mutants each (text edits; for the packages, edits to the XML inside the zip) -- 13,300 runs, output trees (extracted media included), stdout, stderr and exit codes byte for byte, 0 differences. Convert and accessibility suites pass at -O0.
- [x] `mepml_tool.cpp` (581) -- mepml_tool.c: mep-mepml is a C executable (no libstdc++ in its link). std::filesystem's absolute/parent_path/filename/stem/replace_extension and read_symlink(/proc/self/exe) reproduced; an ifstream's reading of a directory (opens, no lines) kept. a11y_file.cpp is gone too: its import callback is a11y_import_with_mepml (C), and a11y::FromFile/FromPdfBytes are inline shims. Against the previous binary: 189 command lines (usage and option errors, --help, tree, style with --media/--sheet including a missing and a broken sheet, a11y read/tree/check over mepml/docx/odt/html/rtf/md/org, convert to tex/--beamer/pptx/odp/unknown, imports to mepml/md/tex/odt, build -d with format aliases, an output path through a file) with stdout, stderr, exit code and the whole working tree compared, plus the export, import and build corpora above; 0 differences. (One found and fixed on the way: libstdc++'s create_directories reports no error for a file in the way of the whole path.)
- [x] `mepml_bench.cpp` (483, test/bench) -- mepml_bench.c on bench_util.h: the same corpora (all 21 --dump outputs byte for byte), the same --list, and in a --quick run the same 535 scenario ids, line counts and repetition counts as the previous executable; no libstdc++ in its link. Its total time was about half the previous one's (the shim's per-call document conversions are gone); no scenario was more than twice as slow.
- [x] `mepml_ts_test.cpp` (318, test/bench). The C17 regression runner compares both native parsers directly and preserves the reference and focused fixtures, timing assertions, and 4,000 seeded mutations. The Debug CTest target passed at `-O0`. Fourfold input growth took 3.7× for trailing display-math closers and 4.0× for dense long lines. The test executable has no C++ runtime dependency.

### `doc` (2.2k lines)

- [x] `doc_export.{cpp,h}` (2.2k) -- doc_export.c in mep_c (C API doc_export_html_to_latex / _html_slides_to_beamer / _html_to_odt; the old names are a C++ shim for lua_env.cpp, mepml_export.cpp and a11y_test_convert.cpp). An old-vs-new harness (the previous doc_export.cpp renamed beside the C) compared LaTeX, Beamer and ODT bytes plus return values and error text over 217 HTML pages (help/, generated mepml exports) with up to 40 mutants each and 16k fragment mixes (maths, boxes, columns, tabs, callouts, code blocks, images present/missing/decorative, tables, links, unwritable ODT paths): 40,144 checks at clang -O2 and 12,688 under gcc ASan+UBSan+LSan, 0 differences, no leaks. The convert and accessibility suites passed at -O0.

### `a11y` (2.0k lines)

- [x] `a11y_doc.{cpp,h}` (635, used by 5) -- a11y_doc.c (A11yNode tree; the shim keeps the C++ Node/Document the format readers fill and converts per call). Differential vs HEAD under ASan/UBSan (overflow check on): 60k random documents, ~2.9M checks over Read/Outline (random widths)/Check/Report x4/InlineText of every node, 0 differences; a11y test unchanged and passing
- [x] `a11y_html.{cpp,h}` (283) -- (waits for html_doc, Stage 9) (html_doc landed 2026-12-09: DomNode/HtmlDoc are C structs with C++ field wrappers, base/cxx_fields.h; C code uses html_doc.h directly) The HTML accessibility builder now walks the C DOM and writes the C document model. A header adapter preserves the existing C++ callers. The C17 syntax check passed. The Debug CLI built and the accessibility suite passed at `-O0`. The suite skipped its optional tagged PDF round trip after TeX compilation failed.
- [x] `a11y_pdf.{cpp,h}` (270) -- a11y_pdf.c builds the C A11yDocument directly (per-page MCID content in an IntMap); shim FromPdf converts with a11y_doc.h's new shim_detail::FromC. Differential vs HEAD under ASan+UBSan: 10.8k documents (2285+360+50+gen incl. LibreOffice/Chromium tagged, 3 mutations each; 65 tagged), 399k nodes: every field bit-for-bit plus Read/Outline/Check/Report identical, planted bug caught; mep-a11y-test unchanged and passing
- [x] `a11y_file.{cpp,h}` (117). C owns format dispatch, the HTML and PDF readers, mepml parsing with imports, accessibility tree construction, and temporary import directory creation and cleanup. The C++ adapter calls the existing mepml format converter and projects results for C++ callers. The base and accessibility suites passed at `-O0`, with the optional TeX round trip skipped. Twelve CLI responses and exit codes and 32 concurrent imports matched the baseline. No temporary directories remained.
- [x] `a11y_test.cpp` (683, test/bench). The test runner, fixtures, and assertions now run in C. A narrow C++ adapter calls the remaining C++ converters. The Debug suite passed at `-O0`, including DOCX, ODT, and the tagged PDF round trips with the Nix TeX bundle.

### `vterm` (2.0k lines)

- [x] `vterm.{cpp,h}` + `vterm_test.cpp` + `vterm_bench.cpp` (2.0k) -- vterm.c (opaque `Vt`, scrollback as a 5000-line ring, cells hold `char ch[5]` instead of a std::string -- bench ~2x faster); C++ `VTerm` shim class. Differential vs HEAD under ASan/UBSan: every codepoint width + ~1M random chunked feeds (resizes, wide/zero-width, OSC/DSR replies, scrollback recycling), 0 differences; HEAD int overflow on long CSI digit runs / near-INT_MAX cursor params fixed (wrap / 64-bit cursor arithmetic). `:terminal` screenshot vs HEAD 0 pixels The terminal benchmark now calls the C API directly. All five scenarios ran at `-O0` and produced their expected JSONL records. The windowless regression suite also runs through the native C API, including all original Unicode, mouse, OSC, scrollback, resize, and alternate-screen checks. It passed at `-O0` and links without a C++ runtime.

### `gui` (5.0k lines)

- [x] `gui_embed.{cpp,h}` + `gui_embed_test.cpp` (1.7k, used by 7) -- gui_embed.c: `GuiEmbedWindow`/`GuiEmbedBackend` ops tables (NULL op = old default; a web view is a window whose ops carry `web`), opaque `GuiEmbedApp`; gui_embed_cxx.cpp is the shim (the old classes over C objects, ops tables over C++ ones, never stacked on a round trip). In mep_core, not mep_c: the backend it picks follows mep_core's MEP_GUI_EMBED_* and macOS's implementors are mep_core .mm files. Differential vs HEAD under ASan/UBSan (overflow check on): 2M SplitCommandLine, 56k FindProgram (random PATHs, symlinks), 50k LauncherTargets scripts, ProcessTree/ProcessExecutable of every live pid, 20k layered-backend runs, 600 EmbeddedApp scenarios (real children, fake backend, random op sequences, every backend/window call logged and compared), 0 differences; test unchanged and passing. Live: exec-gui xterm, scrolled, stopped (saved snapshot PNG identical), `:exec` pane -- root screenshots vs HEAD 0 pixels
- [x] `gui_embed_macos.mm` (911) -- now `gui_embed_macos.m`: plain Objective-C (ARC, as before) straight on the C ops tables, no C++ and no shim (D7). **Syntax-checked against stub framework headers only; not compiled with the real SDK and not runtime-tested on macOS.** MacBackend/MacWindow/CaptureState became NSObject classes (`MepMacEmbedBackend`, `MepMacEmbedWindow`, `MepCaptureState`, ivars = the old members); `MacBackendC`/`MacWindowC` hold them by CFBridgingRetain and the ops' destroy does CFBridgingRelease, so -dealloc runs where the C++ destructor ran (nothing else retains them: the release target, the back-pointer to the backend and the key-monitor block's capture are `__unsafe_unretained`, as the raw C++ pointers were). Mapping: std::set<CGWindowID>/std::set<int64_t> -> NSMutableSet of NSNumber; std::map runs_it -> NSMutableDictionary; stable_sort -> insertion sort (stable, same comparator); std::function reserved -> GuiEmbedChordFn + ctx (`reserved && reserved(ctx, ...)`, what the shim's lambda did); std::mutex -> @synchronized(the shared MepCaptureState); shared_ptr<CaptureState> captured by the blocks -> ARC strong capture; Snapshot -> GuiEmbedSnapshot (malloc'd; freed in -dealloc, copied out under the lock); ProcessExecutable -> gui_embed_process_executable; KeyName's std::map -> a table (NULL for ""). Review checklist (each checked against the .mm line by line): every op (name, usable, child_env no-op, why_no_window, pointer_through_only, note_existing_windows, adopt, adopt_handoff, resolve_application, set_reserved_chords, pump/flush no-ops; alive, place, hide, focus, has_focus, take_release_request, take_reserved_chord, request_close, capture, title; the rest NULL = the old defaults); CF lifetimes (CGWindowListCopyWindowInfo/CreateDescriptionFromArray/CFArrayCreate released; AXUIElementCopyAttributeValue results released; AXValueCreate pair released; ax_app released unless handed to the window, whose -dealloc releases ax_win then ax_app; tap and its run-loop source released in the backend's -dealloc after disable + remove; CGColorSpace/CGContext released, bitmap freed when the context fails); ARC (NSRunningApplication, monitor id, sc_window strong ivars; @autoreleasepool kept around the resolve_application scan and added around each destroy); threading (SCK completion handlers touch only MepCaptureState, under @synchronized, as under the mutex); window lifecycle order (-dealloc: forget, re-activate/unhide unless dead/shared, CFRelease). Not carried over exactly: nothing known; the ResponsibleApp string is built with sv_find in a loop for rfind. Evidence: clang 21 `-x objective-c -fobjc-runtime=macosx-14.0 -fobjc-arc -fblocks -fobjc-exceptions -std=gnu17` with the project's strict -W set and -Werror, Linux target + glibc for libc, against stub Cocoa/AppKit/Foundation/QuartzCore/ApplicationServices/CoreGraphics/CoreFoundation/ScreenCaptureKit/WebKit/libproc/dlfcn headers transcribed from the macOS 14 SDK declarations (BOOL as signed char and as bool): clean. The stubs pass the deleted .mm originals too (as Objective-C++, gnu++20, libstdc++), and catch a misspelt selector and the deprecated activateIgnoringOtherApps: once the file's pragma is removed
- [x] `gui_embed_webkit_macos.mm` (744) -- now `gui_embed_webkit_macos.m`, same treatment and same caveat: **syntax-checked against stub framework headers only; not compiled with the real SDK and not runtime-tested on macOS.** MacWebView -> `MepMacWebView` (NSObject; SnapState -> `MepWebSnapState`, captured strongly by the snapshot block as the shared_ptr was); `MepWebDelegate`'s owner and the local key monitor's delegate capture stay `__unsafe_unretained` (teardown clears them, as before). UrlFor's std::string work is Str/StrView: trim of " \t\r\n", ~ -> $HOME, the lower-cased copy for scheme/host/port tests, std::filesystem::exists -> stat() == 0, std::filesystem::absolute -> getcwd joined with one '/' (no normalisation; "" when getcwd fails, as the error_code overload gives); ThemeJson -> str_appendf. Review checklist: every window op (alive, place, hide, focus, has_focus, take_release_request, take_reserved_chord, request_close = teardown, capture, title) and web op (load, back, forward, reload, edit_address, url, set_theme) mapped; delegate selectors and WK*/NSTextField delegate methods unchanged; std::min/max clamps rewritten with the same tie behaviour; teardown order unchanged and run from -dealloc; snapshot bitmap freed when CGBitmapContextCreate fails. Evidence as above (both files, both BOOL widths, clean); CMakeLists.txt compiles both as OBJC with -fobjc-arc (enable_language(OBJC))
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
- [x] `js_lsp_dts.{cpp,h}` (1.1k) -- js_lsp_dts.c; JsDtsDecl/Member/Signature/Scope/Module are one struct for C and C++ (MEP_DTS_FIELD: C++ sees mep_cxx::StrField/ListField and the old Export/Find/Member/ClassOfType members calling the C functions), decls/exports/ambient are StrMaps iterated in std::map order, modules refcounted (the cache holds one reference); std::filesystem's parent_path/operator//lexically_normal/filename rewritten over strings and checked against libstdc++ on 23M random paths (0 differences). See js_lsp
- [x] `js_parse_parser.h` (544, used by 8) -- C: one JsParser struct for all three dialects, acorn's overridable methods through a function-pointer table (jsp_vt_base/jsx/ts); exceptions are jsp_throw/jsp_try (setjmp/longjmp: raise comes from any depth and both recovery and TS speculation catch it) with unwind handlers for what C++ destructors / catch-rethrow restored; nothing a frame allocates can leak on a throw (result arena, p->tmp, snapshot stacks). Plumbing in the new js_parse_util.c
- [x] `js_parse_expression.cpp` (1.0k) -- see js_parse
- [x] `js_parse_jsx.cpp` (398) -- see js_parse
- [x] `js_parse_regexp.cpp` (1.0k) -- see js_parse
- [x] `js_parse_statement.cpp` (1.6k) -- see js_parse
- [x] `js_parse_tokenize.cpp` (1.6k) -- see js_parse
- [x] `js_parse_ts.{cpp,h}` (1.7k) -- see js_parse; std::regex pragma matching hand-written
- [x] `js_parse_unicode.cpp` (541) -- see js_parse
- [x] `js_engine.{cpp,h}` (8.9k) -- js_gc.c (collector), js_value.c (values, strings, property tables, scopes), js_lex.c + js_parse_engine.c (its own lexer/parser, AST pooled per runtime), js_interp.c (calls, ucontext coroutines, timers, promises, operators, JSON, iteration), js_member.c (property reads on values), js_eval.c (expressions/statements), js_dom.c (DOM bindings, events, canvas), js_globals.c, js_runtime.c (runtime, modules, public API) + js_engine_internal.h; js_prelude.inc moved to src/embed/js/prelude.js; js_engine.h is C with the std::function/shared_ptr shim, callers unchanged. Memory: HEAD's shared_ptr graph leaked every cycle; now every JS heap thing (objects, scopes, strings, value arrays, property tables, closure captures, coroutine records) is a cell of a non-moving conservative mark-sweep GC (size-class pages + page table, interior pointers resolve; roots = registered ranges [runtime, per-document event state], the C stack up to the outermost API entry + setjmp registers, coroutine stacks [the resume chain always, a suspended one while its record is reachable]); JsValue is a plain struct, strings immutable with ropes for `+`; collects past max(8 MB, live), on wasm only at API entry/exit; finalizers only release MepRegex/gradient stops/coroutine stacks; heap freed when nothing is rooted; js_gc_set_stress(N) for harnesses. Differential vs HEAD (console/errors, DOM with styles/detached nodes/canvas command lists, StartScripts + random pump/click/dispatch/key/window steps under a fake clock and seeded rand, next-wake, listeners, style-dirty, one-shot RunScripts, modules): 27.6k unique on-disk .js files x2, 7k generated feature/statement programs, the 12 examples/web levels (file:// and fake server), module graphs, html_doc_test/editor scripts: 73.6k cases at -O2, 0 differences; 5k cases under ASan+UBSan with GC stress (every 3..500 allocations, ~2.1M collections), clean; planted bug caught. HEAD defects made defined (harness copy patched the same): 'abc'.substr(NaN) threw std::out_of_range out of the engine (now clamped: ""); insertBefore/replaceChild used the child-list iterator after taking the node out of that list (an earlier sibling landed a slot late / overwrote the wrong child or past the end; now re-found); a `once` listener that shrank its list erased past the end (skipped); out-of-range/NaN double->integer casts, `length` NaN (LONG_MIN) array arithmetic, index key LONG_MAX + 1, Date year/month INT_MIN - 1900, abs(INT_MIN) BMP height and huge setTimeout delays in chrono all wrap/answer as x86-64 clang did. Only difference: input nested ~3000 deep overflows HEAD's native stack (SIGSEGV); C's smaller frames reach ~6000 before the same crash. html_doc_test, web_ladder_test (12/12), svg_raster_test, mepml_convert_test unchanged and pass
- [x] `js_parse.{cpp,h}` + `js_parse_test.cpp` (2.1k) -- js_parse.c; JsNode/JsNodeList/JsPos/JsComment/JsToken/JsParseOptions are one struct for C and C++ (C++ sees jsparse_cxx::SV string fields, the old enum classes and the old accessors node->left(); C uses jn_left(node)), so js_lsp/js_format read the tree directly; the shim's ParseResult copies only comments/tokens/errors. Differential vs HEAD (every node, field, position, comment, token, error, offset map and the acorn JSON; 6-11 option combinations per file incl. TS/TSX/d.ts/mts, recover off, ES3/5/2015, max_depth): 35.5k unique .js/.jsx/.ts/.tsx/.mjs/.cjs/.mts/.cts files from the whole disk + 3 mutants each (526k checks, -O2), the same + 1 mutant under ASan+UBSan, 2.2k test-file inputs x 20 mutants, 140 deep-nesting/number/BOM/surrogate cases: 0 differences; a planted bug is caught. HEAD terminated (uncaught SyntaxErr) on a TS parse with recovery off (what js_format uses) and a bad `///` directive; now recorded like any escaping error (program NULL), harness copy patched the same; js_parse_test/js_format_test/js_lsp_test unchanged and pass
- [x] `js_parse_ts_expression.cpp` (1.1k) -- see js_parse
- [x] `js_parse_ts_statement.cpp` (1.2k) -- see js_parse
- [x] `js_format_internal.h` (560, used by 7) -- C (JsfPrinter, jsf_<Prettier function>); the three C++ exceptions are flags: abort (budget / unsupported node: printing stops, the result is refused as before) and bailout (ArgExpansionBailout: every frame between the throw sites and printCallArguments returns at once)
- [x] `js_lsp_internal.h` (259) -- C (JsScope/JsVar/JsRef/JsHit, JsLspDoc with IntMaps keyed by node pointer, implicit_globals a UMap so completion/suggestions keep unordered_set's order, jslsp_* functions). See js_lsp
- [x] `js_format.{cpp,h}` + `js_format_test.cpp` (1.5k) -- js_format.c; C API js_format(JsFormatOptions, JsFormatResult), the shim keeps jsfmt::Options (the C struct) / Result / Format / SetDialectForPath for lua_env and the test. Differential vs HEAD's C++ formatter on HEAD's C++ parser (ok, error, error line, text byte for byte; the file's dialect plus 2-8 random option sets per input -- width 0..200, indent 0..8, tabs, semi, quotes, bracket spacing/same line, arrow parens, trailing commas, jsx/ts/dts flips, verify off, small max_depth): the 35.5k-file corpus + 1 mutant each and the test-file inputs x 5 mutants, 208k checks at -O2, then under ASan+UBSan: 0 differences; a planted bug is caught. HEAD divided by zero (SIGFPE) for indent 0 (alignment of indented template/comment text); a 0 tab width now counts as 1 there, harness copy patched the same. js_format_test unchanged and passes
- [x] `js_format_comments.cpp` (921) -- see js_format
- [x] `js_format_expr.cpp` (1.6k) -- see js_format
- [x] `js_format_jsx.cpp` (503) -- see js_format
- [x] `js_format_print.cpp` (1.3k) -- see js_format
- [x] `js_format_ts.cpp` (598) -- see js_format
- [x] `js_format_util.cpp` (1.5k) -- see js_format
- [x] `js_lsp.{cpp,h}` + `js_lsp_test.cpp` (2.8k) -- js_lsp.c (diagnostics), js_lsp_scope.c, js_lsp_features.c, js_lsp_dts.c in mep_c; js_lsp.h is C (js_lsp_analyze/js_lsp_hover/...) with the old JsLsp* std:: API as a convert-at-the-boundary shim for js_lsp_test. Differential vs HEAD (namespace-renamed copies in one binary; diagnostics + formatted lines, symbols, folds, and hover/signature/definition/references/prepareRename at ~18 positions per document incl. out-of-range and INT_MIN/INT_MAX, plus completion and rename with valid/invalid/clashing names; every .d.ts parsed directly and its whole model, exports, member lookups, ClassOfType and every hover rendering compared): all 47.7k unique .js/.jsx/.mjs/.cjs/.ts/.tsx/.mts/.cts files on disk with real paths (so real node_modules/package.json resolution) + 4 mutants each in random dialects, 24.8M checks at gcc -O2; again + 2 mutants at clang -O2 (14.9M); again + 2 mutants under ASan+UBSan (no-recover, signed overflow on); a 3k-file typo corpus for the no-undef suggestions and a MEP_JS_TYPES run: 0 differences; planted bugs (JSDoc markdown, edit-distance transposition) caught. HEAD hung (infinite loop) in DocCommentFor on hover over a later declarator of `const a = 1, b = 2` (the mep-js-lsp process never answered); C stops climbing there, harness copy patched the same. js_lsp_test unchanged, 489 checks pass
- [x] `js_lsp_features.cpp` (2.6k) -- see js_lsp
- [x] `js_lsp_scope.cpp` (2.1k) -- see js_lsp
- [x] `js_lsp_server.cpp` (780) -- js_lsp_server.c, a C executable on json.h/rpc_framing.h like lua_lsp_server.c. Old vs new binaries byte for byte (stdout + exit code) on 1.8k scripted stdin sessions (UTF-8/UTF-16 clients, every method, didOpen/didChange/didClose, formatting, malformed frames and JSON, odd ids, huge/fractional/string positions, notifications for requests, no shutdown, exit mid-buffer) under ASan and at -O2, and 2.9k --lint/--dts-doc runs: 0 differences; a planted bug is caught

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
- [x] Split `editor.h` (pure moves) -- the pre-Editor value types, Buffer,
  Pane, SplitNode, Tab, Workspace and Project live in `editor_types.h`;
  sessions and their supporting types live in `editor_sessions.h`. The
  moved declaration bodies, the size and alignment of 78 types, and the
  `mep_core` export set matched before and after. Native and web builds and
  five focused editor/MEPML tests passed.
- [~] Split `editor.cpp` (pure moves, a few files per commit; shared file-static helpers into `editor_internal.h`) -- editor_theme, editor_org_cards, editor_org, editor_org_render, editor_view, editor_layout, editor_workspace, editor_term, editor_image, editor_imgedit, editor_model3d, editor_cad, editor_html, editor_pdf, editor_music, editor_youtube, editor_office, editor_sheet, editor_orgview, editor_normal, editor_insert, editor_visual, editor_cmdline, editor_overlay, editor_fold, editor_sidebar, editor_picker, editor_complete, editor_motion, editor_syntax, editor_git, editor_collab, editor_notify, editor_fileio, editor_notebook, editor_activity, editor_lua_api -- check: exported symbol set (`nm`) identical, tests, screenshot spot set
  - Activity, collaboration, Git gutter, music, and notifications are now
    in their own C++ files. Their shared file and Org clock helpers live in
    `editor_internal.h`. Native and web builds passed, the complete
    `mep_core` export set matched, and six focused tests plus a headless
    before/after comparison passed.
  - Notebook and YouTube are also in separate C++ files. Their method
    bodies and the full native export set matched before and after.
    Native and web builds and three focused tests passed. Headless
    notebook edits and save produced identical bytes, and the offline
    YouTube pane opened and hid identically.
  - Image viewing and editing are now in separate C++ files. Their
    methods moved verbatim, and the full native export set matched.
    Native and web builds and four focused tests passed. The before/after
    smoke test matched SVG view toggling and the saved PNG bytes.
  - The 3D modeler is now in `editor_model3d.cpp`. The moved bodies and
    native export set matched before and after. Native and web builds
    and three focused tests passed. Headless scene edits, undo and redo,
    and the saved glTF bytes matched the original.
  - The CAD sketcher, part pane, and CAD viewer now live in
    `editor_cad.cpp`. The moved bodies and native exports matched.
    Native and web builds and five focused tests passed. Headless
    sketch/extrude, file reopening, and viewer results matched, including
    both MEPCAD and STL output bytes.
  - HTML and PDF are now in separate C++ files. The moved method bodies
    and native exports matched. Native and web builds and five focused
    tests passed. The headless comparison matched HTML view toggling and
    PDF search, rendered output and the saved annotated PDF bytes.
  - Office and spreadsheet panes are now in separate C++ files. The
    moved methods and native exports matched. Native and web builds and
    three focused tests passed. Headless sort/apply/save and RTF reload/save
    produced byte-identical CSV and RTF files.
  - Terminal panes, scrolling, and the Wasm PTY bridge are now in
    `editor_term.cpp`. The moved code and native exports matched.
    Native and web builds and four focused tests passed. A headless
    comparison matched PTY input, terminal metadata, and run timer state.
  - Org block cards and the Kanban/Gantt views now live in
    `editor_org_cards.cpp` and `editor_orgview.cpp`. Native and web builds,
    three focused tests, and the complete native export comparison passed.
    A headless before/after test matched the parsed card, Kanban move,
    Gantt schedule and progress edits, and saved Org file byte for byte.
  - Folding and Org inline media and LaTeX rendering now live in
    `editor_fold.cpp` and `editor_org_render.cpp`. Native and web builds
    and four focused tests passed. Headless fold shifting/toggling, saved
    text and inline-LaTeX scanning matched. Executable dynamic exports and
    non-weak archive symbols matched; the compiler now also emits a weak
    `Buffer::OrgLatexPreview` destructor in the archive.
  - The theme engine now lives in `editor_theme.cpp`. Native and web
    builds, the complete native export comparison, and two focused tests
    passed. Palette and highlight resolution matched for all 63 themes
    across 103 named and edge-case inputs and 100,000 generated inputs
    per theme.
- [~] `state.dump` extended (agent_rpc.cpp, purely additive `areas` parameter: mode, cursor, registers, marks, search, picker, completion, folds, every session's fields) -- the oracle for every unit below
  - The eight core editor areas are selectable. Native and web builds
    passed. An Xvfb RPC smoke test exercised live editor state and invalid
    requests, and the legacy response matched the pre-change executable.
  - Added terminal, PDF, HTML, office, sheet, presentation, and notebook
    session areas. A two-run Xvfb replay opened and inspected all seven,
    including live terminal output and sparse spreadsheet cell contents.
    The legacy workspace replay still matched. Other session types and
    additional fields within these types are pending.
  - Added image, image editor, modeler, sketch, CAD, and viewer session
    areas. Two Xvfb runs matched for all six and for the exported PNG.
    The captured state included the modeler cube, constrained rectangle,
    two-feature CAD document with volume 24, and viewer time and caption.
- [x] `tools/editor_replay_diff.py` + `tools/replay/*.json` scenarios
  - The runner takes two prebuilt native executables. The workspace scenario
    matched the pre-oracle build and the current build on Xvfb, including
    buffer lines, saved file bytes, workspace JSON bytes, and screenshot
    pixels. The modal scenario matched two runs of the current build with
    the eight opt-in state areas. Deliberate edits to each artifact type
    were detected. Omit `areas` at checkpoints for older baseline builds.
- [x] `buffers_` boxed (`std::vector<std::unique_ptr<Buffer>>`, 233 `buffers_[` sites)
  - Buffer indices and soft-deletion semantics are preserved. Save paths
    take explicit buffer IDs instead of recovering them by pointer
    arithmetic. The reload regression verifies the same object address
    through 512 insertions and delete/reopen/save. Native and web builds,
    five editor/workspace tests, and all four Xvfb before/after replays passed.
- [x] closures -- `prompt_native_callback_`, `confirm_native_callback_`, `html_measure_` to `{fn, ctx, ctx_free}`; std::function boxing overloads kept
  - The closure declarations compile as C17. The focused tests cover native
    prompt and confirmation completion, cancellation, replacement, nested
    overlays, context release, and measurement through both callback forms.
    Native and web builds and all four Xvfb before/after replays passed.
- [x] `folds.h` `Fold` from pattern 1 to pattern 2. The editor stores the shared `FoldSpan` record with an owning C string field. Row visibility and anchor refinding borrow the records directly. The fold and editor-fold suites passed at `-O0`, including all 143 editor checks, and the application entry point compiled.

### `editor` -- the state spine

- [x] `editor_state.{h,c}` + `editor_bridge.{h,cpp}` + `tools/gen_editor_bridge.py`. The C base initializes 254 scalar fields before C++ bootstrap. The generated bridge exposes editor lifecycle, buffer line operations, and command dispatch to C, and checks that the shared state is standard-layout. The C editor benchmark exercises the bridge. The application built at `-O0`, the fold and reload suites passed, and all four Xvfb replays matched the previous executable.
- [~] core value types to pattern 2 (~1k) -- CursorPos, JumpEntry, Register, PickerHlSpan, OrgCardColor/Look, ThemeColor, DiskStamp, Decoration, PaneRect, Palette, RgbaColor, Model3D*Params/*Update, every enum. C and C++ now share the editor mode enumerator list and its storage in the state base.
  - 2026-12-14: Decoration was already a C record (editor_decoration.h). PickerHlSpan is now pattern 2 in editor_picker.h (C record with `editor_picker_span_*` init/free/copy/move, C++ special members, `mep_cxx::StrField hl_group`); two editor.cpp sites and agent_rpc.cpp's JSON export (`.str()`) adjusted, everything else compiled unchanged. PickerItem stays C++ (not on this list); Lua hands items over as C `PickerItemRecord`s that the bridge converts. Still C++ here: Register, Palette, OrgCardColor/Look (mepml, fork B), the Model3D*Params/*Update records.
  - Then Register is pattern 2 in `editor_register.{h,c}` (C record, StrField `text`, C++ value semantics; three call sites adjusted: `append`/`assign` with a string_view, `mepc::sv(reg.text.view())`, agent_rpc's `.str()`), and Palette is `using Palette = EditorPalette` (the same fields; ThemePalette copies the registry entry). A 14-step register replay (named, append, linewise, blockwise, delete, put, undo) and the theme picker's swatch screenshots matched the pre-change binary. Left: OrgCardColor/Look (mepml, fork B) and the Model3D*Params/*Update records (with model3d_doc, fork E).
  - 2026-12-14: OrgCardColor/OrgCardLook are pattern 2 in `editor_mepml.h` (C records, StrField `hl`, C++ value semantics through `org_card_color_*`; OrgCardLook needs no special members of its own). No caller changed. Left: the Model3D*Params/*Update records (with model3d_doc, fork E).
  - 2026-12-14 (agent j): the Model3D*Params/*Update records and Model3DTool are C records in editor_model3d.h (see editor_model3d.c below).
- [x] `editor_layout_state.c` (~1.5k) -- Pane, SplitNode (`ARRAY(SplitNode *)`), Tab (`OwnedPtrField<SplitNode>`), Workspace, Project + split/ComputeRects/neighbours; `projects_`, `float_node_` into EditorState. Saved layout JSON byte-identical; tab_buffer_move_live_check Pane, CursorPos, JumpEntry, and PaneRect now have shared C declarations. Pane tab and jump storage, initialization, copy, move, cleanup, and the terminal buffer replacement operation are implemented in C. Split nodes now use C arrays for owned children and shares. C handles lookup, deletion and collapse, hidden-child shares, and pane rectangles. Tab now uses C ownership for the split root, maximize signature, and saved split shares. C snapshots and restores those shares. Workspace and Project now use shared C records with C-owned names, paths, and nested arrays. EditorState contains the projects and the floating split node. Split creation for normal splits, tab edges, buffer-tab drops, and opening files in new splits now runs in C. Directional neighbor selection uses C pane rectangles, choosing the closest edge and breaking ties by overlap. The native Debug build passed at `-O0`. After the workspace and project port, workspace and modal editor replays matched the previous binary, including saved layout JSON. The live tab-buffer move check preserved unsaved edits and other panes and tabs. C probes exercised tab ownership transfer, share restoration, split collapse, and navigation with hidden panes. The final native Debug build, workspace and tab-edge replays with saved JSON and screenshot comparison, and live tab-buffer move check passed.
- [x] `BufferCore` (~1.5k) -- lines (StrList), filename, flags, disk stamp, undo/redo, marks, decorations (boxed), folds; `buffers_` as `ARRAY(Buffer *)`; the 46 `const std::vector<std::string> &` sites call C helpers on `lines.c()`, the 121 `const std::string &` line bindings become `auto &`/StrView. editor_{fold,reload,text_object,block_settings} tests unchanged; utf8_motion/fold live checks; mep-bench within noise Buffer derives from the shared BufferCore record for flags, workspace ID, and disk stamps. EditorState holds the C pointer array for stable buffer IDs and addresses, including soft-deleted buffers. The C++ Buffer destructor still cleans up per-buffer storage. Filename and base directory now use C strings with C initialization, copy, move, and cleanup. The native Debug build and all 64 reload checks passed at `-O0`. The workspace replay matched, including saved layout JSON and file bytes. A C probe covered path copy and move and stable buffer addresses across 512 table insertions. Live buffer lines now use C-owned StrList storage. C splices transfer line ownership and preserve embedded NUL bytes. The C++ line field borrows individual lines and adapts to vector-only callers. The native Debug build, reload, fold, and text-object tests passed at `-O0`, the workspace and modal replays matched, and a C probe covered insertion, deletion, and embedded NUL bytes. Undo and redo history now uses C line deltas and fold snapshots, including checkpoint capture, replay, depth limits, and reset. The native Debug build, 143 fold checks, 64 reload checks, and text-object suite passed at `-O0`. A C probe verified undo, redo, folded ranges, history copies, and clearing redo after a divergent edit. The live fold list and per-buffer fold options now use C storage. Undo and redo transfer the live list directly. Fold normalization, shifts, visibility queries, and anchor capture read the C storage without copying the text or fold records into vectors. The native `-O0` build, fold, reload, and text-object suites, modal replay, and a C fold ownership probe passed. Named marks now use a fixed C table with a presence mask. C also owns the previous jump position and shifts both kinds of marks after line edits. The RPC dump lists named marks alphabetically. Decoration records and their strings now use C storage, with boxed namespace lists in a C integer map. C shifts surviving decorations and discards decorations on deleted rows. Equal-priority decorations retain their order within each namespace; cross-namespace order follows the C map. The native `-O0` build, fold, reload, and text-object suites passed. Workspace, modal, and document-session replays matched the previous binary. A C probe covered mark shifting, namespace address stability, independent copies, and removal. File loading and reload split bytes directly into C line storage. Saving, Lua reads, spell scanning, and indentation borrow the live lines. Reload and collaboration transfer ownership of the prior text for fold and mark recovery, and terminal snapshots transfer their line storage into the buffer. The native `-O0` build, fold, reload, and text-object suites passed. Workspace and document-session replays matched, and a C probe covered CRLF, embedded NUL bytes, and empty files. Org math and literal scans, notebook and R Markdown scanning and synchronization, and fold anchor recovery now borrow C line views. Comment formatting and snippet diffs read the live line field directly. The native `-O0` build, Org and notebook suites, and document-session replay passed. Synchronous mepml parsing, import and include resolution, math scanning, and saving borrow live C line views. Export copies lines only when replacing GUI results, and asynchronous parsing keeps an owned snapshot. The native `-O0` build and mepml parser suite passed. An include replay matched the visible lines, saved document and include file bytes, and screenshot. Git gutter and hunk staging now diff borrowed buffer lines, and Lua and RPC whole-buffer replacement transfer C lists directly into the buffer. The native `-O0` build and text diff suite passed. A Lua/RPC replacement replay matched line coercion, saved bytes, session JSON, and screenshot. The implicit live-buffer-to-vector conversion is disabled. The remaining Org, mail, presentation, and scope-guide readers now borrow lines. Snapshots that need independent ownership copy explicitly. The four editor suites and mail suite passed at `-O0`. UTF-8 motion and all 69 live fold checks passed, and the modal replay matched. After search switched to borrowed text, all 23 measured `mep-bench` editor cases were faster than the existing pre-BufferCore Debug benchmark binary, including search misses (10–14% faster). The later Buffer typedef item still covers the remaining editor-specific fields and removal of the C++ bridge.

### `editor` -- leaf areas (their models are already C; any order)

Each: the session struct to pattern 2, its maps into EditorState (boxed), its methods into the named `.c`, class methods as forwarders, its Lua bindings into `lua_bind_<area>.c`.

- [x] `editor_theme.c` (1.3k). C owns the palette registry, highlight groups, color math, literal parsing, and applied theme state. The editor forwards its existing theme calls to C. At `-O0`, 9,992,934 lookups matched the former resolver across all 63 palettes. The application and editor-fold suite passed, and Nord, Gruvbox Light, and invalid-theme screenshots matched the previous application.
- [x] `editor_notify.c` (0.4k: notifications, toasts, status). C owns the status string, history, toast ordering and expiry, unread counts, preview image storage, and sidebar row formatting and refresh decisions. The C++ adapter calls the current sidebar widget and pane APIs. The application and C caller built at `-O0`, all 64 editor reload checks passed, and live toast and history screenshots matched the previous application.
- [x] `editor_term.c` (1.0k incl. key encoding) -- TerminalSession holds `Vt *`, freed explicitly; `:terminal` screenshot; run_timer_live_check C now encodes key presses, mouse reports, and bracketed or plain paste, and resolves the terminal color palette. Native PTY writes and resizes call the C job API. The C input checks, terminal regression suite, native application build, and document-session replay with its live terminal checkpoint passed at `-O0`. Terminal sessions now own native Vt handles and release them through vt_free. The editor, mepml, renderer, and RPC paths call the emulator’s C API. Selection copying runs in C and a native check covered reverse selections, wide glyphs, and trailing blanks. The vterm suite, document-session replay, and live PTY run-timer checks passed at `-O0`. The session itself is now a C record containing the PTY handles, VT ownership, title, run timer, viewport, and selection. C handles session moves and cleanup, cursor-independent selection, and timer text and completion status. Native C session checks, the vterm and run-timer suites, the live PTY timer check with a screenshot, and the document-session replay passed at `-O0`. A C map in EditorState now owns boxed terminal sessions, preserving addresses through growth. A C probe verified insertion, removal, cleanup, and address stability across 512 inserts. The native build, vterm suite, live PTY timer check, and document-session replay passed at `-O0`. C now decides whether to forward keys or typed text, handles the pending Ctrl-backslash chord, and selects scrollback, paste, and yank actions. The C input probe, vterm suite, and document-session replay passed after the change at `-O0`. Native PTY startup, environment assembly, output, and exit callbacks now run through the C job API. Callbacks associate updates with the originating job ID so replaced sessions cannot receive stale output or exit state. The native application, vterm suite, live PTY timer check, and document-session replay passed at `-O0`. WebAssembly startup, JSON payload construction, polling, writes, and resize now run in C with the existing JavaScript transport. Both terminal translation units cross-compiled at `-O0`; browser runtime behavior remains unverified. The native vterm and live PTY timer checks passed. Terminal Normal-mode snapshots now extract scrollback text, foreground color runs, cursor position, and viewport in C. A C probe checked colored and wide glyphs. The Debug application, vterm suite, and live Ctrl-backslash Ctrl-N screenshot and buffer replay passed at `-O0`. C now drains graphics key and character queues, handles repeats, writes the encoded input, and runs the per-frame terminal poll. C++ callbacks still apply snapshots, paste and yank through editor registers, and coordinate terminal buffers and panes. The native vterm and live timer tests passed, the live terminal snapshot replay matched, and both terminal translation units cross-compiled at `-O0`. C now applies resize, scroll, paste, and mouse actions and reaps exited sessions, with callbacks for buffer deletion. The native cleanup probe, vterm and live timer checks, screenshot replay, and WebAssembly translation-unit checks passed at `-O0`. C now selects the default shell and prepares the launch arguments, initial VT grid, and OSC colors. The native application, vterm suite, launch-state probe, and WebAssembly translation-unit builds passed at `-O0`. C now owns terminal timer start, clear, elapsed time, and active-session queries, as well as selection extraction and mouse-tracking queries. C now also coordinates in-place launch, including shell argv lifetime, session preparation, spawn, and activation. The pane and buffer operations use editor callbacks until the layout and buffer state ports are ready. The native application build, vterm suite, live PTY timer check, and WebAssembly translation-unit checks passed at `-O0`. In-place launch now resolves the active split and attaches the buffer in C. Normal-mode snapshot application now uses C buffer state, including undo reset, line ownership, ANSI decorations, cursor, and scroll position. Native build, vterm and live timer checks, a colored and wide-glyph in-place terminal replay, and WebAssembly terminal translation-unit checks passed at `-O0`. The terminal Lua bindings for in-place open, direct argv, buffer lookup, write, paste, timer control, and terminal info now run in C. Native build, vterm and live timer checks, direct-argv replay with numeric argument coercion and invalid input, and WebAssembly compilation of the Lua unit passed at `-O0`. C now resolves the focused terminal, checks active-tab visibility for PTY polling, reads the launch workspace and project, and decides whether a terminal exit should close its buffer or quit the app. The remaining C++ forwarding methods supply editor services such as buffer allocation and deletion, register and clipboard access, and embedded session lookup. The native `-O0` build, vterm suite, live PTY timer, direct-argv snapshot replay, and WebAssembly terminal compilation passed. A live check verified both exit with an open document and exit with only scratch buffers.
- [x] `editor_image.c` (0.6k) + `editor_imgedit.c` (0.8k) -- ImageSession owns `ImageDoc *`; replay draw/fill/select/move; saved PNG bytes identical Image viewer sessions are C records in a boxed integer map in EditorState. C owns the native RGBA image, replacement, pan limits, fit-to-pane, and zoom anchoring. The native `-O0` build passed. Generated PNG bytes, zoom and same-file reopen state, and screenshots matched the previous binary. Decode routing, SVG pixel ownership, the POSIX ffmpeg fallback, and viewer key and wheel handling now run in C. C++ callbacks still connect input to commands, navigation hooks, and the editor. The native `-O0` build passed. PNG, SVG picture-to-source-to-picture, and ffmpeg-converted PPM replays matched the previous binary, including screenshots. Image-editing sessions now use C storage for layers, pixel buffers, selection points, and history. Undo and redo preserve layer metadata and transfer layer snapshots between stacks. A C probe covered pixel and name restoration, removal, and stable session addresses across 511 inserts. The native `-O0` build, image history and screenshot replay, and PNG byte comparison matched. Brush strokes, shape rasterization, bucket fill, color picking, selection geometry and edits, and layer compositing now run in C. The native `-O0` build and a C pixel probe passed. A UI replay exercised pencil, bucket, eyedropper, and rectangular selection movement, and matched the prior editor state, screenshot, and exported PNG bytes. Layer seeding, insertion, deletion, duplication, renaming, reordering, pixel application, blur, and recent-color ordering now run in C. The native `-O0` build passed. The layer replay matched selection-aware blur, duplicate and move order, delete and undo, screenshots, and exact PNG bytes. C owns keyboard and canvas gesture handling, viewport pan and zoom, and PNG export. The renderer forwards canvas events while retaining the pane drawing and editor command integration. The PNG size, image navigation callbacks, return callback, and theme bindings now run in `lua_bind_image.c`. The native `-O0` build passed, and the drawing and history replays matched screenshots and exported PNG bytes. The Lua replay verified image dimensions, theme changes, and callback registration.
- [x] `editor_media.c` (music, video, inline video). `editor_music.c` owns directory navigation, playlists, PCM lifetime, transport, and ALSA sound teardown, and retains the browser file-bridge listing interface. `editor_video.c` owns standalone Motion-JPEG sessions, the four-frame cache, timing, and keyboard and scrub controls. `editor_inline_video.c` owns local Motion-JPEG and MP4 sessions, poster decoding, timestamp invalidation, playback and audio clocks, and decoder and stream teardown. The native `-O0` build, MP4 demux suite, and native WAV playback smoke passed. Music navigation, playback and close, standalone stepping and playback, and inline Motion-JPEG and H.264/AAC poster and playback screenshots matched the previous executable. Browser build verification remains at the stage checkpoint.
- [x] `editor_youtube.c` (1.9k, 2 units if needed). C owns session storage, search/resolve/related and thumbnail jobs, result and stream data, playback resources and clocks, key dispatch, resolve retries, and autoplay. The editor forwards pane actions and presents prompts and notifications. The five YouTube Lua bindings live in `lua_bind_youtube.c`. The native `-O0` build and player suite passed. A replay using fixed search and resolve responses and a local H.264/AAC MP4 matched the prior executable for search replacement, resolve fallback, thumbnails, autoplay, playback and keyboard close, and checked the Lua search, play, state, seek, and toggle bindings. A focused ASan/UBSan run passed repeated session and thumbnail replacement and decoder teardown, plus resolve fallback, seek and close with actual decoder workers and a mock audio device.
- [x] `editor_sheet.c` (1.5k). Spreadsheet session, workbook and source byte ownership, history, CSV view stashes, viewport and display order, clipboard, cell edits, and keyboard and wheel handling run in C. The editor retains the integration with pane focus, system clipboard and Buffer text, and `lua_bind_sheet.c` implements the 21 Lua bindings. The native `-O0` build and sheet view suite passed, as did all 122 live checks. The CSV replay matched edit, undo, sort, filter, grid/text switch, apply, screenshots, and saved bytes. XLSX and ODS replays matched saved output, reopened the edited value, and preserved an unrelated ZIP entry in both formats.
- [x] `editor_exec.c` (was `editor_exec.cpp`). C owns ordered pane sessions, app and process lifetimes, command preparation and launch, restart and graceful close, frame placement and focus, pane status, native input forwarding, and Browser state and navigation. The editor forwards pane operations and supplies buffer attachment, theme resolution, and editor command callbacks. Browser Lua bindings are in `lua_bind_exec.c`. The Debug build and embedded-app suite passed at `-O0`. Live Xvfb checks observed direct and shell-launched windows open and close, exercised restart via the pane’s `r` key, and verified Browser URL reads, navigation, and closure through the Lua bindings. Focused C checks exercised frame and input routing.
- [x] `editor_mail.c` (3.4k, 2 units; `mail_ui.h` with it). C reference counts now own worker results and shared worker inputs across job and completion callbacks. Fetching and parsing a full message and writing its cache entry run in C with a native result record. The editor still projects the parsed record for its current views and cache. The `-O0` editor build and mail suite passed. A C harness exercised concurrent retain/release and full-message success, empty responses, and cancellation with a stubbed transport. C now also owns the parsed-message LRU, disk-cache reads, pending prefetch keys, and the prefetch worker payloads. The Debug editor build and mail suite passed. A C harness verified prefetch parsing and transfer, cache promotion, eviction and replacement, disk loads, and pending-key cleanup. The C editor state now owns the boxed mail session registry. Session view, selection and request counters and the cancellation list use a shared C record. The C++ adapter still owns rich view payloads and command integration. The Debug editor build, mail suite, and C session harness passed. A live Xvfb check with a stalled loopback IMAP connection verified pane reuse, job cancellation on close, and reopening. C now owns pane row metadata, draft row paths, and status and title storage and formatting. The Debug build and mail suite passed, as did a C check of row transfers and title formatting. The live loopback check also exercised folder row rendering and activation. The open message now stays in a native record, with C handling copy, replacement, and load transitions. Text and HTML views read that record directly. The Debug build and mail suite passed. A C check covered independent ownership of headers, addresses, and binary attachment data. A live Xvfb replay opened a cached multipart message and verified its displayed subject, sender, body, and attachment row. C now owns mailbox list records, snapshot loading, sorting, pagination merges, and optimistic deletion and restoration. List rendering reads the native summaries. The Debug build and mail suite passed. A C check covered list replacement, duplicate filtering, deletion and restoration, and aliased reset inputs. A live Xvfb check loaded an unsorted snapshot, verified newest-first rows, and opened the selected cached message. Mailbox opening, refresh, pagination, and search now use C worker result records and hand native summaries directly to the session. C handles hinted FETCH fallback and top-up, stale UID filtering, unread arrival counts, snapshots, and the newest-200 search limit. The Debug build, mail suite, C worker harness with stubbed IMAP, and live cached-mail Xvfb check passed. C now owns the per-account folder cache, snapshot age and replacement, LIST worker results, and display-name to wire-name lookup. The Debug build, mail suite, and C folder-cache harness passed. A live Xvfb check resolved a mixed-case display name through a stored folder snapshot and opened the corresponding cached mailbox. C now owns draft context records, return-buffer and reply metadata, forwarded attachment paths, draft serialization and discard cleanup. The Debug build, mail suite, and C draft lifecycle checks passed. A live Xvfb check forwarded a cached message with a binary attachment, kept both files when discard was cancelled, removed both on confirmation, and returned to the mail pane. C now owns the account list, file change detection, lookups, and save and replacement rules. Account replacement keeps the existing ID, signature, and folder overrides when the incoming values are empty. The Debug build and mail suite passed. C checks covered persistence, replacement, removal, and invalid JSON. A live Xvfb check reloaded an edited account file and displayed the new account name in the existing mail pane. C now owns mail worker credentials, login and token-rotation handling, the credential cache, and wiping on replacement, refusal, and lock. A worker that completes after lock cannot refill the editor cache. The Debug build and mail suite passed. Native checks covered cache reuse, rotation, refusal, and completion after lock. A live Xvfb check exercised local login, account reload, cancellation, lock, and reopening. Mail pane and HTML-message key routing now run in C, including counted deletion, move-picker cancellation, and pass-through for editor motions. The adapter invokes editor actions selected by C. The Debug build, mail suite, and C key routing checks passed. Live Xvfb checks exercised the HTML toggle, forwarding, backing out to folders, normal cursor motion, and folder activation. C now generates escaped mail HTML headers and attachment links and decides which elements and image sources the mail page accepts. The Debug build and mail suite passed. A C check covered escaping, inline attachment omission, CID decoding, and remote and local image classification. The live Xvfb HTML toggle and mail navigation replay passed. C also owns mail image directories, URL deduplication, download jobs, stale-result rejection, HTML refresh state, and link classification. The Debug build, mail suite and C image checks passed. A live Xvfb and loopback HTTP check verified that the page made no remote request before the user asked for images, downloaded a repeated URL once, and removed the downloaded file when the pane closed. C now prepares and sends drafts, including recipient and account selection, confirmation text, binary attachment loading, MIME assembly, SMTP, Sent copies, and marking replies answered. The editor still handles prompts and buffer updates. The Debug build and mail suite passed. A C harness verified SMTP refusal, a failed Sent copy, and reply flag updates with stubbed transport. A live loopback SMTP fixture received the expected envelope and binary attachment and the editor removed the sent draft. C now owns move, archive, and trash jobs, including folder-role lookup, duplicate selection filtering, native summary ownership during pending moves, and scoped rollback. The Debug build and mail suite passed. C checks exercised move refusal, rollback, and the trash EXPUNGE fallback. A live Xvfb check confirmed that the selected row disappears while a move is pending and returns after a loopback IMAP failure. C also owns counted selection, move-picker UIDs, read and star flag jobs, and rollback of failed optimistically applied flags. The Debug build and mail suite passed. C checks covered mixed selection, picker state, and flag rollback. A live Xvfb check cancelled the move picker and observed an optimistic star revert after a loopback IMAP failure. C now parses the Mail command, selects the account and mailbox, and handles mailbox and search transitions and refresh eligibility. The Debug build, mail suite and native command checks passed. A live Xvfb check used a mixed-case account selector and a multiword folder, verified pane reuse, and closed the pane. C now owns the account-setup record, provider selection, host parsing, password normalization, credential-store selection, account commit, and password probe. The adapter presents the prompts. The Debug build, mail suite, and C setup checks passed. A live Xvfb setup flow saved an edited disposable account and started the password probe against loopback IMAP. C now owns browser OAuth request and PKCE state, redirect handling, token exchange, IMAP probing, and account commit. The Debug build and mail suite passed. A stubbed C harness exercised exchange and commit, and a live loopback replay verified distinct PKCE attempts and cancellation. C now renders folder and move-picker rows, sorts local drafts, formats mailbox summaries and text messages, and emits pane titles, footer hints, and highlight spans. The native Debug build and mail suite passed. A live Xvfb replay verified summary order, cached message and attachment text, nested folders, and draft order. C now creates new, reply, reply-all, and forwarded drafts directly from native records, applies signatures, and writes forwarded attachments. The native Debug build and mail suite passed. One live Xvfb replay exercised compose, reply, forward with a binary attachment, and discard and return. C now builds the mail HTML DOM, strips blocked elements and alternate image sources, rewrites CID and allowed remote images, inserts the header beside the sender’s body, and computes styles. The native Debug build and mail suite passed. A live loopback replay verified CID extraction, remote opt-in, deduplication, removal of alternate image sources, and image cleanup. C now owns the vault unlock task, passphrase lifetime, credential-store selection, and migration from legacy files. Migration keeps the old files until the updated accounts save successfully. The native Debug build and mail suite passed. A live replay created a vault, migrated a disposable password, locked the vault, and retried after an incorrect passphrase. C now applies rendered mail lines and decorations to BufferCore, resets undo and folds, and clamps the pane cursor. Draft attachment insertion and initial cursor placement also use native buffers. The native Debug build and mail suite passed. A live replay verified cached message rendering, draft creation and discard, and undo of a manual attachment. C now finds the pane displaying a mail buffer, keeps cursor and scroll state, chooses the adjacent message, and resolves row activation against the native account and folder caches. The native Debug build and mail suite passed. One live replay activated a cached folder row, stepped between cached messages, and exercised pane reuse and close. The adapter connects the native operations to editor prompts and HTML sessions. C chooses the view after moving messages, updates discovered folders and rolls back failed moves, formats move and flag status, and prepares counted flag targets and cursor placement. C also prepares the move picker, selects its initial row and folder-fetch requirement, rejects the current folder, and chooses the next account. The `-O0` app build and mail suite passed. Live loopback replays verified picker cancellation, star and move rollback on failed IMAP connections, cached folder activation, and pane reuse and close. C parses provider commands and optional Google client paths, initializes provider settings, chooses the next name and sign-in step, and supplies custom server defaults and password prompt titles. The editor presents the prompts. C also supplies mailbox snapshot and message cache keys, computes older-page ranges, and applies open, search, refresh, pagination, and message results with generation checks. The `-O0` app build and mail suite passed. Live fixtures verified custom account setup and a loopback password probe, snapshot ordering, cached multipart rendering and attachment rows, and pane reuse. C now coordinates prefetch candidates, pending keys, cache updates and fallback fetches, and opened-message read flags. The native mail command table also serves the existing Lua `mep.cmd` route. The `-O0` app build and mail suite passed. Live checks covered mixed-case account and multiword folder arguments, cached message navigation, pane reuse, and one SMTP send with the expected envelope and binary attachment. C validates send requests and expanded attachment paths, owns send state, and marks matching original messages answered after successful sends. EditorState now holds the sending flag and mail namespace. The `-O0` app and mail suite passed, as did live compose, reply, forward, discard, manual attachment undo, and a loopback SMTP send. C allocates and tears down the mail pane sessions and owns their job cancellation and temporary files. The C++ adapter supplies editor prompts, rendering, and job callbacks. The `-O0` mail suite passed, and the live lifecycle replay confirmed close cancels outstanding work, HTML image files are cleaned up, and SMTP sends one message with the expected envelope and binary attachment.
- [x] `editor_sidebar.c` (1.0k), `editor_picker.c` (1.4k incl. editor_file_preview), `editor_complete.c` (1.5k incl. snippets), `editor_overlay.c` (1.8k incl. org settings popup) -- picker sort tie-breaks checked; symbol_picker_live_check. C owns fuzzy scoring and highlight positions, key-first ranking and stable ties, query editing and navigation, selection-change detection, and picker callback sequencing. C also owns the decoded preview cache, including byte storage, path and timestamp matching, recency, eviction, and the decode delay. The editor supplies Lua callbacks, file reads, and rendering. The native `-O0` build and symbol picker live check passed. The picker replay matched 2,500 scores and highlight position sets and eight picker snapshots. A C caller verified cache pixel bytes, timestamp mismatches, promotion, eviction, cleanup, and the delay boundary. C now expands sidebar sections and widget rows, handles image rows and hanging indentation, computes highlight offsets and focused and current-row scroll, and selects dock order, tab-group representatives, neighbors, and divider shares. The native `-O0` build passed. A C caller verified dock and scroll behavior, and a live replay matched 64 row and cursor observations and widget activation across wrapping, images, and collapsed sections. C also routes docked, pane-hosted, and help input, owns focus and tab reset rules, and applies half-page cursor and scroll changes. The native `-O0` build and live replay passed. Docked navigation, tab wrapping, help dismissal, pane focus, and 64 sidebar row observations matched the previous executable. C also classifies preview files, reads them within size limits, formats size labels, decodes images and first PDF pages, and downscales RGBA pixels. The native `-O0` build and live symbol picker check passed. A C caller verified six file kinds, exact downscaled PNG pixels, the PDF page size and center pixel, oversize rejection, and invalid image and PDF messages. C now detects completion prefixes and trigger contexts, manages debounce, dismissal and forced queries, and handles selection and text replacement. It also parses snippet defaults, choices, escaped dollars and mirrors and orders tab stops. Field numbers above the supported integer range are retained as literal text. The shared `-O0` build and editor text-object and reload suites passed. The live replay matched 900 snippet parse results and completion acceptance, linked mirror editing and choice cycling. C now owns snippet sessions, stop and mirror arrays, choice text, and snapshots. It detects cursor-aware edits, tracks ranges and gravity, invalidates overwritten sessions, and replaces multiline placeholders and mirrors. The editor supplies cursor placement, line-edit notifications, and decorations. The shared `-O0` build and editor text-object and reload suites passed. The live replay matched 900 parser cases, completion acceptance, linked mirror editing, choice cycling, and nested multiline sessions. C also owns sidebar sections, widget strings and spans, and replacing sections releases their registered widget callbacks in order. Native row expansion reads that storage directly. The `-O0` build passed. A C caller verified owned copies and callback release, and live replay matched section replacement, widget activation, pane focus, and 64 row observations. C now routes prompt, confirmation, selection, and preview input and owns prompt text and UTF-8 caret editing. C also routes Org settings row, dropdown, and edit input, tracks the UTF-8 caret across soft wraps, and chooses visible list items. The editor supplies settings application and platform and Lua callbacks. The `-O0` build and Org block settings, text-object, and reload suites passed. Nine live modal outcomes matched for prompt editing and cancellation, confirmation defaults, selection, and preview actions. C owns which-key sequence matching and normalization, hint and quick-jump scanning and labels, Roam query editing and navigation, and hover focus input, selection ranges, and yank text. The shared `-O0` build and text-object and reload suites passed. A live replay matched which-key, smart-case quick jumps, hint labels, hover yank, and Roam navigation against the previous executable.
- [x] `editor_workspace.c` (2.7k, 2 units) -- session JSON byte-identical (saved_folds_ order). C traverses the project, workspace, tab, and split trees and writes session and fold-range JSON. C also writes pane fields and filters tab entries, and decodes saved fold ranges with legacy defaults. The editor supplies pane buffer resolution and preserves the existing saved-fold path index order. The `-O0` app build and workspace and fold CTest targets passed. A live split session with a manual fold matched the previous executable byte for byte, and both executables restored the fold. C reconstructs saved splits and shares, decodes pane fields, walks file-tree pane paths, and owns saved fold ranges, anchors, deduplication, and reapplication. The editor supplies buffer allocation and directory hooks. The `-O0` workspace and fold suites passed again, the live replay matched saved session bytes and restored the split and fold, and the changed-file live check found the fold at its new lines. C also owns workspace selection, primary-tab preservation, missing-worktree pruning, and restore result counts. C also hashes the layout and schedules debounced saves. The editor supplies filesystem checks, workspace creation, pane loading, and notifications. The `-O0` workspace and fold suites passed, the session replay matched bytes and restored the split and fold, and all 11 live manual-fold checks passed, including the debounced save before quit. C owns project and workspace lookup, activation, and cyclic selection. The Lua workspace list, current workspace and root, current project, and loaded-project list now read C state through `lua_bind_workspace.c`. C owns workspace mutation guards, renaming, reset and deletion state changes, and project removal and index adjustment. The `-O0` workspace and fold suites passed, and a live replay matched workspace and project Lua queries, navigation, rename, reset, delete, and close. The mutable workspace and project Lua entry points now parse and return values in C. C builds the Git worktree add, attach, and remove arguments and applies the same mutation guards before spawning Git. Both `-O0` suites passed, the Lua command replay matched the previous executable, and a disposable Git repo verified branch creation, forced removal, and reattachment. C now interprets Git discovery and worktree command results, applies automatic adoption rules, selects explicit adoption matches, and classifies removal errors for confirmation. The `-O0` workspace and fold suites passed, and the live Git replay covered startup discovery, branch creation, forced removal, attachment, and explicit adoption outside the automatic directory. C now owns project load and close policy and selects vanished workspaces for pruning. EditorState owns the boxed saved-fold path index through a C interface. Its C++ backing preserves the legacy unordered iteration order required for identical session files. The final `-O0` workspace and fold suites passed, and live checks matched command behavior, session bytes, split and fold restore, and the ordering of 18 carried-over folds. The Git replay also verified pruning after external worktree removal.
- [x] `editor_git.c` + `editor_collab.c` + `editor_activity.c` (1.0k). C owns the collaboration session in EditorState and handles joining, leaving, peer lookup, presence, and remote buffer replacement. The adapter applies the editor’s fold and mark recovery and provides participant UI. C reads and writes legacy Activity todo files and detects failure lines. The native Debug build, Org document and CRDT suites passed. A combined live replay used two editors on a loopback relay, preserved trailing and empty lines, and exercised legacy todo load/save and failure detection through Lua. C now handles Git hunk lookup, deletion anchors, jump wraparound, summaries, previews and reset line selection, and reads Activity clock titles and local timestamps from the Org document. The native Debug build and Git and Org suites passed. A live replay verified hunk jumps, preview and reset, and the Org clock through Lua. C now reads and splices the Git index copy for partial staging and decides Org clock, retitle, archive, and move edits. The native Debug build and Git and Org suites passed. A live replay staged a deletion into the index and stopped, retitled, restarted, and archived an Org task. C now owns the per-buffer Git gutter cache, debounce, diff computation, and decoration application. Request IDs prevent an older refresh from superseding a newer one. The native Debug build and all 575 Git checks passed. A live replay exercised overlapping refreshes, clearing, preview, reset, and staging. The nine Activity todo, clock, and failure-output bindings now run in C, including Org checklist load/save and live-buffer preference. C++ forwards the shared editor path read/write services. The native Debug build and Org suite passed. One live Lua replay covered legacy todo round-trips, malformed input, failure rows, Org moves and clocks, and saving checklist changes into an unsaved buffer without writing it to disk. C now owns ordered local participants, cursor update and removal, the streaming-participant lookup, and the Lua set and clear bindings. The native Debug build and CRDT suite passed. A live two-editor replay verified synchronization and checked participant order, updates, cursor clamping, and removal through Lua. C now combines human, RPC, and local participants in order, serializes the Lua snapshot, and chooses the participant jump and status. The native Debug build and CRDT suite passed. A two-editor and RPC replay verified snapshot order, participant fields, and local updates. The adapter supplies RPC participant records and applies pane focus. Git gutter and staging job launch, output collection, task lifetime, and completion now use the native Git job API. The native Debug build and all 575 Git checks passed. A live replay verified gutter refresh and clear, preview, reset, and staging with the native callbacks. All ten Git gutter Lua bindings now call C directly. The native `-O0` build, Git, CRDT, and Org suites passed in the final batch. One Xvfb run verified gutter navigation and index staging, collaboration and participant ordering, and Activity checklist and clock behavior with unsaved buffers. The C++ adapters forward shared buffer, cursor, pane, and RPC services.
- [x] `editor_fold.c` + `editor_syntax.c` (1.8k) -- editor_fold_test unchanged. C now operates directly on BufferCore folds for normalization, one-level and recursive operations, visibility and jumps, fold levels, and enable/disable restoration. C also restores hidden cursors across panes in background tabs and workspaces. The native `-O0` build, fold suite, and unchanged editor-fold suite passed. C now creates and clears provider folds, owns each provider’s saved collapsed-row state in BufferCore, and rebuilds Org and marker ranges. The native Debug build and unchanged fold suites passed. A live Org replay verified that a rebuild kept a headline collapsed and ignored a heading-like line inside a source block. C now applies CSV and fallback syntax highlighting to native buffer decorations. Their Lua bindings and the four fold Lua bindings call C directly. The native Debug build and unchanged fold suites passed. One Xvfb replay matched fallback and multiline CSV highlighting screenshots against the previous binary. C now scans TODO markers, applies Tree-sitter capture tables, and highlights explicit text with cached capture-group resolution. All three Lua bindings call C directly. The native Debug build and unchanged fold suites passed. One replay matched Tree-sitter capture application and direct-text screenshots against the previous binary and verified TODO match order and bounds. C now applies whole-buffer Tree-sitter results and reconciles decoration rows, with a cache in EditorState that skips unchanged results. The whole-buffer and async-ready Lua bindings call C directly. The native Debug build, Tree-sitter suite, and both fold suites passed. One live replay matched before/after edit screenshots against the previous binary and verified repopulation after a namespace clear. Embedded mepml highlighting now calls C from Lua, including language aliases, keyed parses for code fences, row-ordered span assembly, and incremental decoration application. The native `-O0` application build, Tree-sitter suite, and both unchanged fold suites passed. An Xvfb replay matched the pre-port screenshots before and after edits to mixed C and Python fences. The mepml editor item tracks its own provider and rendering workflows.
- [x] `editor_motion.c` (2.2k) -- search, motions, text objects, jumplist, operators, undo; differential over random key strings in Normal/Visual. C now implements word and WORD starts and ends, paragraph and sentence motions, first nonblank, and matching-bracket traversal. The native Debug build and editor text-object suite passed. An Xvfb differential matched 160 seeded Normal sequences and six Visual selections against the pre-port binary. C now resolves word, WORD, quote, bracket, and counted directional paragraph text objects with the existing linewise and exclusive endpoint conventions. The native Debug build and editor text-object suite passed. An Xvfb differential matched 110 seeded operator sequences and six Visual text-object selections against the pre-port binary. C now performs forward and backward regex or literal matching, wraparound, and incremental preview decoration. The native Debug build and text-object suite passed. One Xvfb comparison matched cursor, mode, and jumplist state for ten search scenarios including case toggles, regex fallback, wrap/no-wrap, repeat, and cancel. C now records and traverses pane jumplists, resolves named and previous-jump marks, and coordinates undo and redo with mark shifts and fold normalization. The native Debug build and text-object and reload suites passed. An Xvfb comparison matched eleven snapshots across cross-buffer jump traversal, forward-history truncation, marks, folds, and undo/redo. C now classifies operators, orders their endpoints, extracts register text, deletes characterwise and linewise ranges, and applies case changes. The native Debug build and text-object and reload suites passed. A live comparison matched 110 seeded operator sequences, six Visual selections, and nine register and edit snapshots. C now resolves counted motions and character finds, including UTF-8 horizontal steps, screen rows, inclusive endpoints, and fold-aware vertical travel. The native Debug build and text-object and reload suites passed. One Xvfb comparison matched 160 seeded Normal sequences and ten Visual selections byte for byte, including counted finds and multibyte text. C now sequences the complete operator dispatch, including undo checkpoints, named and numbered register routing, small and linewise deletes, and cursor placement. The editor provides shared indentation, formatting, line-edit notifications, register storage, clipboard, and mode services. The native `-O0` build and the text-object and reload suites passed. The final Xvfb replay matched 110 seeded Normal commands, six Visual selections, and 15 register and edit snapshots against the previous binary.
- [x] `editor_insert.c` + `editor_visual.c` + `editor_cmdline.c` (2.5k). C handles printable byte insertion, newline splitting, UTF-8 and smart-tab deletion, line joins, Insert Ctrl-W and Ctrl-U, counted replace, Replace restoration, and whole-codepoint Visual replacement. The editor supplies filetype-specific indentation, checkpoints, line-edit notifications, and mode transitions. The shared `-O0` build, indent, text-object, and reload suites passed. Fifteen live before-and-after snapshots matched across Insert, Replace, and Visual modes. C also owns command-line text and history operations, including draft restoration and duplicate suppression, completion key routing, Backspace, and printable input and register paste filtering. The editor supplies completion candidates and executes submitted commands. The shared `-O0` build and both editor suites passed, and eight live command-line snapshots matched. C also computes rectangle bounds, extracts and deletes block selections, replicates insertion across rows, pastes block registers, and grows Visual text objects. C dispatches Insert and Replace keystrokes shared by interactive input and replay, while the editor supplies mode transitions and indentation. The shared `-O0` build and both editor suites passed. Twenty live snapshots matched for Insert, Replace, and Visual Block, including short rows, end-of-line ranges, and named-register paste. C also dispatches Visual keys, including register and count prefixes, find and repeat-find, counted motions, selection reversal, block desired columns, and edit and fold routing. The editor supplies Lua mappings and shared actions. The `-O0` build and both editor suites passed. Twenty-five live snapshots matched, including the prior Insert and Block cases plus Visual prefix and motion cases. C now also routes interactive Insert and Visual input, including completion and snippet priorities, notebook chords, register paste, UTF-8 cursor motion, and queued Visual commands. The editor forwards platform events and supplies shared services. The final `-O0` build and both editor suites passed, and 31 live input snapshots matched the previous executable.

### `editor` -- areas gated on other stages

- [x] (after office_doc's paragraph/table/doc go pattern 2) `editor_office.c` (1.1k). `office_doc.h` is now pattern 2 throughout: OfficePara/OfficeTable/OfficeImage/OfficeDocument are the C++ DocParagraph/DocTable/DocImage/OfficeDoc (aliases; StrField/StrListField/ListField fields, the Align/ListKind enum classes, C++ special members over new office_table_*/office_image_*/office_doc_copy), so the span primitives and loaders/savers no longer convert per call. OfficeSession is a C struct (`editor_office.h`) boxed in `EditorState::officedocs_`; `editor_office.c` owns the session store, load/reload, visual-line motion, snapshot undo, span formatting over the selection, alignment/list kind, tables, zoom, wheel and the OfficeNormal/Insert/Visual keys. `editor_office.cpp` keeps forwarders, buffer opening and the three native insert prompts. At `-O0` the app, office RTF, mepml conversion, accessibility and reload suites passed; an Xvfb replay of an RTF document (motion, typing, split/merge, every Visual format/alignment/list/script key, undo/redo, zoom, table navigation and cell editing, wheel, theme toggle, `:w` and reload) matched the previous executable at all 8 checkpoints: state.dump, screenshots and the saved RTF bytes. (j/k read the UI's last-frame wrap cache, so a replay needs ~300 ms between keys to be deterministic on either binary.)
- [x] (after pres_doc's value types go pattern 2) `editor_pres.c` (0.84k, was editor_pres.cpp). `pres_doc.h` is pattern 2: PresRun/PresPara/PresShape/PresSlide/PresDeck are pres::TextRun/Paragraph/Shape/Slide/Presentation (aliases; images a counted PresBlob behind the shared_ptr-shaped pres::ImageField, new pres_deck_copy), so editing calls no longer convert the shape. PresSession is a C struct (`editor_pres.h`) boxed in `EditorState::presdocs_`; `editor_pres.c` owns sessions, slides/shapes, formatting, text, undo and both keyboard modes; the slide-picture texture cache holds a blob reference instead of a weak_ptr. `pres_doc_test.cpp` unchanged and passing at `-O0`; an Xvfb replay (Lua edits, every PresNormal/PresInsert key incl. Ctrl chords, presenting, images, maths, backgrounds, undo/redo, wheel, `:w deck.odp`) matched the previous executable at 9 checkpoints: state.dump, .pptx/.odp exports and model dumps byte for byte, and screenshots except a 3x17 px caret-blink phase in PresInsert.
- [x] (after notebook_doc's model goes pattern 2) `editor_notebook.c` (1.3k) -- rmd_live_check; notebook screenshots. `notebook_doc.h` is pattern 2: NbOutput/NbCell/NbDoc/NbCellSpan are NotebookOutput/Cell/Doc/CellSpan (aliases; StrField/ListField fields, the Kind/RunState/CellType enum classes, JsonValue fields as the Json-shaped NbJsonField, C++ special members over new nb_output/cell/doc/span_copy); chunk header, kernel spec and kernel message stay call-level C++. NotebookSession is a C struct (`editor_notebook.h`) boxed in `EditorState::notebooks_` (kernels a name-sorted C table in std::map order, the queue a C array, exported figures a StrMap in EditorState). `editor_notebook.c` owns the session store, span scan/sync/refresh, slot cache, .Rmd kernel mapping, resident kernel spawning and the JSON-line protocol (JobManager C closures), per-cell Script runs, the run pump, finish/fail/interrupt/restart/kill, clear outputs, cell insert/delete/retype/move/goto (undoable line splices), .ipynb save, the .Rmd output cache and figure export. `editor_notebook.cpp` keeps forwarders, buffer opening, the kernel registry and PATH probing, figure/cache path resolution, opening a figure in a pane, Lua-facing queries and the wasm save, plus `editor_notebook_host_*` hooks. `notebook_doc_test.cpp` unchanged and passing at `-O0`; rmd_live_check 16/16; four Xvfb replays matched the previous executable at every checkpoint (state.dump, buffer lines, cursor, screenshots, saved bytes): .ipynb with real python3 kernel runs, an error cell, restart, clear, retype and :w; script kernels (stdout, stderr, exit status) and a missing-kernel error, saved .ipynb byte-identical; every cell-structure edit in both formats incl. the implicit leading cell and a saved .Rmd; R plots exported to figures/ and a chunk fig.path, PNG bytes identical.
- [x] (after org) `editor_orgview.c` (1.0k) -- 2026-12-14. org_doc.h's outline (OrgDocTimestamp/Headline/Outline) is now pattern 2: one struct, C++ sees it as OrgTimestamp/OrgHeadline/OrgOutline through cxx_fields (plus an optional-string field for `effort`); org_headline_copy/org_outline_copy added, the old convert-per-call shim reduced to identity. KanbanSession/GanttSession are C structs in editor_orgview.h (pattern 2: StrField edit_buffer, a sorted-int-set field for collapsed_headlines, C++ GanttSession::RulerScale/DragMode spellings); org_view_mode_/kanban_views_/gantt_views_ are EditorState IntMaps (sessions boxed). Board/chart edits and the KanbanNormal/Insert, GanttNormal/Insert keys are in editor_orgview.c; the Editor methods forward, with an EditorOrgHost callback table for line edits, undo/redo, prompts, command/which-key entry. ui_orgview.cpp unchanged but two `const std::string &` loop variables. Evidence: two Xvfb replays (40 checkpoints: keys, rename, new/delete card, undo/redo, card and column drags, add/rename/delete column, the last-column and non-empty-column refusals, Gantt zoom/scale/folds/fit/progress/rename, bar move and both edge resizes, right-click deadline creation, :w) match the previous executable in state, buffer lines, saved files and screenshots; outline copy/move/assign semantics checked under ASan+UBSan over 400 .org files; org_doc_test passes.
- [x] (after org) `editor_org.c` (2.4k), `editor_org_render.c` (2.4k; Buffer's org caches into BufferCore), `editor_org_cards.c` (0.8k) -- org_cards' scan builds OrgCardLook through DocCardLook / DocSheetStyle (the mepml style sheet, editor_mepml), so it waits for editor_mepml unit 1
  - 2026-12-14: `editor_org_cards.c` done. OrgBlockOption/OrgBlockCard are pattern 2 in `editor_org_cards.h` (StrFields, `options` a ListField, C++ value semantics; the one brace-initialised option in MepmlBuildCards now calls the new `OrgBlockOption(key, value, row)` constructor). The Org and Markdown card scans (affiliated keywords, header args with `:var` accumulation, `:title`, closers, box kinds and their `::label` content, Rmd chunk skipping, widths), the `#+begin_`/`#+end_` marker parse and the Markdown fence open/close/lang helpers are C; `ParseOrgBlockMarker` (editor_internal.h), `MdFenceOpen/Close/Lang` (editor.cpp) and `ScanOrgBlockCards` forward. Evidence at `-O0`: a differential harness against the previous C++ (marker, affiliated, header-arg, fence parsers on random token lines; whole Org/Markdown/Rmd scans of random 0-30 line documents, including every card look under the default and a user sheet) ran 1.06M checks under clang -O2, 530k under gcc -O2 and 742k under ASan+UBSan (no leaks), plus a no-user-sheet run; the Xvfb replay below (Org/Markdown checkpoints with cursor inside blocks, user-sheet change) matched the previous executable in state and screenshots, CPU and Mesa GL. Still C++: `editor_org.c` (the org methods at editor.cpp ~995-3500) and `editor_org_render.c`.
  - 2026-12-14, `editor_org.c` part 1: OrgHeadlineParse is pattern 2 in `editor_org.h`; the headline parse (tags, priority, TODO keywords), drawer/property/LOGBOOK line matchers, clock timestamp and `=> H:MM` duration, OrgCurrentHeadlineRow / OrgSubtreeEnd / OrgPropertyGet are C; the editor.cpp helpers forward. Two deliberate differences, both where HEAD failed: an hour count past INT_MAX is not a duration (HEAD's std::stoi threw out of the Lua call -- `org_clock_table_items` reported "stoi" over RPC), and OrgSubtreeEnd with a negative row starts at row 1 (HEAD read before the first line). Evidence: a differential harness against the previous C++ (headline/drawer/property/clock parsers on random token lines, subtree end, current headline and property lookups over random 0-24 line documents with three keyword sets) ran 3.2M checks under ASan+UBSan, 8.1M under clang -O2 and 5.4M under gcc -O2; an Xvfb replay (every row through mep_org_parse_headline / mep_org_subtree_end / mep_org_current_headline_row / org_property_get, org_clock_table_items, property set/overwrite/remove, drawer creation, two drill grades, `:w`) matched the previous executable in its output file, the saved Org bytes, state and screenshot.
  - 2026-12-14, `editor_org.c` part 2: the small line matchers behind agenda, roam, links, images and timestamps are C (`editor_org_matches_glob`, `_match_planning_tag`, `_has_org_extension`, `_match_title_keyword`, `_match_id_property`, `_extract_id_link_targets`, `_is_image_extension`, `_split_link_target_desc` (also the image link target), `_is_digit_run`, `_timestamp_rest`); the editor.cpp helpers forward. One deliberate difference: a timestamp body shorter than its date gives "" where HEAD's substr threw. Evidence: a differential harness (12 functions, random token strings) ran 2.4M checks under ASan+UBSan, 6M under clang -O2 and 3.6M under gcc -O2; an Xvfb replay (agenda globs, roam files/title/backlinks, org_link_at_cursor and org_timestamp_at over a 9x16 grid of positions, org_link_scan, agenda scan, timestamp shifts, set_planning, `:w`) matched the previous executable in its output, the saved bytes, state and screenshot; the orgq and sheets replays still matched on the same build.
  - 2026-12-14, `editor_org.c` part 3 (the Org buffer commands): babel header helpers (src open/close, `#+BEGIN_SRC` header, `:var`/`:results` parse as sorted maps, wrap-main, literal format, header-arg layers, `#+NAME:`) and OrgSrcBlockAt (`EditorOrgSrcBlock`); clock in/out, clock minutes and clock table; property set/remove and drill grade; document dir/base/resolve path and the image scan (Org links and Markdown image lines, `fs_exists`); agenda glob and scan, capture template, refile; the LaTeX scan with the Rmd filter; the bib parser (`@string` macros, crossref inheritance, first-wins option) and cite spans; roam files/title/ensure-id/backlinks/file index; the table-row parse and table align; link at cursor, timestamp at/insert/shift, footnote jump, set planning. All C in `editor_org.c` behind an `EditorOrgEditHost` (lines, ReplaceLinesForLua, SetLineForLua, cursor get/set, notify) plus a directory-lister callback; the Editor methods (and OrgParseVars/OrgParseResults/OrgBabelShouldWrapMain/OrgBabelFormatLiteral, ParseOrgTableRowImpl, MatchesOrgBlockMarker) forward and convert the results per call. Made defined where HEAD had UB or threw: the SM-2 interval's double-to-int cast (NaN/out of range gives INT_MIN, what x86 produced), `reps++` at INT_MAX (saturates), `5 - quality` (computed in double), the clock-minutes int sum (saturates), and timestamp insert on a row/column past the end (no-op; HEAD indexed unchecked and substr threw). The roam id suffix now comes from base/mt19937 seeded from os_random_bytes (random either way). Evidence at `-O0`: a differential harness against the previous C++ (every pure function above on random org/bib/table/timestamp token lines and whole random 0-17 line documents under three TODO keyword sets: src blocks at every row, header layers and names at every start row, clock ranges/table, agenda, roam title/index/backlinks, LaTeX with and without the Rmd filter, bib files with both crossref modes, cite spans, table rows, timestamps at every column) ran 1.18M checks under ASan+UBSan, 5.9M under clang -O2 and 3.5M under gcc -O2 with no differences; an Xvfb replay (src block at every row, clock in twice/out twice, property get/set/overwrite/new drawer/remove, three drill grades, link and cite at every third column of the link line, timestamp at every fifth column of every row, table align on every row, three footnote jumps, timestamp shifts on every timestamp, planning x3, timestamp insert x2, two refiles, capture template, bib parse in both modes, doc dir/base/resolve, image scan on Org/Markdown/Rmd, agenda glob/scan, roam files/index/title/ensure-id x2, LaTeX on Org and Rmd, `:w`; clock times and the generated id normalised in-buffer) matched the previous executable in its output, the saved Org bytes, state and screenshots on CPU and Mesa GL; org-doc, mepml doc/style/convert and editor fold/reload/text-object/block-settings suites pass; check_c_headers 1203/0; editor_org.c also compiles strict for x86_64-windows-gnu (zig cc).
  - 2026-12-14, `editor_org.c` part 4 (the block settings popup): OrgHeaderArgSpec is the C `OrgDocHeaderArgSpec` (pattern 2: StrField/StrListField fields, `kind` an opaque-declared `OrgHeaderArgKind`, value semantics; `org_header_arg_spec_copy` added; OrgHeaderArgSpecsFor moves the C specs out). The popup's rows are a C array in EditorState (`org_settings_rows_`, `EditorSettingRow`), with its title, `:results` value, list filter/before value, staged value and `settings_source_` (`SettingsPanelSource`, now in editor_org.h). BeginOrgBlockSettings, OrgSettingsReload/Apply/Preview/ListMatches/ListOpenAtFocus/ListClose/ListStep/ListClampToFilter/ListChoose/Select/CommitEdit, EndSettingsPanelSession, BeginSettingsPanel and CloseOrgBlockSettings are C (`editor_org_settings_*`) behind an `EditorOrgSettingsHost` (buffers, block cards, notify, overlay restore, undo, the Lua on_change/unref, the mepml block settings); the Editor methods forward. C++ keeps `OrgBlockSettingRow` (std::string value) and reads the rows converted (`OrgSettingsRows()` returns a vector; `SetOrgSettingsRows` for the mepml block settings), so editor_block_settings_test and DrawOrgBlockSettingsOverlay compile unchanged; forced fixes: ui_overlays.cpp one range-for (`const auto &choice`), lua_bind's `field_strings` lambda made generic, StrListField gained `insert`. Made defined where HEAD had UB: ListChoose/ListStep with no valid focused row (indexed unchecked) close the list / do nothing, and Reload with a negative begin row reads no begin line. Evidence at `-O0`: an Xvfb replay (`bs`: an Org src block's popup -- row moves, Ctrl-N cycling, text edit with caret moves, G/g, clear, Escape commit, undo; an example block's switch; a quote block's warning; an R block's number stepping; `:w`; mep's Settings panel -- eight list rows opened, filtered, stepped and cancelled with live preview; a mepml code block's eval cycle and an added `rows=7` option, `:w`) matched the previous executable in state, buffers, saved bytes and screenshots at all 41 checkpoints, CPU and Mesa GL; org-doc, mepml doc/style/convert and editor fold/reload/text-object/block-settings suites pass; editor_org.c and editor_mepml.c are strict C17 under gcc and clang -Werror and for x86_64-windows-gnu (zig cc); check_c_headers 1210/0; with parts 2-3 of editor_mepml unit 1 in the same build, live checks mepml_ui, mepml_run, mepml_settings, rmd, fold (69), latex_scan and latex_typing (54) passed, and `all` plus mep-amalgam build.
  - 2026-12-14, `editor_org_render.c` done. Buffer's render records are C and live in BufferCore (`editor_org_render.h`, pattern 2): OrgImageRender, OrgLatexRender (its `styled` captions a MepmlRenderedLines; C++ reads elements converted, by value), OrgLatexInlineSpan, OrgLatexPreview; the row maps `org_image_rows`, `mepml_hidden_videos`, `org_latex_rows`, `mepml_html_rows`, `org_latex_inline` are IntMaps of `{row, value}` entries that C++ reads through `editor_org_render_cxx::RowMapField` (unordered_map-shaped: find/count/[]/erase/iteration, entries with `.first`/`.second`, so DrawPane and lua_bind compile unchanged); `mepml_table_math_cols` is an IntMap keyed by row<<32|col, and `mepml_table_math_gen` moved with it. BufferCore init/free/copy cover them. The logic is C: the mtime-cached image header sniff (SVG fallback), image/video rows and the video reveal tick, display-maths rows and the preview seeding, OrgLatexRenderForRow, the inline render info cache (size + `.base` baseline) and draw columns, AddOrgLatexInlineSpan, OrgLatexInlineRevealed, the fragment identity, OrgLatexScanDelta's keep/drop pass, ClearOrgLatexInlineSpans, the inline-span row shift (ShiftDecorationsForLineEdit), the preview set/clear, and OrgTableCursorRowLayout (`editor_org_table_cursor_row_layout`). The Editor methods in editor_org_render.cpp (and OrgLatexScanDelta / OrgTableCursorRowLayout in editor.cpp) forward. No ui_* file changed; editor_mepml.cpp's two math-cols sites call the C helpers. Deliberate differences: the fragment identity is FNV-1a (was std::hash; process-local, never shown); the clip MepmlVideoToggleAtCursor picks on a distance tie is the upper one (HEAD: unordered_map order); among several spans/renders the cursor is in, the preview seeds from the first in the map's dense order (HEAD: unordered order); the draw-column double-to-int cast saturates at INT_MAX (HEAD UB); the `.base` baseline parse accepts what istream's float extraction does (no inf/nan/hex). Evidence at `-O0` (build/c-agent-m): a differential harness against the previous C++ (random sequences of image rows/sizes, latex rows, inline span adds with identities, scan deltas over persistent and fresh fragment sets followed by Lua-style re-registration, clears, row shifts, preview set/clear, mepml math-cols set/drop; every step compares the whole state plus render-for-row / revealed / draw-cols queries, BufferCore copies; plus the cursor-row table layout on random table lines; mutation-checked) ran 4.7M checks under ASan+UBSan, 23.7M under clang -O2 and 14.2M under gcc -O2 with no differences (it found an unsequenced `array_push(&a, array_last(&a) + ...)` in the port, fixed); an Xvfb replay (Org file with real PNG/SVG images, inline/table/display maths rendered through the TeX bundle, q1/q2 Lua probes of buf_set_image_row/latex_row/add_latex_inline/scan_delta at every cursor row/latex_inline_list/preview/clears, line insert/delete shifts, table wrap, maths popup, `:w`; Markdown images; a mepml document with an image, caption, table maths, HTML and code blocks, cursor walks and an edit, `:w`) matched a snapshot build without this change in state, outputs, saved bytes and screenshots at all 21 checkpoints, CPU and Mesa GL; org-doc, mepml doc/style/convert and editor fold/reload/text-object/block-settings suites pass; check_c_headers 1205/0; editor_org_render.c is strict C17 under gcc and clang -Werror and for x86_64-windows-gnu (zig cc). Live checks latex_scan, latex_typing (54), mepml_ui, mepml_run, mepml_settings, rmd and fold (69) passed. Still C++ in this item: the block settings popup (above).
- [~] (after Stage 8 mepml) `editor_mepml.c` in 2 units (~3k scan/caches/render state -- memo raw pointers become indices, std::async parse a JobTask; ~2.7k runs/presentation/terminal/gui) -- mepml live checks; screenshots
  - 2026-12-14, unit 1 part 1 (style state): `editor_mepml.{h,c}` own the sheet files (mtime-checked, missing files cached; inline `\raw(style,...)` sheets keyed by their full text, signature by FNV-1a), the sheet list a buffer is drawn with (default, user, then what the host lists: the document's `Style:` files and inline sheets, or a presented deck's), the scan memo's depth/buffer/sheets, RefreshDocSheets, DocSheetStyle's cache (boxed MepmlComputed by chain key, generation-counted), DocCardLook / DocTableLook and the colour helpers. The state is `EditorMepmlStyles`, held by pointer in EditorState (`mepml_styles_`, created on first use, freed in ~EditorState). The sheets are C `MepmlSheet`s end to end: MepmlStylesCurrent / MepmlChainStyle / MepmlStateStyle / MepmlBuildCards cascade over them through a small C++ `SheetCascade` (the old `mepml::style::Cascade` converted every sheet to C again on each Compute). C++ keeps a per-generation copy of each DocSheetStyle result for its callers (`const Computed &`). The memo's pinned parse-cache entries stay C++ until the cache is C (keyed by their own buffer, so a C-side buffer switch cannot hand back another buffer's entry). The background parse is a JobTask (job_spawn_task; the result is the task's ctx, freed with the job; a failed spawn parses inline). Evidence at `-O0`: Xvfb replays vs the previous executable matched state and screenshots at every checkpoint -- 18 checkpoints over Org, Markdown, test.mepml (imports, include=, its own sheet and `\raw(style)`), styles.mepml with paper.mepss, a user sheet written and then rewritten mid-run, and a `.mepss` appended on disk (restyle via MepmlStylesStale) -- on CPU and Mesa GL; a 2,629-line mepml (async parse) replay with edits, `dd` and `:w` matched including the saved bytes; mepml_ui, mepml_run, mepml_settings, rmd (16) and fold (69) live checks passed; org-doc, mepml-doc/style/convert and editor fold/reload/text-object/block-settings suites passed; check_c_headers 1196/0. Left in unit 1: the parse cache itself (it holds C++ `mepml::Document`s; the memo's raw pointers become indices when it moves), MepmlScan (~1.15k), MepmlTablesStale (~0.8k), MepmlBuildCards/FitCards, tabs/folds/columns and the Buffer mepml_* render state into BufferCore.
  - 2026-12-14, unit 1 part 2 (render state into BufferCore): Buffer's remaining mepml_* render records are C (`editor_mepml_render.h`, pattern 2; functions in `editor_mepml.c`) and live in BufferCore: the flags (`mepml_folds_seeded/raw/view/presentation`), heading rows/scale/look, row align, columns and their placement/pad (`mutable` C++ views), page paper, row scales, table pictures, virtual (\toc/\bibliography) rows, fold summaries, tab strips/active tabs/signature, table row columns, conceal runs (`MepmlConcealRun` lists, sorted in C), single-line rows and alt notes. Row maps are IntMaps of `{row, value}` entries read through `editor_org_render_cxx::RowMapField` (gained `at()`; `RowSetField` for the row set); records holding strings have C++ value semantics; `StyledLinesField` gained by-value iteration and `StrListField` an `== std::vector<std::string>` (base/cxx_fields.h) so DrawPane, lua_bind and editor_fold_test compile unchanged. BufferCore init/free/copy cover them. Deliberate difference: the rows' `text_hash` is FNV-1a (`editor_mepml_text_hash`; was std::hash, process-local). `mepml_include_synced` stays a C++ std::map in Buffer (the include-sync code is unit 2). Evidence at `-O0` (build/c-agent-p): an Xvfb replay (`r.mepml`: headings with a user sheet's size/align/underline/strike, \toc, \columns, \tabs stepped with j/k, a table with cell pictures and maths, captioned image with alt text, display maths, >big< runs, citations/\bibliography; every row walked, header/toc folds, view/raw/alt-popup toggles, line insert/delete, `:w`; Org and Markdown conceal runs; a deck presented and paged) matched the previous executable in state, buffers, saved bytes and screenshots at all 30 checkpoints, CPU and Mesa GL (the only pixel differences, in both directions, were the message line's `LSP attached: <build dir>` path); suites below.
  - 2026-12-14, unit 1 part 3 (the parse cache): the cache is C (`EditorMepmlParse` in `editor_mepml.h`, boxed by buffer id in EditorMepmlStyles `parse[2]`, never removed): the text, the C `MepmlDocument`, files read with their mtimes (fs_mtime_ns; -1 unreadable), spans / element tree / block nodes (mepml_highlight, made on first ask under the presented page's context), generation counters. The scan memo pins entries by kind (`memo_entry[2]`: plain or imports entry of `memo_buffer`), not by pointer. The import reader reads lines as std::getline did (a directory reads as empty, as an ifstream on one). The background parse (`editor_mepml_parse_ready`) is C, its job's ctx a C result moved into the entries. C++ keeps a per-entry view (`Editor::MepmlParseCache`, keyed by the C entry): the document converted when the generation moves (`mepml::shim_detail::BorrowDoc`: the C document is its c_origin, borrowed, not copied -- COrigin gained an `owned` flag), the spans/paths/block nodes when the spans generation moves (`SpansFromC`, factored out of Highlight), and the computed styles (still C++: SheetCascade over the C++ paths). Evidence: a differential harness of the import reader and the absolute-path rule against the previous C++ (ifstream/getline over random CR/LF files, missing files, a directory; std::filesystem::absolute over relative/absolute names with cwd changes) ran 40k checks each under ASan+UBSan, clang -O2 and gcc -O2 with no differences; the render replay (CPU, Mesa GL), the style-sheet replay (`sheets`, 18 checkpoints: imports, include=, inline sheets, a user sheet rewritten, a .mepss appended on disk) and the 2,629-line async-parse replay (edits, `dd`, `:w`) matched in state, buffers and saved bytes; screenshot differences appeared only where a TeX render or an LSP diagnostic landed later on one side, at different checkpoints and on either side across three runs (timing under machine load), never in state. Still C++ in unit 1: MepmlScan, MepmlTableLayout/MepmlTablesStale, MepmlBuildCards/FitCards, the tab/fold/column builders, the styles of the parse cache (MepmlNodeStyles, part styles), and the scan state (`mepml_scan_state_`).
  - 2026-12-14, unit 1 part 4 (styles, cards, folds/tabs, scan state): the node styles are C on the parse entry (`EditorMepmlParse` styles_rendered/styles_source/inline_bg, part/chain styles boxed by "node|chain key"; `editor_mepml_current_spans/current_styles/chain_style/part_style/state_style`), cascaded over the C sheets and C paths; the codepoints of the sheets' generated text are a C set (`glyphs`, `glyph_generation`; `Editor::MepmlGlyphs()` now returns a `std::set<int>` by value -- main.cpp unchanged). C++ keeps a per-generation view (`MepmlNodeStyles`, `MepmlStyleView`). OrgTableGrid is a C struct (pattern 2, `editor_mepml.h`; `Editor::OrgTableGrid` is an alias, ui_pane/editor.cpp unchanged). The block cards are C (`editor_mepml_cards.c`: `editor_mepml_build_cards`, `editor_mepml_fit_cards`; the C++ methods move the result into `mepml_block_cards_`). The folds and tabs are C (`editor_mepml_folds.c`: tab sets and signature, RecomputeMepmlTabFolds, MepmlSelectTab, MepmlCycleTab, MepmlTabStep, RecomputeMepmlFolds; the methods forward). The scan state is C (`EditorMepmlScanState`, boxed by buffer in EditorMepmlStyles; the doc it records is the C entry). New host calls (editor_mepml.cpp): presenting / present context / page outputs, the run at a fence (terminals, GUIs), the current buffer and pane cursor, clamp. Deliberate difference: the tabs signature hashes titles with FNV-1a (was std::hash; process-local). Evidence at `-O0` (build/c-agent-t, vs a baseline build of the tree before these changes): a differential harness of the tab sets and the card fitting against the previous C++ (random documents biased to well-formed, nested and spoiled `\tabs` sets; random cards and grids; mutation-checked) ran 260k checks under ASan+UBSan, 600k under clang -O2 and 600k under gcc -O2 with no differences; Xvfb replays matched in state, buffers, saved bytes and screenshots: `rs` (30 checkpoints: headings, \toc, \columns, \tabs stepped with j/k, tables, folds, a deck presented and paged) CPU and Mesa GL, `bs` (41) CPU and GL, `sheets` (18) CPU and GL, and the 2,629-line async-parse scenario with edits, `dd`, `:w` (with longer settles: at the original 300 ms the baseline side dropped the last typed characters under load ~15, two runs); single screenshot differences in reruns were late TeX renders or the caret, never on rerun. org-doc, mepml doc/style/convert and editor fold/reload/text-object/block-settings suites pass; check_c_headers 1211/0; editor_mepml.c, editor_mepml_cards.c, editor_mepml_folds.c strict C17 under gcc and clang -Werror and for x86_64-windows-gnu (zig cc); `all` and mep-amalgam build; live checks mepml_ui, mepml_run (terminal, prepared program, GUI, web server), mepml_settings, rmd, fold (69), latex_scan and latex_typing (54) passed. Still C++ in unit 1: MepmlScan (~1.1k) and MepmlTableLayout/MepmlTablesStale (~0.8k; with them the `mepml_table_grids_`/`mepml_block_cards_` storage, still C++ maps of the C records) and MepmlColumnsPlace; HeaderRuns/MetaCols helpers used by the scan.
  - 2026-12-14, unit 1 part 5 (the scan): MepmlScan, MepmlTableLayout (with the wrapped-row layout), MepmlTablesStale, MepmlColumnsPlace and the styled generated lines (MepmlStyleRendered) are C (`editor_mepml_scan.c`: `editor_mepml_scan`, `editor_mepml_tables_stale`, `editor_mepml_columns_place` (the pane's row walk passed in as callbacks), `editor_mepml_style_rendered`); the Editor methods forward, and MepmlBuildCards/MepmlFitCards/MepmlTableLayout/MepmlStyleRendered left the class (no other callers). The grids and cards live in EditorMepmlStyles (`table_grids`, `block_cards`: lists boxed by buffer id; `editor_mepml_table_grids/block_cards`); C++ keeps `mepml_table_grids_`/`mepml_block_cards_` as copies, refreshed by `editor_mepml_host_layout_changed` after a scan that changed them, so OrgTables()/OrgBlockCards() and ui_pane are unchanged. C++ state the scan still reads or fills goes through host hooks in editor_mepml.cpp (members of `EditorMepmlScanHost`, a friend of Editor's): pane widths, the terminal/program runs (listed, then followed to their blocks), the presented page's blocks and alt texts and a run's source fence, the HTML measurer, the link registry (Buffer::org_link_spans), OrgResolvePath, the wrapped-row registry (Buffer::org_table_wrap_rows: the C layout builds an `EditorMepmlWrapRow`, the host converts it and keeps std::hash of the row's text, which TableWrapRowFor checks), MepmlStylesStale. `editor_mepml_absolute_file` is public. Made defined where HEAD had UB: a column whose `\column(` never closed has last_row 0 (HEAD: uninitialised); MepmlColumnsPlace skips a set with no widths (HEAD: min_element of nothing); the include line-number padding is clamped at 0. Evidence at `-O0` (build/c-agent-u, vs a baseline build of the tree before this part, scratchpad u/base): Xvfb replays `rs` (30 checkpoints), `bs` (41), `sheets` (18) and the 2,629-line async-parse scenario matched in state, buffers, saved bytes and screenshots on CPU, and `rs`, `bs`, `sheets` on Mesa GL (sheets: only the message line's LSP path); a new scenario `tw` (59 checkpoints: a grid fixture with header options, callout, aligned/GFM/edge-markup tables, maths in cells, a table wider than the pane, lists, boxes, a rule, an `include=` block; every table row walked, an edit in a cell, three-way split so tables wrap, rows walked in the wrapped tables, the table-wrap toggle, `:w`; test.mepml walked every 23rd row; README.mepml's wide tables in a split) with each checkpoint dumping `mep.ns_decorations` of the scan's namespace matched in state, saved bytes and screenshots; its decoration dumps differed only in order (identical multisets) at the rows after a TeX render landed -- full scan vs patch order -- and a baseline-vs-baseline run of `tw` shows the same order differences at the same rows, so it is timing; `tw` on Mesa GL likewise (screenshots: message line only). An ASan+UBSan build (build/c-agent-u-san, -O1) ran `tw`, `rs` and `bs` with no report from the scan (the one UBSan report, memmove of an empty ListField<Decoration> in Editor::OrgLinkScan via lua_bind l_org_rescan_rows, predates this work); a planted off-by-one in the wrapped-row caret array was caught as a heap-buffer-overflow on the same scenario. Live checks mepml_ui, mepml_run (terminal, prepared program, GUI, web server), mepml_settings, rmd, fold (69), latex_scan and latex_typing (54) passed. Scenario generator: scratchpad u/sc/gen_tw.py. org-doc, mepml doc/style/convert and editor fold/reload/text-object/block-settings suites pass; check_c_headers 1212/0; editor_mepml_scan.c and editor_mepml.c strict C17 under gcc and clang -Werror and x86_64-windows-gnu (zig cc); `all` and mep-amalgam build. Still C++ (unit 2): runs, terminals, GUIs, presentation, include sync (`Buffer::mepml_include_synced`), block settings reload/apply, the Lua bindings; HeaderRuns stays for MepmlToggleHeaderFolds.
  - 2026-12-14, unit 2 part 1 (include sync, block settings, header folds, terminal runs): **include blocks** are C (`editor_mepml_include.c`): BufferCore owns `mepml_include_synced` (the C `MepmlSynced`, sorted by key, freed/copied with the mepml render state; Buffer's std::map is gone), and `editor_mepml_fill_includes`, `_sync_includes_in`/`_out`, `_lines_for_disk`, `_resync_includers_of` and `_replace_rows` (the pane-cursor walk over `projects_` and ClampPositionInBuffer in C) do the work; the pure steps are exposed (`editor_mepml_apply_line_edits`, `_lines_for_disk_of`, `_include_plan`, `_include_write_puts`), and `editor_mepml_parse_lines` is MepmlParseBuffer's rule; ReplaceLinesAt, SetLineAt, ResolveBufferPath, ReloadBufferFromDisk and LspFiletype are host hooks (`EditorMepmlScanHost` statics). **Block settings** are C (`editor_mepml_settings.c`: the specs, `editor_mepml_settings_begin`/`_reload`/`_apply` building EditorSettingRows directly; Editor::BeginMepmlBlockSettings/MepmlSettingsReload/MepmlSettingsApply forward with OrgSettingsHost()). **MepmlToggleHeaderFolds** is C (`editor_mepml_toggle_header_folds`, on the scan's header runs, now public as `editor_mepml_header_runs`; C++ HeaderRuns and TerminalShellFor are gone). **Terminal runs** are C (`editor_mepml_runs.{h,c}`): `EditorMepmlTermRun` (a C EditorTerminalSession; boxed, by ascending id, in EditorMepmlStyles `terms`), start (job_manager_spawn with a C ctx, the vt's OSC colours, the placeholder results), stop, run-at, focus, at-fence, the frame tick (screen text, alt-screen snapshot, results, notification) and their helpers (shell, int option, block for run, run-finished text, steady clock); `Editor::MepmlTermRun`/`mepml_terms_` are gone; MepmlTerminalStop/RunAt/Focus keep their GUI half and call the C; editor_term.cpp's embedded-session lookup, the scan host and the presentation's source-fence lookups read the C runs; new host hooks: highlight rgb, active root, notify. Deliberate difference: blocks of one file with the same first line are written in document order (a stable sort; HEAD's std::sort only matches that below 17 blocks per file). **Fixed** (pre-existing UBSan report): base/cxx_fields.h never calls memmove with a zero count -- erasing from an empty ListField<Decoration> in Editor::OrgLinkScan (via lua_bind l_org_rescan_rows) did memmove(NULL, NULL, 0); every insert/erase there is guarded. Evidence at `-O0` (build/c-agent-w, vs a baseline build of the tree before these changes, scratchpad w/base): a differential harness of the include pure steps against the previous C++ (random documents of include blocks with lines=/region=/dedent over random in-memory files, empty/blank/file-equal/edited bodies, unterminated fences, random prior synced maps; the fill's edit application with out-of-range edits, lines-for-disk, the save plan with its notes, refreshes, per-file grouping and synced map, the per-file write with its notes and written list; scratchpad w/h) ran 170k checks under ASan+UBSan, 509k under clang -O2 and 509k under gcc -O2 with no differences, and caught planted bugs (sort tie order, refresh dropped, edit clamp, tab-only blank lines, write limit); new Xvfb replays matched in state, buffers and saved bytes: `inc` (22 checkpoints: two documents including lib.py/other.py whole, by lines=, by region=, dedented, a missing file; a block grown past lines= and saved (lines=1-3 written on the fence), the file's own buffer opened/edited/saved (includers resync), reloaded after a document save, left unsaved through one, a conflict (lib.py changed on disk under an edited block), a block emptied, undo, :e!) on CPU and Mesa GL with identical screenshots, and `term` (13: an exec block, a failing shell block with rows=/cols=, a sleep stopped, a cat run followed by the scan across an edit above it, focused and typed into, stopped twice, a non-terminal block refused, :w) on CPU and GL -- its only pixel differences are the run timer in the title bar, which a baseline-vs-baseline run shows too; `bs` (41, block settings) CPU and GL, `rs` (30) CPU, `sheets` (18) CPU and GL, the 2,629-line `big_slow` (6) CPU, all identical; `rs` on GL and `tw` (59) on CPU differ only where a TeX render (a maths popup, an `x^2` cell) landed on one side first, and `tw`'s decoration dumps only in order (identical multisets), as recorded for part 5. An ASan+UBSan build (build/c-agent-w-san, -O1) ran `inc`, `term`, `bs`, `rs` and `tw` with no report (its state differences are scroll rows after TeX renders landing late in the slow binary, and one Ctrl chord's timing in `term`); the previous memmove report came from the `bs` run and is gone. Live checks mepml_ui, mepml_run (terminal, prepared program, stop, GUI, web server), mepml_settings, rmd, fold (69), latex_scan and latex_typing (54) passed; org-doc, mepml doc/style/convert/format and editor fold/reload/text-object/block-settings suites pass; check_c_headers 1216/0; editor_mepml_include.c, editor_mepml_settings.c, editor_mepml_runs.c (and editor_mepml.c, _folds.c, _scan.c) are strict C17 under gcc and clang -Werror and compile for x86_64-windows-gnu (zig cc); `all` and mep-amalgam build. Scenario generators: scratchpad w/sc/gen_inc.py, gen_term.py. Still C++ (unit 2 part 2): the GUI runs (`mepml_guis_`: MepmlGuiStart/WebStart/StartImpl/ViewOf/Place/AppOf/GuisEndFrame/GuisTick, MepmlWebServerLine/Exit), the presentation (`present_` and every MepmlPresent*), MepmlSpliceResults, MepmlLatexFragments/LiteralSpans, MepmlParseForExport, Accessibility, the scan host hooks that read those (runs listing/follow for GUIs, present page/context/outputs/source fence, run at fence) and the ones over other C++ state (pane cols, HTML measure, link registry, resolve path, wrap rows, layout copies), and the mepml Lua bindings (`l_mepml_*` in lua_bind.cpp, ~1k lines; `lua_bind_mepml.c` not started).
  - 2026-12-14, unit 2 part 2 (GUI runs, presentation, results/fragments; Lua bindings and Accessibility still to do): **GUI runs** are C (`editor_mepml_guis.c`, declared in `editor_mepml_runs.h`): `EditorMepmlGuiRun` (a C `GuiEmbedApp`, the web view as a borrowed `GuiEmbedWindow`, an `EditorEmbeddedPointer`; boxed, by ascending id, in EditorMepmlStyles `guis`), start (program or web view; the web app's server a job with a C ctx), view-of, place, app-of, end-frame, tick (picture saved as PNG unless a clipped one would lose to the one on disk, output/exit status into the results, notification), the server's line/exit handlers (the address extraction is the pure `editor_mepml_web_address`), and the GUI halves of stop/run-at/focus (`editor_mepml_run_stop/_run_at_row/_run_focus`) and run-at-fence. `mepml_guis_`/MepmlGuiRun are gone from Editor; the runs are freed by `editor_mepml_guis_free` at the top of ~Editor (while gui_backend_ exists, the order HEAD's member destruction gave). `Editor::MepmlGuiAppOf` returns the C `GuiEmbedApp *`; forced fixes: ui_pane.cpp's DrawMepmlGui passes it straight to DrawEmbeddedFrame (one line), editor_exec.cpp's pointer/keyboard loops read the C runs. Host hooks: gui backend (EnsureGuiBackend + UnwrapC), themed web view, ExecAppsTick, RunReservedChord, InvalidateOrgInlineImageTexture. **MepmlParseForExport** is C (`editor_mepml_parse_for_export`: a running GUI block's picture taken for the export). **The presentation** is C (`editor_mepml_present.{h,c}`): `EditorMepmlPresent` (pages are `MepmlPresentationPages`; page sizes/settled pages/auto-started fences sorted arrays in std::map/std::set order), held by EditorMepmlStyles `present` (created on first start; `editor_mepml_present()` returns an inactive state otherwise); start/stop/show-page/math-ready/reveal/goto/fullscreen/caret/scroll/rebuild/tick/keys/source-fence/running-at/run-blocks/take-warm/outputs/context/sheet sources. `present_` is gone from Editor; the inline accessors (MepmlPresentActive/Page/PageCount/Fullscreen/Caret/Showing/Overflow, IsMepmlPresentPane, MepmlPresentViewBuffer) read the C state, so ui_* is unchanged; editor.cpp's five `present_` sites use the accessors. MepmlPresentPlaceScroll keeps the pane walk in C++ (PaneNextDrawnRow/PaneRowSlots) and hands the rows to the C `editor_mepml_present_place`. Host hooks: current pane info, set buffer/cursor/scroll row, SetPaneScrollTop, focus pane, sync mode, create buffer, enter command, Lua DoString, font size get/set, view undo/folds reset, the fit walk (RenderContaining/PaneRowSlots). **MepmlLatexFragments** (`editor_mepml_latex_fragments_of`, used by the preview, the slide reveal and the warm list), **MepmlLiteralSpans** and **MepmlSpliceResults** are C. **Scan host hooks shrunk**: the runs listing/follow (now `editor_mepml_run_refs`/`_run_follow`), present page/source buffer/source fence/outputs/context/presenting and run-at-fence are C calls, no longer hooks. Made defined where HEAD had UB: the export's results splice clamps a range past the end; the splice's "unchanged" test is std::equal's four-iterator form (lengths must match). Evidence at `-O0` (build/c-agent-y, vs a baseline build of the tree before this part, scratchpad y/base): a differential harness (scratchpad y/h) of the LaTeX fragments (random documents of inline/display/multi-line maths, $$ blocks with captions/alt texts, lists, tables), the picture paths and code hash (relative/absolute/dotted file= values, dotfile/extension-less documents), the PNG height sniff and the web-address extraction against the previous C++ ran 82k checks under ASan+UBSan, 246k under clang -O2 and 246k under gcc -O2 with no differences, and caught 6 planted bugs (part columns, caption end row, stem of a dotfile, `]` trimming, rows-owned test, IHDR check); new Xvfb replays: `gui` (21 checkpoints: an exec-gui program finishing with output, one failing with stderr, one stopped (asked, then stopped), focus refused before a window, an edit above a running block, HTML export while one runs, web apps printing an address / none / an unknown language, a plain web page, a deck slide with a live block auto-started and stopped with the presentation, `:w`) matched in state, buffers, saved bytes and screenshots on CPU and Mesa GL; `pg` (37: a deck paged by l/h/space/arrows/BackSpace/Home/End/g/G/C-n/C-p, text +/-/0 with j/k/C-d/C-u scrolling, caret mode with an edit refused, P back, mep.mepml_present_goto/caret, full screen and back, r, q, a source edit then present again, `MepmlPresent full` + Escape, stop by `:b`; each checkpoint appends mep.mepml_present_info() to a file) matched in state, buffers and files at every checkpoint on CPU (three runs) and GL; its one screenshot difference per run is the first slide's maths, the fast preview on the baseline side vs the final TeX render (at p_start or p_prev, varying by run); `inc` (22), `bs` (41), `sheets` (18), `big_slow` (6) identical on CPU, and inc/bs/sheets/rs identical on GL; `term` differs only in the run timer / a notification's elapsed seconds, `rs` CPU only in a maths popup landing late, `tw` only in late TeX renders and decoration order (identical multisets), as recorded for part 1. An ASan+UBSan build (build/c-agent-y-san, -O1) ran `pg`, `gui`, `inc`, `term`, `rs` and `tw` with no report. Live checks mepml_ui, mepml_run (terminal, prepared program, stop, GUI, web server), mepml_settings, rmd (16), fold (69), latex_scan and latex_typing (54) passed. Suites: editor fold/reload/text-object/block-settings, org-doc, mepml doc/style/convert/format, a11y pass; check_c_headers 1217/0; editor_mepml_guis.c and editor_mepml_present.c are strict C17 under gcc and clang -Werror and compile for x86_64-windows-gnu (zig cc); `all`, mep-amalgam and the test targets build. Scenario generators: scratchpad y/sc/gen_pg.py, gen_gui.py. Still C++ in editor_mepml: the Lua bindings (`l_mepml_*` in lua_bind.cpp ~2602-3900 plus l_mepml_citations; `lua_bind_mepml.c` not started), Accessibility (reads PDF/HTML sessions), and the scan host hooks over other C++ state (pane cols, HTML measure, link registry, resolve path, wrap rows, layout copies).
  - 2026-12-14, unit 2 part 3 (Lua bindings, Accessibility): **the mepml Lua bindings** are C: `lua_bind_mepml.c` (scan, folds, block_at, code_blocks, ts_code_blocks, outline, parse_ready, tables_stale, splice_results, terminal/gui/web start, terminal stop/focus, link_at, header_toggle, tab_cycle, raw/view (and doc_view) toggles, present/stop/goto/caret/info/warm, diagnostics, alt popup, and mep.a11y) and `lua_bind_mepml_export.c` (run_cache, export_html, export, export_path, post_script, import, convert_text, citations), straight over the C parse entry (`editor_mepml_parse_entry`), editor_mepml_runs/present/guis, mepml_export.h/mepml_import.h/mepml_convert_format.h and editor_mepml_parse_for_export; 40 functions left lua_bind.cpp (with PushMepmlValue and MepmlExportOptions). Every luaL_check* runs before the first allocation (the C++ order of argument errors kept: web_start checks its URL first, terminal/gui start check 1, 2, 5 before reading the tables; run_cache raises on a non-string output only once the entry is known to be writable, as before, freeing first); a11y's C data lives in a `lua_env_box_new` box. Strings the C++ read as `std::string(const char *)` stay cut at their first NUL. **Accessibility** is C (`editor_mepml_a11y.c`, `editor_mepml_accessibility`): the PDF viewer's cached tree (`pdf_file_accessibility`, borrowed, no copy), an HTML session's DOM, a mepml buffer's parse with imports, else a11y_from_file; `Editor::Accessibility` is gone. Two host hooks were added for C++ state (`editor_mepml_host_link_at` over Buffer::org_link_spans, `editor_mepml_host_video_toggle` = MepmlVideoToggleAtCursor); Editor methods left without callers were removed (MepmlParseForExport, MepmlTerminalStart, MepmlGuiStart, MepmlWebStart, MepmlPresentTakeWarm, MepmlSpliceResults, ToggleMepmlAltPopup, MepmlToggleHeaderFolds, MepmlTablesStale, MepmlPresentStart). Generators: gen_reference_pages output unchanged; gen_lua_vocab changes one row of this area -- mepml_export_html no longer takes the MepmlExportOptions helper's comment as part of its doc (the other rows that differ, chdir/getcwd/ref_*, are other agents' concurrent edits). Open question settled: the `pg` replay's maths screenshots (fast preview vs final TeX render at p_start/p_zero/p_big/p_smaller) flip baseline-vs-baseline too, in each of 4 runs: timing, not the C presentation. Evidence at `-O0` (build/c-agent-ee, vs a baseline build of the tree just before, scratchpad ee/base_mep): a 270-probe scenario (scratchpad ee/probes/mepml.lua: every binding incl. argument errors via pcall, short and wrong-typed arguments, NUL bytes in texts/keys/paths/flags, bogus buffer ids, missing files, a directory as output, unwritable paths; block_at over every row with and without run resolution (use=/id=/cache=, a missing use=), link_at over a grid, tab/header/raw/view/alt toggles, splices, every export format incl. beamer without slides, no-notice, pdf tags, unknown/pdf/mepml extensions, imports of md/html/rtf/pdf/missing, convert_text across formats incl. imports and presentations, run_cache stores/lookups incl. NUL keys, malformed and truncated cache files, a directory entry, invalid ids; a deck presented, paged, caret, full/fill, warm list, stopped; a11y of a mepml buffer, a deck, Markdown, a PDF, RTF, an HTML session, bad ids) matched the baseline byte for byte in probe output, written files (imports, cache entries, every export) and screenshots; the sorted `mep.*`/`mep_*` key/type dump (1,804) is identical; replays: gui, inc, bs, sheets, big_slow, tw identical on CPU; pg differs only in the maths checkpoints that flip baseline-vs-baseline; rs only in a maths popup landing late (m_row7); term only in the run timer and the Ctrl-\ Ctrl-N chord's timing (whether `^N` reaches the `cat` before the chord takes the keyboard back: a build of the baseline plus only this part, against the baseline, gave `^\` on the baseline side in both of two runs and on its own side in one, so both binaries flip). On Mesa GL: gui, inc, bs, sheets, big_slow identical; pg one maths checkpoint (p_smaller), rs the m_row7 popup, term the run timer only, tw one late TeX render and one decoration dump in another order (identical multiset). An ASan+UBSan build (build/c-agent-y-san, -O1) ran pg, gui, inc, term, rs, tw and the probe scenario (byte-identical to the baseline) with no report. Live checks mepml_ui, mepml_run (terminal, prepared program, stop, GUI, web server), mepml_settings, rmd (16), lua_ui, fold (69), latex_scan and latex_typing (54) passed. Suites: editor fold/reload/text-object/block-settings, org-doc, mepml doc/style/convert/format, a11y pass; check_c_headers 1230/0; lua_bind_mepml.c, lua_bind_mepml_export.c, editor_mepml_a11y.c strict C17 under gcc and clang -Werror and compile for x86_64-windows-gnu (zig cc); `all`, mep-amalgam and the test targets build. Task 3 (scan host hooks over other C++ state) found no hook whose state is C yet: pane cols go through CurPane()/ActiveTab()/TextColsForBuffer (the split tree is C structs but the active-tab/float-pane navigation is C++, as editor_view/editor_normal's own `*_host_pane` hooks show), the HTML measurer is `html_measure_` in Editor's C++ part, the link and wrapped-row registries are C++ maps in Buffer (editor_types.h), OrgResolvePath is C++ (editor.cpp), and the grid/card copies exist because OrgTables()/OrgBlockCards() hand ui_* a `const std::vector&`. Still C++ in this item: those host hooks, the C++ views of the parse/styles for C++ callers (MepmlCacheView, MepmlSpansCurrent, MepmlStylesCurrent, DocSheetStyle ...), and the draw-layout helpers in editor_mepml.cpp (HeadingLevelForRow/HeadingStyleForRow, RowHeadroomSlots, InlineMathPadFor, RowMathExtraSlots, WrapLenForRow, MepmlTableImageBoxes, MepmlTabStripLines/Pins, MepmlPresentPlaceScroll's pane walk; ~400 lines DrawPane and the scroll code call), so the item stays [~].
- [x] (after pdf_doc, pdf_text) `editor_pdf.c` (1.5k) -- shared_ptr state refcounted, std::future render a JobTask, sel_quads_pages ordered; editor_reload_test
  - 2026-12-14 (agent f): converted. PdfTextHit (C++ PdfTextMatch, `rects` renamed `rects_pt`), PdfPageLink (PdfLinkAnnot), PdfAnnotOverlay (PdfAnnotDraw) and PdfDescribedRegion (PdfDescribedBox) are pattern 2; the shared document is a refcounted C `PdfDocCore` (atomic count; C++ `PdfDoc` derives from it with no members, `mep_cxx::PdfDocRef` reads like the shared_ptr and converts to one for ui_pdf's picker worker). PdfBufferState/PdfSession are C structs in `editor_pdf.h`, boxed in `EditorState::pdf_buffers_`/`pdfs_` (buffer state refcounted by its sessions); rasters and the per-page selection quads are page-keyed C arrays (sel_quads_pages kept sorted) behind small find/end/->second wrappers; the render is a `job_spawn_task` job. `editor_pdf.c` owns everything (stores, rasters, scroll/zoom, search, caret, selections, annotations and the :w save, reload, auto-reload, all three key modes); `editor_pdf.cpp` keeps forwarders, OpenPdfInPlace, the note-LaTeX cache and `editor_pdf_host_*`. Forced edits elsewhere: ui_pane.cpp (one pointer type), lua_bind.cpp (`const auto *` for PdfFind), agent_rpc.cpp (`.str()`, sorted pane list), editor.cpp (pane close and the save path call C). AnyPdfSessionForBuffer now picks the lowest pane id when the active pane is not on the buffer (was hash order). HEAD's PdfTextUnderAnnot read quads from a destroyed temporary vector (UB); the C keeps the list alive. Evidence: mep and all pdf/editor/a11y/mepml test targets build at -O0; pdf annots/content/document/links/outline/text/writer/font, a11y, editor reload (64)/fold (143)/text-object/block-settings, mepml convert/doc pass; check_c_headers 1196/0 failed; editor_pdf.c and the pdf_*.c clean under gcc and clang -O2 strict. Two Xvfb replays (scratchpad f/replay/pdf.json, 36 checkpoints: scroll/pan/zoom/fit/theme/PageUp-Down/Ctrl chords, PdfNav counts and goto prompt, :pdfsearch n/N/p, pdf_find/goto_match/goto_page, annotate caret motions, visual/yank, leader highlight/note/colour/delete, note editing keys, mouse drag + :pdfhighlight/:pdfnote, wheel, :w, vsplit, pdf_reload; pdf2.json, 14: hover-edit of a file highlight note, hover-delete of a file sticky note, :w with edits+deletes) matched the pre-change binary in every state.dump, buffer, screenshot and the .bak; the saved annotated PDF matches modulo its /M timestamps and /ID (they differ between two runs of the old binary too). Follow-up: a third replay (f/replay/pdf3.json, 7 checkpoints at the default zoom) crosses the page break in a visual selection both ways (17j, v, j, j, $, k, k, <space>h) and matched the pre-change binary, including the cross-page selection text and page from mep.pdf_selection. The C harness f/h/pdf_harness.c (stub hosts, a hand-made EditorState; sessions, worker renders, multi-page selection/yank, search and find, highlights and notes, editing a file note via the caret, deleting a file note, a second pane, save + .bak, reload with keep_view, closing a pane mid-render, teardown) passes under ASan+UBSan, clang -O2 and gcc -O2. ASan found a real leak, now fixed: editor_pdf_add_pending_annot re-initialised the annotation it took, so the highlight/note callers leaked its "Note" icon string; the annotation is now left zeroed.
- [x] (after Stage 9 html_doc + js_engine) `editor_html.c` (1.1k) -- 2026-12-14: HtmlSession/HtmlTextLine/HtmlMatch/HtmlHistoryEntry are C structs in `editor_html.h` (pattern 2; HtmlTextLine/HtmlMatch keep C++ special members for the UI's std::vectors), sessions boxed in `EditorState::htmldocs_`; `editor_html.c` (mep_c) owns the store, page parse/script start-up (C url fetcher; html_doc.h's GetHtmlUrlFetcher now also returns a C-installed hook), history, form fields, clicks/hover, omnibar, `/` find and the Html keys; `editor_html.cpp` keeps forwarders + `editor_html_host_*` hooks (friend EditorHtmlHost). Callers adjusted: editor_mail.cpp (ensure/remove/stop_scripts), agent_rpc state.dump (`.str()`, sorted ids), lua_bind html_find (`auto`), cxx_fields gained StrField::append(sv,pos,n) and ListField::insert(pos,n,v). Recorded difference: OpenHtmlInPlace's dedup by source picks the lowest buffer id when two sessions share a source (was unordered_map order). Evidence (built on a snapshot tree, since the live tree was broken by the in-progress pdf conversion): an 43-checkpoint Xvfb replay (form typing/submit, select stepping, labels, checkbox/radio, page keydown preventDefault, Ctrl chords, j/k/G/gg/zoom, Ctrl-R, `/` find + n/p/Esc, html_find/goto/preview, omnibar editing + Enter navigation, H/L history, Ctrl-E/Ctrl-V and html_view_toggle, wheel/nav-panel/Ctrl-wheel, hover, reload/settle/r/f, a remote page over mep.http_serve) matched the pre-change binary in state.dump, probe files and screenshots except caret-blink columns and Lua os.tmpname names; editor-document-sessions/modal/workspace replays match; FindHtmlMatches differential vs the old C++ 620k cases (ASan+UBSan, clang -O2) 0 mismatches, planted bug caught; gcc+clang strict -Werror. Then on the live tree (build/c-agent-h): the same replay matched again under the software renderer and under Mesa GL (only caret-blink columns and os.tmpname names differ); check_c_headers 1199/0. The 14 html Lua bindings then moved to `lua_bind_html.c` (editor_html_host_preview_match added for the picker preview; reload/navigate share one body); a 30-probe Lua scenario (every binding incl. argument errors via pcall, NUL in a find query, missing files, foreign buffer ids) plus the full replay is byte-identical to the pre-change binary. The anonymous-namespace `Sv` helper is `HtmlSv` (mep-amalgam collision).
- [x] `model3d_doc` + `model3d_blend_import` (moved here from Stage 8) -- Scene/MeshData/Object3D as pattern 2. Both are C now (`model3d_doc.c`, `model3d_blend_import.c`, in mep_c; the .cpp files are gone). The model is one struct per type: Model3DMesh/Vec3/Vec2/Texture/Color/Object/Light/Scene are the C++ MeshData/Vec3f/Vec2f/TextureData/RgbaColorF/Object3D/Light/Scene (aliases; StrField/ListField fields, PrimitiveKind/LightType enum-class fields, C++ value semantics over the new model3d_*_init/copy/free, and the old member functions as forwarders to model3d_mesh_* / model3d_scene_*). The glTF writer builds a C JsonValue in the same member order; LoadModel3DFile, the primitives, lathe, custom meshes, textures and the light read-back are C over the gfx C API. The .blend side keeps BlendImporter and its std::string functions in a C++ shim (the importer setting is an AtomicInt). Forced edits elsewhere: three `.str()` calls (agent_rpc.cpp x2, ui_model3d.cpp), and model3d_blend_import.h's `struct Scene;` forward declaration (now `struct Model3DScene; using Scene = ...`). Evidence: model3d_doc_test.cpp and blend_import_test unchanged and passing at -O0; mep, agent-rpc and model3d/blend tests build; the new files and headers are clean under strict gcc and clang -O2. A differential harness (scratchpad f/m3d: HEAD's model3d_doc.cpp in `namespace old` against the C) runs random meshes through random sequences of all eleven mesh edits, plus random scenes (lathes, custom meshes including invalid ones, groups, lights, descendants, ensure-unique, removals), and compares every array bit for bit and the saved glTF text byte for byte: 3000 seeds under ASan+UBSan and 20000 seeds at clang -O2, all equal. An Xvfb replay (f/replay/model.json: every primitive, two lathes, a custom mesh, transforms, materials, lights, duplicate/mirror/radial/group/parent, all mesh edits through RPC, undo/redo, deletes, `:w scene.gltf`, reopening it through the gfx glTF loader) matched the pre-change binary at all 7 checkpoints, including state.dump, screenshots and the 92 KB saved glTF.
- [x] `editor_model3d.c` (1.55k, after model3d_doc)
  - 2026-12-14 (agent j): converted. Model3DSession is a C struct in `editor_model3d.h` (pattern 2), boxed in `EditorState::model3d_sessions_` (IntMap of Model3DSession *; the editor's std::unordered_map is gone). Its arrays are ListFields to C++ (selection, vertex_selection, camera_keyframes, undo_stack/redo_stack as arrays of whole Model3DScene snapshots); `object_keyframes` is a C array of {object_id, keyframes} tracks kept sorted by id, seen by C++ as Model3DObjectTracksField, which iterates as {first, second} like the unordered_map it replaces (ascending id order; the UI's only use, the video export, saves and restores per object, so order never reached output). `Model3DSession::CameraKeyframe/ObjectKeyframe` are member aliases of the C Model3DCameraKeyframe/Model3DObjectKeyframe. Model3DTool (dual enum, as Mode) and the Model3DCameraParams/LightParams/TransformUpdate/MaterialUpdate records moved from editor_types.h into the same header as C records with MEP_DEFAULT values, which finishes the "core value types" item's model3d part. `editor_model3d.c` owns the store, every edit with its snapshot undo (200-entry cap), the mesh edits, keyframes and their sampling, world bounds and camera fit, the .gltf save, the open path (in-house .blend reader, then the Blender CLI as a `job_manager_spawn` job with C callbacks and a heap ctx in place of the lambda captures), the Model3D keys and the wheel. `editor_model3d.cpp` keeps forwarders and the `editor_model3d_host_*` hooks (find/create/show buffer, `:`, which-key); Model3DSampleCameraAtTime/Model3DSampleObjectAtTime/ComputeSceneWorldBounds are inline shims over the C. Forced edits elsewhere: agent_rpc.cpp (sorted session list from editor_model3d_at, `.str()`, `std::vector<int>(...)` for Ids), ui_model3d.cpp (one `.str()`), editor.cpp (free_all in the destructor, the :w path looks the session up by pointer), editor_office.cpp's `Sv` renamed `OfficeSv` (it collided with editor_pres.cpp's in mep-amalgam). One deliberate difference: sampling a camera/object track at a NaN time (or across a NaN keyframe time) read outside the keyframe array in HEAD (ASan heap-buffer-overflow); the C holds the nearer end. Evidence: everything in build/c-agent-j (Debug -O0) builds, including mep-amalgam and the test targets; model3d-doc, blend-import, editor reload (64)/fold (143)/block-settings/text-object, cad-doc/sketch, view-scene pass; mep-cad-live-test and mep-viewer-live-test pass on Xvfb (mep-cad-sketch-live-test and mep-agent-rpc-test fail identically with the pre-change binary); check_c_headers 1204/0 failed; editor_model3d.c clean under strict gcc -O2, clang -O2 and zig cc x86_64-windows-gnu. Differential harness (scratchpad j/h/m3d_harness.cpp: the pre-port Editor methods on a mock in `namespace old_m3d` against the C on a calloc'd EditorState; random sequences over all 53 entry points with NaN/inf arguments, every return value, session field, both undo-stack ends, status line, camera/object samples and bounds compared after every op; 1 seed in 10 runs 600 ops to reach the undo cap): 1000 seeds under ASan+UBSan, 5000 at clang -O2, 3000 at gcc -O2, 0 mismatches (NaNs compared as equal regardless of sign bit, which varies with codegen at -O1; NaN times excluded as HEAD UB). Mutation check: four of five planted bugs, the undo cap included once long runs were added, were caught. Xvfb replays against the pre-change binary (f/base/mep), software and Mesa GL: f/replay/model.json matched at all 7 checkpoints; the new j/replay/model2.json (23 checkpoints: batch transforms/materials, textures by kind and failing loads, selection, clamped camera set, view toggles, frame-all, orbit/added camera keyframes and time scrubs, object keyframes (move, add/replace, set time), model.renderToImage and model.renderAnimationToVideo output bytes, parents and cycles, cascade duplicate/delete, deep undo/redo, the a/2/g/z/u/Ctrl-R/Ctrl-D/Delete/Escape/BackSpace keys, wheel dolly, `:`, `:w`, a .blend through the in-house reader, then through a fake `blender` on PATH (success, failure with output, and 'auto' falling back from a non-.blend)) matched in every state.dump, screenshot and file except the Blender-converted object's name, which is mkstemp's random .glb name (differs between any two runs).
- [x] (after Stage 6 cad_*, Stage 7 view_scene) `editor_cad.c` (1.2k: part pane, sketcher, viewer)
  - 2026-12-14 (agent j), not started: blocked on the session members, which are still C++ convert-at-the-boundary shims, not C structs: CadSketchSession holds cad::Sketch (a CadSketch plus a C++ SketchPlane, whose face name is cad_naming's C++ EntityName), cad::SketchDiagnosis and std::vector<cad::Sketch::Profile>; CadSession holds cad::CadDocument (std::string title/notes, C++ FeatureTree), cad::Model (C++ topology storage that C only borrows views of) and cad::TessellationMesh; ViewerSession holds view::Scene (std::vector<view::Item{fem::RenderMesh, std::string}>, Labels). ui_cad.cpp, lua_bind.cpp (~35 sites) and agent_rpc.cpp (~35) call the C++ APIs on those members. Prerequisites, each a pattern-2 unit with its own differential: SketchPlane/EntityName (so cad::Sketch can be the CadSketch with member functions), SketchDiagnosis and Profile, CadDocument/FeatureTree/Feature, TessellationMesh, fem::RenderMesh + view::Scene/Item/Label, and cad::Model's storage in C. Then the three sessions can follow the editor_model3d recipe.
  - 2026-12-14 (agent n): prerequisites 1, 2, 4 and 5 done; 3 and 6 remain, then the sessions. Each type below is now ONE struct for both languages (base/cxx_fields.h spellings, value semantics through its C init/copy/free via the new CAD_VALUE_MEMBERS / CAD_VALUE_DEFS(_PRE) macros in cad_math.h; `_PRE` releases what a member's own constructor allocated, e.g. CadFeature's CadSketch): cad::EntityName = CadEntityName (StrField role, ListField<int> neighbours, HEAD's enum classes and Vec3d); cad::SketchPlane = CadSketchPlane (Vec3d fields with HEAD's defaults, Normal/ToWorld/ToPlane members); cad::Sketch = CadSketch (HEAD's members declared in the struct, defined in the shim; moved-from keeps HEAD's empty tables); cad::Sketch::Profile = CadSketchProfile (ListField<Piece> outer, ListField<PodVecField<Piece>> holes); cad::SketchDiagnosis = CadSketchDiagnosis (free_directions read as rows through cad_cxx::MatRowsField); cad::TessellationMesh = CadTessellationMesh (ListField<Vec3d>/<int>; Tessellate* still append like HEAD, via the new cad_tessellation_mesh_append); fem::RenderMesh = FemRenderMesh (ListField<float/uchar/uint>; render_detail::View/Take are now a reference and a move); view::Label/Item/Scene = ViewLabel/ViewItem/ViewScene (builders run the C on the scene itself; the Scratch/SceneView conversions are gone). C API changes that came with it (C++ cannot take these by value from C any more): cad_entity_name_init/capture_face_name/capture_edge_name and cad_plane_from_normal take out-pointers, cad_sketch_plane_default became cad_sketch_plane_init; new cad_entity_name_copy, cad_sketch_profile_init/copy (cad_sketch_profile_free moved from cad_feature.c to cad_sketch.c), cad_sketch_diagnosis_copy, cad_tessellation_mesh_init/copy/append, fem_render_mesh_copy, view_label_*/view_item_*/view_scene_copy. CadFeature got C++ value members (FeatureToC now fills an initialised feature). Two shim bugs the conversion would have introduced were caught by the differential: ReadDxf must pass its plane to cad_read_dxf (HEAD kept it outside the C sketch), and fem_study.h/cad_assembly.h ToC wrote names into malloc'd memory (now cad_entity_name_copy). Forced caller edits: agent_rpc.cpp `.str()` on diagnosis.message and the viewer's units/caption (Json has no StrField overload). Evidence: everything in build/c-agent-n (Debug -O0) builds incl. all 200 test targets and mep-amalgam; unit suites pass: all 19 cad-* (incl. cad-fem-api), fem-render, fem-movie, fem-study, view-scene, editor reload/fold/block-settings/text-object, blend-import (the remaining fem-* suites were still running at handoff: scratchpad n/unit.log); mep-cad-live-test, mep-viewer-live-test and mep-cad-fem-api-live-test pass on Xvfb, mep-cad-sketch-live-test fails identically to the pre-change binary (same output); changed .c files clean under strict C17 gcc/clang -O2 -Werror and zig cc x86_64-windows-gnu. Differential (same driver source compiled against a pre-change snapshot of src/ and against the tree, outputs compared byte for byte; scratchpad n/h): sk_driver (names, planes, random sketches with copies/moves, solve/diagnose/drag, profiles, WriteSketch/ReadSketch incl. mutated text, DXF, placements, extrude/revolve/loft, face/edge names and resolution, attach/reattach, fem targets, mate ends, feature trees and documents) 1000 seeds ASan+UBSan, 2000 clang -O2, 1500 gcc -O2; te_driver (tessellation of random primitives with/without p-curves and odd options, appends, copies, STL round trips incl. mutated bytes) 300/1500/1000; vs_driver (random view::Scene op sequences, every builder, NaN/inf inputs, copies, RenderScene/RenderFrame pixels) 400/2000/1500: 0 mismatches; a planted bug caught by each. Replay n/replay/cad.json (19 checkpoints: sketches through RPC and Lua incl. conflicting/odd constraints, drag, delete, keys; a part with sketch/extrude/cut/revolve features, set/suppress/select/remove, shaded/wireframe/drawing views, STL/STEP/OBJ/glTF/SVG/MEPCAD exports and saves, reopening the .mepcad and the STEP as an import; a Lua-built viewer with part/mesh/line/point/label, camera/time, clear; examples/viewer_modes.lua) vs the pre-change binary, software and Mesa GL: every screenshot and file identical; state.dump identical except CadSession.generation, which ui_cad.cpp bumps once per frame while a part has no triangles (frame-count noise: the pre-change binary against itself differs the same way).
  - 2026-12-14 (agent q): prerequisites (6) and (3) done; the sessions remain. (6) cad::Model *is* CadModel (pattern 2, cad_topology.h): Vertex/Edge/CoEdge/Loop/Face/Shell/Body are the C structs with C++ spellings (CAD_TOPOLOGY_FIELD: Vec3d point, HEAD's Orientation enum class, ListField<EntityId> id lists, StrField names, HEAD's default member values), the seven tables are ListFields (Vertices()/Faces()/... return `const ListField<T> &`), Loop/Face/Shell/Body/Model have value semantics through the new cad_loop/face/shell/body_init/copy/free and cad_model_*; Model's members are HEAD's API, declared in the struct and defined in the shim, running the C on the model itself. CadFace/CadBody `name` became a Str (was char *): storage keeps every byte as HEAD's std::string did, and the C readers go through str_cstr, i.e. exactly the previous port's behaviour. Geometry is C only; CurveAt/SurfaceAt/PCurveAt hand out Curve3/Surface objects from a cache the model owns (`cxx_cache` + `cxx_cache_free`: C never reads it, cad_model_copy starts without one, cad_model_free frees it), keyed by index and C pointer, superseded wrappers kept alive with the model; AddCurve/AddSurface/AddPCurve store a C copy and cache the caller's own object, so CurveAt(i) returns what was added. Differences from HEAD, all invisible to callers found: a Model copy deep-copies its geometry (HEAD shared shared_ptr<const>); the lazy cache makes concurrent CurveAt on one const Model a race (no C++ caller does that; C readers never touch the cache). ModelCView is now a trivial pointer holder (its borrowed per-query tables are gone); BuildInC runs the builder on the model and truncates back on failure (new cad_model_truncate replaces cad_model_pad_to; the cache drops wrappers past the end), EditInC just runs it; a new ModelInput copies an input that is also `out` (CopyBodyInto, BooleanOperation, TransformBody) so the C never reads what it writes, which is what the old copy-and-write-back gave. pcurve_detail::Build and feature_detail::ModelFromC collapsed to direct calls. (3) cad::Feature/FeatureResult/FeatureTree are CadFeature/CadFeatureResult/CadFeatureTree (CAD_FEATURE_FIELD: StrField name/error, ListField sections/bodies/features/results, HEAD's FeatureKind/FeatureCombine/ExtrudeEnd enum classes moved above the structs), FeatureTree's members run the C tree directly (the C++ mirrors, SyncIds and the per-Rebuild FeatureToC/ResultFromC/ModelFromC are gone), Result() returns the tree's own `model`, so references stay valid for the tree's life; new cad_feature_result_init/copy/free. cad::CadDocument is CadDoc (StrField title/notes, new cad_doc_copy); WriteCadDocument runs cad_doc_write on it, ReadCadDocument keeps HEAD's AddSketch/AddFeature replay. Forced caller edit: editor_cad.cpp `.str()` on the document title (ternary with a literal). Evidence (the live tree's mep did not build during this work because of other agents' in-progress editor.h/lua_bind/ui_overlays edits, so executables come from a snapshot tree: src as of 05:59 plus these files; scratchpad q/mksnap.sh): every target incl. mep-amalgam and all 200 test targets builds at -O0 (snapshot), the cad/fem/view targets also in build/c-agent-q; all 19 cad-*, 21 fem-*, view-scene, blend-import, model3d-doc, sheet-view, editor reload (64)/fold (143)/block-settings/text-object pass, unchanged; mep-cad-live-test, mep-viewer-live-test, mep-cad-fem-api-live-test pass on Xvfb, mep-cad-sketch-live-test fails with output identical to the pre-change binary; check_c_headers 1209/0 failed; changed .c files (cad_topology, cad_feature, cad_doc, cad_assembly, cad_boolean, cad_modify, cad_naming, cad_pattern, cad_step_write, fem_study) clean under strict C17 gcc -O2, clang -O2 and zig cc x86_64-windows-gnu. Replay n/replay/cad.json (19 checkpoints, screenshots, the saved STL/STEP/OBJ/glTF/SVG/MEPCAD files) vs the pre-change binary, software and Mesa GL, after (6) and again after (3): identical except CadSession.generation (frame-count noise, as before). Differential (q/h, the same driver source against the pre-change snapshot and the tree): new md_driver (random primitives incl. failing ones, hand-made topology with bogus ids and NUL-bearing names, p-curves, Get*-pointer mutations, copies/assignment/moves, every query over every id incl. out of range, CurveAt/SurfaceAt/PCurveAt evaluation and pointer stability, CopyBodyInto/TransformBody/BooleanOperation including into the input model itself, tessellation, STEP write + read into a non-empty model, STL, Validate) 300 seeds ASan+UBSan, 2000 clang -O2, 1000 gcc -O2: 0 mismatches; planted bug (face copy truncating names at NUL) caught; n's sk_driver (sketches, feature trees, documents) 300 ASan+UBSan / 1500 clang -O2 / 800 gcc -O2, te_driver 200/1000/500, vs_driver 200/1000/800: 0 mismatches; planted bug in ReadCadDocument (sketch suppression dropped) caught by sk_driver.
  - Remaining: the three sessions (editor_sessions.h CadSketchSession/CadSession/ViewerSession) as C structs boxed in EditorState (IntMaps of pointers, like model3d_sessions_) with editor_cad.c, following editor_model3d. Every member type is now a C struct C++ reads as before: CadSketch, CadSketchDiagnosis, CadSketchProfile (sessions' std::vector<Profile> -> ListField), CadDoc, CadModel, CadTessellationMesh, ViewScene; the rest is Vec2d/Vec3f/ints/strings/id vectors. Callers: editor_cad.cpp (19 map uses; becomes forwarders + editor_cad_host_* hooks), editor.h (3 map members), agent_rpc.cpp state.dump (3; sort the session lists by id), editor.cpp (1), lua_bind.cpp (~35 sites through the Editor getters), ui_cad.cpp (another agent's: forced fixes only). editor.cpp WantsFullFrameRate reads viewer `playing`.
  - 2026-12-14 (agent s): converted. CadSketchSession, CadSession and ViewerSession are C structs in the new `editor_cad.h` (pattern 2; MEP_CAD_FIELD: ListField profiles/pending/selections/imported_bodies/failed_features, StrField message/source_path/script_path, CadSketchTool and CadView as dual enums moved there from editor_sessions.h; C++ construction/copy/destruction deleted), boxed in three new EditorState IntMaps (`cad_sketch_sessions_`, `cad_sessions_`, `viewer_sessions_`; the editor.h unordered_maps are gone). `editor_cad.c` (mep_c) owns the stores, every sketch edit with its re-solve/profile refresh, pick and fit, the part pane's open (.mepcad replayed through add_sketch/add_feature as HEAD's ReadCadDocument did; STEP/IGES), save, rebuild, feature edits, exports (STEP/STL/OBJ/glTF/SVG/.mepcad), camera, summary, the viewer camera/time/play/script runs (calling lua_env_* directly; the session is found again after every Lua call), and the keys of all three modes; the dimension prompt is an EditorPromptCallback with a heap ctx. `editor_cad.cpp` keeps forwarders and the `editor_cad_host_*` hooks (current/create/show buffer, filename/modified, current filename, `:`, which-key, prompt, the LuaEnv) through a friend `EditorCadHost`. Forced edits elsewhere: agent_rpc.cpp (state.dump `SortedSessions` over the C stores, sorted by buffer id, replacing the now unused SessionList; `.str()`/`std::vector<int>(...)` for Json), editor.cpp (WantsFullFrameRate via `editor_cad_viewer_any_playing`, `editor_cad_free_all` in the destructor), editor_model3d.cpp (IsCadSketchBuffer moved to editor_cad.cpp), ui_cad.cpp (one `std::vector<cad::SketchId> &` became `mep_cxx::ListField<int> &`); lua_bind.cpp compiled unchanged, so its CAD/viewer bindings were left there (not moved to a lua_bind_cad.c while other agents edit that file). Deliberate differences: Delete/Backspace in the sketcher deletes every selected entity (HEAD range-for'd over the selection it erased from inside the loop, UB that in practice skipped every other entity); `:w`/ViewerScriptSaved re-runs bound viewers in ascending buffer id (HEAD: unordered_map order); opening a directory named like a CAD file reads it as empty and reports the parse error (HEAD's istreambuf read threw std::ios_failure into the frame-level catch); an export whose file opens but whose write fails still reports "written", as HEAD did. Evidence: build/c-agent-s (Debug -O0) builds mep, mep-amalgam and all 200 test targets; check_c_headers 1212/0 failed; editor_cad.c clean under strict C17 gcc -O2, clang -O2 and zig cc x86_64-windows-gnu; all 19 cad-*, the fem-* suites, view-scene, blend-import, model3d-doc, sheet-view and editor reload/fold/block-settings/text-object pass; mep-cad-live-test, mep-viewer-live-test, mep-cad-fem-api-live-test pass on Xvfb, mep-cad-sketch-live-test fails with output identical to the pre-change binary. Replays vs q/after3/mep: n/replay/cad.json software matched completely (generation included), Mesa GL identical except CadSession.generation (frame-count noise); tools/replay/editor-graphics-sessions.json matched in software and GL. Differential (scratchpad s/h/cad_harness.cpp: the pre-port Editor methods on a mock Ed in `namespace old_cad` against the C on a calloc'd EditorState, gfx input and lua_env_* mocked identically for both (scripted DoFile/on_frame that add scene items, register callbacks, open new viewers mid-call and fail); random sequences over every entry point incl. NaN/inf/huge arguments, bogus ids, NUL-bearing names and paths, keys and prompt answers, composite part builds with all six exports and reopening the written .mepcad/.step; after every op a canonical dump of all sessions (sketch tables bit-exact, diagnosis, profiles, documents, models, tessellations, scenes), status, mode, buffers, host events, Lua log, return values and written files is compared; HEAD-only UB/order patched in the harness copy as above): 400 seeds ASan+UBSan, 1500 clang -O2, 2000 gcc -O2 (each seed 120 ops, every tenth 360), 0 mismatches. Planted bugs (selection not forgetting a deleted entity's points; viewer zoom clamp 1e-4 -> 1e-3) both caught.

### `editor` -- the dispatchers and the end of the class

- [x] `editor_normal.c` (2.3k) -- mod1 + normal mode; after motion/insert/visual
  - 2026-12-14 (agent dd): `editor_normal.{h,c}` (mep_c) + `editor_normal.cpp` (host hooks, `friend struct EditorNormalHost`). C owns: mod1 (IsMod1Down/Mod1KeyPair/Mod1Name/ConsumeMod1Tap/SetMod1, HandleMod1Shortcuts, HandleTabShortcuts), the Normal input loop (Ctrl chords and the Ctrl-C chord family, Escape, Enter routing, the held-motion pacer), HandleNormalChar/TryBufferKeyHook/TryLuaMapping, all of DispatchNormalKey (register/count prefixes, f/t, marks, r, the z fold family on editor_fold_*, ZZ, q/@ macros, g/[/] prefixes and their Lua tables, operator-pending incl. text objects and dn/dN, the single-key switch), ProcessNormalKey, `.` repeat, macros, ClampCursor and LineLen (Editor methods are forwarders). State moved into EditorState: `mod1_` (dual enum EditorModKey; `Editor::ModKey` is an alias), `motion_repeat_` (EditorMotionRepeat), `pending_op_start_`, `last_visual_anchor_/cursor_`, `replace_overwritten_`, the `.`/macro key lists as ListField<int>/EditorKeyList (`macros_` became 26 a-z slots; only a-z were ever recorded or played), and every key table: mod1/normal/visual/g/visual-g/bracket mappings as StrMaps, the four SetBufferOn* hook tables as IntMaps (all lookup-only, so unordered_map order never mattered). Host hooks (query/action enums + apply_operator, operator_search, lua_command) cover what is still C++: mode entries, undo, paste, search, panes/tabs/workspaces, org/notebook/mail/mepml/dashboard services, `o`/`O`'s filetype indent (IsLispFiletype/LispNewlineIndent now `editor_internal::`). Bridge: editor_register_{g,visual_g,bracket_prev,bracket_next}_mapping, editor_set_mod1, editor_mod1_name, editor_mod1_down moved out of gen_editor_bridge.py into editor_normal.c; the generated bridge header includes editor_normal.h (regenerated output differs only by those). editor_exec.cpp's reserved-chord lookups use editor_mod1_mapping. Evidence (build/c-agent-dd, Debug -O0): mep, all, mep-amalgam and the editor test targets build; editor fold (143)/reload (64)/text-object/block-settings pass; check_c_headers 1226/0; editor_normal.c clean under strict gcc, clang, zig cc x86_64-windows-gnu and emcc. Xvfb replays vs the pre-change binary (scratchpad dd/gen_keys.py: seeded random key strings, each ending in Escape x2 and a mode/cursor/registers/marks/folds/search + buffers checkpoint, screenshots every tenth): 210 sequences (40 Normal, 40 Visual, 40 Insert/Replace, 80 mixed with Ctrl chords, searches with operators, macros, `.`, gv/gU/zM..., one batch on a .c file) matched byte for byte, plus tools/replay/editor-modal.json. With editor_view.c added (binary dd/new2): all 21 tools/replay/*.json scenarios matched (software) except pres-corpus's two checkpoints, which differ only in a 2x17 px caret-blink box (the known fmod(GetTime(),1) flake); keys-mixed-14 and view-scroll matched under Mesa GL; an ASan+UBSan build (build/c-agent-dd-san, -O1) replayed keys-mixed-14/keys-normal-11/view-scroll matching, with no sanitizer report; live checks fold, utf8_motion, symbol_picker, lua_ui, sheet, pdf, tab_buffer_move, run_timer, mepml_ui and rmd pass; tools/bench_live.py (software, alternating, 2 rounds each) shows no regression beyond the shared machine's noise on cpp_2k/org_20k/org_images frame times. mep-agent-rpc-test fails at line 205 (`!watcher_events.empty()`) with both the pre-change and the new binary (once the new one got further, to 642's README.md workspace scoping, with the old scratch cwd); not a regression of this unit.
- [~] `editor_view.c` (1.8k) -- HandleInput dispatch, pane slots, scroll, wheel, ShutdownMedia, Tick functions
  - 2026-12-14 (agent dd), first unit: `editor_view.{h,c}` (mep_c) + `editor_view.cpp` (host, `friend struct EditorViewHost`). C owns HandleInput (ticks, wheel + embedded pointer, key-filter mode drop, mod1/tab chords, presentation/mail-html precedence, Normal straight to editor_normal_input), ShutdownMedia (all C calls), TickWorkspacePersistence, PaneNextDrawnRow/PrevDrawnRow, PaneSlotOffsetOfRow, SetPaneScrollTop, ScrollPaneBySlots, ScrollFigureStep, ScrollHalfPage/FullPage/CursorTo, WheelSteps, WheelScrollTextBuffer, WheelHoverRetargetAllowed, HandleMouseWheel (hover retarget on the C layout tree), DispatchMouseWheel. Still C++ behind hooks: the per-mode input switch and non-text wheel targets (their handlers are C++ methods), PaneRowSlots/PaneFigureSlots/RenderContaining/OrgLatexRenderForRow (they read Buffer's C++ org caches: org_table_wrap_rows, and mepml helpers in editor_mepml.cpp), WheelModeForBuffer, WheelScrollSidebarById. Not started: UpdateScrollForPane (~380 lines; needs the row-measure hooks above plus MepmlPresentPlaceScroll/MepmlTabPins), VirtualLineStep/Activate (MepmlVirtualBlockForRow). The other Tick functions live in their areas (collab, exec, mepml, mail, pdf, org_render) and are C or forwarders there. Evidence: as editor_normal plus tools/replay/*.json all matched (software) and a scroll/wheel scenario (dd/sc/view-scroll.json: Ctrl-D/U/F/B, zz/zt/zb, wheel in one and two panes with hover retarget, folded org, `:set wrap`, wheel in Visual and on the command line; 24 checkpoints with screenshots) matched software and Mesa GL.
- [ ] Buffer fully C (`struct Buffer : BufferCore {}` becomes a typedef); `editor_bridge.cpp` empty and deleted
  - Inventory 2026-12-14 (agent dd): Buffer's C++-only members are `footer_hint`/`footer_hint_hl` (std::string; editor.cpp, ui_pane.cpp), `org_table_wrap_rows` (unordered_map<int, OrgTableWrapRow{vector<OrgTableWrapLine>, vector<OrgTableWrapPos>, vector<OrgTableWrapRun>}>; editor.cpp, editor_mepml.cpp, ui_pane.cpp), `org_link_spans` (unordered_map<int, vector<OrgLinkSpan{std::string target, display}>>), `org_lsp_status_rows` (unordered_map<int, OrgLspStatus>), plus the member aliases and LineCount/UndoDepth/ResetUndo. The org ones belong with the org/mepml agents' render work; the footer pair is a pattern-2 StrField move. editor_bridge.cpp still has ~325 forwarders. The Editor class still holds ~92 C++ data members (picker/sidebar/whichkey/completion/hover/search/command history/org caches/snippets/dap/lua_ and lua_commands_ ...), and editor.cpp is 16.3k lines.
- [ ] `editor.h` only the shim; `editor_block_settings_test.cpp` (136), `editor_fold_test.cpp` (1.3k), `editor_reload_test.cpp` (545), `editor_text_object_test.cpp` (326) become C

### `lua` (bindings follow their areas)

- [x] `lua_lsp_vocab.{cpp,h}` (1.7k) -- lua_lsp_vocab.c, generated: tools/gen_lua_vocab.py now emits C (static table, C header); the table is the old one byte for byte
- [x] `lua_parse.{cpp,h}` (2.0k) -- lua_parse.c (LuaNode/LuaVar tree in the result's arena; errors longjmp, lexical ones to the scanner loop, parse ones to the statement being recovered). Full tree dumps (every node, var, comment, error, global, with positions and FormatError) diffed vs HEAD: 9,207 system/embedded/kBuiltin .lua files, 6,000 mutants, 13 limit files (nesting, 200 locals, 255 upvalues, goto/label), 0 differences (ASan+UBSan, -O2); planted bug caught. No C++ caller left (lua_lsp is C), so no shim
- [x] `lua_format_walk.h` (285) -- C: one lf_walk(kind, node, ...) for the templates, plus lf_first_tok/lf_last_tok and their path-copying _mut forms (in lua_format_cst.c); see lua_format
- [x] `lua_lsp_meta.{cpp,h}` (1.1k) -- lua_lsp_meta.c (refcounted LmModule, arena-held; std::filesystem parent_path reproduced exactly, checked on 5,650 odd paths); shim for lua_lsp_test.cpp. Diffed vs HEAD: 3,261 stub-like files + 3,000 mutants (every class/enum/member/Members lookup, all hovers and signatures) ~2.7M comparisons, 60k type strings, .luarc.json/.jsonc + MEP_LUA_LIBRARY dirs/find over 13 doc paths: 0 differences; planted bug caught
- [x] `lua_format_cst.{cpp,h}` (1.4k) -- lua_format_cst.c; immutable arena-held nodes shared between trees (a C++ deep copy is a shallow copy plus a copied path to the edited token), parse errors longjmp; see lua_format
- [x] `lua_format_internal.h` (463) -- C header; templates over node types became functions taking an LfNodeKind; see lua_format
- [x] `lua_format.{cpp,h}` + `lua_format_test.cpp` (1.5k) -- lua_format.c in mep_c, C API lua_format(StrView, const LuaFormatOptions *, LuaFormatResult *); luafmt::Options is the C struct (MEP_DEFAULT), luafmt::Format a shim. Diffed vs HEAD (ok/text/error/line, byte for byte) under ASan+UBSan and at -O2: 15,243 system .lua files x 10 option sets + idempotence + 2 reflows, 6 mutants each (trivia/token insertion, deletion, byte noise, reflow), 111 embedded chunks (src/embed + 82 kBuiltin*) x the 200-combination option matrix and 20 mutants each, 137 pathological nesting/edge files x 200 combinations, 20k random programs: ~640k comparisons, 0 differences; a planted off-by-one gave 333. Work budget exhaustion longjmps out as the C++ threw. Peak memory on a 1.8 MB table file matches HEAD (1.9 GB) by freeing the trees before the self-check. mep-lua-format-test unchanged and passing
- [x] `lua_format_expr.cpp` (1.0k) -- lua_format_expr.c; see lua_format
- [x] `lua_lsp.{cpp,h}` + `lua_lsp_test.cpp` (3.4k) -- lua_lsp.c in mep_c (LuaLspDoc opaque; hits sorted with sort_like_std, maps iterated in std::map order); C++ shim keeps the old API for the test (unchanged, 152 checks pass). Diffed vs HEAD (lua_parse/meta/format/vocab HEAD copies alongside): 15,220 files (system, embedded, kBuiltin, mutants) with diagnostics, symbols, folds, luac, format at two widths, and 25 hover/signature/definition/references/prepare-rename/rename + 3 completion positions each, ~4.9M comparisons; 199 LuaCATS-stub-backed docs (MEP_LUA_LIBRARY) 152k comparisons: 0 differences, planted bug caught. HEAD UB guarded in both: signature help indexed line_starts past the end for a line beyond the document, and `line - 40` overflowed for INT_MIN
- [x] `lua_lsp_server.cpp` (581) -- lua_lsp_server.c, the C executable mep-lua-lsp (links m). HEAD and C binaries on 800 identical stdin LSP sessions (random requests/positions incl. out-of-range and non-numeric, edits, closes, malformed frames/JSON, odd ids, stub-backed docs), --lint on 3,000 files in 15 batches, --luac-check, stdin/unreadable/bad-arg modes: stdout and exit code identical (ASan+UBSan)
- [~] prep (C++, pure moves): lua_env.cpp splits into the LuaEnv core (~0.6k) and `lua_bind_<area>.cpp` files mirroring the editor areas, each a `luaL_Reg` array registered in kMepFuncs's original order
  - 2026-12-14: the core left for `lua_env.c`; everything else is `lua_bind.cpp` (the C++ bindings, kMepFuncs and `lua_bind_register()`), which areas leave one at a time straight into `lua_bind_<area>.c` instead of via an intermediate C++ split. kMepFuncs stays one table in its original order (registration order is not observable anyway: Lua's string hash is seeded per run, so `pairs(mep)` order differs between two runs of the same binary). tools/gen_reference_pages.c, gen_lua_vocab.py, new_language.py and amalgamate.c read `src/lua_bind.cpp` now; once bindings move to .c files those generators must also scan `src/lua_bind_*.c` for doc comments.
- [x] `lua_env.{c,h}` core -- before the editor area units (every area calls CallRef*/UnrefFunction); C++ `LuaEnv` shim class. `LuaEnvState` (lua_State, EditorState, frame hook refs, hook-profile StrMap/IntMap) is a C struct; `class LuaEnv : public LuaEnvState` forwards every method, and only the two Json-typed calls stay C++ (in lua_bind.cpp). The registry now holds the `EditorState *` (C++ casts back to `Editor *`); `lua_binding_editor` is C. Hook stats keep insertion order and are sorted as before (ties were unordered_map order, now first-seen). Evidence at `-O0`: a sorted dump of every `mep.*`/`mep.git.*` key and type and every `mep_*` global (1,804 entries) identical to the pre-change binary; a hooks replay (hook_profile locations of all ~100 builtin hooks, a one-shot hook dropped after returning true, a hook registered from inside a hook, an erroring hook, reset, org_todo_keywords with a non-string entry) identical; all four tools/replay scenarios matched; fold (69), lua_ui, symbol_picker and run_timer live checks passed; editor fold/text-object/block-settings/reload suites passed; check_c_headers 1158/0.
- [~] `lua_bind_<area>.c` -- one per area, with or right after the area (~13k code lines in all); rule: every luaL_check*/luaL_error before any allocation (a longjmp leaks a Str)
  - 2026-12-14: `lua_bind_notify.c` (5), `lua_bind_theme.c` (3), `lua_bind_complete.c` (completion and snippet, 10) and `lua_bind_overlay.c` (float pane, preview float, hover, 11) are C; the C++-only editor calls go through new `editor_bridge.h` entries (tools/gen_editor_bridge.py), each binding's doc comment moved with it, and tools/gen_reference_pages.c and gen_lua_vocab.py now read `src/lua_bind_*.c` as well as lua_bind.cpp. Evidence at `-O0`: the sorted `mep.*` key/type dump, the modal and workspace replays, and a 70-probe scenario (every moved binding incl. its argument errors via pcall, toast levels, unread counts, the notification panel, every theme, completion_rank ordering ties/priorities/limits/NUL texts/non-table items, snippet splice/jump/choice/info, preview float with an action and a number hint, float pane open/close) byte-identical to the pre-change binary. completion_rank keeps its keys in a userdata and its texts in a scratch table, so an item's __index error leaks nothing; snippet_splice checks every body line before allocating.
  - Then `lua_bind_sidebar.c` (25), `lua_bind_picker.c` (8 of 11; open/set_items/set_preview wait for PickerItem/PickerHlSpan to be C), `lua_bind_edit.c` (lines, cursor, modes, commands, mappings, leader: 23) and `lua_bind_layout.c` (panes, splits, tabs, layouts, bars: 42). Evidence: two more replays against the pre-change binary, byte-identical -- 72 sidebar/picker probes (docked, focused, popout, tab groups, help, widget ids, every argument error) plus state and screenshot, and 120 editing/layout probes (incl. split/swap/maximize/tab/bar toggles) plus state, workspace session JSON and screenshot; the key dump, modal and workspace replays still match.
  - Then `lua_bind_buffer.c` (buffers, per-buffer hooks and flags, decoration namespaces, epochs: 34): 60 probes incl. save/reload/delete, state, saved file bytes, session JSON and screenshot identical to the pre-change binary. Full pass on that build: all eight scenario replays above and the four tools/replay scenarios matched; fold (69), lua_ui, symbol_picker, run_timer, tab_buffer_move live checks passed; editor fold/text-object/block-settings/reload suites passed; sheet's "double-click on the edge autofits" failed twice at load average ~11 and passed 5 of 5 reruns at lower load (the pre-change binary passed 3 of 3), a timing flake in a path these bindings do not touch; check_c_headers 1171/0. mep-gen-reference-pages over the split sources differs from the pre-split generator on two api-ui.org rows only (hover_close, ns_decorations): in the old single file the greedy @brief scan ran from hover_close's brief past ns_decorations' brief, so both fell back to their `//` lines; apart, both now take their @brief, as every other row does. (help/ was already stale against both generators.)
  - Then `lua_bind_spell.c` (8), `lua_bind_hooks.c` (editor-wide hook refs and inline suggestion, 8), `lua_bind_misc.c` (confirm, termsend, env/direnv, file preview, projects, quick jump, title bar, ...: 25) and `lua_bind_format.c` (the 21 formatters with C APIs: python, cpp, r, maxima, nix, ocaml, apl, ruby, nim, java, kotlin, go, julia, fish, fortran, cobol, tcl, octave, gap, lua, js). Evidence against the pre-change binary, byte-identical: 525 formatter runs (21 languages x the examples/language file or an inline sample, its first half, a broken tail, empty and binary garbage x five width/spec sets incl. out-of-range and wrong-typed values, ts/tsx dialects) plus each formatter's argument errors, and 90 spell/hook/misc probes; the key dump, hooks, b1-b4 and the four tools/replay scenarios all still match; editor fold/text-object/block-settings/reload suites pass; fold (69), lua_ui, symbol_picker, run_timer, tab_buffer_move, cpp_ui and cobol_ui live checks pass. tools/gen_reference_pages.c now ends a one-line `/** @brief ... */` at its own `*/` (it used to run on into the next block, which the split exposed); against the pre-split generator 19 rows change, every one from `--` or code-spliced text to the binding's own brief.
  - Still C++ in lua_bind.cpp (for later passes): formatters without a C API or behind out-of-line C++ shims (bash, sql, clojure, vb, php, perl, swift, pascal, zig, rust, scheme, crystal, csharp, c, lisp) and format_mepml (fork B's area);
  - Then the span/item/decoration readers: `lua_bind_decoration.c` (deco_add, buffer_deco_add, ns_decorations), picker_open/set_items/set_preview (`lua_bind_picker.c`, which also exports the shared span reader), hover_show and hover_text_width, sidebar_set_parent/set_preview/default_cols, file_preview_text (17). Lists read from Lua live in a GC-backed box (`lua_env_box_new`/`lua_env_box_free` in lua_env.c), so an argument error midway leaks nothing; each such binding pads the stack to its last argument first, since a box pushed at a missing argument's index would otherwise be read as that argument (found by the short-argument probes: `picker_set_preview(text, spans)` failed with 'got mep.box'). The decoration reader keeps string fields on the Lua stack until every luaL_opt* check has run. Evidence: 60 probes (every decoration field incl. NUL-containing and number strings, swatches, wrong-typed fields, bad buffers; picker items as strings, tables, numbers, missing display/data, span edge cases; previews, hover, sidebar parent/preview, file preview, each with short and wrong argument lists) plus state and screenshots byte-identical to the pre-change binary; all earlier probe scenarios and the four tools/replay scenarios still match; symbol_picker, fold (69) and lua_ui live checks and the four editor suites pass.
  - Then jobs and http (10): `lua_bind_job.c` (job_start/write/close_stdin/kill/is_running, defer) builds C `JobCallbacks` closures (a malloc'd ref record with `ctx_free`) and `JobTask`s directly, including the in-house git and builtin ripgrep routes (the RgOptions from rg_parse_args go straight to rg_run instead of round-tripping through the C++ Options, which carried every field); `lua_bind_http.c` (http_get/serve/stop/servers) keeps the server registry as a C array, freed at exit as the C++ function-local static was. Evidence: a job scenario (stdout/stderr/exit codes, env incl. non-string keys, default and explicit cwd, in-house git, git with env (CLI), builtin rg incl. --files, an unsupported rg flag falling back to the binary, missing program, stdin write/close, kill, defer fire/cancel/negative, argument errors) and an http scenario (serve/reuse/explicit port/bad dir, servers listing and request counts, get 200/404/bad URL, stop by port and all, argument errors) byte-identical to the pre-change binary; every earlier scenario, the four tools/replay scenarios, the four editor suites and the fold, lua_ui, symbol_picker, run_timer and tab_buffer_move live checks pass.
  - Then pres and office (20: `lua_bind_pres.c`, `lua_bind_office.c`, over fork E's editor_pres.c/editor_office.c; pres_color normalizes the colour after every check), sidebar_create/set_sections/set_tabs (the Lua tables become a C `SidebarPayload` directly; `Editor::SetSidebarPayload` is split out of the former SetSidebarSections, the notification panel builds its payload the same way, and the C++ SidebarSection/SidebarWidget transport structs and SetSidebarSections are gone -- their field documentation moved to editor_sidebar.h), and the LSP/DAP client (9, `lua_bind_lsp.c` + `lua_json.c`): the shared_ptr client state is a refcounted C record (one reference for the client registry, one for the job/TCP callbacks via `ctx_free`), messages are C JsonValues (same insertion order, so the wire bytes are unchanged) and the Lua side goes through C `lua_push_json`/`lua_to_json` with the same null/empty-array sentinels. One recorded difference: the requests still pending when a server exits are failed in request-id order; HEAD fired them in libstdc++ unordered_map order. Also found: HEAD's office_reload on a directory let a C++ exception (basic_filebuf underflow) escape through the Lua C call; the C version reads nothing and reloads empty, so that case was dropped from the comparison. Evidence: pres (60 probes incl. every shape kind, styles, colours, geometry, undo/redo, info dumps, non-pres errors) and office (theme toggles, reload, missing and empty files) with state and screenshots; sidebar sections (every widget field, spans, refs, wrapping, images rows, bad elements, unknown sidebar), tabs and the notification panel with screenshots; and an LSP/DAP session against a scripted server (split and back-to-back frames, a malformed header, notifications with and without params, server requests answered with and without a handler, DAP responses/events/reverse requests/failures, pending requests at server death and at lsp_stop, a missing server binary, argument errors) -- all byte-identical to the pre-change binary except the recorded exit order.
  - Then the C areas' models (144, build/c-agent-aa): `lua_bind_model3d.c` (41 mep.model_* + model3d_set_blend_importer, straight over editor_model3d.c/model3d_doc.c), `lua_bind_cad.c` (21 sketch_*, 17 cad_*, 18 view_* over editor_cad.c, view_scene.c and cad_fem_api.c -- the viewer builders now hand the session's C CadModel/FEM results to view_scene_add_* directly instead of the C++ copy-and-convert-back), `lua_bind_notebook.c` (30; the kernel registry, figure export and per-cell kernel/language helpers still C++, reached through 12 new editor_bridge.h entries -- the bridge header now includes editor_notebook.h) and `lua_bind_pdf.c` (16 incl. pdf_rasterize and pdf_note_latex_done; 2 bridge entries for the picker's doc preview and the note-LaTeX map). Integer lists read from Lua are validated in a first pass and copied in a second, batch tables go into GC-owned userdata, and pdf_page_png frees its pixels before re-raising a bad crop argument, so no argument error leaks. Found and fixed: `Editor::NotebookCellLspContext` kept a reference into `spans` across NotebookCellLanguageAtRow (which refreshes and can reallocate them) and returned freed memory -- base vs base already differed there (mep.notebook_lsp_context first_row 25448 etc.); the span bounds are now copied first. Evidence at -O0, byte-identical to the pre-change binary (state, probe output, written files, screenshots): model3d (170 probes: every binding, primitive names incl. case/NUL, transforms/materials batches with bad elements, mesh edits, undo/redo), cad (180: sketch geometry/constraints/selection/solve/profiles, part features/export/save/reopen, viewer camera/time/caption/lines/points/labels/meshes, view_add_part/result/mode over a real static and modal FEM solve, on_frame), notebook (259: an .ipynb with every output kind and a PNG, set_kernels incl. a raising __len, cell edits, a script kernel run, open_figure, an .Rmd; identical apart from the two lsp_context lines that were the UB above) and pdf (139: a generated outlined 3-page PDF, find/preview/goto, page_text/quality, page_png scales and crops incl. bad crop args and a blank page, reload/missing/bad, rasterize, a scanned and a degenerate fixture); the sorted `mep.*`/`mep_*` key dump (1,804) and the editor-modal, editor-workspace, editor-document-sessions, editor-graphics-sessions, pdf-picker and texture-corpus replays match; mep-cad-live-test, mep-viewer-live-test, mep-cad-fem-api-live-test and the editor fold/text-object/block-settings/reload, notebook-doc, model3d-doc, cad-sketch, cad-doc suites pass (mep-cad-sketch-live-test's mouse-rectangle check fails identically on the pre-change binary); fold (69), lua_ui, symbol_picker, cpp_ui, rmd, latex_typing (54) and pdf (38) live checks pass; check_c_headers 1224/0; strict C17 gcc+clang -Werror and zig x86_64-windows-gnu compile clean; gen_reference_pages output identical; gen_lua_vocab differs on two rows only, both a misplaced comment fixed (sketch_new no longer takes the Part F.5 banner as its doc; native_file_dialog takes its own @brief instead of pdf_fit_page's stray comment).
  - Remaining in lua_bind.cpp (296 binding functions): org (86 incl. roam/agenda/babel/clock/latex/images and the buf_* latex/image rows, md_*, ref_*), mepml (39, fork B), the C++-backed formatters (16), and misc ones still on C++ helpers (fs_*, settings, git CLI, ctest/test_protocol, ui_input/select, l_cad_fem_call with its Json, print, ...).
  - Then org (109, build/c-agent-cc): `lua_bind_org.c` (82: rendering toggles and scans, the image/LaTeX row registries and inline spans, the LaTeX preview, LSP status rows, md_*, roam_graph_open, the mep_org_* bare globals, clock/property/drill/agenda/capture/refile/bib/roam/table/link/timestamp/footnote/planning commands, literal spans, LaTeX fragment scans, ref_data_dir/can_insert/open_file) and `lua_bind_org_babel.c` (27: export heading, html escape, macros, the babel/results/noweb/tangle/export-gate helpers, slugify, the babel cache). Commands go straight to editor_org.c through a C `EditorOrgEditHost`; render rows to editor_org_render.c; babel to org_doc.c; the flag-only toggles flip EditorState fields. OrgRoamSlugify, OrgExportHeading, OrgHtmlEscape, OrgSubtreeEndLines, OrgCollectMacros and OrgExpandMacroLine (C++ in editor.cpp, no other caller) are ported into lua_bind_org_babel.c; the one deliberate difference: a `$N` macro reference past INT_MAX is "" (HEAD's std::stoi threw through the C Lua frames and aborted). 27 new editor_bridge.h entries for what is still C++ (ReplaceLinesForLua, ListDirectory, the conceal/plain/table-wrap toggles and scans, md_*, link/emphasis scans and rescan rows, block settings popup, LSP status rows (an unordered_map), LaTeX fragment scans (mepml branch), literal spans, image scan, doc dir/base/resolve path, roam graph open, OpenFileToRight, add/clear inline LaTeX spans). String arrays are checked in a first pass and copied in a second (NUL-truncated as the std::string copies were); roam_graph_open keeps its lists in a lua_env_box; buf_latex_inline_list sorts with sort_like_std. Evidence at -O0, byte-identical to the pre-change binary: a 650-line probe scenario (every moved binding incl. argument errors via pcall, NUL bytes, missing dirs, bogus rows, __index raising mid-read, multi-bad-argument ordering, todo-keyword overrides; an org document, Markdown, a bib file, a roam tree; edits incl. time-dependent ones sanitized and reset) with state, buffers and 9 screenshots; the sorted key dump; all 20 tools/replay scenarios; fold (69), lua_ui, symbol_picker, latex_typing (54), latex_scan, rmd, mepml_settings and reference_manager live checks; mep-editor-{block-settings,fold,reload,text-object}-test and mep-org-{doc,lsp,ts}-test; gen_reference_pages and gen_lua_vocab output identical; check_c_headers 1226/0; strict C17 gcc+clang -Werror and zig x86_64-windows-gnu clean; all, the test targets and mep-amalgam build. Now dead in C++ (callers gone; for the editor.cpp cleanup pass): Editor::OrgClockIn/Out/ClockTableItems/Property*/DrillGrade/Agenda*/ExpandCaptureTemplate/RefileMove/Bib*/Roam*/TableAlign/LinkAtCursor/Timestamp*/FootnoteJump/SetPlanning/CurrentHeadlineRow/SubtreeEnd, the flag toggles, SetOrgLatexRow/ClearOrgLatexRows/SetOrgLatexPreview/ClearOrgLatexPreview/OrgLatexFragmentIdentity, and the editor.cpp free functions above plus OrgBabelShouldWrapMain/FormatLiteral/ParseVars/ParseResults.
  - Still C++ in lua_bind.cpp after org (187): ref_path/ref_write/ref_scan_pdfs (std::filesystem weakly_canonical, the C++ pdfxref/XMP reader, JobManager tasks), mepml (fork B), the C++-backed formatters, and the misc ones on C++ helpers (fs_*, settings, git CLI, ctest/test_protocol, ui_input/select, print, l_cad_fem_call).
  - Then files, references, tests, git, settings and prompts (40, build/c-agent-ff): `lua_bind_fs.c` (list_dir, is_image_path, fs_mkdir/mkdirp/exists/mtime/chmod/create_file/rename/delete/copy/image_stamps, getcwd, chdir), `lua_bind_ref.c` (ref_path, ref_write, ref_scan_pdfs), `lua_bind_test.c` (ctest_*, test_protocol_*, test_driver_path), `lua_bind_git_repo.c` (mep.git.run/supported/use_cli/toplevel/status/log), `lua_bind_settings.c` (settings_load/save/path, run_config_load/save, set_option) and `lua_bind_prompt.c` (ui_input, ui_select, print). Each fs_* reproduces libstdc++'s std::filesystem error_code semantics rather than base/fs's: create_directory succeeds on an existing directory, remove_all succeeds on nothing (incl. ""), walks in readdir order and stops at the first failure; copy(recursive|copy_symlinks) is libstdc++'s rules (symlinks recreated, `to` a directory takes the file, the new directory gets `from`'s mode, a copied file is O_EXCL + fchmod to the source mode, fifo/equivalent/dir-onto-file refused); fs_mtime and fs_image_stamps keep the file-clock tick values (libstdc++: ns since 2174-01-01; MSVC/libc++ variants for the other platforms); fs_image_stamps walks depth first in readdir order with the same 20,000-entry, depth, hidden/build-dir and symlink rules (symlinked directories are not entered, symlinked images count). ref_path/ref_write's weakly_canonical(absolute(p)) is a port of libstdc++'s (status errors other than ENOENT/ENOTDIR fail it, so a path under a mode-000 directory gives nothing), not fs_weakly_canonical, which treats such errors as "missing". ref_scan_pdfs is a C JobTask (the Info/XMP reader on pdf_xref.c/pdf_filters.c/xml_doc.c; rows still go through json_dump/json_parse as the job's line protocol) with C JobCallbacks. Six new editor_bridge.h entries (ListDirectory with mtime, the rename/remove buffer retargeting, a buffer's resolved filename, BeginPrompt, BeginSelect). The generated test_drivers.h struct is now a typedef so C can include it. Lists from Lua are checked in a first pass and copied in a second; list_dir sorts in a Lua-owned box; settings/run_config JSON is built in one. Evidence at -O0, byte-identical to the pre-change binary: a fs/ref probe scenario (620 output lines: every fs_* incl. argument errors, NUL bytes, "", symlinks/dangling/loops, mode-000 and read-only directories, a fifo, renames and deletes under open buffers, copies of trees with modes/hidden files/symlinks onto new/existing/merging targets, image stamps at fixed mtimes with depth limits, ref_path over 35 odd paths, ref_write incl. stale/blocked/missing, ref_scan_pdfs over generated PDFs with Info strings (UTF-16BE, escapes, >4 KB), ASCIIHex XMP with rdf:Alt/Seq/Bag and attributes, a root-rdf:RDF packet, junk/empty/unreadable/symlinked/known files, hidden and unreadable directories) ), with tree listings, state and screenshots; and a 160-line test/git/settings/prompt scenario (ctest JSON/lines/output, protocol lines/cases/output, every driver written and rewritten, git toplevel/status/log on a scratch repo with a rename, untracked, ignored and bare repo, supported/use_cli round trip incl. the argv check being skipped while the CLI is in use, run with callbacks incl. an erroring one, settings/run_config round trips incl. sentinels, NUL keys and corrupt files, set_option, print with __tostring cases, ui_input/ui_select argument errors and an open select) plus screenshots. The one difference found and fixed: fs_delete("") is true (libstdc++). Also: the sorted key dump; all 21 tools/replay scenarios; fold (69), lua_ui, symbol_picker, reference_manager, mepml_settings and run_timer live checks (on the final build, after the dead-code removal below); gen_reference_pages and gen_lua_vocab output identical (a 5-line comment orphaned by the first cut had been prepended to settings_open's vocab doc -- caught and moved); check_c_headers 1235/0; strict C17 gcc+clang -Werror, wasm-path (-D__EMSCRIPTEN__) and zig x86_64-windows-gnu compiles clean; editor block-settings/fold/reload/text-object, org doc/lsp/ts, pdf-xref, test-runner and base suites pass; all, 207 test/bench targets and mep-amalgam build.
  - Dead C++ removed after the org move: 31 Editor methods with no caller left (OrgClockIn/Out/MinutesInRange/TableItems, OrgProperty{Get,Set,Remove}, OrgDrillGrade, OrgAgenda{ExpandGlob,ScanLines}, OrgExpandCaptureTemplate, OrgRefileMove, OrgBib{ParseFiles,CiteAtCursor}, OrgRoam{FilesIn,TitleOf,EnsureId,FindBacklinkLines,ParseFileIndex}, OrgLinkAtCursor, OrgTimestamp{At,Insert,Shift}, OrgFootnoteJump, OrgSetPlanning, OrgCurrentHeadlineRow, OrgSubtreeEnd, SetOrgLatexPreview, ClearOrgLatexPreview, ClearOrgLatexRows, OrgLatexFragmentIdentity) with their editor.h declarations and doc blocks, plus the four editor.cpp helpers only they used (TakeStrList, TodoViews, LuaTodoKeywords, OrgListDir). Checked mechanically (scratchpad dead.py: no code reference other than the declaration and the `Editor::` definition, comments and strings stripped); all, every test/bench target and mep-amalgam build. Kept: OrgTableAlign and SetOrgLatexRow (dead too, but their editor.h comment blocks head a section shared with live members -- remove by hand), OrgTableAlignAt (still called), the result structs (OrgAgendaEntry, OrgBibEntry, OrgLinkAtCursorResult, OrgTimestampMatch, OrgRoamFileIndexEntry) and the flag toggles, which this pass did not check.
  - Still C++ in lua_bind.cpp (107): settings_open (SettingRow/BeginSettingsPanel are C++), the C++-backed formatters and dialect helpers (15 + pl/m dialect, objc_header), l_cad_fem_call (Json dispatch), and the misc ones on C++ Editor helpers or C++-only data: lines/buffers/maps/commands (replace_lines, insert_text, map*, cmd, open, buffer_* text, get_lines, ...), clipboard, audio_record_start/stop (C++ JobManager task over audio_capture), ts_* tree-sitter readers, tex_*/math_render_fast, term_start/resize, LSP helpers (LuaToJson-based), url/ansi/leetcode/doc_export, hook/frame stats, the inline suggestion trio, project list, bundled help/tool paths.
  - Then mepml (40, build/c-agent-ee): `lua_bind_mepml.c` and `lua_bind_mepml_export.c` -- see the `editor_mepml.c` entry (unit 2 part 3) for the evidence. Still C++ in lua_bind.cpp: format_mepml and the other C++-backed formatters, ref_*, and the misc ones on C++ helpers.
  - Then the rest of the non-Stage-5 bindings (88, build/c-agent-hh): `lua_bind_lines.c` (replace_lines, visual_range, insert_text, buffer_text, get_lines, in_mathzone, buffer_set/get_lines, read_lines, read_disk_lines, filename, unsaved_buffers, reload_changed_buffers, buffer_list, pane_buffers, buffer_set_on_key, diff_lines, file_preview_kind), `lua_bind_keymap.c` (map, mapping_descriptions, leader_bindings, map_mod1, leader_map, cmd, open, pick_pane_open, command_names, clipboard_get/set), `lua_bind_panels.c` (settings_open -- the Lua rows become C `EditorSettingRow`s in a Lua-owned box and go to editor_org_settings_begin_panel directly -- the inline-suggestion trio, tree_build_rows, project_list/readme_path, url_under_cursor, list_urls_scan, active_todo_set, dap_breakpoint_lines, termsend_candidates, svg_view_toggle, quick_jump_matches, set_completion_keyword_triggers, snippet_parse on editor_snippet_parse, font_size, frame_stats, icon_for_file, fuzzy_score on editor_picker_fuzzy_score), `lua_bind_runtime.c` (platform, on_frame, cpu_count, clock, hook_profile/hook_stats (stable insertion sort -- std::sort's order for the dozen rows there are), bundled_help_root/bundled_tool (exe path, std::filesystem's `/` with a backslash on Windows), native_file_dialog, audio_record_start/stop as a C JobTask over audio_record_segments with C JobCallbacks, term_start/term_resize on job_manager_spawn), `lua_bind_textutil.c` (python_doc_format, ts_captures/ts_fold_ranges/ts_structure, rmd_chunks on nb_scan_rmd_chunks, math_render_fast, tex_command/tex_system_command_names/tex_error_line on the C tex_backend, url_normalize/url_resolve, doc_export_html_to_latex/odt, ansi_render, leetcode_html_to_text), `lua_bind_lsp_util.c` (mep_ai_json_encode/decode, docs_signature_info, lsp_symbols_flatten, mep_lsp_word_at_cursor/apply_text_edit/apply_edits_current_buffer, lsp_diag_wrap, mep_lsp_filetype/abspath on lua_json.c's lua_to_json and C json, and l_cad_fem_call with `lua_bind_cad_fem_register` over cad_fem_methods/cad_fem_session_call). kMepFuncs and lua_bind_register are C (`lua_bind_register.c`); the 19 Stage-5 bindings left in lua_bind.cpp (bash, sql, clojure, scheme, rust, zig, vb, php, swift, pascal, perl, crystal, csharp, mepml, c, lisp formatters, pl_dialect, m_dialect, objc_header) have C linkage through `lua_bind_cxx.h`; lua_bind.cpp keeps them, LuaEnv's constructor and the lua_syntax_*/lua_workspace_* hosts. LuaEnv::CallRefWithJson/CallRefWithJsonReturningJson (no callers) and the C++ PushJson/LuaToJson are gone. 49 new editor_bridge.h entries (appended; `--check` passes; the generated header now includes editor_org.h and the .cpp <filesystem>; GetFontSizePx/SetFontSizePx/MathRenderFastPng declared in its preamble). tools/new_language.py registers a new formatter in lua_bind_register.c and declares it in lua_bind_cxx.h; amalgamate.c's lua_bind.cpp rename went with ReplaceAllLiteral. Two orphaned doc comments the generators read (mep.job_start's, now above l_job_start in lua_bind_job.c; mep.lsp_symbols_flatten's) were kept. Lists read through __index-capable getfield (settings rows, LSP edits, audio/term options) live in lua_env_box boxes; rawgeti-only lists are checked in a first pass. Known baseline quirks kept: read_disk_lines on a directory raises the C++ ifstream exception through the bridge as before; ansi_render's std::stoi overflow (a 10+ digit SGR code threw out of Lua) now just leaves the colour alone.
    Evidence at -O0 against a baseline build of the tree before these changes: the sorted mep.* key/type dump (1804 entries) identical; probe scenarios byte-identical in output, state, buffers and files -- p1 (296 lines: lines/buffers incl. Visual ranges via keys, 154 in_mathzone cases, background buffer lines with NUL/number/table elements, read/reload on changed files, diff_lines, file kinds, every keymap binding incl. NUL keys and argument errors), p2 (743 lines: panels, inline suggestion accept paths, tree rows, fuzzy positions, runtime incl. PTY jobs with exit codes and an empty/number argv, ts/rmd/tex/url/doc_export/ansi/leetcode/json/signature/symbol/text-edit cases incl. partial failure, cad part_* calls, three settings panels with screenshots) and p3 (audio start/stop callbacks); the only screenshot difference found was the active-todo chip's running clock (time-based, then cleared in the probe). All 22 tools/replay scenarios matched; live checks fold (69), lua_ui, symbol_picker, cpp_ui, run_timer, mepml_settings, latex_typing (54) and tab_buffer_move passed; check_c_headers 1242/0. gen_reference_pages output identical; gen_lua_vocab identical except mep.now, whose doc the baseline took from mep.clock's comment ("mep.now() is the frame's own timestamp...") and now takes from its own. Dead code removed (dead.py, no code reference left): OrgTableAlign (+ its OrgEditHostFor helper), SetOrgLatexRow, ToggleOrgBlockCards/HeadingScale/Images/Latex/LspStatus/PlainCursorLine, the inline OrgLspStatusVisible and ToggleOrgLatexPopup, and the result structs OrgAgendaEntry, OrgBibEntry, OrgBibCiteSpan, OrgRoamFileIndexEntry, OrgLinkAtCursorResult, OrgTimestampMatch (the kBuiltinOrgLinks section comment went with its last member). all, mep-amalgam and the 207 test/bench targets build; editor block-settings/fold/reload/text-object, org-doc, notebook-doc, text-diff, cad-fem-api, job, lua-lsp, tex-backend, base, base-cxx and treesitter suites pass; the seven new C files are clean under strict C17 gcc+clang -Werror, -D__EMSCRIPTEN__ and zig cc x86_64-windows-gnu.
- [x] `lua_frame_hook_bench.cpp` (125, test/bench). The C executable ran all twelve timing scenarios at `-O0`. The filtered JSONL run preserved the scenario ID and workload count. The executable has no C++ runtime dependency.

### `agent` / `mcp`

- [x] `mcp_bridge.cpp` (1.3k) -- mcp_bridge.c, the C executable mep-mcp (raw-string schemas now escaped literals; errors as bool + Str *err). HEAD and C binaries on 7000 identical stdin sessions (random/malformed MCP lines) against a fake agent socket replaying seeded canned, erroneous, split, oversized and malformed replies, plus socket discovery (env, 0/1/many .sock, no HOME, long path): stdout, stderr, exit code and every request byte identical, ~800 MB compared (ASan+UBSan); mep-mcp-live-test passes. HEAD's int cast of a reply's out-of-range id/error code (UB) now gives INT_MIN, the x86 result
- [x] `mcp_live_test.cpp` (456, test/bench) -- mcp_live_test.c: passes; its 35 lines to the bridge and socket probes identical old vs new. Evidence (2026-12-14, build/c-agent-l): the old .cpp test and the C one, built in the same tree, run against the same mep (a pre-change Debug build) on Xvfb with an empty environment: same results and output apart from timing figures, pids and Lua's per-process table order; strace of the test process shows every request byte it sends (socket frames, and for mep-mcp-live-test the bridge's stdin lines) identical old vs new; ASan+UBSan builds (LeakSanitizer on) pass clean; strict C17 -Werror with gcc and clang; no libstdc++ in the link
- [x] `agent_ui_input.{cpp,h}` (230) + `agent_ui_input_macos.mm` (94) -- agent_ui_input.c (in the mep target, beside main.cpp) + agent_ui_input_macos.m (Objective-C, untested: no macOS here). Every X call of HEAD and C recorded against a mock Xlib/XTest: 42.8k comparisons (all key names, TypeChar of every byte, mouse/scroll extremes), identical; fold_live_check passes. HEAD's window-origin + x signed overflow and abs(INT_MIN) now wrap / give the x86 result
- [x] `agent_rpc` transport + registry (~1.5k) -- after the state spine; UiMethodHandler a closure. 2026-12-14: `agent_transport.{h,c}` (mep_c): the socket, accept thread, per-connection reader threads and Content-Length framing (rpc_framing.c), the non-blocking outbound queue with its soft/hard caps, stale-socket pruning, participants, and the ui.* registry (`AgentUiMethod` closure {fn, ctx, ctx_free} in a StrMap). `AgentConn` is the connection (pattern 2: participant_id/display_name/status are StrFields; `using Connection = AgentConn` in agent_rpc.cpp, so Dispatch is unchanged but for two `.str()`); `agent_server_poll_once` takes the C++ Dispatch and FlushAgentEvents as callbacks (exceptions become JSON-RPC errors in the thunk); RegisterUiMethod boxes the std::function. Evidence: mep-agent-rpc-test and mep-mcp-live-test against the pre-change and new binaries give the same results (the rpc test's one pre-existing failure, the README.md buffer in main after workspace.switch, is identical on both -- it is not this code; the idle-watcher check passed on both); a raw-socket wire script (identify/info/insert/events/notifications/error codes/string, float, null and object ids, notifications, null and array params, missing or non-string method, non-object bodies, split frames, 300 KB payload, a broken frame on a second connection, ui.* errors, :qa! and socket cleanup) is byte-identical apart from the pid; an ASan+UBSan and a clang -O2 stress harness (6 clients, stalled readers past the soft cap, random chunking, bad bodies, a dropped client, registry replace) ran clean. mep-amalgam could not be built at the time (other areas mid-edit); its sources are checked for name collisions by hand.
- [x] `agent_rpc` editor methods (~2.3k) -- after buffer/pane/project/cad/model3d areas; agent_rpc_test unchanged. 2026-12-14: agent_rpc.cpp is gone; all of it is C in mep_c: agent_rpc_methods.c (dispatch: the CAD/FEM kernel table, then per-area method tables, then the ui.* registry; cursor/buffer/session/file/pane/command/state.dump/workspace/project), agent_rpc_dump.c (state.dump areas, sessions sorted by key with qsort), agent_rpc_cad.c (cad.*/view.*/sketch.*), agent_rpc_model.c (model.*), agent_rpc_image.c (image.*), agent_rpc_events.c (event.* + start/stop/poll), agent_rpc_util.c + agent_rpc_internal.h (lenient param getters reproducing Json::as_* -- an int read of NaN/out-of-range gives INT_MIN, the x86 static_cast result; builders in the C++ member order; ARPC_SET picks bool vs number by _Generic). agent_rpc.h is C with the C++ shim (Start/Stop/PollOnce/SocketPath/AgentParticipants/RegisterUiMethod) for main.cpp, editor.cpp, editor_collab.cpp; PollOnce's shim dispatcher catches a std::exception from a still-C++ editor function and answers -32000 what() as before (the C method files get -fexceptions). C++-only editor needs are 33 new editor_bridge entries (StrView where HEAD took std::string, so an embedded NUL reaches the method as before); editor.h gains LastSearch/SearchAnchor/SearchHistory/Registers accessors and loses the EditorStateDump friend; amalgamate.c drops agent_rpc.cpp. Evidence (build/c-agent-bb, Debug -O0, vs a baseline binary of the same tree before the change): a raw-socket scenario of 377 requests calling every method with valid, invalid and edge params (bogus ids, wrong types, 1e400/-1e400/3e9/fractions/strings/null/arrays for ints, embedded NULs, 20k-point constraints, 100k-id selections, 3000-vertex meshes, every state.dump area, throwing :commands, events on a second connection, :qa!) is byte-identical old vs new apart from the pid (old vs old identical too); the same scenario on an ASan+UBSan (LeakSanitizer on) build: clean, and byte-identical to the plain build; soft mep-agent-rpc-test identical (its one known README.md workspace failure on both); mep-mcp/cad/cad-fem-api/viewer/quit live tests and session-restore pass on both with identical output (cad-fem-api differs only in Lua table print order), cad-sketch-live fails identically on both (Xvfb mouse step); all 18 tools/replay scenarios identical (state.dump with areas, buffers, files, screenshots) except pres-corpus screenshots, whose only differences are the 2x17 px time-based caret blink -- a rerun of pres-corpus old vs new passes, another flags one checkpoint, same as known pres caret noise; strict C17 -Werror gcc and clang, zig x86_64-windows-gnu compile; gen_editor_bridge.py --check passes (regenerated output differs only by the new entries). Not exercised by the scenario with live sessions: the pdf/html/office/sheet/presentation/notebook/image dump areas (empty lists there; the replay scenarios cover them).
- [x] `agent_rpc_test_harness.h` (189, test/bench) -- C header + agent_rpc_test_harness.c (compiled into each live-test executable): agent_test_call/drain_events/connect_once/wait_connect/socket_path, a printf-style CHECK_CTX, and tjson_* getters (the C++ Json's fallbacks) and builders. agent_rpc_test.cpp keeps CHECK/CHECK_CTX(std::string)/Call/DrainEvents/ConnectOnce through the C++ shim at the bottom of the header (goes with agent_rpc_test.cpp). Through the shim, the soft copy of mep-agent-rpc-test (its two known failures as reports) gives the same output as the old harness's against the same mep, timing aside. Evidence (2026-12-14, build/c-agent-l): the old .cpp test and the C one, built in the same tree, run against the same mep (a pre-change Debug build) on Xvfb with an empty environment: same results and output apart from timing figures, pids and Lua's per-process table order; strace of the test process shows every request byte it sends (socket frames, and for mep-mcp-live-test the bridge's stdin lines) identical old vs new; ASan+UBSan builds (LeakSanitizer on) pass clean; strict C17 -Werror with gcc and clang; no libstdc++ in the link
- [x] the three CAD live tests deferred from Stage 6 (`cad_fem_api_live_test.cpp`, `cad_live_test.cpp`, `cad_sketch_live_test.cpp`) -- they include agent_rpc_test_harness.h, so they convert with it. Done: see the Stage 6 entries

## Stage 11. The frame loop

12 units, 77.4k lines.


### `main` -- prep, still C++

- [x] `builtin_lua.{c,h}` (~40k) -- every `kBuiltin*` chunk and the settings,
  keybindings, Mod1 bindings and About text moved verbatim. A compiled
  comparison against HEAD matched all 93 payloads byte for byte (combined
  SHA-256 `c96d8d597018189f084e3e2fd82b296ec4d5c1b44080ea54cc3f0f7e28b0b652`).
  Native and web builds passed, and Zig compiled the C unit for Windows.
  The live headless MEPML runner, focused editor tests and reference-index
  comparison passed. The literal-length warning exception is scoped to
  `builtin_lua.c` so the existing literals can remain intact.
- [x] split main.cpp into `ui_*.cpp` (pure moves) + `ui_state.h` (the 178 `g_*` globals) -- ui_text, ui_click, ui_menus, ui_overlays, ui_popups, ui_sidebars, ui_textures, ui_terminal, ui_media, ui_math, ui_html, ui_orgview, ui_cad, ui_imgedit, ui_model3d, ui_pres, ui_office, ui_sheet, ui_pdf, ui_pane, ui_layout, ui_input; main.cpp keeps UpdateDrawFrame, persistence, automation, headless runners, main
  - main.cpp's anonymous namespace is now `namespace mep_ui` (main.cpp
    has `using namespace mep_ui;`, which is what the anonymous namespace
    implied). `ui_state.h` holds, in their original order, the shared
    types and constants, an `extern` declaration (with its documentation)
    for each global, and a prototype for every function. The
    globals are still defined in main.cpp in their original order, so
    their initialization order is unchanged. The 340 functions moved
    verbatim into the 22 files; main.cpp keeps 4 of them plus the code
    after the namespace (34.1k -> 2.2k lines).
  - Lines removed from the old main.cpp, as a multiset: only the two
    namespace lines, `static` on 7 functions and 1 global, and the default
    arguments on 5 definitions (they moved to the prototypes). No name is
    used in the old file before its declaration, so the earlier visibility
    of every declaration cannot change overload resolution; the one
    overload pair (`IsEmojiCodepoint(int/long)`) was checked by hand.
  - The defined symbols of the new objects match the old main.cpp object
    exactly once lambda numbering and the namespace name are normalized.
    The old and new driver objects were linked against the same frozen
    `-O0` libraries. The four `tools/replay` scenarios and a UI corpus
    produced 0 differing pixels in 28 screenshot pairs per renderer, and state, buffers,
    files and sessions matched under both the software renderer and Mesa
    GL. The corpus covered the dashboard, Org, menu and picker, which-key,
    fold prefix, splits, command line, tabs and every document and
    graphics session. Each checkpoint took a screenshot. The fold, sheet,
    symbol-picker and UTF-8 motion live checks passed on the Debug build.
    The web build compiled main.cpp and all 22 ui files. The web link is
    unchecked because `editor_music.cpp` fails to compile under
    Emscripten: `array_push` assigns a `void *` in C++. That error is
    unrelated to the split.
- [~] DrawPane decomposed (C++, 9.0k, pixel-verified) -- DrawPaneHeader, DrawPdfContent, DrawOfficeContent, DrawSheetContent, DrawHtmlInline, and DrawTextPane split into TextPaneLayout / CollectOrgOverlays / DrawTextRows / DrawTextPostPasses; `[&]` lambdas become static functions over a `TextPaneCtx`; screenshot corpus vs HEAD, 0 pixels
  - First level done (`ui_pane.cpp`): DrawPane is now a ~90-line
    dispatcher. It works out the pane's rect, buffer, sessions and header
    metrics into a `PaneFrame`, then calls `DrawPaneHeader`,
    `DrawHtmlPaneContent`, `DrawPdfContent`, `DrawOfficeContent`,
    `DrawSheetContent` or `DrawTextPane` (5.4k). Each body moved verbatim
    (the four early-return branches dedented one level). Each starts by
    binding the `PaneFrame` members it uses to locals of the original
    names. DrawPane reads none of those values after a piece runs: the
    header assigns none of them, and the other pieces end DrawPane. So a
    piece that changes its copy (DrawTextPane resets `w`) cannot leave
    DrawPane with a stale value. The stripped-line multiset matches the old file exactly,
    apart from the added frame, signatures, bindings and calls.
  - Verification: the old and new drivers were linked against the same
    frozen `-O0` libraries. Every `tools/replay` scenario was run with
    `--screenshot-all`, under both software and Mesa GL: 0 pixels and
    identical state, buffers, files and sessions. That includes the new
    `pane-corpus`, which covers Org with a visual selection, Python with
    wrap and fold, Markdown, a styled HTML page scrolled, a rich ODT
    scrolled, a 40-row CSV with cursor moves, and a split.
  - `ui-corpus`'s Org fixture no longer contains inline math. Its
    preview renders asynchronously, and under GL it was still rendering
    at some checkpoints, which made even an old-vs-old run differ.
    `math-corpus` covers the math rendering.
  - Second level done: `DrawTextPane` builds a `TextPaneCtx` and runs
    `TextPaneLayout`, `CollectOrgOverlays`, `DrawTextRows` and
    `DrawTextPostPasses`. The context holds the frame values and the 58
    locals that one phase sets and a later one reads. Each phase binds the
    members it uses to references of the original names at its top. Where
    a phase declared one, the declaration became a reference initialised
    by assigning the member (`const bool &org_plain = (tp.org_plain =
    ...)`), at the same place and with the same scoping.
  - The six `[&]` lambdas used across phases are static functions over
    the context: `TextPaneInPlacedColumn`, `TextPaneCoverCardWash`,
    `TextPaneColorTableRule`, `TextPaneDrawOrgTableBand`,
    `TextPaneDrawTabStrip` and `TextPaneUnclipRow`. Each phase that calls
    one gets a one-line alias lambda of the old name, so call sites are
    unchanged. The local structs (`NbCellBox`, `OrgCardBox`,
    `OrgCardEolText`, `OrgTableRule`, `OrgTableConceal`, `OrgTableBox`)
    and `kNoDecos` moved to file scope.
  - No early return leaves `DrawTextPane`: every `return;` in it is
    inside a lambda, so the phases simply run in sequence. A scan of
    every function-scope name found none that a later phase uses without
    a context member.
  - Comparing lines with whitespace stripped, the only lines lost are the
    rewritten declarations and lambda heads. Every scenario, under both
    renderers with `--screenshot-all`, gave 0 differing pixels against the
    frozen-library baseline.
- [~] UI closures -- ClickRegion::action (151 registrations), g_ui_input_queue, menu actions become `UiAction {fn, ctx}` with ctx in a per-frame Arena; the `std::stof` try/catch sites become checked parses
  - The click-region registry is C (`ui_click.{h,c}` in `mep_c`). It is
    `g_ui_click_regions`, an array of `{GfxRectangle, UiAction}`. A
    `UiAction` is `{fn, ctx, retain, release}`: the registry owns one
    reference per region, and `ui_click_clear` drops them at the start of
    the next frame. `ui_action_run` holds a reference while the action
    runs. Link-hint targets keep their own reference (C++ `UiActionRef`)
    instead of copying a std::function, so a hint picked after the
    registry was rebuilt still has its action. The 151 C++ registrations
    are unchanged: `RegisterClickRegion(rect, std::function)` boxes the
    function in a refcounted context (`UiActionFromFunction`). One
    difference: a hint shares its region's closure instead of holding a
    copy, which only matters for a `mutable` closure (there are none
    among the registrations).
  - Verification: frozen-library builds, all scenarios with
    `--screenshot-all` (software and GL), and the new
    `tools/replay/click-corpus.json`. That scenario has a dashboard
    click, 14 link-hint picks over every registered region (each preceded
    by an `ui.hints {scope: all}` checkpoint), and 8 raw clicks on the
    menu bar, tab bar and pane header controls. 39 checkpoints matched
    with 0 pixels. Hint labels that start the Pomodoro timer were left
    out: its seconds made even an old-vs-old run differ.
  - The synthetic-input queue is C (`ui_input_queue_*` in `ui_click.c`).
    Each step is a tagged record (mouse button, mouse move, key, char)
    applied by `ui_input_queue_run_one`, one per frame as before. The
    std::function deque and its seven capturing lambdas in main.cpp are
    gone.
  - The fifteen `std::stof`/`std::stoi`/`std::stol` try/catch sites in
    `ui_imgedit.cpp` and `ui_model3d.cpp` are checked parses
    (`ui_parse.{h,c}`). `ui_parse_float`/`_int`/`_long` fail exactly
    where the std functions threw: no conversion, ERANGE, or (for int)
    outside int. They matched the std functions on 400,000 generated
    strings each (signs, whitespace, hex, inf/nan, overflow, trailing
    junk; 0 mismatches, ASan+UBSan). Two of the model3d sites had their
    try blocks around editor calls too. Those calls don't throw, so the
    only behaviour lost is a swallowed `bad_alloc`.
  - Still open: the 151 registrations becoming static functions over
    per-frame arena contexts as their files go C; menu actions (`MenuItem`
    holds a std::function over `g_editor` methods, so it waits for the
    editor bridge); the frame-level `catch (std::exception)` in
    UpdateDrawFrame (goes with `main.c`).
- [~] `ui_state.h` to C -- the globals get C types; C++ keeps the old names through reference aliases
  - Done so far (all in `mep_c`; C++ code unchanged except where noted):
    - `ui_globals.{h,c}`: the 107 plain-value globals (fonts, flags,
      sizes, popup anchors, rects) with their documentation, as C
      variables. The default font size is `UI_DEFAULT_FONT_SIZE`, and
      `kDefaultFontSize` is defined from it.
    - `ui_geometry.{h,c}`: the ten per-frame hit-test lists (pane screen
      rects, tab chips, borders, sidebar rows/tabs/panels/borders/stacks,
      buffer drag rows). They are C structs in C arrays. C++ sees each as
      a `mep_cxx::ListField` over the same memory (the `MEP_UI_LIST`
      spelling macro), so its `push_back`/range-for/`clear` callers are
      unchanged.
    - The click registry and input queue (above).
  - Verified like the DrawPane split: frozen-library builds, every
    scenario under software and GL with `--screenshot-all`, 0 pixels.
    The C units pass strict gcc/clang C17, a Windows zig compile and the
    header check.
  - Six struct-typed globals are C too, with their types:
    `RowCursorAnchor`, `OfficeScrollDragState`, `CadCameraDragState`,
    `Model3DVertexBoxSelectState`, `TerminalGridCapture` and
    `ViewerDragState`. Their default member initializers stay for C++
    through `MEP_DEFAULT` (base/defaults.h), so the `T{}` resets and
    aggregate assignments at their use sites are unchanged. The C
    definitions spell the same defaults out (designated initializers).
    `g_ui_editor` gives C code the `EditorState`; it is set first thing
    in main().
  - 2026-12-14 (with `ui_text.c`): the font-bake thread, its two
    `FontBakeResult` slots and done flag, and the math tier's extras
    (`g_math_extra_codepoints`/`g_math_extra_set`) are C state in
    ui_text.c; their main.cpp definitions are gone.
  - 2026-12-14 (with `ui_sheet.c`, `ui_pdf.c`, `ui_textures.c`): the
    eleven texture caches (`g_image_textures`, `g_image_editor_textures`,
    `g_office_image_textures`, `g_org_inline_image_textures`,
    `g_notebook_image_textures`/`_failed`, `g_data_uri_image_textures`,
    `g_themed_data_uri_image_textures`, `g_themed_html_image_textures`,
    `g_org_latex_textures`, `g_pdf_page_textures`) are file-static C maps
    in ui_textures.c, and `g_pdf_picker_preview` is a C struct in ui_pdf.c
    (a `PdfDocCore` reference and an `EditorPdfRender` job instead of
    `shared_ptr`/`std::future`). Their main.cpp definitions are gone.
    `SheetRowSlot`/`SheetColSlot` are C (ui_sheet.h).
  - 2026-12-14 (with `ui_office.c`, `ui_pres.c`, `ui_imgedit.c`):
    `g_office_status` (`OfficeStatusInfo`, its Outline rows a C array),
    `g_pres_textures` (file-static in ui_pres.c), `g_imgedit_pan_drag`
    and `g_pane_control_tooltip_text` (a C `Str` in ui_globals; C++ sees a
    `mep_cxx::StrField` through `MEP_UI_STR`, so its assignments, `clear()`
    and `DrawSimpleTooltip(const std::string &)` callers are unchanged)
    are C; their main.cpp definitions are gone.
  - 2026-12-14 (with `ui_media.c`): the video, inline-video and YouTube
    frame/thumbnail caches are file-static C maps in ui_media.c and
    `g_youtube_chip_title` is a C `Str` in ui_globals; their main.cpp
    definitions are gone.
  - Still open: ~25 container globals (`std::map` caches for viewer and
    HTML media textures, `g_menus`, hint targets,
    pane-pick targets, strings). Also seven struct-typed globals whose
    types hold C++ members or enum classes (`Model3D*` drag states over
    `Vec3f`, `PaneDragState`'s enum classes, `WindowState`), and
    `g_editor`.

### `main` -- conversion (each after the editor area it draws)

- [x] `ui_text.c` (1.2k; after editor_theme) -- ResolveHlGroup is a hot path: frame time vs HEAD
  - `ui_text.{h,c}` in `mep_c` holds the fallback-font routing tables and
    predicates and `ui_resolve_hl_group` (2026-12-13), and since
    2026-12-14 the rest: UI chrome text (`ui_draw_text`,
    `ui_measure_text`, `ui_draw_text_spans`), the buffer-line fast path,
    `ui_wrap_pos`, grid/italic text, styled runs, line metrics, font
    baking and sizing (`ui_apply_font_size`, office and math faces, the
    zoom preview and settle re-bake), the background icon/emoji bake (a
    `base/thread.h` thread and an `AtomicInt` done flag, replacing
    `std::thread`/`std::atomic`), the math tier's on-demand extras (an
    ordered `ARRAY(int)` plus an `IntMap` set, replacing the
    vector/unordered_set pair) with `ui_request_text_glyph`,
    column/byte conversion, and the prose-fence-aware scope-guide lexer
    with its per-buffer cache (entries boxed, so a returned list survives
    other buffers' inserts). The codepoint tables (`kMathCodepoints`,
    the terminal extras, the office palette, the HTML UI glyphs) are C
    data; C++ sees them through iterable views. `ui_text.cpp` keeps only
    `SplitLines`, `Basename`, `IsCommandLineMode`, `ToRaylib` and
    `DrawRenderedLine` (mepml's rendered lines are still C++), plus the
    `ui_recompute_menu_label_layout` hook the C zoom path calls. Every
    other old name is an inline wrapper in ui_state.h, so callers are
    unchanged (ui_pane.cpp's scope-guide pointer became a
    `ScopeGuideView`). `gfx_get_codepoint_next` reads up to four bytes
    and stopped at the std::string's NUL; on a view the last bytes are
    copied into a NUL-padded buffer, so decoding is unchanged.
  - Verification: old and new drivers linked against the same frozen
    `-O0` libraries (build/c-agent-k). All eight `tools/replay`
    scenarios with `--screenshot-all` matched (0 pixels; state, buffers,
    files and sessions identical) under the software renderer and Mesa
    GL, plus a new scenario (`tools/replay/text-zoom.json`: UTF-8 Markdown with fenced code, a C file
    with braces in strings and comments, mepml styled runs, then
    Ctrl+Shift+= twice and Ctrl+Shift+- with settle re-bakes), which
    matched under both renderers. Strict gcc/clang C17, a Windows zig
    compile and the header check pass. The fold, sheet, symbol-picker
    and UTF-8 motion live checks pass on the Debug build, every target
    and mep-amalgam build, and Emscripten compiles `ui_text.c`,
    `ui_terminal.c` and the changed C++ files (the web link was blocked
    that day by another unit's in-progress CAD headers).
  - Frame time (tools/bench_live.py, software renderer, Debug `-O0`,
    3 rounds x 2 runs per binary, a loaded machine): cpp_2k idle
    10.5/10.6 ms before vs 9.1/9.9 after, scroll 10.7/10.7 vs 9.3/9.6,
    cursor_down 9.6/13.6 vs 8.9/9.6; org_20k scroll 24.0/23.3 vs
    23.7/21.8, idle 10.9/26.5 vs 10.5/9.6. No regression; the C path
    is if anything slightly faster (no per-glyph std::string).
- [ ] `ui_click.c` + `ui_menus.c` (0.9k)
- [x] `ui_math.c` (1.2k; can go early) -- differential layout boxes over the math_tex corpus
  - The layout engine, delimiter and radical strokes, drawing, and both
    PNG renderers (`mep.math_render_fast` and the pptx/odp math pictures)
    are C in `mep_c`. They work on the C parse tree from `tex_math_parse`,
    so the C++ `MathNode` copy is no longer made. `ui_state.h` keeps a
    C++ face: `MathLayoutResult` derives from `UiMathLayout` and owns it,
    with a deep copy on copy. The `LayoutMathExpression`,
    `DrawMathLayout`, `RenderMath*` and `StripMathDelimiters` wrappers
    bind the four baked math faces with `ui_math_bind_fonts` before each
    call. Callers were not changed. The Liberation Serif codepoint list is
    `UI_MATH_SERIF_CODEPOINTS`, shared by both languages. `std::max` and
    `std::min` keep their exact operand order, including for NaN.
  - The old and new driver objects were linked against the same frozen
    `-O0` libraries and compared on a corpus of 741 expressions. The
    corpus had 41 fixed edge cases and 700 seeded random nestings of every
    construct: scripts, fractions, binomials, roots, all `\left`/`\right`
    delimiters, accents, braces, matrices, cases, aligned, phantom,
    spacing and big operators. Each expression went through every
    delimiter form at three sizes. That gave 2,223 fast PNGs and their
    `.base` files, plus a math-heavy mepml document exported to
    docx/odt/html and a deck exported to pptx (20 math pictures) and odp.
    All matched byte for byte under the software renderer and Mesa GL.
    The five screenshot scenarios also matched with 0 differing pixels. A
    planted 0.001 change in delimiter spacing was caught. 741 corpus
    expressions and 2,968 mutants were laid out, copied and freed under
    ASan+UBSan with no reports and no leaks; those fonts were unbaked.
    The module passes strict gcc/clang C17 checks and a Windows zig
    compile. The native and Emscripten builds compile it and every ui
    file.
- [x] `ui_textures.c` (0.75k) -- eviction order as HEAD's
  - The eleven caches are C maps in `ui_textures.c` (`mep_c`), behind
    `ui_textures_*` getters; `ui_textures.cpp` is gone and the old
    `GetOrLoad*`/`GetOrUpdatePdfPageTexture`/`PrunePdfPageTextures`/
    `EvictOrgInlineImageTexture` names are inline wrappers in ui_state.h,
    so callers are unchanged. Getters that hand out a pointer keep boxed
    entries (a returned texture pointer survives later inserts, as the
    unordered_map nodes did); the by-value ones (image, image editor, PDF
    page) store entries inline. The (pane, page) and (buffer, image ref)
    keys pack into one 64-bit IntMap key. The two evictions (PDF pages
    leaving the raster window, image-editor buffers that closed) unload
    every matching texture; only the order of the unloads differs from
    the std::map/unordered_map walk, which nothing observes. The mtime
    checks keep `stat()`'s whole-second `st_mtime` (fs_mtime_ns would
    change when the poisoned-cache case in the evict comment recurs).
    `ui_textures_prune_image_editor` replaces DrawEditor's `erase_if`.
  - Verification: frozen-library drivers and a new
    `tools/replay/texture-corpus.json` (image-editor texture before and
    after a dirtying fill, an image buffer plain and themed, Org inline
    PNG and SVG images plus a missing link, an HTML page's file and
    data-URI images in page colors and themed, a notebook PNG output, and
    the same after a colorscheme change bumps the theme epoch); the PDF
    page path is in `pdf-picker` and `editor-document-sessions`.
  - Batch evidence for `ui_sheet.c`, `ui_pdf.c` and `ui_textures.c`
    (2026-12-14, build/c-agent-o): old and new drivers linked against the
    same frozen `-O0` libraries; all 13 `tools/replay` scenarios with
    `--screenshot-all` matched (0 differing pixels; state, buffers, files
    and sessions identical) under the software renderer and Mesa GL, 26
    runs. The sheet (122 checks), pdf (38), fold, symbol-picker and UTF-8
    motion live checks pass on the Debug build; `all` and `mep-amalgam`
    build. Strict gcc and clang C17 `-Werror` and a zig Windows compile
    pass for the three units and editor_pdf.c, the header check passes
    (1209 headers), and Emscripten compiles all four. The web link and
    the `tests` target were blocked that day by other agents'
    in-progress files (mepml_doc_cxx.h, editor_cad.cpp,
    editor_block_settings_test.cpp's StrField use), not by these units.
    The bridge regeneration differs from the previous output only by the
    three sheet entries.
- [x] `ui_terminal.c` (0.2k; after editor_term)
  - The cell grid, the run-timer pill and the mouse
    forwarding/selection state machine are C (`ui_terminal.{h,c}`,
    `ui_terminal.cpp` is gone), working on `EditorTerminalSession` and
    the `editor_term_*` API directly. The pill's click action carries the
    buffer id in its context pointer (no allocation). The two actions that
    touch registers go through the bridge:
    `editor_term_selection_release_by_id` and `editor_term_paste_by_id`.
    The old names are inline wrappers in ui_state.h.
  - Verification: frozen-library drivers, a new terminal scenario
    (`tools/replay/terminal-corpus.json`: SGR colours, 256-colour and RGB backgrounds, bold/faint/reverse/
    underline, Greek, a check mark, braille and a Powerline glyph, 40
    lines of scrollback; a selection drag, wheel scroll both ways, a
    middle-click paste, then a child with button-event mouse tracking
    receiving a drag and a right click), and editor-document-sessions,
    0 pixels under both renderers; every scenario again with both
    conversions together. Strict gcc/clang C17, zig Windows compile.
- [x] `ui_imgedit.c` (0.95k; after editor_imgedit)
  - `ui_imgedit.{h,c}` (`mep_c`): the menubar and its dropdowns
    (registration half and drawing half, as before), the brush and
    recent-colour toolbar, the layers sidebar (ops, visibility,
    rename, opacity, activate), the tool palette and swatches, the canvas
    (checkerboard, grid, shape/selection/lasso/move previews, status)
    and the colour-picker popup. `g_imgedit_pan_drag` is C there;
    `kImgEdit*` come from `UI_IMGEDIT_*`. Menu items are static tables of
    `{label, act}`; every action is one `imgedit_do` over a heap
    `{pane, buffer, act, from_dropdown}` context. The chained Texture
    prompts are C `EditorPromptCallback`s with heap contexts (the second
    prompt's context carries the first answer), opened through the new
    bridge entry `editor_prompt_begin_native`; the text is copied to a
    NUL-terminated `Str` for the `ui_parse_*` checked parses. Saving,
    "Close editor" and the buffer-level edits (undo/redo, layer ops,
    push-undo, mark-modified, apply-pixels, blur, the pointer) go through
    new bridge entries; zoom, resize, recent colours and selection bounds
    call `editor_imgedit_*` directly. The procedural fills write into a
    zeroed `w*h*4` buffer (the vector shim's resize) and pass NULL/0 when
    the canvas is empty, as the empty vector did.
  - Verification: new `tools/replay/imgedit-corpus.json` (an image from
    `mep.math_render_fast` opened in the editor; View zoom/grid items, brush
    size, tool tooltip, both swatches' pickers with S/V and hue clicks,
    a recent colour, all eight Texture items with their prompts answered
    (and a bad number), Edit and Layer menus, the five sidebar ops, layer
    visibility, rename, opacity and activation, pencil/line/rect/ellipse
    strokes with mid-stroke checkpoints, bucket, eyedropper, rect/ellipse/
    lasso selections and a move, pan, Save As cancelled, Save (the written
    PNG compared) and Close): 56 checkpoints, 0 differing pixels,
    identical state and files under software and Mesa GL.
  - Batch evidence for `ui_office.c`, `ui_pres.c` and `ui_imgedit.c`
    together (build/c-agent-r, drivers relinked against libraries frozen
    after the bridge change): all 17 `tools/replay` scenarios under both
    renderers, 33 of 34 runs exact; the other differed only by the pres
    caret's 2-pixel blink bar. `all`, `mep-amalgam`, `tests` and the
    Emscripten build (build/c-agent-r-web) link; strict gcc/clang C17,
    zig Windows and the header check (1212) pass; the fold (69), sheet
    (122; one double-click timing failure on a loaded run passed alone),
    pdf (38), symbol-picker and UTF-8 motion live checks pass.
  - Frame time (tools/bench_live.py, software renderer, Debug `-O0`,
    `--quick --rounds 3`, load average 5-7): new fixture `org_images`
    (2,000 lines of Org with an inline PNG every 12 lines, 8 distinct
    images: the texture getters per frame) idle 7.2/7.7 ms before vs
    7.4/7.9 after, scroll 7.8/8.2 vs 8.1/8.4; cpp_2k idle 8.7/9.0/9.9 vs
    9.2/9.4 (one 21 ms outlier run under load), org_20k scroll
    21.0/22.1/22.6 vs 21.7/24.3. Within the machine's noise.
- [x] `ui_media.c` (1.5k; after editor_media/editor_youtube)
  - `ui_media.{h,c}` (`mep_c`; `ui_media.cpp` is gone): the video pane,
    a mepml `\video(path)` row, the music player, the YouTube pane (video,
    result list with thumbnails, transport, footer, the '?' key sheet), the
    status pill's miniplayer, the floating viewer and its keys. The four
    texture caches are file-static C maps there: video frames
    ((buffer, frame) packed into one IntMap key), inline clips (a StrMap of
    boxed entries, since a texture pointer is handed out), YouTube frames
    and thumbnails (IntMaps by value; an erase while scanning becomes
    swap-remove, which only reorders unloads). `g_youtube_chip_title` is a
    C `Str` in ui_globals (C++ sees a `StrField`, so ui_layout.cpp's
    compare/assign is unchanged); the key sheet rows moved out of
    ui_state.h. Models are called directly (`editor_video_*`,
    `editor_inline_video_*`, `editor_music_*` with
    `&status_message_`, `editor_youtube_*`, `youtube_playback_*`); three
    new bridge entries cover what is still C++: `editor_mod1_down`,
    `editor_youtube_buffer_id` (workspace filter) and
    `editor_youtube_toggle`. Click actions are one `uimedia_run` over a
    refcounted `{act, buffer, pane, index, focus, seek geometry}`
    context (`ui_action_with_data`); an inline clip's action carries its
    path; the video toggle and the pane focus fallbacks use the id in
    the context pointer. Every action keeps HEAD's order of session
    lookup, focus and call. The old names are ui_state.h wrappers
    (`kVideoTransportH` = `UI_VIDEO_TRANSPORT_H`), so ui_pane.cpp,
    ui_layout.cpp, ui_popups.cpp, ui_input.cpp and main.cpp are unchanged.
  - Verification: frozen-library drivers (build/c-agent-v) and a new
    `tools/replay/media-corpus.json` (a 320x180 8-frame MJPEG .mov and two
    WAVs written over Lua; the video pane scrubbed by down/move/up with a
    mid-drag checkpoint, bar hover, focus click; a mepml `\video` row
    scrubbed both ways (scrubbing readout, then the seeked frame); the
    music browser drilled by link-hint picks (an empty folder, up, two
    levels to the songs), prev/next, wheel, volume drag, button hovers;
    the YouTube pane with button hovers, mute twice, volume drag, wheel
    over the results, the key sheet opened and closed by a click; then
    the status pill's miniplayer (hover, mute twice, volume drag, pop
    out), the floating viewer (hover strip, alt+drag move, alt+right-drag
    resize, Escape, focus click, alt+d close) and the miniplayer again
    closed by its button): 56 checkpoints, 0 differing pixels and
    identical state under software and Mesa GL. The YouTube, miniplayer
    and viewer part needs a playing or finished track, which needs the
    network, so both drivers were built from a scratch `ui_pane.cpp` that
    gives the session a fake finished track (title, query, status, a
    64x36 frame, four results with live/long/zero-view variants and
    non-ASCII titles); with a plain build that part replays the empty
    player. Rows that would start playback (a song, a result, the play
    buttons) are not clicked.
  - Batch evidence (2026-12-14, build/c-agent-v): all 17 `tools/replay`
    scenarios (media-corpus with a plain build) under software and Mesa
    GL, 33 of 34 runs exact; cpu pres-corpus differed at one checkpoint by
    a 3x18-pixel box, the pres caret's wall-clock blink. `all`,
    `mep-amalgam`, `tests` and the Emscripten Debug build
    (build/c-agent-v-web) build and link; strict gcc/clang C17 `-Werror`
    and a zig Windows compile pass for ui_media.c and ui_globals.c; the
    header check passes (1213); the fold (69), sheet (122), pdf (38),
    symbol-picker and UTF-8 motion live checks pass. The bridge
    regeneration differs from the previous output only by the three new
    entries and `--check` passes. No frame-time run: nothing here is on
    the cpp_2k/org_20k/org_images paths (an inline clip draws only in a
    document holding one).
- [x] `ui_sheet.c` (1.0k; after editor_sheet)
  - `ui_sheet.{h,c}` (`mep_c`): the grid slots, the column-header menu
    (open, apply ticked values) and the sheet mouse (edge resize and
    double-click fit for columns and rows, header-letter menus, cell
    click, drag selection, double-click edit, caret placement inside the
    edit box). The three actions that change the editor's mode go
    through the bridge (`editor_sheet_commit_edit_by_id`,
    `editor_sheet_begin_edit_at_end_by_id`,
    `editor_sheet_cursor_from_mouse_by_id`); the rest call `editor_sheet_*`
    directly, as the `Editor::Sheet*` methods did. `BuildSheetSlots` keeps
    its vector signature for ui_pane.cpp (a wrapper copying the C lists).
    `kDoubleClickThresholdSec` is `UI_DOUBLE_CLICK_THRESHOLD_SEC`.
  - Verification: a new `tools/replay/sheet-mouse.json` (cell click,
    drag select, column-edge drag, double-click autofit, row-edge
    double-click fit and drag, header menus opened and closed, "apply
    ticked" with all ticked and with none via link hints, double-click
    edit, caret click, typing, commit by clicking another cell).
- [x] `ui_office.c` (1.8k; after editor_office)
  - `ui_office.{h,c}` (`mep_c`): font choice, word-wrap, the anchored
    table/image height, format and `$...$` display runs, the icon rail
    with the Outline panel, the Format/Insert panel and the scrollbar
    drag. `g_office_status` (`OfficeStatusInfo`) is a C struct there (the
    Outline rows are a C array); `kOffice*W` come from `UI_OFFICE_*`.
    `OfficeWrapLine` is `EditorOfficeWrapLine` and `OfficeFormatRun` a C
    struct; the old names are ui_state.h wrappers copying into vectors, so
    ui_pane.cpp and ui_pres are unchanged. Click actions are static
    functions with the format letter/alignment/tab in the context pointer;
    the Outline row jump carries `{buffer_id, para}` in a refcounted heap
    context (`ui_action_with_data`, new in ui_click.c, so a link hint that
    outlives the frame keeps it). The three Insert prompts go through the
    bridge (`editor_office_insert_{image,table,math}_prompt`).
  - Nothing in the tree opens the Format panel (`g_office_format_open` is
    never set true); it was verified with both drivers built from a
    scratch `ui_globals.c` that starts it open.
  - Verification (2026-12-14, build/c-agent-r, frozen `-O0` libraries):
    new `tools/replay/office-panels.json` (rail hover, Outline open, row
    jumps, thumb drag by mouse_down/move/up, track click, close, full
    width drag) and the same corpus with the Format panel open (hover,
    B/I/U/S over a visual selection, the four alignments, Insert tab,
    image/table/equation prompts answered, tab switch, both closes,
    Outline toggled back): 27 and 7 checkpoints, 0 differing pixels and
    identical state under software and Mesa GL. (`ui.mouse_drag` let the
    release land in the same frame as the last move, which made even
    old-vs-old runs differ; the scenario uses separate down/move/up.)
- [x] `ui_pres.c` (0.9k; after editor_pres)
  - `ui_pres.{h,c}` (`mep_c`): colours and theming, faces, the maths
    fallback segments, text layout (`ui_pres_layout_text` into C
    `UiPresLayout`), the picture textures (an IntMap keyed by blob address
    with the themed flag in the low bit, swept when refs == 1), shapes,
    slides, caret and click-to-character, handles, the toolbar, colour
    row, thumbnails, footer and the canvas mouse. Toolbar/swatch/thumbnail
    actions are one `pres_run_act` over a heap `{pane, buffer, act, arg,
    hex}` context; focus goes through the new bridge entry
    `editor_pane_focus` (`FocusPaneById`). `g_pane_control_tooltip_text`
    is a C `Str` in ui_globals (C++ sees a `StrField`), and
    `g_pres_textures` left main.cpp.
  - Differences, none observable: the maths-layout cache is trimmed (past
    2,000 entries) at the start of a layout instead of inside a lookup,
    where HEAD's `clear()` could free layouts the same layout still
    pointed at; a themed picture builds its ramp once instead of once
    per pixel (same ramp, same bytes).
  - Verification: new `tools/replay/pres-corpus.json` (a deck built over
    Lua: wrapped bold centred text with a tab and maths-face symbols,
    inline and display maths, rect/ellipse/roundrect with fills and
    outlines, a line, a PNG picture, a bulleted second slide; then
    thumbnail clicks, toolbar tooltip, fill palette and swatches, shape
    move and resize drags, double-click into text, typing, caret click,
    theme off, presenting and advancing): 22 checkpoints, 0 differing
    pixels under software and Mesa GL. The caret blinks by wall-clock
    time, so a run can differ by that 2-pixel bar alone (old-vs-old too);
    one run per renderer matched completely.
  - Batch evidence for `ui_office.c` and `ui_pres.c`: all 13 earlier
    `tools/replay` scenarios with `--screenshot-all` matched under both
    renderers; strict gcc/clang C17 `-Werror`, zig Windows compile and
    the header check (1211 headers) pass; `all`, `mep-amalgam` and
    `tests` build; the Emscripten build (build/c-agent-r-web) links.
    The bridge regeneration differs from the previous output only by the
    four new entries.
- [x] `ui_orgview.c` (1.5k; after editor_orgview)
  - 2026-12-14 (agent x): `ui_orgview.{h,c}` (`mep_c`; `ui_orgview.cpp` is
    gone): the Kanban board (toolbar, columns, kebab menu, cards, drop
    previews and ghosts) and its mouse drag state machine, the Gantt chart
    (Days/Months/Years rulers, today line, divider, rows, bars, effort bars,
    milestones, dependency arrows) and its mouse (divider resize, fold
    toggle, double-click rename, right-click deadline, timeline clicks, bar
    move/resize), the SVG/PNG/PDF exports and the roam backlink-graph
    overlay. The board/chart edits call editor_orgview.c directly with an
    `EditorOrgHost` from the new bridge entry `editor_orgview_host`
    (`Editor::OrgViewHost`, made public), one fresh host per edit as each
    Editor method built; the roam graph's C++ vectors are read through nine
    new bridge entries (`editor_roam_graph_title/query/node_count/node_hop/
    node_title/node_path/edge_count/edge/filtered`). Click actions are one
    `orgview_run` over `ui_action_with_data` contexts (a column rename
    carries the name after the struct); the two prompts are C
    `EditorPromptCallback`s. `DrawFloatFrame` is C too (`ui_overlays.{h,c}`,
    `ui_float_frame`; `FloatFrame` = `UiFloatFrame`), and
    `kKanban*` left editor_sessions.h as `UI_KANBAN_*`. Old names that other
    files still call are ui_state.h wrappers.
  - The SVG writer formats floats with `%g` of the double: an `ostream <<
    float` vs `snprintf("%g")` differential over 5.6M floats (4M random bit
    patterns, 1.6M grid values, inf/nan/denormals) had 0 mismatches. The PDF
    writer keeps the literal `%%EOF` the ostream wrote. The
    `std::unordered_map` id -> headline lookups became a reverse scan of the
    rows (last row with the id wins, as the map's overwrite did).
    `std::clamp` keeps libstdc++'s min(max()) form; HEAD's assertion-enabled
    clamp aborted when hi < lo (a board with no columns during a new-card
    drag, a label-column drag in a pane under 200 px wide); the C clamps.
    Differences: the SVG/PDF are written with `fs_write_file` (binary,
    UTF-8 paths on Windows) instead of `std::ofstream` (text mode), so on
    Windows the SVG now has LF line endings; on POSIX the bytes are equal.
  - Verification: frozen-library drivers (build/c-agent-x) and a new
    `tools/replay/orgview-corpus.json` (Gantt: row focus, double-click
    rename, fold/unfold, right-click deadline on a milestone, timeline
    click, bar move and both edge resizes with mid-drag live previews, a
    short bar click, divider drag, SVG/PNG/PDF exports at Days, SVG at
    Months and Years, PDF at Years, `f` fit (fractional px/day) then SVG and
    PDF -- every exported file compared byte for byte; Kanban: add column
    by prompt, column menu, rename by prompt, delete a column, card focus,
    cross-column and same-column card drags, a column drag, a new-card chip
    drag into rename and typing, menu dismissal; the roam graph with six
    nodes (a path label, a long label, hops 0-3, an out-of-range edge),
    query typing, selection, and an empty graph): 56 checkpoints, 0
    differing pixels, identical state and files.
  - Batch evidence (2026-12-14, build/c-agent-x): old and new drivers
    linked against the same frozen `-O0` libraries; all 18 `tools/replay`
    scenarios with `--screenshot-all` matched under the software renderer
    and Mesa GL (36 of 36 runs exact). `all`, `mep-amalgam` and `tests`
    build; the Emscripten Debug build (build/c-agent-x-web) links; strict
    gcc/clang C17 `-Werror` and a zig Windows compile pass for ui_orgview.c
    and ui_overlays.c; the header check passes (1216); the fold (69), sheet
    (122), pdf (38), symbol-picker, UTF-8 motion and lua_ui (5) live checks
    pass. The bridge regeneration differs from the previous output only by
    the ten new entries (and the editor_orgview.h include) and `--check`
    passes. No frame-time run: nothing converted here is on the
    cpp_2k/org_20k paths (the float frame draws only under an overlay, the
    board/chart only in their panes).
- [~] `ui_overlays.c` (1.3k), `ui_popups.c` (1.6k), `ui_sidebars.c` (0.6k) -- after overlay/picker/complete/sidebar -- ui_overlays done; ui_popups and ui_sidebars remain
  - 2026-12-14 (agent x, with `ui_orgview.c`): `ui_overlays.{h,c}` exists
    in `mep_c` with the float frame only (`ui_float_frame`; ui_state.h's
    `DrawFloatFrame` wraps it). The rest of ui_overlays.cpp joins it there.
  - 2026-12-14 (agent z): six overlays moved into `ui_overlays.c`: the
    prompt (masked, caret at the byte cursor, title-sized width), confirm
    (danger header/border, default hint), select (multi-row items,
    selection-following scroll), which-key, the `z` fold hint panel (normal
    and visual) and the help/text overlay (`ui_show_overlay`;
    `g_help_overlay_text` is file-static C, its main.cpp definition and
    ui_menus.cpp's `ShowOverlay` are gone). ui_state.h's `Draw*Overlay`,
    `ShowOverlay` and `kFoldPanelEdgeWidth` (= `UI_FOLD_PANEL_EDGE_WIDTH`)
    wrap them. The C++-member text comes through 8 new bridge entries
    (`editor_prompt_title/input`, `editor_confirm_message`,
    `editor_select_title/item_count/item`, `editor_whichkey_title/entries`
    -- icons as their UTF-8 from `Utf8FromCodepoint`); prompt cursor/mask,
    confirm flags, select index, zen/status bar and mode are read from
    EditorState. Text keeps the C-string (first NUL) drawing of the c_str()
    calls. One guard added: a negative select index (UB in HEAD) counts one
    row. Still C++ in ui_overlays.cpp: the Org block settings popup (its
    rows still via `OrgSettingsRows()`), the previews/file-preview float,
    the picker and the picker doc preview; ui_popups and ui_sidebars are
    untouched.
  - Verification: frozen-library drivers re-taken after the bridge change
    (build/c-agent-z) and a new `tools/replay/overlays-corpus.json` (30
    checkpoints: prompts with caret moves, typing, Home, UTF-8, masked, a
    six-line title and no title; confirms default no/yes, long and short;
    a 40-item select with a three-row item scrolled to the end, an untitled
    one and an empty one; which-key top level and a group; the fold panel in
    Normal and Visual; Help > Keybindings and About through the menu bar).
    overlays-corpus, ui-corpus, editor-modal, click-corpus,
    editor-workspace and pane-corpus with `--screenshot-all` under software
    and Mesa GL: 12/12 exact. The danger confirm has no scripted trigger
    (only a git worktree force-delete opens it). Bridge regeneration added
    only these entries; `--check` passes. Strict gcc/clang C17, zig Windows and check_c_headers (1226) pass; `all`,
    `mep-amalgam` and `tests` build; the Emscripten build links; fold (69),
    sheet (122), pdf (38), symbol-picker, UTF-8 motion and lua_ui (5) live
    checks pass. No frame-time run: none of these draws unless its overlay
    is open.
  - 2026-12-14 (agent gg): the rest of ui_overlays.cpp is C and the file
    is gone. In `ui_overlays.c`: the settings popup
    (`ui_org_settings_overlay_draw`: org block header args, mepml blocks
    and mep's own Settings panel -- sections, the label/value columns,
    dropdown/switch arrows, list_popup rows, text and number fields with
    their carets, wide_text prose boxes wrapped to byte ranges that
    partition the text (handed back through the new bridge entry
    `editor_org_settings_set_wide_lines`), line-based scrolling, the
    footer key help, and the open drop-down with group headings, labels,
    the filter line, "no match"/allow_custom notes and the above/below
    flip). It reads EditorState's C rows (`org_settings_rows_`, copied per
    frame as `OrgSettingsRows()` did, so a click that reloads them cannot
    pull them out from under the loop) and the index/editing/pending/
    cursor/list state directly; clicks go through
    `editor_org_settings_select_ui` / `_list_choose_ui` (the C++ methods
    pass Editor::OrgSettingsHost()). The read-only preview float
    (`ui_preview_overlay_draw`, texts via `editor_preview_texts`), the
    file preview float (`ui_file_preview_float_draw`: tick, both texture
    syncs, text with spans and tabs as one column, pictures scaled to fit,
    left/right placement; the previews read through
    `editor_file_preview_view` as views of Editor::FilePreview), and the
    picker (`ui_picker_overlay_draw`: hint footer with the
    replace-standard case, tab strip, prompt and caret, results with spans
    or UTF-8 through ui_draw_text, the preview column -- PDF/HTML page,
    picture, colorscheme swatches from `editor_theme_find`, or text with
    glyph, wrap, scroll, foreground and background spans). The picker reads
    the existing `editor_picker_strings` / `_items_count` / `_item` /
    `_item_spans` / `_preview_spans` bridge entries, and the new
    `editor_picker_doc_preview`; the HTML page preview is still C++
    (`ui_html_draw_picker_preview`, an extern "C" entry in ui_html.cpp, as
    ui_text.c reaches ui_menus.cpp). `PickerLineColors` /
    `DrawPickerColoredRun` are C (`ui_picker_line_colors` takes a row
    filter so the per-row grouping needs no map; ui_popups.cpp and
    ui_sidebars.cpp use them through ui_state.h wrappers). New bridge
    entries: `editor_preview_texts`, `editor_file_preview_tick`,
    `editor_file_preview_view`, `editor_picker_doc_preview`,
    `editor_org_settings_select_ui`, `editor_org_settings_list_choose_ui`,
    `editor_org_settings_set_wide_lines`.
  - Verification: frozen-library drivers re-taken after the bridge change
    (build/c-agent-gg) and a new `tools/replay/picker-corpus.json` (43
    checkpoints, generator scratchpad gg/scen/mkpick.py; a 1000x650 window,
    so the panel scrolls): mep's Settings panel with every row kind
    (sections, hints, a list_popup row with labels and groups, number,
    switch, a cycled choice, an allow_custom list, a text field, a wide
    prose row and an empty one) -- j/k, Ctrl-N cycling, the drop-down open,
    stepped, filtered, with no match, cancelled, an allow_custom filter,
    text editing with the caret moved, wide-text typing that re-wraps and
    Up between wrapped lines, row and field clicks; an org src block's
    header-argument popup (move, edit, Ctrl-N cycle that rewrites the
    header); the preview float with a diff hunk and untitled; the picker
    with span items and UTF-8 items, a query, moves, scrolling 40 rows,
    no matches, an own hint (joined, and replacing the standard one), a tab
    strip, a text preview with wrap, foreground and background spans, a
    glyph preview, the Colorscheme swatches (a known theme and an unknown
    one), an empty picker, a picture preview; the file preview float
    beside a split pane with text (spans, a tab) and with a picture.
    All 22 `tools/replay` scenarios with `--screenshot-all` under the
    software renderer and Mesa GL: 42 of 44 runs exact; pres-corpus
    differed in both only by its caret's 2-pixel blink bar (three
    checkpoints, bounding boxes 2 px wide). picker-corpus first differed on
    the software renderer at two wide-text checkpoints taken while a
    47-character `ui.type_text` was still being typed (one character per
    frame, two replays running at once); with a 4 s settle it matched under
    both renderers. Strict gcc/clang C17 `-Werror`, zig Windows and
    check_c_headers (1235/0) pass; `all`, `mep-amalgam` and `tests` build;
    the Emscripten build links; fold (69), sheet (122), pdf (38),
    symbol-picker, UTF-8 motion, lua_ui (5) and mepml_settings live checks
    pass. The bridge regeneration differs from the previous output only by
    the seven entries and `--check` passes.
    Frame time (the file preview float's tick and texture syncs run every
    frame): bench_live cpp_2k, org_20k and org_images, software renderer,
    old/new drivers alternated twice: frame_idle/scroll/cursor_down medians
    of the new driver were within noise of (and slightly under) the old
    in every pair (e.g. org_20k idle 8.33 -> 8.04 ms, cpp_2k idle 9.34 ->
    8.99 ms in the second pair).
- [x] `ui_pdf.c` (0.6k; after editor_pdf)
  - `ui_pdf.{h,c}` (`mep_c`): the PDF picker preview (render job,
    recolor, upload, match rects, scroll to the match) and its release,
    with `g_pdf_picker_preview` a C struct. The `std::async` render is
    editor_pdf.c's worker render, now public as
    `editor_pdf_render_start/done/doc/take/free` (the same job the pane's
    page renders use; the render holds its own `PdfDocCore` reference,
    which is what the `shared_ptr` copy in the lambda did).
    `MakeThemedPdfRamp` stays a C++ inline; C uses
    `ui_make_themed_pdf_ramp`.
  - Verification: a new `tools/replay/pdf-picker.json` (a three-page
    text PDF, `MepPdfSearch` for a term on every page, moving through the
    matches across pages and back, changing the query, closing and
    reopening the picker).
- [ ] `ui_html.c` (2 units: layout engine 2.5k, paint + omnibar 0.9k; after editor_html)
- [x] `ui_cad.c` (0.85k; after editor_cad), `ui_model3d.c` (2.15k; after editor_model3d)
  - 2026-12-14 (agent z): `ui_model3d.{h,c}` (`mep_c`; `ui_model3d.cpp` is
    gone): the menubar with its File/Edit/Add/View (and, in Edit Mesh mode,
    Mesh) dropdowns, the tool sidebar (tools, Grid/Wireframe/Snap, Edit Mesh,
    tooltips), the Outliner (depth-indented, visibility, shift-select,
    ellipsized names) and Inspector (single-object number fields, rename,
    colour and texture prompts; multi-selection delta/factor fields through
    the transforms batch), the viewport (shadow pass, render texture, grid,
    wire/unlit/texture toggles, selection boxes, vertex markers, gizmo arrows,
    cubes and rings), camera orbit/pan, click-to-select (box then exact mesh
    test), the gizmo/free Move/Rotate/Scale drags with snapping and the
    descendant cascade, vertex click/shift/drag and box select, the status
    readout, and the off-screen renders behind `model.renderToImage`,
    `model.renderAnimationToVideo` and File > Render Image
    (`ui_model3d_render_to_image_file` / `_animation_to_video_file`: RGBA
    render, box downsample, `jpeg_encode` + `mov_write_file`). The three drag
    states (Vec3f vectors) and the GPU mesh/texture caches and render targets
    (`std::unordered_map`s) are file-static C state (IntMaps of boxed
    entries); their main.cpp definitions are gone. Every action calls
    editor_model3d.c directly; focus, prompts, save and the filename use the
    existing bridge entries, notifications `editor_notify_push`. Menu items
    are static `{label, act}` tables run by one `m3d_do` over
    `ui_action_with_data` contexts; prompts are `EditorPromptCallback`s whose
    heap contexts carry the captured vertex/selection ids after the struct.
    ui_state.h keeps `kModel3D*`, `Model3DRenderToImageFile`,
    `Model3DRenderAnimationToVideoFile` and `DrawModel3DPane` as wrappers.
    No new bridge entries.
  - Verification: frozen-library drivers (build/c-agent-z) and a new
    `tools/replay/model3d-corpus.json` (93 checkpoints: every dropdown and
    most items incl. Undo/Redo, Duplicate (with children), Mirrored (prompt,
    upper-case axis), Radial Array (valid and count < 2), Group, Clear
    Parent, normals, both Deletes; tooltips; Outliner select/shift/visibility;
    Inspector value/rename prompts incl. a bad number and a cancel; the
    multi-selection delta fields; Move/Scale handle and Rotate ring drags
    with mid-drag checkpoints, free drags with snap, multi-object drags with
    the cascade; viewport picking; middle/right-button and tool camera
    drags; File > New; Edit Mesh on a plane: vertex click, shift add/remove,
    vertex drag, box selects, Make Face, Subdivide, Extrude/Inset prompts,
    Merge, Delete Vertices, Dissolve, the mode dropping on a two-object
    selection; the off-screen Color and Texture fields through link hints;
    File > Render Image, Save As, Save, `model.renderToImage` (opaque and
    transparent/unlit) and `model.renderAnimationToVideo` -- render.png,
    scene.gltf, rpc*.png and anim.mov compared byte for byte). All 19
    `tools/replay` scenarios with `--screenshot-all` under the software
    renderer and Mesa GL: 36 of 38 runs exact; pres-corpus differed in both
    only by the caret's 2-pixel blink bar. Strict gcc/clang C17 `-Werror`
    and a zig Windows compile pass; check_c_headers 1223/0 failed; the
    Emscripten Debug build (build/c-agent-z-web) links.
  - 2026-12-14 (agent gg): `ui_cad.{h,c}` (`mep_c`; `ui_cad.cpp` is gone):
    the viewer pane (input: timeline play button, track click and scrub,
    orbit/pan drags, the unfocused wheel zoom; the CPU render through
    `fem_render_scene` into a per-buffer cached texture, half resolution
    while dragging, re-rendered only when generation/time/camera/size
    change; the empty-scene note, the timeline with its lightness-derived
    ink, the footer), the part pane (outliner with failed/selected/
    suppressed rows and the imported-geometry note, camera drags, the
    software-shaded part -- back-face cull, headlight shade, painter's sort
    -- or its wireframe, the axis triad, the footer) and the 2D sketcher
    (two-density grid and axes, profiles with areas and holes, sampled
    curves with dashed construction geometry, fixed/free/selected points,
    pending clicks, every tool's clicks, shift-select, point drags,
    middle-drag pan, the solver status band). Every edit calls
    editor_cad.c directly (`editor_cad_*`, `editor_cad_sketch_*`,
    `editor_cad_viewer_*`); curves are `cad_sketch_curve` +
    `cad_curve3_domain/_length/_point` (the C behind HEAD's
    `cad::Curve3`); the C++ Vec3d operators are spelled out in their
    evaluation order. `g_viewer_textures` (a `std::map`) is a file-static
    IntMap in ui_cad.c and the sketcher's middle-drag pan statics are
    file-static too; the main.cpp definition and the `CadSketchToScreen` /
    `CadSketchFromScreen` / `CadSketchSnap` / `ViewerTexture` declarations
    are gone. ui_state.h keeps `kViewerTimelineH` and the three `Draw*Pane`
    names as wrappers. No bridge entries. The facet sort is
    `sort_like_std` (HEAD's `std::sort` tie order).
  - Verification: frozen-library drivers (build/c-agent-gg) and a new
    `tools/replay/cad-corpus.json` (53 checkpoints, generator
    scratchpad gg/scen/mkcad.py): a sketch with a rectangle around a circle
    (a profile with a hole), an arc, a construction line, a fixed point and
    an ellipse; an API selection; a conflicting distance+vertical pair (the
    red status); line (chained, pending marker), construction line,
    rectangle, circle, arc and point tools by mouse; select, shift-select
    and shift-deselect; a point drag with a mid-drag checkpoint; snap off;
    a middle-drag pan; zoom in/out (grid densities) and fit. The part pane:
    empty, extruded (shaded), a failing revolve (warn row and message),
    selected and suppressed features, wireframe, an API camera, orbit, shift
    and middle-button pans with mid-drag checkpoints, STEP export and
    .mepcad save (compared byte for byte) and the STEP re-opened as an
    imported part. The viewer: empty, a scripted scene (mesh, label, point,
    line) at two times and an API camera, orbit (half-resolution mid-drag
    checkpoint), shift and middle pans, play/pause then a pinned time, a
    track click, a scrub drag (mid and end), mesh lines toggled. The
    playing state's pause bars have no checkpoint (the time advances with
    wall-clock frames).
  - Batch evidence (2026-12-14, build/c-agent-gg): old and new drivers
    linked against the same frozen `-O0` libraries; all 21 `tools/replay`
    scenarios with `--screenshot-all` under the software renderer and Mesa
    GL: 42 of 42 runs exact (cad-corpus's 53 checkpoints and saved files
    included). `all`, `mep-amalgam` and `tests` build; the Emscripten Debug
    build (build/c-agent-gg-web) links; strict gcc/clang C17 `-Werror` and
    a zig Windows compile pass; check_c_headers 1235/0 failed; the fold (69),
    sheet (122), pdf (38), symbol-picker, UTF-8 motion, lua_ui (5) and
    mepml_settings live checks pass; mep-cad-live-test and
    mep-viewer-live-test pass. mep-cad-sketch-live-test fails at "the
    rectangle tool should have made 4 lines" (the mouse drew one point) --
    identically with the old C++ ui_cad.cpp driver (and in an earlier
    agent's run), so it predates this. No frame-time run: the CAD panes
    draw only when shown.
- [ ] `ui_pane_header.c` (0.7k)
- [ ] `ui_text_pane*.c` (5.4k in 3 units; after editor_org_render and editor_mepml)
- [ ] `ui_layout.c` (2.0k) + `ui_input.c` (1.9k)
- [ ] `main.c` (1.8k) -- frame loop, automation methods, headless runners; `editor_init` called explicitly; the frame-level exception catch goes

### `quit` (137 lines)

- [x] `quit_live_test.cpp` (137, test/bench) -- quit_live_test.c over agent_rpc_test_harness: passes (0.1-0.15 s quit), 7 request frames identical old vs new (Stage 10 `agent` has the method)

### `session` (385 lines)

- [x] `session_restore_test.cpp` (385, test/bench) -- session_restore_test.c over agent_rpc_test_harness (std::map of buffer names became a small id/name array): passes, all 16 request frames identical old vs new (only the fixture files are written in a different order: the C++ ofstreams flushed in destruction order)

### `viewer` (234 lines)

- [x] `viewer_live_test.cpp` (234, test/bench) -- viewer_live_test.c over agent_rpc_test_harness: passes, same output (timing aside), 25 request frames identical old vs new

### `bench` (1.2k lines)

- [x] `bench_util.h` (425). The C harness owns argument parsing, entry and scenario filters, timing, statistics, and JSONL output. Existing C++ callers use a callback adapter. At `-O0`, all standalone benchmark targets built, the aggregate benchmark sources compiled, and the Lua, terminal, and mepml runs verified filtering, JSONL, and repetition statistics.
- [x] `bench/bench_core.cpp` (224, test/bench). C runs the regex, compression, image codec, JSON, and spell benchmarks through their native APIs. All 27 scenario IDs, workload counts, and repetition counts matched the previous executable at `-O0`.
- [x] `bench/bench_docs.cpp` (69, test/bench). The Org outline, HTML parsing with and without styling, and SVG raster scenarios call the native C APIs. All five produced the expected JSONL scenario IDs in the aggregate Debug benchmark at `-O0`. The HTML run used a temporary fixture because the generated README was absent.
- [x] `bench/bench_editor.cpp` (139, test/bench). C owns fixture creation, scenario registration, commands, and timing. The generated editor bridge invokes the existing editor methods, with C++ stubs for windowless UI hooks. At `-O0`, four records matched the previous executable. All 11 10,000-line scenarios and the 60,000-line load also ran.
- [x] `bench/bench_project.cpp` (73, test/bench). C runs project search and Git status, discovery, and branch benchmarks directly. All nine scenario IDs, workload counts, and repetition counts matched the previous executable at `-O0`, and aggregate entry order matched.
- [x] `bench/bench_syntax.cpp` (108, test/bench). The C workloads call the native tree-sitter APIs for cold and incremental highlighting, buffer switches, joins, and folding. At `-O0`, the aggregate entry order matched, and 12 Lua and cross-language join records matched the previous executable.
- [x] `bench/fixtures.h` (102, test/bench). The shared suite reads fixtures, splits and joins lines, grows inputs, and generates deterministic prose in C. All aggregate workloads now call the C fixtures directly. The Debug document, syntax, and editor benchmark runs exercised them at `-O0`.
- [x] `bench/mep_bench_main.cpp` (18, test/bench). The C entry point installs the native backends and registers all five workload groups through the C session. The Debug executable retained its 19-entry listing and order at `-O0`.

## Stage 12. Finish

- [x] `tools/amalgamate.cpp`, `check_help.cpp`, `filter_compile_commands.cpp`, `gen_reference_pages.cpp`
  - `amalgamate.c` generates the combined C++ editor and driver. The
    target links the remaining support objects from the regular build,
    including migrated C modules. The native amalgamated build passed
    and matched the regular executable in all four Xvfb replays.
  - `filter_compile_commands.c` matched the C++ tool byte for byte on
    the native database and on fixtures covering filtering and Unicode
    escapes.
  - `check_help.c` matched the C++ tool's exit codes and both output
    streams for fixtures exercising all five checks and for the full
    strict repository audit. The audit originally reported nine help issues,
    which are now resolved.
  - `gen_reference_pages.c` matched all eight generated Org files byte
    for byte, including 811 Lua bindings, 459 commands and 202 leader
    entries. Unicode, ordering and CLI failure fixtures matched. The
    repository generation also passed under ASan and UBSan.
- [x] `tools/ts_generate` and `tools/ts_grammar_diff/maxima_check.cpp` migrated to C
  - `maxima_check.c` matched the old executable byte for byte on 619
    Maxima corpus files and fixtures for CRLF and missing paths. The
    Maxima LSP and formatter tests passed. The checker uses a C API for
    the C reader migrated under Maxima in Stage 5. A fresh comparison
    matched all 517 paths in the retained corpus manifest byte for byte.
  - `corpus_test.c` passed all 4,298 cases. CLI and fixture output
    matched the old runner, including CRLF, field handling, expected
    errors, skipped cases, and failure output. ASan and UBSan passed the
    targeted fixture run.
  - `grammar_js.c` matched the evaluated JSON for all 50 JavaScript
    grammars. Ten representative grammars matched in all six generated
    files, and module resolution and evaluation error fixtures matched.
  - `json.c` now parses and writes the generator's ordered JSON with
    exact numeric literals. A C++ adapter remains for the generator
    stages still using C++ objects. The old and new JSON tools matched
    on 2,264 inputs under ASan and UBSan, and all six generated files
    matched for ten representative grammars. A separate Nim rerun also
    matched the old generator and reproduced its existing difference
    from the committed `parser.c`.
  - `main.c` owns the generator CLI, metadata lookup, and file I/O.
    The C++ pipeline still builds the grammar tables. CLI fixtures
    matched for ABI fallback and override, parent metadata, symlinks,
    explicit JSON input, and existing error diagnostics. Nine grammars
    matched across all six generated files. Invalid ABI values now
    return a usage error. Both regeneration recipes request
    ABI 14 for Nim, which reproduced all six committed Nim outputs.
    The corrected full regeneration command matched all 50 grammars.
    That run began before the decoder port and finished after its build.
  - `parse_grammar.c` decodes grammar rules and prunes unreachable
    variables before handing the remaining C++ stages the grammar.
    ASan and UBSan passed on all 50 committed grammar JSON files.
    Fixtures matched for malformed rules, unreachable cycles, and
    regex flag diagnostics. Nine representative grammars matched
    across all six generated files.
  - `rust_sort.c` computes the same unstable-sort permutation over
    indices. The adapter applies it to the remaining C++ objects.
    ASan and UBSan passed 43,680 differential cases comparing exact
    permutations and comparator traces. Nine representative grammars
    matched all six generated files, and all 4,298 corpus cases passed.
  - `character_set.c` owns the lexer's character ranges and implements
    their set operations, ordering, and hashing. The C++ wrapper retains
    value semantics around the C storage. ASan and UBSan passed 20,000
    differential pairs. Eight grammars matched all six output files
    and all 4,298 corpus cases passed.
  - `token_set.c` owns the packed terminal and external sets, including
    logical bit lengths. A C++ wrapper retains value semantics.
    ASan and UBSan passed 216,000 differential operations and fixtures
    for trailing zero bits. Eight grammars matched all six generated
    files, and all 4,298 corpus cases passed. A fixed executable from
    the token-set build reproduced all 50 committed grammars.
  - `nfa.c` owns the NFA state table and its character ranges, and
    implements split-state closure, completion lookup, and transition
    grouping by indexing that table. A C++ wrapper retains value
    semantics for the grammar builder. ASan and UBSan passed 12,500
    differential cases covering state ownership, cycles, and overlapping
    transitions. The C state-storage build reproduced all six outputs
    for all 50 committed grammars and passed all 4,298 corpus cases.
  - `regex_class.c` owns the regex character-class ranges and implements
    canonicalization, set operations and Unicode simple case folding.
    ASan and UBSan passed 192,000 differential set operations and
    401 case-fold comparisons. Fourteen regex grammar fixtures and
    all 4,298 corpus cases passed. All six generated files matched for
    each of the 50 committed grammars. The regex parser and its
    high-level IR still use C++.
  - `regex_unicode.c` implements Unicode property aliases, named
    classes, Perl classes, and character classification for regex
    parsing and keyword detection. The generated Unicode 16 tables
    now compile as C with unchanged contents. ASan and UBSan passed
    2,098 differential property queries and three classification
    comparisons for every Unicode code point. Twenty-five regex grammar
    fixtures and all 4,298 corpus cases passed. All six generated
    files matched for each of the 50 committed grammars.
  - `regex_input.c` owns the decoded pattern and implements UTF-8
    conversion, cursor movement, and escape classification. ASCII
    class lookup and expansion now use the C character-class table.
    ASan and UBSan matched the previous parser's intermediate
    representation or diagnostics for 40,135 patterns. Twenty-five
    generator fixtures and all 4,298 corpus cases passed. All six
    generated files matched for each of the 50 committed grammars.
  - `regex_hir.c` owns the high-level regex IR and implements literal
    merging, class merging, repetition simplification, and common-prefix
    factoring. The NFA builder reads the C tree directly. ASan and UBSan
    matched the previous IR or diagnostics for 55,150 patterns.
    Twenty-five generator fixtures and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - `regex_ast.c` owns syntax nodes, their child arrays and character
    class trees. `regex_translate.c` translates those nodes to the C
    high-level IR, including scoped flags and class set operations.
    ASan and UBSan matched the previous IR or diagnostics for
    55,190 general patterns and 13,122 scoped-flag patterns.
    Twenty-five generator fixtures and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - `regex_parse.c` completes the C regex pipeline from pattern bytes
    through the high-level IR. The generator calls the C parser directly
    and the former C++ parser is removed. The parser builds and links with
    GCC in C17 mode. ASan and UBSan matched the previous IR or diagnostics
    for 78,312 patterns. Twenty-five generator fixtures and all 4,298
    corpus cases passed. All six generated files matched for each of
    the 50 committed grammars.
  - `nfa_build.c` expands regex patterns and string literals directly
    into C NFA states. It handles repetition, alternative ordering,
    lexical precedence, separator transitions, and the generator's ASCII
    shorthand substitutions. ASan and UBSan matched 30,016 NFA graphs
    or assertion rollbacks. Thirty-three generator fixtures and all
    4,298 corpus cases passed. All six generated files matched for each
    of the 50 committed grammars. The regex-to-NFA path also passed a
    standalone GCC C17 build and smoke test.
  - Lexical token assembly now runs in `nfa_build.c`, including rule
    traversal, empty-rule diagnostics, immediate tokens, separator
    attachment, and completion and implicit precedence. The grammar
    builder supplies a borrowed view of its normalized rules.
    ASan and UBSan matched NFA states, token metadata, or diagnostics
    and rollback across 30,000 rule trees. Thirty-three generator
    fixtures and all 4,298 corpus cases passed, as did a standalone
    C17 token assembly smoke test. All six generated files matched
    for each of the 50 committed grammars.
  - `validate_grammar.c` checks conflicting precedence orderings,
    undeclared precedences, and indirect recursion over the normalized
    grammar. Lexical assembly and validation share the borrowed rule
    view. ASan and UBSan matched 60,000 mixed validation cases and
    20,000 dependency graphs. Fifteen generator fixtures and all
    4,298 corpus cases passed. A standalone C17 test checked a chain
    of 30,000 rules and reported the expected cycle when one was added.
    All six generated files matched for each of the 50 committed grammars.
  - `intern_symbols.c` resolves rule references, external names,
    supertypes, conflicts, inlines, and the word token in the original
    diagnostic order. An adapter updates the owning C++ rule objects.
    ASan and UBSan matched 25,000 symbol-interning cases, including
    5,232 diagnostics. Thirteen generator fixtures, all 4,298 corpus
    cases, and a standalone C17 smoke test passed.
    All six generated files matched for each of the 50 committed grammars.
  - `expand_repeats.c` owns repetition traversal, deduplication, auxiliary
    symbol numbering and naming, and hidden-rule promotion. C++ adapters
    construct and update the owning rule objects. ASan and UBSan matched
    40,000 repetition cases. Twelve generator fixtures and all 4,298
    corpus cases passed. A standalone C17 test covered hash collisions,
    auxiliary numbering, and hidden-rule promotion.
    All six generated files matched for each of the 50 committed grammars.
  - `flatten_grammar.c` expands alternatives, scopes precedence, fields,
    aliases and reserved words, and validates the resulting productions.
    The C++ adapter imports the ordered production arrays. ASan and UBSan
    matched 35,000 cases, including 85,573 productions from successful
    inputs. Twelve generator fixtures, all 4,298 corpus cases, and a
    standalone C17 smoke test passed.
    All six generated files matched for each of the 50 committed grammars.
  - `default_aliases.c` selects symbol defaults and removes redundant
    aliases directly from the C production arrays before C++ imports them.
    ASan and UBSan matched 40,000 cases, covering 149,085 defaults and
    171,661 cleared aliases. Twelve generator fixtures, all 4,298 corpus
    cases, and a standalone C17 test of ties and retained aliases passed.
    All six generated files matched for each of the 50 committed grammars.
  - `process_inlines.c` expands and deduplicates inlined productions in C,
    preserving replacement order and inherited aliases, fields, and
    precedence. The adapter imports the productions and resolves their
    indices to C++ pointers. ASan and UBSan matched 25,000 cases, covering
    34,300 generated productions and 26,971 replacement lists. Twelve
    generator fixtures, all 4,298 corpus cases, and a standalone C17
    smoke test passed.
    All six generated files matched for each of the 50 committed grammars.
  - `extract_tokens.c` deduplicates lexical rules, promotes single-use
    tokens, renumbers symbols, and resolves conflicts, extras, externals,
    word tokens, and reserved words. The C++ adapter retains rule
    ownership and supplies rule equality and cloning. ASan and UBSan
    matched 45,000 cases, including 24,457 extracted tokens and 6,903
    promotions. Fourteen generator fixtures, all 4,298 corpus cases,
    and a standalone C17 smoke test passed.
    All six generated files matched for each of the 50 committed grammars.
  - `node_type_json.c` assembles and serializes node-type entries from the
    C++ child summaries, preserving alias merging, field requirements,
    subtype ordering, and Rust-compatible ties. ASan and UBSan matched
    25,000 cases, including 2,758 dependency-cycle diagnostics. Twelve
    generator fixtures, all 4,298 corpus cases, and a standalone C17
    smoke test passed.
    All six generated files matched for each of the 50 committed grammars.
  - `node_summary.c` computes per-variable child and field summaries over
    the C productions and feeds the C node-type JSON builder directly.
    The C++ parse-table builder imports the summaries. ASan and UBSan
    matched 20,000 cases, including 76,976 fields from successful
    inputs and 2,691 diagnostics. Ten node-summary fixtures, twelve
    node-type fixtures, all 4,298 corpus cases, and a standalone C17
    smoke test passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `token_conflicts.c` computes the lexer token-conflict matrix and
    resolves token and transition precedence over the C NFA. The C++
    table builders call the C implementation. ASan and UBSan matched
    all six conflict flags for 42,000 token pairs from 6,000 generated
    NFAs. Sixteen lexer fixtures, all 4,298 corpus cases, and a strict
    C17 compilation passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `coincident_tokens.c` indexes the parse states shared by each
    terminal pair, supplying the keyword and lexer builders. A C17
    differential test under ASan and UBSan matched 879,795 ordered
    pair queries. Sixteen lexer fixtures and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `identify_keywords.c` selects keyword tokens from the C NFA,
    token-conflict matrix, and coincident-token index. A C17 differential
    test under ASan and UBSan matched 112,303 decisions across 15,000
    generated inputs. Eight keyword lexer fixtures, one external word-token
    fixture, sixteen general lexer fixtures, and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `following_tokens.c` builds terminal follow sets from adjacent
    production steps, reserved sets, and terminal extras. ASan and UBSan
    matched 75,217 sets. Four generator fixtures exercised reserved words
    and terminal, external, and nonterminal extras in regular and inlined
    productions.
  - [x] `table_tokens.c` selects terminals for error recovery and flags
    terminals whose parse actions cannot be reused. ASan and UBSan
    matched 408,000 decisions, including 16,828 recovery exclusions and
    65,136 fragile terminals. All 4,298 corpus cases and 37 generator
    fixtures passed.
    All six generated files matched for each of the 50 committed grammars
    with both token-analysis migrations enabled.
  - [x] `external_lex_states.c` maps internal terminals to external scanner
    tokens and assigns deduplicated scanner-state IDs in first-use order.
    `table_tokens.c` also orders used symbols, preserving the preferred word
    position. ASan and UBSan matched 46,794 scanner-state queries and
    180,623 ordered symbols. Thirty-five generator fixtures and all 4,298
    corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `lex_groups.c` builds lexer token groups from parse states and
    reserved words, including keyword substitution and first-compatible
    group selection. ASan and UBSan matched 105,000 assignments,
    including 52,701 merges. Thirty-nine generator fixtures and all
    4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `lex_dfa.c` builds the main, keyword, and single-token DFA state
    graphs from the C NFA, preserving precedence, separator handling, EOF
    acceptance, and state numbering. It also collects and deduplicates
    large character sets from single-token DFAs. The C++ NFA cursor and
    precedence adapters were removed. ASan and UBSan matched 84,000
    start-state requests, 89,670 states, and 4,064 large character sets.
    Forty-seven generator fixtures and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `minimize_lex.c` groups equivalent DFA states, stably orders the
    minimized table, and remaps parse-state lexer IDs before importing the
    result. ASan and UBSan matched all 557,835 input IDs and 345,687
    minimized states. Forty-seven generator fixtures and all 4,298 corpus
    cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `parse_state_groups.c` groups parse states by core, refines groups
    using compatibility and successor checks, and prunes and renumbers the
    resulting table with Rust-compatible size ordering. ASan and UBSan
    matched 1,002,650 group assignments and 436,168 retained state IDs.
    Forty-seven generator fixtures and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `parse_compat.c` checks terminal action compatibility and successor
    differences directly in C for the parse-state grouping pass. ASan and
    UBSan matched 390,000 state pairs, including 118,440 compatible pairs
    and 60,103 pairs with different successors. All 47 generator fixtures
    and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `unit_reductions.c` detects eligible one-child reductions and
    redirects references through the originating state's goto chain.
    ASan and UBSan matched 326,257 references, including 275,321 bypasses.
    Cycles, missing gotos, and extra shifts retain the original target.
    All 55 generator fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `first_last.c` computes FIRST and LAST terminal and external-token
    sets and reserved-set IDs for nonterminals, including recursive
    production graphs. ASan and UBSan matched 249,942 token sets and
    124,971 reserved-set IDs.
  - [x] `follow_closure.c` computes the lookahead information used to
    expand parse-item closures, preserving reserved sets and inherited
    lookaheads from single-symbol productions. ASan and UBSan matched
    1,018,692 closure entries. All 63 generator fixtures and 4,298 corpus
    cases passed with both analyses enabled.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `follow_closure.c` also applies local and inherited lookaheads to
    parse items and propagates reserved-set IDs through the word token.
    `parse_precedence.c` resolves numeric, named, and symbol precedence.
    ASan and UBSan matched 45,000 lookahead decisions and 45,000 precedence
    decisions. All 70 generator fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `parse_item.c` compares, equates, and hashes LR items through borrowed
    production steps. It preserves the inherited-field distinction between
    equality and ordering. ASan and UBSan matched 140,000 item pairs and
    their hashes, including 6,231 ordering-only ties. All 92 generator
    fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `production_info.c` collects direct and inherited field locations,
    trims trailing absent aliases, and assigns stable production metadata
    IDs. ASan and UBSan matched 84,500 ID assignments and 613,367 field
    locations. All 100 generator fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `parse_state_index.c` deduplicates full parse item sets and assigns
    independent core IDs in first-seen order. ASan and UBSan matched
    142,600 interning requests, including 64,854 repeats and 51,435 new
    states sharing an existing core. All 100 generator fixtures and
    4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `parse_precedence.c` arbitrates shift/reduce conflicts, including
    auxiliary repetition, precedence disagreements, and associativity
    ties. ASan and UBSan matched 65,000 decisions. All 108 generator
    fixtures and 4,298 corpus cases passed, including unresolved-conflict
    diagnostics.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `render_table.c` selects the dense parse-table prefix, groups
    compressed rows, and assigns stable offsets to unique action lists.
    ASan and UBSan matched 5,000 rows, 64,982 groups, and 550,000 action
    IDs. All 108 generator fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `render_parse_table.c` emits dense and compressed parse tables,
    compressed row offsets, and action lists from borrowed parse rows.
    A standalone ASan and UBSan test matched the emitted text exactly.
    All 108 generator fixtures and 4,298 corpus cases passed. The
    generated C parser compiled under C17 for ABI 14 and ABI 15.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `render_lex_metadata.c` assigns reserved-word set IDs and emits
    lexer modes, reserved words, and external scanner tables. A standalone
    ASan and UBSan test matched the emitted text exactly. All 108 generator
    fixtures and 4,298 corpus cases passed. Reserved-word fixtures matched
    and the generated Bash parser compiled on ABI 14 and ABI 15.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `render_production.c` emits field identifiers and names, deduplicated
    field-map slices and entries, and production alias sequences. A
    standalone ASan and UBSan test matched the text exactly. All 108
    generator fixtures and 4,298 corpus cases passed. The generated
    JavaScript parser compiled under C17 for ABI 14 and ABI 15.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `render_symbol_maps.c` emits the nonterminal alias map, primary
    parse-state IDs, and supertype symbol lists and slices. A standalone
    ASan and UBSan test matched the text exactly. All 112 generator fixtures
    and 4,298 corpus cases passed. The generated JavaScript parser compiled
    under C17 for ABI 14 and ABI 15.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `render_lexer.c` emits the main and keyword lexer functions and
    referenced large character-set declarations. A standalone ASan and
    UBSan test covered NUL, EOF, Unicode ranges, advance maps, and
    last-match selection among equally compact large sets. All 112
    generator fixtures and 4,298 corpus cases passed. The generated
    JavaScript parser compiled under C17 for ABI 14 and ABI 15.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `render_language.c` emits parser headers, compiler pragmas, table
    counts, scanner declarations, and the ABI-specific language export.
    A standalone ASan and UBSan test covered both ABI layouts. All 112
    generator fixtures and 4,298 corpus cases passed. The generated Bash
    parser compiled under C17 for ABI 14 and ABI 15.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `render_symbols.c` sanitizes identifiers and string literals and
    emits symbol enums, names, public symbol maps, and metadata. ASan and
    UBSan matched 100,000 identifier and literal pairs, including Unicode
    and arbitrary byte inputs. All 112 generator fixtures and 4,298 corpus
    cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `render_symbols.c` also allocates numeric suffixes for colliding
    identifiers and selects public symbols and alias matches. ASan and
    UBSan matched 142,594 assignments, including 46,389 mappings to a
    different symbol. All 120 generator fixtures and 4,298 corpus cases
    passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `render_symbols.c` resolves and orders production aliases and
    field names. `render_lexer.c` assigns numbered character-set names
    per terminal and for extras. ASan and UBSan matched 49,357 alias
    resolutions, 22,397 field names, and 78,381 character-set names.
    All 120 generator fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `normalize_input.c` normalizes parsed grammar rules before they
    enter the remaining C++ grammar model. It merges nested metadata,
    preserves token boundaries and pattern flags, and expands optional
    repetition. A standalone ASan and UBSan test and all 128 generator
    fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `normalize_input.c` also flattens and deduplicates alternatives,
    validates the normalized tree, and interns symbols before importing
    resolved rules. The C++ raw input model and its validation and
    interning adapters were removed. A standalone ASan and UBSan test and
    all 156 generator fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `normalize_input.c` runs token extraction and symbol remapping on
    the normalized C rules before importing the extracted syntax and
    lexical grammars. The C++ interned-grammar model and token extraction
    adapter were removed. A standalone ASan and UBSan test covered token
    promotion, external references, and cloned rules. All 170 generator
    fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `normalize_input.c` expands syntax repetitions on C rules before
    importing them. It interns repeated bodies, appends auxiliary rules,
    and removes promoted rules from the inline list. The C++ repeat
    adapter was removed. A standalone ASan and UBSan check and all 182
    generator fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `normalize_input.c` flattens productions directly from the C rule
    tree. The C++ syntax staging model and flattening adapter were removed.
    A standalone ASan and UBSan check and all 194 generator fixtures and
    4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `normalize_input.c` expands lexical tokens and separators directly
    into the C NFA. The remaining C++ rule tree and lexical adapter were
    removed. A standalone ASan and UBSan check covered case-insensitive NFA
    transitions. All 227 generator fixtures and 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `normalize_input.c` extracts default aliases and expands inline
    rules before the C++ import. It builds node summaries and renders
    `node-types.json` from the same C grammar. A standalone C17 ASan and
    UBSan check passed, as did 251 generator fixtures and 4,298 corpus cases.
    All six generated files matched for each of the 50 committed grammars.
  - [x] Parse-table construction and supertype rendering consume the C
    node summaries directly. The C++ summary model and `node_types.cpp`
    were removed. All 254 generator fixtures passed with ASan and UBSan,
    including inherited field ordering, and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] Table construction and rendering borrow flattened and inlined C
    productions directly. The duplicate C++ production, step, precedence,
    and associativity types were removed. All 254 generator fixtures passed
    with ASan and UBSan, and all 4,298 corpus cases passed. An empty
    nonterminal extra now produces a diagnostic instead of crashing.
    All six generated files matched for each of the 50 committed grammars.
    The generated Lua parser compiled under C17 for ABI 14 and ABI 15.
  - [x] `lex_tables.c` groups parse states, builds and minimizes the main
    lexer, and builds the keyword lexer and large character sets. The
    renderer reads the C tables and the duplicate C++ lexer and character
    set types were removed. A standalone C17 ASan and UBSan check covered
    keyword and EOF handling, table replacement, and rendering. All 254
    generator fixtures passed with ASan and UBSan and all 4,298 corpus
    cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `minimize_parse.c` merges compatible parse states, follows unit
    reductions, and orders and remaps retained states. A standalone C17
    ASan and UBSan check passed for row metadata, reserved tokens, unit
    reduction targets, and extra shifts. All 254 generator fixtures passed
    with ASan and UBSan and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] Minimized parse rows stay in C through lexer-mode assignment,
    external-scanner state construction, fragile-token marking, and
    parse-table rendering. The C++ row reimport was removed. A standalone
    C17 ASan and UBSan check, all 254 generator fixtures with ASan and UBSan,
    and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] Parse-table construction writes states, actions, and gotos into
    the C rows used by minimization and rendering. The duplicate C++ row
    model and export adapter were removed. A standalone C17 ASan and UBSan
    check covered growth, insertion order, and in-place updates. All 254
    generator fixtures passed with ASan and UBSan, and all 4,298 corpus
    cases passed.
    All six generated files matched for each of the 50 committed grammars.
    The generated Bash parser compiled under C17 for ABI 14 and ABI 15.
  - [x] Production metadata stays in C from interning through rendering.
    A standalone C17 ASan and UBSan check matched inherited field maps and
    alias sequences. All 254 generator fixtures passed with ASan and UBSan,
    and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
    The generated JavaScript parser compiled under C17 for ABI 14 and ABI 15.
  - [x] `render.c` emits the parser directly from the C grammar, rows,
    lexers, and production metadata. The C++ renderer was removed. A
    standalone C17 ASan and UBSan check passed for ABI selection, metadata
    diagnostics, and output replacement. All 254 generator fixtures
    passed with ASan and UBSan, and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
    The generated Lua parser compiled under C17 for ABI 14 and ABI 15.
  - [x] `build_tables.c` computes lexical conflicts from following sets,
    selects keywords, fills the error row, collects used symbols, and
    drives minimization and lexer finalization. Three C++ driver files and
    their duplicate NFA and alias wrappers were removed. A standalone C17
    ASan and UBSan check, all 254 generator fixtures with ASan and UBSan,
    and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `lr_items.c` owns LR item-set storage, FIRST and LAST sets,
    reserved-word sets, inline lookups, and lookahead closure. A standalone
    C17 ASan and UBSan check covered recursive propagation, insertion
    order, and in-place closure. All 254 generator fixtures passed with
    ASan and UBSan, and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
  - [x] `build_parse_table.c` constructs the LR states and reports conflicts.
    `pipeline.c` runs the generator end to end. All generator sources build
    and link as C. On Linux, the executable needs only libc and libm.
    All 254 generator fixtures passed under ASan and UBSan, including
    differential conflict diagnostics, and all 4,298 corpus cases passed.
    All six generated files matched for each of the 50 committed grammars.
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
