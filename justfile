web_build_dir := "build/web"
native_build_dir := "build/native"
native_build_dev_dir := "build/native-dev"
ts_grammar_dir := ".ts-grammars/lib"
# macOS: the code-signing certificate `just install` signs mep with (scripts/macos-signing-setup.sh).
macos_sign_identity := "mep Local Code Signing"

# Windows builds into their own directory with their own toolchain
# (MSVC + Ninja, set up by scripts\windows-build.bat), so they never
# share build/native with a WSL/MSYS build of the same checkout.
windows_build_dir := 'build\win'

# just's default shell on every platform is `sh`, which a plain Windows
# box does not have -- without this, every recipe below dies with
# "could not find the shell `sh`: program not found" before running a
# single command. cmd.exe is what is always there (the two bash.exe on a
# typical machine are WSL's, which builds in a different filesystem
# entirely, and Git's, which is optional), and it is also the shell
# vcvars64.bat needs anyway. Unix is unaffected: this setting applies
# only when just itself is running on Windows.
set windows-shell := ["cmd.exe", "/c"]

# macOS: Homebrew LLVM (`brew install llvm`) is the compiler there, and
# Ninja (the Linux Nix devShell already exports CMAKE_GENERATOR=Ninja) is
# passed explicitly. Empty on Linux, where the devShell provides everything.
llvm_prefix := if os() == "macos" { `command -v brew >/dev/null && brew --prefix llvm || echo /opt/homebrew/opt/llvm` } else { "" }
native_cmake_flags := if os() == "macos" { "-G Ninja -DCMAKE_C_COMPILER=" + llvm_prefix + "/bin/clang" } else { "" }

# Build the native (X11) binary and launch it directly (default).
default: run

# Configure and build the wasm target via emscripten.
build-web:
    emcmake cmake -S . -B {{web_build_dir}} -DCMAKE_BUILD_TYPE=Release
    cmake --build {{web_build_dir}} -j

# Configure and build a native desktop binary.
[unix]
build-native:
    cmake -S . -B {{native_build_dir}} -DCMAKE_BUILD_TYPE=Release {{native_cmake_flags}}
    cmake --build {{native_build_dir}} -j

# Same, on Windows. All of the toolchain setup lives in the batch script
# (see its own header): there is no equivalent of a Nix devShell or a
# Homebrew prefix here -- cl.exe, the Windows SDK and the bundled Ninja
# only exist on $PATH after vcvars64.bat has run, and vcvars64.bat only
# works in cmd. Nothing about the CMake invocation itself is special, so
# running the ordinary `cmake -S . -B build/win -G Ninja` from a
# developer prompt by hand stays equivalent.
[windows]
build-native:
    scripts\windows-build.bat {{windows_build_dir}} Release

# Same as build-native, but -O0 (CMake's stock Debug flags) in a
# separate build/native-dev directory that never collides with
# build-native's own Release one -- both stay independently
# incrementally-buildable side by side (BUILD_PERFORMANCE_PLAN.md).
# Real payoff on the actual inner loop -O3 can't share with ccache: a
# genuine same-file edit (not just a touch/no-op) still has to actually
# recompile that one translation unit, and -O3's optimizer alone was
# measured at over half of main.cpp's ~17s compile (-O0: ~7s, -O3:
# ~17s) -- most of that difference is pure optimizer time this build
# type skips, not something ccache or the build-graph generator can get
# back. Use `./build/native-dev/mep` for fast local edit/test iteration
# -- NOT for anything performance-sensitive or for shipping; `mep`
# itself (build-native, unaffected by this recipe) stays the one built
# and tested at full -O3 throughout this repo (`just test`/`just run`).
build-native-dev:
    cmake -S . -B {{native_build_dev_dir}} -DCMAKE_BUILD_TYPE=Debug {{native_cmake_flags}}
    cmake --build {{native_build_dev_dir}} -j

# TinyCC development builds share one Ninja tree.
build: build-c

# Keep the compiler path available when clean removes the configuration
# stamp in a shell without tcc on PATH. Just evaluates this before recipes run.
c_dev_stamp := "build/c-dev/.dev-configure"
export MEP_CACHED_TCC := if path_exists(c_dev_stamp) == "true" { replace_regex(read(c_dev_stamp), '(?s)\n.*', "") } else { "" }

# Delete all build output, then configure and build the C development targets.
clean-build: clean && build

# Rebuild from scratch with TinyCC and launch the new editor.
clean-run: clean-build && (_launch "build/c-dev")

[positional-arguments]
build-c *targets:
    python3 scripts/dev_c.py "$@"

# Time clean and no-op builds in a disposable Ninja tree.
[positional-arguments]
bench-build-c trials="3" *targets:
    python3 scripts/dev_c.py --benchmark "$@"

build-c-tests:
    python3 scripts/dev_c.py mep-unit-tests

[positional-arguments]
test-c *targets:
    python3 scripts/dev_c.py --test "$@"

# Build just the TinyCC editor.
pure-c:
    python3 scripts/dev_c.py mep

# Opt-in unity/jumbo build of mep_core (BUILD_PERFORMANCE_PLAN.md Round 2
# Phase C): CMake's native UNITY_BUILD, batching mep_core's ~49
# translation units into groups of 8 so each batch's shared headers are
# parsed once per batch instead of once per file -- a real clean-build
# win, but it comes straight out of incremental-rebuild speed (touching
# any file now recompiles its whole batch). Its own build dir, never
# build-native/build-native-dev -- neither of *those* pay this cost, and
# `just test`/day-to-day iteration keep using them unchanged.
build-native-unity:
    cmake -S . -B build/native-unity -DCMAKE_BUILD_TYPE=Release -DMEP_UNITY_BUILD=ON {{native_cmake_flags}}
    cmake --build build/native-unity -j

# Build every test/smoke/benchmark binary (BUILD_PERFORMANCE_PLAN.md
# Round 3's `tests` CMake target -- every EXCLUDE_FROM_ALL binary in
# CMakeLists.txt, i.e. everything build-native's own default `all` build
# no longer builds for you). Convenience for "I want all of them on disk
# right now" (e.g. before going offline, or poking at one by hand) --
# `test`/`bench`/`test-gui` above each already build only the specific
# subset they actually run, so none of them need this first.
build-native-tests: build-native
    cmake --build {{native_build_dir}} -j --target tests

# Build every Treesitter grammar mep has a highlight query for but doesn't
# compile in (scripts/ts_grammars.tsv, ~49 languages -- see
# src/treesitter.cpp's own DynamicLanguageTable) into .ts-grammars/lib/,
# so org-babel src blocks (and any other file) get real syntax
# highlighting for all of them without needing Nix. Safe to re-run --
# already-built grammars are skipped; pass `--force` to rebuild everyone.
# `run` below picks these up automatically once this has been run once.
fetch-grammars *ARGS:
    ./scripts/fetch-grammars.sh {{ARGS}}

# Build and launch the native (X11) binary directly -- no wasm/Emscripten,
# WebKitGTK, or deno anywhere in the loop, for isolating whether a given
# issue is specific to the wasm+webview path (`just run-wasm`) or present
# natively too. Prepends .ts-grammars/lib (see `fetch-grammars` above) to
# $MEP_TS_PARSER_PATH when it exists, composing with -- not replacing --
# whatever a Nix devShell may have already exported there, so `just
# fetch-grammars` and the flake.nix/devShell path both just add more
# languages rather than competing over the same variable.
[unix]
run: build-native && (_launch native_build_dir)

[unix]
_launch directory:
    #!/usr/bin/env bash
    set -euo pipefail
    if [ -d "{{ts_grammar_dir}}" ]; then
        export MEP_TS_PARSER_PATH="$(realpath {{ts_grammar_dir}})${MEP_TS_PARSER_PATH:+:$MEP_TS_PARSER_PATH}"
    fi
    # mep.browse() (kBuiltinTextTools, src/main.cpp) shells out to this --
    # an absolute path since mep.chdir()/:cd (a real chdir(2)) can move the
    # process's own cwd away from the repo root at any point in the session,
    # same reasoning as MEP_TS_PARSER_PATH above needing a resolved path.
    export MEP_BROWSER_LAUNCHER="$(realpath launcher/browser.ts)"
    exec ./{{directory}}/mep

# Build and launch the native (Win32/WGL) binary. Neither environment
# variable the unix recipe above exports has anything to set it from
# here: $MEP_BROWSER_LAUNCHER drives a child process, and every
# child-process path (job.cpp) is compiled out on Windows (README.org's
# own port status), while $MEP_TS_PARSER_PATH points at what `just
# fetch-grammars` builds -- a bash script needing the tree-sitter CLI,
# not yet ported either. The grammars compiled into the binary are
# unaffected, so highlighting for mep's own languages works regardless.
[windows]
run: build-native && (_launch windows_build_dir)

[windows]
_launch directory:
    {{directory}}\mep.exe

# Build the wasm target and open it in a native window via deno + webview.
run-wasm: build-web
    LD_LIBRARY_PATH="${MEP_WEBVIEW_LD_LIBRARY_PATH:-}${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" deno task launch

# Regenerates the CAD/FEM reference in MEP_AGENT_API.md and
# help/cad-fem.org from the one method table in src/cad_fem_methods.cpp
# (plans/CAD_FEM_PLAN.md Part K.4). Run it after adding or changing a
# method and commit the result; `mep-cad-fem-api-test` fails when the
# files and the table have drifted apart, so this is not optional.
cad-fem-docs:
    nix develop --command cmake --build {{native_build_dir}} --target mep-cad-fem-docs
    ./{{native_build_dir}}/mep-cad-fem-docs .
    @echo "now run `just help` to re-export help/cad-fem.html"

# Rebuild the NAFEMS example geometry: one .mepcad feature tree per
# benchmark in examples/nafems, each rebuilt and measured against its own
# closed-form volume before it is written. Run it after changing
# src/nafems_examples_main.cpp and commit the result -- the files are
# checked in, because an example you have to build before you can open it
# is not an example.
nafems-geometry:
    nix develop --command cmake --build {{native_build_dir}} --target mep-nafems-examples
    ./{{native_build_dir}}/mep-nafems-examples .

# Run every NAFEMS example and print a table. Each one opens its part,
# states the benchmark's own conditions through the public Lua surface,
# solves, compares against a reference and writes a film into
# examples/nafems/film. Several take a minute or two -- a modal analysis
# of ten thousand hexahedra is not quick -- and some are blocked in the
# mesher and say so. Exit status 0 if every example that ran agreed with
# its reference.
nafems:
    #!/usr/bin/env bash
    set -uo pipefail
    nix develop --command cmake --build {{native_build_dir}} --target mep
    ran=0; agreed=0; blocked=0; failed=0
    for script in examples/nafems/*.lua; do
        name=$(basename "$script" .lua)
        [ "$name" = "nafems" ] && continue
        ./{{native_build_dir}}/mep --run-lua "$script"
        case $? in
            0) ran=$((ran+1)); agreed=$((agreed+1));;
            2) blocked=$((blocked+1));;
            *) ran=$((ran+1)); failed=$((failed+1));;
        esac
    done
    echo ""
    echo "NAFEMS examples: $agreed of $ran agreed with their references, $blocked blocked"
    [ "$failed" -eq 0 ]

# With mep's own tools -- no tree-sitter CLI or Node (tools/ts_generate/
# README.md). The generated src/ is committed; rebuild mep afterwards to
# pick it up. `just <name>-grammar` below is the same.
# Regenerate grammars/tree-sitter-<name> from grammar.js and run its corpus.
grammar-generate name:
    cmake -S . -B {{native_build_dir}} -DCMAKE_BUILD_TYPE=Release {{native_cmake_flags}}
    cmake --build {{native_build_dir}} -j --target mep-ts-generate
    env -u LD_LIBRARY_PATH ./{{native_build_dir}}/mep-ts-generate {{ if name == "nim" { "--abi 14" } else { "" } }} grammars/tree-sitter-{{name}}
    python3 scripts/pack_parser.py grammars/tree-sitter-{{name}}/src
    cmake --build {{native_build_dir}} -j --target mep-ts-corpus-test
    env -u LD_LIBRARY_PATH ./{{native_build_dir}}/mep-ts-corpus-test {{name}}

# Every grammar is regenerated into a scratch directory, and each file --
# grammar.json, parser.c, node-types.json and the tree_sitter/ headers --
# must be byte-identical to the committed one: the check that
# mep-ts-generate is a faithful replacement for `tree-sitter generate`.
# Check that regenerating every grammar reproduces its committed src/.
grammar-generate-check:
    #!/usr/bin/env bash
    set -euo pipefail
    cmake -S . -B {{native_build_dir}} -DCMAKE_BUILD_TYPE=Release {{native_cmake_flags}} > /dev/null
    cmake --build {{native_build_dir}} -j --target mep-ts-generate
    out=$(mktemp -d)
    trap 'rm -rf "$out"' EXIT
    failed=0
    for dir in grammars/tree-sitter-*/; do
        name=$(basename "$dir"); name=${name#tree-sitter-}
        abi_args=()
        # Nim's committed parser is ABI 14 despite having version metadata.
        if [ "$name" = nim ]; then abi_args=(--abi 14); fi
        env -u LD_LIBRARY_PATH ./{{native_build_dir}}/mep-ts-generate "${abi_args[@]}" --out "$out/$name" "$dir" > /dev/null
        differ=""
        for f in grammar.json parser.c node-types.json tree_sitter/alloc.h tree_sitter/array.h tree_sitter/parser.h; do
            expected="$dir/src/$f"
            if [ "$f" = parser.c ] && [ -f "$dir/src/parser.tar.zst" ]; then
                cmake -Darchive="$PWD/$dir/src/parser.tar.zst" -Ddestination="$out/expected/$name" -P cmake/unpack_parser.cmake
                expected="$out/expected/$name/parser.c"
            fi
            cmp -s "$out/$name/$f" "$expected" || differ="$differ $f"
        done
        if [ -n "$differ" ]; then echo "$name: differs:$differ"; failed=1; else echo "$name: identical"; fi
    done
    exit $failed

# Check every committed generated archive unpacks, and none has a stray
# unpacked copy beside it (scripts/check_generated.py).
check-generated:
    python3 scripts/check_generated.py

# Use the repository's git hooks (scripts/hooks): the pre-commit hook warns
# when a commit mixes regenerated files with hand-written changes.
install-hooks:
    git config core.hooksPath scripts/hooks

# Regenerate src/d_lsp_vocab_data.c (mep-d-lsp's druntime/Phobos names,
# signatures and ddoc summaries) from the ldc2 on PATH, then pack it.
d-lsp-vocab:
    env -u LD_LIBRARY_PATH python3 -I tools/gen_d_vocab.py
    python3 scripts/pack_parser.py src/d_lsp_vocab_data.c

# Pack any large generated table a generator rewrote in place (src/<name>.c
# beside src/<name>.tar.zst; see mep_packed_sources in CMakeLists.txt).
# The unpacked copies are gitignored: pack them to commit a regeneration.
pack-generated:
    #!/usr/bin/env bash
    set -euo pipefail
    for archive in src/*.tar.zst; do
        c="${archive%.tar.zst}.c"
        if [ -f "$c" ]; then python3 scripts/pack_parser.py "$c"; echo "packed $c"; fi
    done

mepml-grammar: (grammar-generate "mepml")
nix-grammar: (grammar-generate "nix")
maxima-grammar: (grammar-generate "maxima")
just-grammar: (grammar-generate "just")
r-grammar: (grammar-generate "r")
lua-grammar: (grammar-generate "lua")
c-grammar: (grammar-generate "c")
python-grammar: (grammar-generate "python")
# Regenerate the C++ grammar (it extends C's: after changing either).
cpp-grammar: (grammar-generate "cpp")
org-grammar: (grammar-generate "org")
# The Markdown grammars share tree-sitter-markdown/common.js.
# Regenerate the Markdown block grammar (and markdown_inline after common.js).
markdown-grammar: (grammar-generate "markdown")
markdown_inline-grammar: (grammar-generate "markdown_inline")
javascript-grammar: (grammar-generate "javascript")
# The TypeScript grammars share tree-sitter-typescript/common/ and extend
# JavaScript's: regenerate both after changing either.
# Regenerate the TypeScript and TSX grammars.
typescript-grammar: (grammar-generate "typescript") (grammar-generate "tsx")
tsx-grammar: (grammar-generate "tsx")
commonlisp-grammar: (grammar-generate "commonlisp")
bash-grammar: (grammar-generate "bash")
clojure-grammar: (grammar-generate "clojure")
crystal-grammar: (grammar-generate "crystal")
c_sharp-grammar: (grammar-generate "c_sharp")
sql-grammar: (grammar-generate "sql")
scheme-grammar: (grammar-generate "scheme")
fish-grammar: (grammar-generate "fish")
tcl-grammar: (grammar-generate "tcl")
# Regenerate the Fortran grammar (free and fixed form).
fortran-grammar: (grammar-generate "fortran")
# Regenerate the MATLAB/Octave grammar (.m files).
matlab-grammar: (grammar-generate "matlab")
# Regenerate the GAP grammar (.g/.gi/.gd).
gap-grammar: (grammar-generate "gap")
# Regenerate the Go grammar.
go-grammar: (grammar-generate "go")
# Regenerate the COBOL grammar (fixed and free format; from yutaro-sakamoto/tree-sitter-cobol).
cobol-grammar: (grammar-generate "cobol")
# Regenerate the APL grammar (GNU APL and Dyalog; mep's own).
apl-grammar: (grammar-generate "apl")
rust-grammar: (grammar-generate "rust")
# Regenerate the Zig grammar (oracle: Zig's own parser via tools/ts_grammar_diff/zig_check.sh).
zig-grammar: (grammar-generate "zig")
# Regenerate the Julia grammar (from tree-sitter-julia 0.25.0; oracle tools/ts_grammar_diff/julia_check.jl).
julia-grammar: (grammar-generate "julia")
# Regenerate the Ruby grammar (tree-sitter-ruby 0.23.1, vendored).
ruby-grammar: (grammar-generate "ruby")
# Regenerate the Visual Basic grammar (VB.NET; mep's own).
vb-grammar: (grammar-generate "vb")
# Regenerate the PHP grammar (tree-sitter-php 0.24.2, vendored; its `php` dialect).
php-grammar: (grammar-generate "php")
# Regenerate the Perl grammar (tree-sitter-perl 2.1.2, vendored).
perl-grammar: (grammar-generate "perl")
# Regenerate the Swift grammar (tree-sitter-swift 0.7.4, vendored).
swift-grammar: (grammar-generate "swift")
# Regenerate the Pascal grammar (tree-sitter-pascal 0.10.3, vendored).
pascal-grammar: (grammar-generate "pascal")
# Regenerate the Dart grammar (tree-sitter-dart, UserNobody14, commit 0fc19c3, vendored).
dart-grammar: (grammar-generate "dart")
# Regenerate the Haskell grammar (tree-sitter-haskell 0.23.1, vendored).
haskell-grammar: (grammar-generate "haskell")
# Regenerate the Ada grammar (tree-sitter-ada 0.9.0, briot, commit 0a4c27d, vendored).
ada-grammar: (grammar-generate "ada")
# Regenerate the Objective-C grammar (tree-sitter-objc 3.0.2 on tree-sitter-c 0.23.4, vendored).
objc-grammar: (grammar-generate "objc")
# Regenerate the Prolog grammar (tree-sitter-prolog 3.0.2 with SWI-Prolog's operators, vendored).
prolog-grammar: (grammar-generate "prolog")
# Regenerate the OCaml grammars (tree-sitter-ocaml 0.26.0, vendored): .ml and .mli.
ocaml-grammar: (grammar-generate "ocaml") (grammar-generate "ocaml_interface")
ocaml_interface-grammar: (grammar-generate "ocaml_interface")
# Regenerate the D grammar (from gdamore/tree-sitter-d 0.8.2; oracle tools/ts_grammar_diff/d_check.sh).
d-grammar: (grammar-generate "d")
# Link the pinned LDC (the D compiler's own parser: the oracle for `just
# grammar-diff d --oracle`, d_check.sh) into build/grammar-diff/d/ldc.
d-check:
    mkdir -p build/grammar-diff/d
    nix build --inputs-from . --out-link build/grammar-diff/d/ldc nixpkgs#ldc
# Build go_check, the go/parser oracle for `just grammar-diff go --oracle`.
go-check:
    mkdir -p build/grammar-diff/go
    go build -o build/grammar-diff/go/go-check tools/ts_grammar_diff/go_check.go
# Regenerate the Kotlin grammar (from fwcd/tree-sitter-kotlin 0.3.8; oracle KotlinCheck.java).
kotlin-grammar: (grammar-generate "kotlin")
# Build kotlin-check, the Kotlin compiler's PSI parser as the oracle for
# `just grammar-diff kotlin --oracle`, `just kotlin-parse-check` and the
# formatter comparison (javac against nixpkgs' kotlin-compiler.jar).
kotlin-check:
    #!/usr/bin/env bash
    set -euo pipefail
    k=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#kotlin)
    j=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#jdk)
    d=build/grammar-diff/kotlin
    mkdir -p "$d/classes"
    cp="$k/lib/kotlin-compiler.jar:$k/lib/kotlin-stdlib.jar"
    "$j/bin/javac" -nowarn -cp "$cp" -d "$d/classes" tools/ts_grammar_diff/KotlinCheck.java
    printf '#!/bin/sh\nexec %s -cp %s:%s KotlinCheck "$@"\n' "$j/bin/java" "$PWD/$d/classes" "$cp" > "$d/kotlin-check"
    chmod +x "$d/kotlin-check"
# Regenerate the Java grammar (from tree-sitter-java 0.23.5; oracle JavaCheck.java).
java-grammar: (grammar-generate "java")
# Build java-check, javac's own parser (JDK 25's JavacTask.parse()) as the
# oracle for `just grammar-diff java --oracle` and `just java-parse-check`.
java-check:
    #!/usr/bin/env bash
    set -euo pipefail
    j=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#jdk25)
    d=build/grammar-diff/java
    mkdir -p "$d/classes"
    "$j/bin/javac" -nowarn -d "$d/classes" tools/ts_grammar_diff/JavaCheck.java
    printf '#!/bin/sh\nexec %s -Xshare:auto -XX:+UseSerialGC -cp %s JavaCheck "$@"\n' "$j/bin/java" "$PWD/$d/classes" > "$d/java-check"
    chmod +x "$d/java-check"
# Regenerate the Nim grammar (from alaviss/tree-sitter-nim, MPL-2.0; oracle nim_check.nim).
nim-grammar: (grammar-generate "nim")
# Build nim_check, Nim's own parser (compiler/parser.nim) as the oracle for
# `just grammar-diff nim --oracle` and `just nim-parse-check`.
nim-check:
    #!/usr/bin/env bash
    set -euo pipefail
    mkdir -p build/grammar-diff/nim
    src=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#nim-unwrapped.src)
    dir=build/grammar-diff/nim/nim-src
    if [ ! -d "$dir/compiler" ]; then mkdir -p "$dir" && tar -xf "$src" -C "$dir" --strip-components=1; fi
    nim c -d:release --hints:off --warnings:off --path:"$dir" --nimcache:build/grammar-diff/nim/nimcache \
        -o:build/grammar-diff/nim/nim-check tools/ts_grammar_diff/nim_check.nim

# Replacing a vendored tree-sitter grammar with mep's own: the tools in
# tools/ts_grammar_diff (README there; plans/TREESITTER_GRAMMAR_PLAN.md).

# Fetch a corpus of real code in a language from nixpkgs sources.
grammar-corpus lang:
    python3 -I tools/ts_grammar_diff/grammar_diff.py corpus {{lang}}

# Compare a grammar's node types and fields with the one it replaces.
grammar-symbols name *args:
    python3 -I tools/ts_grammar_diff/grammar_diff.py symbols {{name}} {{args}}

# Compare every tree over the corpus with the replaced grammar's (--oracle).
grammar-diff name *args:
    env -u LD_LIBRARY_PATH python3 -I tools/ts_grammar_diff/grammar_diff.py diff {{name}} {{args}}

# Parse damaged copies of the corpus under ASan + UBSan.
grammar-fuzz name *args:
    env -u LD_LIBRARY_PATH python3 -I tools/ts_grammar_diff/grammar_diff.py fuzz {{name}} {{args}}

# Compare mep's formatter for a language with the standard one over its
# corpus: byte-identical share, idempotence, refusals (tools/format_compare.py).
format-compare lang *args:
    env -u LD_LIBRARY_PATH python3 -I tools/format_compare.py {{lang}} {{args}}

# Lint a language's corpus with mep's own server and tally the codes, to
# calibrate false positives (tools/lsp_lint_corpus.py).
lsp-lint-corpus lang *args:
    env -u LD_LIBRARY_PATH python3 -I tools/lsp_lint_corpus.py {{lang}} {{args}}

# Bytes left inside ERROR nodes on damaged copies, old grammar vs new.
grammar-recovery name *args:
    env -u LD_LIBRARY_PATH python3 -I tools/ts_grammar_diff/grammar_diff.py recovery {{name}} {{args}}

# Regenerate src/crystal_lsp_stdlib.c (the Crystal language server's stdlib
# table) from `crystal docs` over the stdlib's docs_main.cr, as the official
# API docs are built. The LLVM_* variables stand in for llvm-config, which
# docs_main.cr's `require "./llvm"` asks for; nothing is linked.
crystal-vocab:
    #!/usr/bin/env bash
    set -euo pipefail
    std=$(env -u LD_LIBRARY_PATH crystal env CRYSTAL_PATH | tr ':' '\n' | grep -v '^lib$' | tail -1)
    ver=$(env -u LD_LIBRARY_PATH crystal --version | sed -n 's/^Crystal \([^ ]*\).*/\1/p')
    llvm=$(env -u LD_LIBRARY_PATH crystal --version | sed -n 's/^LLVM: //p')
    out=$(mktemp -d /dev/shm/crystal-docs.XXXXXX)
    trap 'rm -rf "$out"' EXIT
    env -u LD_LIBRARY_PATH LLVM_CONFIG=true LLVM_VERSION="$llvm" LLVM_TARGETS=X86 LLVM_LDFLAGS=" " \
        crystal docs "$std/docs_main.cr" --project-name=Crystal --project-version="$ver" -o "$out"
    python3 -I tools/gen_crystal_vocab.py "$out/index.json" --version "$ver" -o src/crystal_lsp_stdlib.c
    python3 scripts/pack_parser.py src/crystal_lsp_stdlib.c

# Build the Crystal parser oracle (tools/crystal_ast_dump.cr, format in
# tools/crystal_ast_dump.md): dumps the AST the real Crystal parser builds
# for each file, for diffing against mep's C++ port. Needs `crystal` on PATH;
# `require "compiler/crystal/syntax"` comes from its installed stdlib dir.
# Usage: build/crystal-ast-dump/crystal-ast-dump FILE... | --stdin-list | --schema
crystal-ast-dump:
    mkdir -p build/crystal-ast-dump
    env -u LD_LIBRARY_PATH crystal build --release --no-debug tools/crystal_ast_dump.cr -o build/crystal-ast-dump/crystal-ast-dump
    @echo "  build/crystal-ast-dump/crystal-ast-dump"

# Build the C# oracle (tools/csharp_oracle): Roslyn's own parser and
# formatter, the copies the .NET SDK ships, for `grammar-diff c_sharp
# --oracle`, for diffing mep-csharp-lsp's parser and mep's C# formatter.
# Needs `dotnet` on PATH; works offline.
# Usage: dotnet build/csharp-oracle/csharp-oracle.dll check|dump FILE... | --stdin-list
# (dump's format: tools/csharp_oracle/DUMP.md, what `mep-csharp-lsp-test --parse`
# prints; also `compile REF_DIR FILE...` / `compile-each REF_DIR` for the lints'
# calibration, `unicode-categories` for csharp-syntax-gen, and `format FILE` /
# `format --out DIR FILE...|--stdin-list` -- what `dotnet format whitespace`
# writes with no .editorconfig -- against `mep-csharp-format-test --format`).
csharp-oracle:
    env -u LD_LIBRARY_PATH dotnet build tools/csharp_oracle -c Release -o build/csharp-oracle
    @echo "  build/csharp-oracle/csharp-oracle.dll"

# Regenerate src/csharp_lsp_bcl.c (mep-csharp-lsp's table of the .NET base
# class library) from the SDK's reference assemblies and XML docs, read with
# the SDK's own Roslyn (tools/csharp_vocab). Needs `dotnet`; works offline.
csharp-vocab:
    #!/usr/bin/env bash
    set -euo pipefail
    sdk=$(dirname "$(readlink -f "$(command -v dotnet)")")
    ref=$(ls -d "$sdk"/packs/Microsoft.NETCore.App.Ref/*/ref/net* | sort -V | tail -1)
    env -u LD_LIBRARY_PATH dotnet build tools/csharp_vocab -c Release -o build/csharp-vocab
    env -u LD_LIBRARY_PATH dotnet build/csharp-vocab/csharp-vocab.dll "$ref" src/csharp_lsp_bcl.c
    python3 scripts/pack_parser.py src/csharp_lsp_bcl.c

# Regenerate src/sql_lsp_names.c (mep-sql-lsp's SQLite functions and
# PRAGMAs): names and argument counts from the `sqlite3` on PATH, signatures
# and prose from DOCDIR, an unpacked sqlite-doc-<version>.zip from sqlite.org.
sql-lsp-vocab docdir:
    python3 -I scripts/gen_sql_lsp_vocab.py {{docdir}} "$(command -v sqlite3)" > src/sql_lsp_names.c

# Regenerate src/julia_lsp_vocab.c (mep-julia-lsp's Base/Core/stdlib names,
# signatures and docstrings) from the installed Julia.
julia-vocab:
    env -u LD_LIBRARY_PATH julia --startup-file=no tools/gen_julia_vocab.jl > src/julia_lsp_vocab.c.tmp
    mv src/julia_lsp_vocab.c.tmp src/julia_lsp_vocab.c
    python3 scripts/pack_parser.py src/julia_lsp_vocab.c

# Regenerate src/haskell_lsp_stdlib.c (mep-haskell-lsp's Prelude/base/containers
# names, types and Haddock docs) from the ghci on PATH.
haskell-lsp-vocab:
    python3 -I tools/gen_haskell_vocab.py
    python3 scripts/pack_parser.py src/haskell_lsp_stdlib.c

# Regenerate src/prolog_lsp_builtins.c (mep-prolog-lsp's SWI-Prolog built-in and
# library predicates, modes and summaries) from the swipl on PATH and its manual.
prolog-lsp-vocab:
    python3 -I tools/gen_prolog_vocab.py

# mep-go-lsp's standard-library table (src/go_lsp_vocab_data.c): names,
# signatures and docs read with go/doc from Go's own source tree.
go-lsp-vocab:
    nix shell nixpkgs#go --command go run tools/gen_go_vocab.go > src/go_lsp_vocab_data.c.tmp
    mv src/go_lsp_vocab_data.c.tmp src/go_lsp_vocab_data.c
    python3 scripts/pack_parser.py src/go_lsp_vocab_data.c

# Regenerate src/rust_lsp_vocab_data.c (mep-rust-lsp's std vocabulary)
# with rustdoc's JSON output over the pinned rustc's library/ sources.
rust-lsp-vocab:
    nix develop --command python3 -I tools/gen_rust_vocab.py
    python3 scripts/pack_parser.py src/rust_lsp_vocab_data.c

# Regenerate src/nix_lsp_builtins.c (mep-nix-lsp's builtins: names,
# arguments, and which are in scope bare or as __name) from the installed
# Nix, and src/nix_parse_tables.{c,h} (Nix's grammar as LALR tables).
nix-lsp-vocab:
    env -u LD_LIBRARY_PATH python3 -I tools/gen_nix_vocab.py
    python3 -I tools/nix_lalr.py

# Every tree mep's Maxima grammar builds over the maxima corpus, against
# the one mep's Maxima reader (src/maxima_parser.c) builds.
maxima-grammar-check *args:
    python3 -I tools/ts_grammar_diff/maxima_check.py {{args}}

# mep-nix-lsp's parser against `nix-instantiate --parse` over the nix corpus
# (and --mutants N damaged copies of each file): messages and line:col.
nix-parse-check *args:
    env -u LD_LIBRARY_PATH python3 -I tools/nix_parse_check.py {{args}}

# Regenerate src/lua_lsp_vocab.c (mep-lua-lsp's names: Lua 5.4's standard
# library with the reference manual's text, and mep's own `mep.*` API) from
# the `lua` on PATH and a Lua 5.4 source tree's doc/manual.html.
lua-lsp-vocab manual:
    python3 -I tools/gen_lua_vocab.py {{manual}}
    python3 scripts/pack_parser.py src/lua_lsp_vocab.c

# Regenerate src/js_lsp_vocab.c from TypeScript's lib files (pass the
# typescript package directory, e.g. $(npm root -g)/typescript).
js-lsp-vocab typescript:
    nix shell nixpkgs#nodejs --command node tools/gen_js_vocab.js {{typescript}}
    python3 scripts/pack_parser.py src/js_lsp_vocab.c

# mep-fish-lsp's reader against `fish --no-execute` over the fish corpus (and
# --mutants N damaged copies of each file): first error, message and line.
fish-parse-check *args:
    env -u LD_LIBRARY_PATH python3 -I tools/fish_parse_check.py {{args}}

# mep-fortran-lsp's reader against `gfortran -fsyntax-only` (via
# tools/ts_grammar_diff/fortran_check.py) over the Fortran corpus (and
# --mutants N damaged copies): first syntax error, message and line.
fortran-parse-check *args:
    env -u LD_LIBRARY_PATH python3 -I tools/fortran_parse_check.py {{args}}

# Regenerate src/fortran_lsp_vocab.c (intrinsic procedures, modules and
# their names/signatures) from gfortran's info manual: `just fortran-vocab
# $(nix build --no-link --print-out-paths nixpkgs#gfortran.cc.info)/share/info`.
fortran-vocab info:
    python3 -I tools/gen_fortran_vocab.py {{info}}

# Check mep-julia-lsp's parser (a JuliaSyntax port) against Julia's own:
# trees vs JuliaSyntax 0.4.10, diagnostics vs Julia 1.12, over the corpus and damaged copies.
julia-parse-check *args:
    env -u LD_LIBRARY_PATH python3 -I tools/julia_parse_check.py {{args}}

# Regenerate src/fish_lsp_vocab.c (mep-fish-lsp's commands: synopsis lines
# and option spellings) from the `fish` on PATH and a fish source tree.
fish-vocab *src:
    env -u LD_LIBRARY_PATH python3 -I tools/fish_vocab.py {{src}}

# mep-tcl-lsp's parser against libtcl's own (Tcl_ParseCommand/Tcl_ParseExpr),
# span by span, over the tcl corpus (and --mutants N damaged copies).
tcl-parse-check *args:
    env -u LD_LIBRARY_PATH python3 -I tools/tcl_parse_check.py {{args}}

# Regenerate src/tcl_lsp_vocab.c from the tclsh on PATH (commands, argument
# counts, usage lines) and an unpacked Tcl source tree (doc/*.n).
tcl-lsp-vocab src:
    env -u LD_LIBRARY_PATH python3 -I tools/gen_tcl_vocab.py {{src}}
    python3 scripts/pack_parser.py src/tcl_lsp_vocab.c

# mep-octave-lsp's reader against Octave's own `__parse_file__` (message and
# "near line L, column C"), over the matlab corpus and --mutants N damaged copies.
octave-parse-check *args:
    env -u LD_LIBRARY_PATH python3 -I tools/octave_parse_check.py {{args}}

# Regenerate src/octave_lsp_vocab.cpp from the octave on PATH (function names
# and their @deftypefn usage lines).
octave-lsp-vocab:
    env -u LD_LIBRARY_PATH python3 -I tools/gen_octave_vocab.py

# mep-scheme-lsp's reader against Guile's own `read` over the scheme corpus
# (and --mutants N damaged copies): accept/reject and the error position.
scheme-read-check *args:
    env -u LD_LIBRARY_PATH python3 -I tools/scheme_read_check.py {{args}}

# Check mep's Rust parser (src/rust_parse*, build/rust-parse/mep-rust-parse-test)
# against `rustc -Zparse-crate-root-only` over build/grammar-corpus/rust
# (and --mutants N damaged copies): accept/reject, first error line:col + message.
rust-parse-check *args:
    env -u LD_LIBRARY_PATH python3 -I tools/rust_parse_check.py {{args}}

# Regenerate src/scheme_lsp_names.c (names, kinds, arities, argument
# lists; no prose) from the guile on PATH.
scheme-lsp-vocab:
    env -u LD_LIBRARY_PATH guile --no-auto-compile -s tools/gen_scheme_vocab.scm > src/scheme_lsp_names.c
    python3 scripts/pack_parser.py src/scheme_lsp_names.c

# mep-go-lsp's parser (a go/parser port) against go/parser itself over the
# go corpus (and --mutants N damaged copies of each file): every error, its
# message, line and column. Needs `just go-check` for the oracle.
go-parse-check *args:
    env -u LD_LIBRARY_PATH python3 -I tools/go_parse_check.py {{args}}

# mep-lua-lsp's parser against `luac -p` over the lua corpus (and
# --mutants N damaged copies of each file): message and line.
lua-parse-check *args:
    env -u LD_LIBRARY_PATH python3 -I tools/lua_parse_check.py {{args}}

# Regenerate mep's C# syntax tables (src/csharp_syntax_kinds.inc,
# csharp_errors.inc, csharp_syntax_constructors.{h,c}, csharp_unicode.inc) from
# Roslyn's own Syntax.xml, SyntaxKind.cs, ErrorCode.cs and resources, at the
# commit the SDK's compiler was built from (fetched once into
# build/cs-lsp-roslyn), and .NET's own Unicode categories.
csharp-syntax-gen: csharp-oracle
    #!/usr/bin/env bash
    set -euo pipefail
    commit=$(env -u LD_LIBRARY_PATH strings "$(dirname "$(readlink -f "$(command -v dotnet)")")"/sdk/*/Roslyn/bincore/Microsoft.CodeAnalysis.CSharp.dll | sed -n 's/.*+\([0-9a-f]\{40\}\)$/\1/p' | head -1)
    dir=build/cs-lsp-roslyn
    if [ ! -f "$dir/src/Syntax/Syntax.xml" ]; then
        mkdir -p "$dir/src"
        base="https://raw.githubusercontent.com/dotnet/dotnet/$commit/src/roslyn/src/Compilers/CSharp/Portable"
        for f in Syntax/Syntax.xml Syntax/SyntaxKind.cs Errors/ErrorCode.cs CSharpResources.resx; do
            mkdir -p "$dir/src/$(dirname $f)"; curl -sf -o "$dir/src/$f" "$base/$f"
        done
        for d in Parser Syntax; do
            tree=$(curl -sf "https://api.github.com/repos/dotnet/dotnet/contents/src/roslyn/src/Compilers/CSharp/Portable/$d?ref=$commit" | python3 -c 'import json,sys; print(" ".join(e["name"] for e in json.load(sys.stdin) if e["type"] == "file"))')
            mkdir -p "$dir/src/$d"
            for f in $tree; do curl -sf -o "$dir/src/$d/$f" "$base/$d/$f"; done
        done
    fi
    env -u LD_LIBRARY_PATH dotnet build/csharp-oracle/csharp-oracle.dll unicode-categories > "$dir/unicode_categories.txt"
    python3 -I tools/gen_csharp_syntax.py "$dir/src" "$dir/unicode_categories.txt"

# mep-tex's TeX bundle (nix/tex-bundle.nix, tools/tex_bundle.py): the TeX
# Live packages mep's own engine reads, so builtin TeX compiles need no TeX
# installation. Built by nix and linked beside the dev build's mep-tex,
# where it looks for it (an installed mep has it in share/mep/tex: `just
# install` runs this first). A copy, not a symlink: cmake --install copies
# a symlink as a symlink, which would dangle under PREFIX.
tex-bundle:
    nix build .#tex-bundle -o {{native_build_dir}}/tex-bundle-out
    rm -f {{native_build_dir}}/tex-bundle.mtb
    cp {{native_build_dir}}/tex-bundle-out/tex-bundle.mtb {{native_build_dir}}/tex-bundle.mtb
    chmod 644 {{native_build_dir}}/tex-bundle.mtb
    @echo "  {{native_build_dir}}/tex-bundle.mtb"

# mep's TeX engine (src/tex/gen/): tex.web and mep's change files
# translated to C by tools/web2c. Run after changing either; the output is
# committed.
tex-gen:
    python3 -B tools/web2c/web2c.py third_party/tex/tex.web src/tex/web/mep-tex.ch src/tex/web/mep-etex.ch src/tex/web/mep-pdftex.ch --out src/tex/gen

# Re-render the built-in help workspace: every help/*.org through mep's own
# Org exporter (`mep --export-org`, src/main.cpp's RunHeadlessOrgExport) to
# the help/*.html the Help sidebar actually lists and ships. Needs no
# display -- the export path branches off before InitWindow -- so this is
# equally usable from CI and over ssh. The .html files are checked in
# (CMakeLists.txt installs help/ wholesale), so run this and commit the
# result whenever a help source changes; `mep-help-test` fails when they
# have drifted apart.
help: build-native
    #!/usr/bin/env bash
    set -euo pipefail
    shopt -s nullglob
    # The Lua API reference is generated from src/lua_bind_register.c's binding
    # table -- ~445 entries is not something to hand-maintain -- so refresh
    # those sources before exporting anything (tools/gen_reference_pages.c).
    cmake --build {{native_build_dir}} --target mep-gen-reference-pages
    ./{{native_build_dir}}/mep-gen-reference-pages
    for src in help/*.org; do
        # _-prefixed sources are not pages: help/_template.org is the
        # starting point a new page is copied from, and would otherwise
        # export to a _template.html the Help sidebar would then list.
        case "$(basename "$src")" in _*) continue ;; esac
        out="${src%.org}.html"
        ./{{native_build_dir}}/mep --export-org "$src" "$out"
        echo "  $src -> $out"
    done

# README.org, README.md and README.html are exported from README.mepml (the
# file to edit): each text export starts with a comment saying so. Like
# every mepml document's exports they are built into build/ (the
# document's `//? Build:` directory, `build` by default), and the
# document's `//? Post:` command then copies build/README.org back beside
# the source, since that is the file GitHub renders (it would prefer a
# README.md, which is why that one stays in build/ -- see .gitignore).
# All three render in mep from the one default style sheet the .mepml
# does (assets/mepml/default.mepss): :OrgViewToggle / :MarkdownViewToggle
# / :HtmlViewToggle show each as the document, :MepmlViewToggle the
# source of truth.
readme: build-native
    ./{{native_build_dir}}/mep-mepml build README.mepml org md html

# Check the built-in help workspace: that every help/*.html is exactly what
# its .org source exports today (re-exported and compared, not an mtime
# check -- git does not preserve mtimes), that every page declares the title
# and section the sidebar places it by, that internal links resolve, and how
# much of mep's command/<leader> surface the manual actually mentions.
# Coverage is reported but only enforced with --strict, since the manual is
# being written incrementally (plans/HELP_DOCS_PLAN.md).
# The checker is tools/check_help.c, built on demand as mep-check-help.
help-check *ARGS: build-native
    cmake --build {{native_build_dir}} --target mep-check-help
    ./{{native_build_dir}}/mep-check-help {{native_build_dir}}/mep {{ARGS}}

# Build the Release binaries and install them natively under PREFIX
# (default ~/.local: no sudo, and ~/.local/bin is the usual user PATH
# entry). Installs mep, its LSP/mepml helper binaries, and the help pages
# and assets to PREFIX/share/mep, which the binary finds relative to its
# own path (l_bundled_help_root / DashboardAssetPath). Re-running replaces
# the previous install: every file the last install recorded in its
# install_manifest.txt is removed first, so pages dropped from help/ don't
# linger, and binaries are unlinked rather than overwritten in place --
# on macOS rewriting a signed Mach-O in place gets the next launch
# SIGKILLed by the kernel's stale code-signature cache.
#
# Build and install mep natively (default prefix ~/.local), replacing any previous install.
[unix]
install prefix=(env("HOME") / ".local"): build-native
    #!/usr/bin/env bash
    set -euo pipefail
    # mep-tex's TeX bundle, so builtin TeX compiles (mepml maths, exports)
    # work without a system TeX. Built by nix; without nix the install
    # goes on and mep-tex falls back to a system TeX Live.
    if command -v nix >/dev/null 2>&1; then
        just tex-bundle
    elif [ ! -f "{{native_build_dir}}/tex-bundle.mtb" ]; then
        echo "note: nix not found -- the TeX bundle is not installed; mep-tex will need a system TeX Live"
    fi
    manifest="{{native_build_dir}}/install_manifest.txt"
    if [ -f "$manifest" ]; then
        while IFS= read -r f; do
            case "$f" in "{{prefix}}"/*) rm -f "$f" ;; esac
        done < "$manifest"
    fi
    cmake --install {{native_build_dir}} --prefix "{{prefix}}"
    if [ "$(uname)" = Darwin ]; then
        # A stable identity for the Keychain (see scripts/macos-signing-setup.sh):
        # without it each install is a new program and mail's password asks again.
        if security find-certificate -c "{{macos_sign_identity}}" >/dev/null 2>&1; then
            codesign -f -s "{{macos_sign_identity}}" -i mep "{{prefix}}/bin/mep" ||
                echo "warning: signing failed (re-run scripts/macos-signing-setup.sh); mep stays ad-hoc signed"
        else
            echo "note: mep is ad-hoc signed -- run scripts/macos-signing-setup.sh once so the Keychain"
            echo "      keeps trusting mep across installs"
        fi
    fi
    echo "Installed mep to {{prefix}}/bin/mep"
    case ":$PATH:" in *":{{prefix}}/bin:"*) ;; *) echo "note: {{prefix}}/bin is not on your PATH" ;; esac
    if [ "$(uname)" = Darwin ]; then just install-app "{{prefix}}"; fi

# Same, on Windows: default prefix %USERPROFILE%\.local, so mep.exe lands in
# %USERPROFILE%\.localin. The work (manifest cleanup, cmake --install, a
# Start Menu shortcut, the PATH check) is in scripts/windows-install.ps1,
# since cmd.exe -- this justfile's Windows shell -- can't sensibly do it.
#
# Build and install mep natively (default prefix %USERPROFILE%\.local), replacing any previous install.
[windows]
install prefix=(env("USERPROFILE") / ".local"): build-native
    powershell -NoProfile -ExecutionPolicy Bypass -File scripts\windows-install.ps1 -BuildDir {{windows_build_dir}} -Prefix "{{prefix}}"

# macOS: put a mep.app launcher in ~/Applications so Spotlight/Launchpad
# find it. The bundle holds no copy of mep -- its executable is a script
# that execs PREFIX/bin/mep, so the binary still resolves its help pages
# and helper LSPs relative to its real path. It goes through a login shell
# because apps started from Finder get launchd's bare PATH (no ~/.local/bin
# or Homebrew), which terminals, runners and external LSPs depend on.
#
# Install the mep.app Spotlight launcher for the binary under PREFIX.
[macos]
install-app prefix=(env("HOME") / ".local") dest=(env("HOME") / "Applications"):
    #!/usr/bin/env bash
    set -euo pipefail
    app="{{dest}}/mep.app"
    rm -rf "$app"
    # LaunchServices never starts a second copy of a running bundle -- it
    # just activates it. So the bundle Spotlight finds is a windowless
    # launcher (LSUIElement) that `open -n`s a nested bundle and exits:
    # every launch gets a fresh mep instance, each with its own Dock tile.
    inner="$app/Contents/Resources/mep.app"
    mkdir -p "$app/Contents/MacOS" "$inner/Contents/MacOS" "$inner/Contents/Resources"
    printf '%s\n' '#!/bin/sh' \
        'exec /usr/bin/open -n "$(dirname "$0")/../Resources/mep.app" --args "$@"' \
        > "$app/Contents/MacOS/mep"
    # The nested bundle's executable is a small signed program that runs
    # PREFIX/bin/mep as its child, not a script: macOS checks permissions
    # (Accessibility for exec-gui embedding) against the launched bundle's
    # signature, which a script bundle lacks (scripts/macos-app-launcher.c).
    cc -O2 -DMEP_BINARY="\"{{prefix}}/bin/mep\"" -o "$inner/Contents/MacOS/mep" scripts/macos-app-launcher.c
    chmod +x "$app/Contents/MacOS/mep"
    tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
    iconset="$tmp/mep.iconset"; mkdir "$iconset"
    sips -s format png --padToHeightWidth 800 800 assets/mep-light.png --out "$tmp/square.png" >/dev/null
    for sz in 16 32 128 256 512; do
        sips -z $sz $sz "$tmp/square.png" --out "$iconset/icon_${sz}x${sz}.png" >/dev/null
        sips -z $((sz*2)) $((sz*2)) "$tmp/square.png" --out "$iconset/icon_${sz}x${sz}@2x.png" >/dev/null
    done
    iconutil -c icns "$iconset" -o "$app/Contents/Resources/mep.icns"
    cp "$app/Contents/Resources/mep.icns" "$inner/Contents/Resources/mep.icns"
    # write_plist DIR BUNDLE_ID EXTRA_KEYS
    write_plist() {
        cat > "$1/Contents/Info.plist" <<PLIST
    <?xml version="1.0" encoding="UTF-8"?>
    <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
    <plist version="1.0">
    <dict>
      <key>CFBundleName</key><string>mep</string>
      <key>CFBundleDisplayName</key><string>mep</string>
      <key>CFBundleExecutable</key><string>mep</string>
      <key>CFBundleIdentifier</key><string>$2</string>
      <key>CFBundleIconFile</key><string>mep</string>
      <key>CFBundlePackageType</key><string>APPL</string>
      <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
      <key>CFBundleShortVersionString</key><string>0.1.0</string>
      <key>CFBundleVersion</key><string>0.1.0</string>
      <key>NSHighResolutionCapable</key><true/>$3
    </dict>
    </plist>
    PLIST
    }
    write_plist "$app" com.mep.launcher '
      <key>LSUIElement</key><true/>'
    # LSUIElement: the launcher shows no Dock tile -- mep, its child, has its own.
    # NSMicrophoneUsageDescription: speech-to-text records the microphone
    # in-process (src/audio_capture_macos.mm). The inner bundle is mep's
    # responsible app, and without this key macOS kills mep outright the
    # first time it would ask for microphone access.
    write_plist "$inner" com.mep.editor '
      <key>LSUIElement</key><true/>
      <key>NSMicrophoneUsageDescription</key><string>mep records the microphone for speech-to-text dictation.</string>'
    # Signed with the stable certificate, the Accessibility grant survives
    # reinstalls; ad-hoc, it holds until the launcher itself changes.
    if security find-certificate -c "{{macos_sign_identity}}" >/dev/null 2>&1 &&
        codesign -f -s "{{macos_sign_identity}}" "$inner" 2>/dev/null; then :
    else
        codesign -f -s - "$inner"
    fi
    /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$app" || true
    mdimport "$app" 2>/dev/null || true
    echo "Installed $app"

# macOS: build a Python whose tkinter draws through X11 (scripts/python-tk-x11.nix)
# and link it as PREFIX/bin/python3-x11. An X11 program shows inside mep on a
# private display of its own, with no permission asked; nixpkgs' own Tk is Aqua.
#
# Build an X11-Tk Python for permission-free exec-gui tkinter on macOS.
[macos]
python-x11 prefix=(env("HOME") / ".local"):
    #!/usr/bin/env bash
    set -euo pipefail
    out="$(nix-build --no-out-link scripts/python-tk-x11.nix)"
    mkdir -p "{{prefix}}/bin"
    ln -sfn "$out/bin/python3" "{{prefix}}/bin/python3-x11"
    echo "Linked {{prefix}}/bin/python3-x11 -> $out/bin/python3"

# Remove everything the last `just install` put down.
[unix]
uninstall:
    #!/usr/bin/env bash
    set -euo pipefail
    manifest="{{native_build_dir}}/install_manifest.txt"
    [ -f "$manifest" ] || { echo "nothing to uninstall (no $manifest)"; exit 0; }
    xargs rm -fv < "$manifest"
    rm -f "$manifest"
    if [ "$(uname)" = Darwin ]; then rm -rfv "$HOME/Applications/mep.app"; fi

# Remove everything the last `just install` put down, and the Start Menu shortcut.
[windows]
uninstall:
    powershell -NoProfile -ExecutionPolicy Bypass -File scripts\windows-install.ps1 -BuildDir {{windows_build_dir}} -Uninstall

# Remove all build output.
[unix]
clean:
    rm -rf build

[windows]
clean:
    if exist build rmdir /s /q build

# Fails on anything scripts/deps-allowlist.txt does not classify
# (plans/DEPENDENCY_REMOVAL_PLAN.md, Phase 0). Also part of `just test`.
# Dependency audit: the libraries mep links and the programs its code runs.
[unix]
deps-audit: pure-c
    scripts/deps-audit.sh build/c-dev/mep

# Build and run every *-test binary that needs no display: the pure
# DOM/CSS, workspace-helper and collab tests. Exits non-zero on the first
# failure (each binary aborts on a failed CHECK()).
#
# BUILD_PERFORMANCE_PLAN.md Round 3: every test/smoke/benchmark binary is
# EXCLUDE_FROM_ALL in CMakeLists.txt (so a plain `build-native`/`nix
# build` -- production -- only builds `mep` + its two companion tools,
# not a single test binary), so this recipe has to build the specific
# targets it needs itself rather than getting them for free from
# `build-native`'s own default-`all` build.
test: build-native
    #!/usr/bin/env bash
    set -euo pipefail
    # Every header compiles alone as strict C17.
    echo "== check_c_headers"
    python3 tools/check_c_headers.py --build-dir {{native_build_dir}}
    echo "== check_help"
    cmake --build {{native_build_dir}} --target mep-check-help
    ./{{native_build_dir}}/mep-check-help {{native_build_dir}}/mep --strict
    echo "== deps-audit"
    scripts/deps-audit.sh {{native_build_dir}}/mep
    targets=(mep-editor-mail-test mep-editor-fold-test mep-aac-decoder-test mep-audio-capture-test mep-cad-fem-api-test mep-fem-assemble-test mep-fem-elem-test mep-fem-render-test mep-fem-result-test mep-fem-static-test mep-fem-study-test mep-h264-decoder-test mep-image-codec-test mep-mail-test mep-mp4-demux-test mep-pres-test mep-tex-backend-test mep-view-scene-test mep-editor-reload-test mep-pdf-caret-test mep-editor-text-object-test mep-editor-block-settings-test mep-base-test mep-test-runner-test mep-job-test mep-project-search-test mep-cad-math-test mep-cad-predicates-test mep-cad-nurbs-test mep-cad-curve-test mep-cad-surface-test mep-cad-mass-test mep-cad-topology-test mep-cad-intersect-test mep-cad-boolean-test mep-cad-sketch-test mep-cad-feature-test mep-cad-modify-test mep-cad-pattern-test mep-cad-assembly-test mep-cad-doc-test mep-cad-step-test mep-cad-exchange-test mep-fem-mesh-test mep-fem-adapt-test mep-fem-modal-test mep-fem-thermal-test mep-fem-nonlinear-test mep-fem-movie-test mep-num-sparse-test mep-fem-test mep-html-doc-test mep-svg-raster-test mep-web-ladder-test mep-math-tex-test mep-org-doc-test mep-mepml-doc-test mep-mepml-style-test mep-mepml-ts-test mep-org-ts-test mep-ts-corpus-test mep-a11y-test mep-mepml-convert-test mep-org-lsp-test mep-mepml-lsp-test mep-python-lsp-test mep-cpp-lsp-test mep-r-lsp-test mep-c-lsp-test mep-maxima-lsp-test mep-lisp-lsp-test mep-bash-lsp-test mep-clojure-lsp-test mep-crystal-lsp-test mep-crystal-parse-test mep-csharp-lsp-test mep-sql-lsp-test mep-nix-lsp-test mep-d-lsp-test mep-d-format-test mep-vb-lsp-test mep-vb-format-test mep-php-lsp-test mep-php-format-test mep-perl-lsp-test mep-perl-format-test mep-swift-lsp-test mep-swift-format-test mep-pascal-lsp-test mep-pascal-format-test mep-haskell-lsp-test mep-haskell-format-test mep-dart-lsp-test mep-ada-lsp-test mep-objc-lsp-test mep-prolog-lsp-test mep-ocaml-lsp-test mep-ocaml-format-test mep-apl-lsp-test mep-apl-format-test mep-ruby-lsp-test mep-ruby-format-test mep-cobol-lsp-test mep-cobol-format-test mep-nim-lsp-test mep-nim-format-test mep-java-lsp-test mep-java-format-test mep-kotlin-lsp-test mep-kotlin-format-test mep-zig-lsp-test mep-zig-format-test mep-rust-lsp-test mep-rust-vocab-test mep-rust-format-test mep-rust-parse-test mep-go-lsp-test mep-go-format-test mep-gap-lsp-test mep-gap-format-test mep-julia-parse-test mep-julia-lsp-test mep-julia-format-test mep-tcl-lsp-test mep-tcl-format-test mep-octave-lsp-test mep-octave-format-test mep-fish-lsp-test mep-fish-format-test mep-fortran-lsp-test mep-fortran-format-test mep-scheme-lsp-test mep-scheme-format-test mep-lua-lsp-test mep-lua-format-test mep-js-lsp-test mep-vterm-test mep-term-run-timer-test mep-spell-test mep-indent-test mep-treesitter-test mep-python-format-test mep-r-format-test mep-cpp-format-test mep-maxima-format-test mep-bash-format-test mep-clojure-format-test mep-crystal-format-test mep-csharp-format-test mep-sql-format-test mep-nix-format-test mep-c-format-test mep-lisp-format-test mep-notebook-doc-test mep-sheet-view-test mep-office-rtf-test mep-workspace-test mep-git-test mep-fold-test mep-pure-c-editor-test mep-model3d-doc-test mep-blend-import-test mep-image-procgen-test mep-jpeg-codec-test mep-ccitt-codec-test mep-text-diff-test mep-pdf-object-test mep-pdf-xref-test mep-pdf-crypt-test mep-pdf-filters-test mep-pdf-document-test mep-pdf-outline-test mep-pdf-links-test mep-pdf-annots-test mep-pdf-writer-test mep-rasterizer-test mep-pdf-content-test mep-cff-test mep-type1-test mep-pdf-encodings-test mep-pdf-font-test mep-pdf-text-test mep-theme-recolor-test mep-text-quality-test mep-mov-container-test mep-youtube-player-test mep-collab-crdt-test mep-collab-session-test)
    if [ "${OS:-}" != "Windows_NT" ]; then targets+=(mep-gui-embed-test); fi
    cmake --build {{native_build_dir}} -j --target "${targets[@]}"
    for t in "${targets[@]}"; do
        if [ -x "{{native_build_dir}}/$t" ]; then
            echo "== $t"
            if [ "$t" = mep-collab-session-test ]; then
                python3 tools/test_collab_session.py "{{native_build_dir}}"
            else
                "./{{native_build_dir}}/$t"
            fi
        fi
    done

# The benchmark suite (plans/PERFORMANCE_PLAN.md): every bench binary
# (mep-bench's editor/syntax/core/project/docs groups, plus the older
# buffer/crdt/luahook/vterm/pdf/mepml ones) and the live-editor tier
# (tools/bench_live.py: a throwaway mep -- startup, open, hooks, per-frame
# CPU cost, memory; on macOS it briefly opens a window) as one suite.
# With no arguments it runs everything; otherwise the arguments are
# benchmark ids or globs, plus tools/bench.py run's options:
#
#   just bench                          everything
#   just bench editor/cpp_60k           one entry
#   just bench 'syntax/*/highlight*'    a glob across entries
#   just bench core --quick --no-record a fast look, nothing recorded
#   just bench --no-live                skip the windowed tier
#
# Results append to bench_results/history.jsonl (git-tracked, never
# rotated) and each run prints a comparison with the previous one.
#
# Run the benchmark suite: all of it, or the benchmarks matching ARGS.
bench *args: build-native
    python3 tools/bench.py run {{args}}

# Every benchmark id (optionally only those matching the given patterns).
bench-list *args:
    python3 tools/bench.py list {{args}}

# The "before" of a performance change: `just bench-save before editor`.
# Run (a subset of) the suite and save it as a named baseline.
bench-save name *args: build-native
    python3 tools/bench.py run --save {{name}} {{args}}

# The "after": `just bench-compare before editor`.
# Run (a subset of) the suite and compare it against a saved baseline.
bench-compare name *args: build-native
    python3 tools/bench.py run --compare {{name}} {{args}}

# A/B on a busy machine: the same benchmarks from two builds, interleaved
# round by round so load hits both alike -- `just bench-ab HEAD editor`
# compares the working tree against HEAD (built in a git worktree under
# build/bench-ab/); `--before-dir DIR` uses an existing build instead.
# Compare the working tree's benchmarks against another revision's.
bench-ab ref *args: build-native
    python3 tools/bench.py ab --ref {{ref}} {{args}}

# How much each benchmark moves on an unchanged build (bench_results/noise.json);
# comparisons only flag changes past it. Run it on a quiet machine.
bench-noise *args: build-native
    python3 tools/bench.py noise {{args}}

# About a minute: one or two measurements per area against the saved baseline
# `smoke` (made by `just bench-save smoke <the same patterns>`), to notice a
# large regression before it is committed. Nothing is recorded.
bench-smoke: build-native
    python3 tools/bench.py smoke

# Latest vs previous record of every benchmark in the history file.
bench-report *args:
    python3 tools/bench.py report {{args}}

# Generate the real-world PDF fixtures the PDF tests and benches use.
# They are deliberately not committed: .gitignore ignores both `test/`
# and `*.pdf`, and the repo's convention (src/pdf_text_test.cpp's own
# top comment) is a local-only test/pdf_fixtures/ with `pdftotext`'s
# independent extraction stored beside each as an oracle. Needs
# pdflatex; xelatex adds the CID-font case.
pdf-fixtures:
    tools/pdf_make_fixtures.sh

# Measure PDF text extraction and page rendering against poppler, over
# the generated fixtures (or, with --corpus DIR, a real library). Prints
# a word-level F1 per file plus `missing_rate`, the share of ground-truth
# words mep never produced -- the number that catches a glyph whose font
# gives no usable Unicode being dropped from the text layer. Pass
# `--baseline f.json` to record and `--compare f.json` to diff.
pdf-accuracy *args: build-native
    #!/usr/bin/env bash
    set -euo pipefail
    cmake --build {{native_build_dir}} -j --target mep-pdf-probe
    if [ ! -d test/pdf_fixtures ]; then echo "no fixtures; run 'just pdf-fixtures'" >&2; exit 2; fi
    python3 tools/pdf_accuracy.py text --build-dir {{native_build_dir}} {{args}} test/pdf_fixtures/*.pdf

# plans/MEPML_PERFORMANCE_PLAN.md: every mepml path, timed. The headless
# half (mep-mepml-bench: parser, highlight spans, exporters, importers,
# language server, tree-sitter grammar) over generated corpora, then the
# editor half (tools/mepml_editor_bench.py: a throwaway mep on its own
# Xvfb display -- per-edit hooks, idle/scroll/typing frames, cold maths
# rendering). Both append to bench_results/history.jsonl, so
# tools/bench_report.py compares each run with the last. Pass
# `--no-record` through `args` to look without recording.
bench-mepml *args: build-native
    #!/usr/bin/env bash
    set -euo pipefail
    cmake --build {{native_build_dir}} -j --target mep-mepml-bench
    mkdir -p bench_results
    echo "== mep-mepml-bench"
    "./{{native_build_dir}}/mep-mepml-bench" {{args}}
    echo "== mepml editor bench"
    python3 tools/mepml_editor_bench.py --build-dir {{native_build_dir}} {{args}}
    echo
    python3 tools/bench_report.py

# Real-window regression for UTF-8 h/l motions (requires Xvfb).
test-utf8-motion: build-native
    python3 tools/utf8_motion_live_check.py --build-dir {{native_build_dir}}

# The tests that drive a real `mep` window: the agent-RPC test (spawns
# mep, needs a display and a working GL driver -- under Xvfb that means a
# GPU-capable/llvmpipe driver; the sandbox WORKSPACES_PLAN.md was written
# in segfaults in raylib's InitWindow) and the MCP bridge end-to-end test
# (mep-mcp-live-test: spawns mep plus mep-mcp, same display requirement).
# Builds its own EXCLUDE_FROM_ALL targets explicitly, same reasoning as
# `test` above --
# `mep` itself doesn't need this since it's still part of the default
# `all` build `build-native` already does.
test-gui: build-native
    #!/usr/bin/env bash
    set -euo pipefail
    cmake --build {{native_build_dir}} -j --target mep-agent-rpc-test mep-quit-live-test mep-session-restore-test mep-cad-live-test mep-cad-sketch-live-test mep-cad-fem-api-live-test mep-viewer-live-test mep-mcp mep-mcp-live-test
    echo "== mep-agent-rpc-test"
    "./{{native_build_dir}}/mep-agent-rpc-test" "./{{native_build_dir}}/mep"
    # Quitting: :qa! has to end the process even with children whose
    # output never reaches EOF (a hidden terminal's backlog, a PTY held
    # open by a process that escaped the killed group). Lives here
    # because it needs a real windowed mep to shut down.
    echo "== mep-quit-live-test"
    "./{{native_build_dir}}/mep-quit-live-test" "./{{native_build_dir}}/mep"
    # Session restore: needs two mep instances in sequence (the layout only
    # comes back in a process that reads the previous one's session file), so
    # it lives here rather than in `just test`. Uses a throwaway
    # $XDG_DATA_HOME, never the real per-user session files.
    echo "== mep-session-restore-test"
    "./{{native_build_dir}}/mep-session-restore-test" "./{{native_build_dir}}/mep"
    echo "== mep-cad-live-test"
    "./{{native_build_dir}}/mep-cad-live-test" "./{{native_build_dir}}/mep"
    echo "== mep-cad-sketch-live-test"
    "./{{native_build_dir}}/mep-cad-sketch-live-test" "./{{native_build_dir}}/mep"
    # Part K: the agent surface for the kernel and the solver, over the
    # socket, through Lua, and headless through `mep --cad-fem`.
    echo "== mep-cad-fem-api-live-test"
    "./{{native_build_dir}}/mep-cad-fem-api-live-test" "./{{native_build_dir}}/mep"
    # Part L: the viewer -- its script, its timeline and its camera, in a
    # real pane.
    echo "== mep-viewer-live-test"
    "./{{native_build_dir}}/mep-viewer-live-test" "./{{native_build_dir}}/mep"
    # The MCP bridge (mep-mcp) driven over its stdio transport the way an
    # MCP client drives it, against a real mep behind it.
    echo "== mep-mcp-live-test"
    "./{{native_build_dir}}/mep-mcp-live-test" "./{{native_build_dir}}/mep"
    echo "== move buffer to tab live check"
    python3 tools/tab_buffer_move_live_check.py --build-dir {{native_build_dir}}
    echo "== reference manager live check"
    python3 tools/reference_manager_live_check.py --build-dir {{native_build_dir}}
    echo "== Unicode symbol picker live check"
    python3 tools/symbol_picker_live_check.py --build-dir {{native_build_dir}}
    # PDF selection end to end: annotate mode's caret, `v`, `y`, and the
    # passage mep.pdf_selection() hands an AI prompt. That layer is only
    # reachable from a running editor -- the AI client is Lua embedded in
    # main.cpp -- so it cannot live in `just test`. Needs the generated
    # fixtures; skipped with a note if they are absent rather than
    # failing the run.
    echo "== pdf live check"
    if [ -d test/pdf_fixtures ]; then
        python3 tools/pdf_live_check.py --build-dir {{native_build_dir}}
    else
        echo "   (skipped: run 'just pdf-fixtures' first)"
    fi
    # Folding end to end, in Python files: fold by keystroke, quit, and
    # open the file again in a *new process* that reads the session file
    # the first one wrote -- including the cases where the file changed in
    # between (another editor, a formatter, an agent, a git pull), which
    # is what used to bring every fold back a few rows above its own
    # function. Needs two real instances sharing one throwaway HOME, so
    # like the session-restore test it cannot live in `just test`.
    echo "== fold live check"
    python3 tools/fold_live_check.py --build-dir {{native_build_dir}}
    # The run timer: Run a file and watch the terminal's header count,
    # then report the total -- against a real shell in a real PTY, which
    # is where the "is it still running" signal comes from.
    echo "== run timer live check"
    python3 tools/run_timer_live_check.py --build-dir {{native_build_dir}}
    # Hand-typed LaTeX in an org note (plans/LATEX_IN_ORG_TYPING_SPEC.md):
    # math autosnippets, tab stops, nesting, mirrors, choice fields, the
    # Tab/completion-menu split and the delimiter linter, all typed as real
    # keystrokes -- the autosnippet poller only sees what the frame loop
    # sees, so nothing short of a real window exercises it.
    echo "== latex typing live check"
    python3 tools/latex_typing_live_check.py --build-dir {{native_build_dir}}
    # The spreadsheet pane's view layer end to end: zoom, Alt+arrow sizing,
    # sort and filter display order, freeze, autofit, stats, find-in-grid,
    # and the mouse (edge drag, double-click autofit, click-to-select, the
    # column-header menu). None of it is reachable from `just test`: the
    # keystroke and mouse paths need a real window, and autofit needs a
    # real font to measure. CSV fixtures only -- xlsx/ods open in the same
    # grid but are out of scope for this phase.
    echo "== sheet live check"
    python3 tools/sheet_live_check.py --build-dir {{native_build_dir}}
    # R Markdown notebooks: the R kernel's protocol on its own (state,
    # streams, plots, errors, SIGINT), then an .Rmd driven by real keys --
    # Shift+Enter / C-c C-c in a chunk, nothing in the prose, :w leaving
    # the document untouched, outputs back from the cache on reopen, the
    # R language server inside chunks. Both skip without Rscript.
    echo "== R kernel check"
    python3 tools/r_kernel_check.py
    echo "== rmd live check"
    python3 tools/rmd_live_check.py --build-dir {{native_build_dir}}

# Part G.7: the mesher measured against Gmsh, on geometry carried across
# as STEP written by mep's own writer. Separate from `test` because it
# needs Gmsh on the machine, and Gmsh is not something to make the whole
# suite depend on -- but it is the only test that can say whether the
# mesher is merely valid or actually good, and the only one that reads
# mep's STEP with somebody else's kernel. Nix has a Gmsh built with
# OpenCASCADE, Netgen and TetGen, so one binary provides both opinions.
test-mesh-compare: build-native
    #!/usr/bin/env bash
    set -euo pipefail
    cmake --build {{native_build_dir}} -j --target mep-fem-mesh-compare-test
    scratch="$(mktemp -d)"
    trap 'rm -rf "$scratch"' EXIT
    gmsh="${GMSH:-$(command -v gmsh || true)}"
    if [ -z "$gmsh" ]; then
        echo "gmsh is not on PATH; try: nix shell nixpkgs#gmsh --command just test-mesh-compare"
        exit 1
    fi
    "./{{native_build_dir}}/mep-fem-mesh-compare-test" "$gmsh" "$scratch"

# Part H.6: the same mesh solved here and by CalculiX, which is free and
# reads Abaqus .inp. Separate from `test` because it needs CalculiX, and
# it is the only check on the conventions this solver shares with the rest
# of the world -- a node ordering or a sign that is self-consistent here
# and nowhere else would pass everything in `test`.
test-fem-compare: build-native
    #!/usr/bin/env bash
    set -euo pipefail
    cmake --build {{native_build_dir}} -j --target mep-fem-static-compare-test
    scratch="$(mktemp -d)"
    trap 'rm -rf "$scratch"' EXIT
    ccx="${CCX:-$(command -v ccx || true)}"
    if [ -z "$ccx" ]; then
        echo "ccx is not on PATH; try: nix shell nixpkgs#calculix-ccx --command just test-fem-compare"
        exit 1
    fi
    "./{{native_build_dir}}/mep-fem-static-compare-test" "$ccx" "$scratch"

# Static analysis of mep's own C (src/*.c, src/*.h) -- deliberately
# excludes third_party/ and the build/native/_deps/*-src/ vendored trees
# for all three tools below, same "own code only" scoping .clang-tidy's
# HeaderFilterRegex already uses (we don't own that code and can't act on
# findings inside it). All three read build/native/compile_commands.json,
# so `just build-native` must have run at least once first.

# clang-tidy over every own .c/.h, using the project's own curated
# .clang-tidy config (checks list + ExtraArgsBefore, which works around
# clang-tidy's clang driver choking on GCC-only flags baked into
# compile_commands.json by a GCC-compiled build -- see .clang-tidy's own
# comment). clang-analyzer-* is enabled in that checks list, so this also
# *is* mep's clang static analyzer pass -- clang-tidy runs the same
# analyzer engine scan-build would, per-translation-unit, without a
# separate from-scratch build under scan-build's fake-compiler wrapper.
# The file-filter regex run-clang-tidy takes is matched as a substring
# against each compile command's *absolute* path, so a naive 'src/.*\.
# (cpp|h)$' also matches vendored FetchContent sources with their own
# "src" subdirectory on the path (e.g. build/native/_deps/pugixml-src/
# src/pugixml.cpp) -- anchored on the repo's own top-level src/ via
# .* /mep/src/ (no further slashes allowed after it) to rule those out,
# mirroring .clang-tidy's HeaderFilterRegex anchoring for the same reason.
lint-tidy:
    run-clang-tidy -p {{native_build_dir}} -quiet '.*/mep/src/[^/]+\.(c|h)$'

# cppcheck in compile_commands.json ("--project") mode, so it sees the
# same include paths/defines the real build uses instead of guessing.
# --enable=warning,style,performance,portability (not "all" -- that also
# turns on "unusedFunction", which is wrong for a project where most
# functions are reached via raylib/Lua callbacks or mep's own dispatch
# tables rather than being called directly, and would be pure noise).
#
# Filters compile_commands.json down to mep's own src/ first
# (tools/filter_compile_commands.c, the mep-filter-compile-commands
# host tool) so only our own .c files are
# used as translation units -- but cppcheck (unlike clang-tidy's
# HeaderFilterRegex) has no concept of "only report diagnostics located
# in these paths": it happily walks into and reports on any header a
# translation unit #includes, own or vendored, tagging each finding with
# that header's own path. Piping through the grep -v below (matched
# against --template's leading {file} field) is the actual "own code
# only" filter; cppcheck's own -i third_party / -i _deps flags looked
# like the right tool for this but are silently a no-op once --project
# is given (verified against cppcheck 2.18.3 -- confirmed by-hand: it
# still analyzed and reported on build/native/_deps/lua-src/**.c with
# -i "$(pwd)/build/native/_deps" passed), so this works around that gap
# rather than depending on a flag that doesn't do what it says here.
#
# --suppress=useStlAlgorithm: manually reviewed a sample of these across
# main.cpp/editor.cpp -- 100% linear scans over small per-frame UI-state
# vectors (panes, tabs, sidebars) where an explicit loop with an early
# continue/break is at least as readable as a find_if/any_of + lambda,
# not a correctness or measurable-perf issue either way. Left enabled
# it's ~150 pure-style findings urging exactly the kind of abstraction-
# for-its-own-sake this codebase avoids elsewhere.
lint-cppcheck:
    #!/usr/bin/env bash
    set -euo pipefail
    filtered="$(mktemp --suffix=.json)"
    trap 'rm -f "$filtered"' EXIT
    cmake --build {{native_build_dir}} --target mep-filter-compile-commands
    ./{{native_build_dir}}/mep-filter-compile-commands {{native_build_dir}}/compile_commands.json "$filtered"
    cppcheck --project="$filtered" \
        --enable=warning,style,performance,portability \
        --suppress=useStlAlgorithm \
        --inline-suppr --std=c17 \
        --template='{file}:{line}:{column}: {severity}: {message} [{id}]' \
        --error-exitcode=0 2>&1 \
        | grep -Ev '/(third_party|build/[^/]+/_deps)/' || true

# include-what-you-use over every own .c, via the iwyu_tool.py wrapper
# that ships with IWYU (drives it from compile_commands.json instead of
# needing per-file invocation). IWYU brings its own pinned clang, so its
# analysis is independent of clang-tools' clang-tidy/clangd version --
# which also means, unlike clang-tidy (a libTooling consumer that reuses
# whatever compiler compile_commands.json names, gcc included, via its
# own auto toolchain detection), IWYU's clang has no idea where this
# devShell's glibc/etc headers live: it isn't a "real" GCC
# install at a conventional path, it's a Nix store path only this
# devShell's own $NIX_CFLAGS_COMPILE-equivalent knows about. Reusing that
# exact list (queried from the real `gcc` on PATH, the same compiler
# build/native/compile_commands.json itself was generated with) via
# -isystem, rather than guessing individual store paths, is what makes
# this portable across machines/nix store GC.
# -Wno-unknown-warning-option: same GCC-only-flags-on-a-clang-driver
# mismatch as .clang-tidy's ExtraArgsBefore -- see its comment.
lint-iwyu:
    #!/usr/bin/env bash
    set -euo pipefail
    isystem_flags=()
    while IFS= read -r dir; do
        isystem_flags+=(-isystem "$dir")
    done < <(gcc -E -v -xc /dev/null 2>&1 \
        | sed -n '/#include <...> search starts here/,/End of search list/p' \
        | sed '1d;$d' | sed 's/^ //')
    iwyu_tool.py -p {{native_build_dir}} $(find src -maxdepth 1 -name '*.c') -- \
        -Wno-unknown-warning-option "${isystem_flags[@]}"

# Run every static analysis tool above.
lint: lint-tidy lint-cppcheck lint-iwyu

# Live C++ session adapters and panels (uses crepl from PATH).
test-cpp-ui:
    python3 tools/cpp_ui_check.py

# Lua language UI: editor-side logic against a stubbed mep, and the console's
# init script in a real `lua` (also under a pty). Uses lua from PATH.
test-lua-ui:
    python3 tools/lua_ui_check.py

# The Julia UI mode without a window: the Lua chunk on stubs, the MepUI init
# script in julia (panels, eval with source lines, help, inspect) and the
# real REPL under a pty (the prompt hook refreshes the panels).
test-julia-ui:
    python3 tools/julia_ui_check.py

# The Ruby UI mode without a window: the Lua chunk on stubs, the MepUI init
# script in ruby (panels, eval with source lines in the session's binding,
# help resolved at runtime and read by mep-ruby-lsp --doc from the datamunge
# fixture's YARD docs, inspect) and the real irb under a pty.
test-ruby-ui:
    python3 tools/ruby_ui_check.py

# The OCaml UI mode without a window: the Lua chunk on stubs, the MepUI init
# script in the `ocaml` toplevel (panels, eval with source lines, help read by
# mep-ocaml-lsp --doc from a fixture .mli's odoc comments, inspect) and the
# real toplevel under a pty. Skips cleanly without `ocaml` on PATH.
test-ocaml-ui:
    python3 tools/ocaml_ui_check.py

# The JavaScript UI mode without a window: the Lua chunk on stubs, the init
# script in node (panels, :eval with source lines, the import rewrite, help
# from a package's .d.ts JSDoc -- via mep-js-lsp --dts-doc when a build has
# it, and the script's own reader) and the real REPL under a pty.
test-javascript-ui:
    python3 tools/javascript_ui_check.py

# The C# UI mode's console without a window: built with the real SDK, then
# :run / :evalat of a file-based app whose #:project it builds, and :help of
# the referenced library (its XML documentation).
test-csharp-ui:
    python3 tools/csharp_ui_check.py

# The Fortran UI mode without a window: its Lua against stubs, then the
# console with the real gfortran -- inputs, the Variables file, :help from a
# used module's FORD docs and for an intrinsic, errors, :run of a program.
# Uses gfortran from PATH, else nixpkgs' (mep-fortran-lsp from build/native).
test-fortran-ui:
    if command -v gfortran >/dev/null; then python3 tools/fortran_ui_check.py; else nix shell nixpkgs#gfortran --command python3 tools/fortran_ui_check.py; fi

# The Java UI mode without a window: the Lua chunk on stubs, the jshell-engine
# console with a real JDK (snippets, panels, /evalat line numbers, the CMD:
# header's class path and its restart, /run, Javadoc via mep-java-lsp --doc
# and the JDK's src.zip) and the console under a pty. Skips without a JDK.
test-java-ui:
    python3 tools/java_ui_check.py

# The Go UI mode without a window: the Lua chunk on stubs, the console with a
# real go offline (go run of a package and a file, a CMD: header, godoc via
# mep-go-lsp --doc from a replace dir and the module cache, go doc, exports)
# and the console under a pty. The go parts skip without go.
test-go-ui:
    python3 tools/go_ui_check.py

# The Visual Basic UI mode without a window: its Lua against stubs, the
# console with a built mep-vb-lsp (:doc, :members) on a copy of
# test/fixtures/vb, :run of a CMD: line, a .vbproj and a lone file with
# dotnet, and the console under a pty. The dotnet runs skip without dotnet.
test-vb-ui:
    python3 tools/vb_ui_check.py

# The PHP UI mode without a window: its Lua against stubs, the console with
# a built mep-php-lsp (:doc, :members) on a copy of test/fixtures/php, :run
# of a CMD: line and of a lone file with php, and the console under a pty.
# The php runs skip without php.
test-php-ui:
    python3 tools/php_ui_check.py

# The Perl UI mode without a window: its Lua against stubs (.pl claimed only
# when the buffer reads as Perl), the console with a built mep-perl-lsp
# (:doc, :members) on a copy of test/fixtures/perl and perldoc for a builtin,
# :run of a CMD: line and of a lone file with perl, and the console under a
# pty. The perl runs skip without perl.
test-perl-ui:
    python3 tools/perl_ui_check.py

# The Swift UI mode without a window: its Lua against stubs, the console with
# a built mep-swift-lsp (:doc, :members) on a copy of test/fixtures/swift (a
# datamunge-shaped binding with DocC comments), :run of a CMD: line and of a
# lone file with `swift FILE`, and the console under a pty. The swift run
# skips without swift.
test-swift-ui:
    python3 tools/swift_ui_check.py

# The Rust UI mode without a window: its Lua against stubs, the console with
# a built mep-rust-lsp (:doc, :members) on a copy of test/fixtures/rust (a
# datamunge-shaped Cargo workspace), :run of a CMD: line, cargo run
# --example / build / test and rustc on a lone file, and the console under a
# pty. The cargo runs skip without cargo and rustc.
test-rust-ui:
    python3 tools/rust_ui_check.py

# The APL UI mode without a window: its Lua against stubs, then GNU APL's
# console driven headless with the run.apl / eval.apl files the mode )COPYs,
# and mep-apl-lsp --doc / --outline / --glyphs (the Help, Functions and
# Glyphs panels). The console part skips without `apl` on PATH.
test-apl-ui:
    python3 tools/apl_ui_check.py

# The Octave UI mode without a window: the Lua chunk on stubs, the init script
# in octave-cli (panels, source with source lines, mep_run, help -- Octave's
# own, then .m stub comments through mep-octave-lsp --doc, also for a compiled
# .oct without a docstring when mkoctfile exists), and the real prompt under a
# pty (its input-event hook refreshes the panels). Skips without octave-cli.
test-octave-ui:
    python3 tools/octave_ui_check.py

# The Tcl UI mode without a window: the Lua chunk on stubs, the init script in
# tclsh 8.6 or 9 (panels, ::mep::eval_file with source lines, help from a
# package's proc doc comments through mep-tcl-lsp --doc, built-in manual text,
# inspect) and its prompt loop under a pty. Skips without tclsh.
test-tcl-ui:
    python3 tools/tcl_ui_check.py

# The Guile UI mode without a window: the Lua chunk on stubs, the init script
# in guile (Module/Modules panels, mep-eval-file with source lines, help --
# procedure-documentation / object-documentation plus the module source's
# docstring through mep-scheme-lsp --doc -- and inspect) and the real REPL
# under a pty (its before-read-hook refreshes the panels). Skips without guile.
test-guile-ui:
    python3 tools/guile_ui_check.py

# The Lua UI in the actual editor on a private X11 display: <leader>re, Run
# (with a LUA_PATH-only module), gh, teardown.
test-lua-ui-live: build-native
    python3 tools/lua_ui_live_check.py --build-dir {{native_build_dir}}

# COBOL in the actual editor on a private X11 display: highlighting, mep-cobol-lsp
# (copybook doc hover through gh, definition, completion, the Run Setup's -I),
# the COBOL UI mode's Copybooks and Build tabs, teardown. Uses cobc from PATH
# when there is one.
test-cobol-ui-live: build-native
    python3 tools/cobol_ui_live_check.py --build-dir {{native_build_dir}}

# Actual editor, PTY, object panels, figures, and teardown on a private X11 display.
test-cpp-ui-live: build-native
    python3 tools/cpp_ui_live_check.py --build-dir {{native_build_dir}}

# Document UI, compiled previews, and language UI inside literate code blocks.
test-mepml-ui-live: build-native
    python3 tools/mepml_ui_live_check.py --build-dir {{native_build_dir}}

# Elapsed-time notifications from batch jobs, terminals, GUI and web programs.
test-mepml-run-live: build-native
    python3 tools/mepml_run_live_check.py --build-dir {{native_build_dir}}

# Click a MEPML code card's settings gear and edit its source options.
test-mepml-settings-live: build-native
    python3 tools/mepml_settings_live_check.py --build-dir {{native_build_dir}}
