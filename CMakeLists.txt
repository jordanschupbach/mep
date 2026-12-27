cmake_minimum_required(VERSION 3.28)

# macOS: pin the deployment target to the host's own OS version, BEFORE
# project() (where CMake would otherwise initialize it from the
# MACOSX_DEPLOYMENT_TARGET environment variable). The Nix devShell
# exports that variable (14.0, for its own toolchain's benefit), and a
# mep build inherits it with fatal results: Homebrew Clang emits
# Objective-C class-message-send stubs for backend_native_macos.m at
# *every* deployment target (verified -- there is no codegen flag to
# suppress them, unlike the instance-send stubs), and ld only accepts
# those relocations when the link targets the current OS ("objc class
# message stub ... is not supported. Use ld, not ld_classic"). Pinning
# to `sw_vers -productVersion` makes every environment agree. A caller's
# explicit -DCMAKE_OSX_DEPLOYMENT_TARGET still wins (it is already in
# the cache here, and CACHE set without FORCE never overwrites).
# NOT guarded by CMAKE_HOST_APPLE: that variable is only set by
# project() itself, which is exactly too late here. /usr/bin/sw_vers
# existing is the macOS test that works this early.
if(EXISTS "/usr/bin/sw_vers")
    execute_process(
        COMMAND /usr/bin/sw_vers -productVersion
        OUTPUT_VARIABLE MEP_HOST_MACOS_VERSION
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(MEP_HOST_MACOS_VERSION)
        set(CMAKE_OSX_DEPLOYMENT_TARGET "${MEP_HOST_MACOS_VERSION}"
            CACHE STRING "Minimum macOS version (pinned to the build host's own -- see comment above)")
    endif()
    # Same story for the SDK: the Nix devShell also exports SDKROOT
    # (pointing at nixpkgs' apple-sdk, macOS 14.x), which CMake would
    # otherwise adopt as CMAKE_OSX_SYSROOT -- and ld judges the
    # message-send stubs by the SDK/platform version too, so a 14.x SDK
    # re-breaks the link even with the deployment target pinned above.
    # Pin the system Command Line Tools SDK, which is what the Homebrew
    # Clang toolchain (justfile) builds against outside the shell anyway.
    # An explicit -DCMAKE_OSX_SYSROOT still wins, as above.
    if(EXISTS "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk")
        set(CMAKE_OSX_SYSROOT "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk"
            CACHE PATH "macOS SDK (pinned to the system CLT SDK -- see comment above)")
    endif()
endif()

# mep is C: no C++ compiler in the toolchain.
option(MEP_FAST "Build only the Linux editor with TinyCC and software rendering" OFF)
if(MEP_FAST AND NOT DEFINED CMAKE_C_COMPILER)
    find_program(CMAKE_C_COMPILER tcc REQUIRED)
endif()
project(mep LANGUAGES C)
if(MEP_FAST)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_C_COMPILER_ID STREQUAL "TinyCC")
        message(FATAL_ERROR "MEP_FAST requires Linux and TinyCC. Configure in a fresh build directory.")
    endif()
    add_compile_definitions(MEP_FAST=1)
endif()
include(cmake/tcc_sources.cmake)

include(GNUInstallDirs)

function(mep_install_lsp target)
    install(TARGETS ${target} RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endfunction()

# C17. Extensions stay on -- gnu17, what Clang and
# GCC default to anyway -- because the vendored C (Lua, tree-sitter) uses
# POSIX declarations that strict -std=c17 hides; mep's own C keeps to ISO
# C17 so MSVC's `cl /std:c17` can build it too, and -Wpedantic in
# MEP_STRICT_FLAGS reports the GNU extensions that would break that.
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()


# ccache (BUILD_PERFORMANCE_PLAN.md): auto-detected, not opt-in -- every
# invocation path (the justfile, `nix build`'s mepPackage, a manual
# `cmake -S -B` a dev runs by hand) picks this up automatically with no
# per-caller wiring, and it's a silent no-op if ccache isn't installed
# (`find_program` just returns NOTFOUND). Real payoff here isn't just
# "rebuild a file identically" (unrelated single-file touches rarely
# regenerate a byte-identical preprocessed TU) -- this codebase's own
# CMakeLists.txt already compiles several .cpp files (model3d_doc.cpp,
# wav_doc.c, deflate.c, the *_codec.cpp files, ...) into *multiple*
# separate targets (mep_core, several of the mep-*-test binaries, the
# gfx-native smoke tests) with identical flags -- ccache turns every one
# of those repeat compiles, across the *same* build directory and across
# a from-scratch `rm -rf build && rebuild`, into a cache hit.
if(APPLE)
    # js_interp.c's generator coroutines use the POSIX ucontext
    # routines; macOS's <ucontext.h> hard-errors unless _XOPEN_SOURCE is
    # defined (they're deprecated-but-present there). _DARWIN_C_SOURCE
    # keeps the BSD extensions visible that _XOPEN_SOURCE would
    # otherwise hide from the rest of the file's headers.
    # -Wno-deprecated-declarations: with _XOPEN_SOURCE defined the
    # routines exist but still carry Apple's deprecation attribute, which
    # -Werror would otherwise turn fatal.
    set_source_files_properties(src/js_interp.c PROPERTIES
        COMPILE_DEFINITIONS "_XOPEN_SOURCE=600;_DARWIN_C_SOURCE"
        COMPILE_OPTIONS "-Wno-deprecated-declarations")
    # Link with the real system linker, by concrete absolute path. The
    # Nix devShell both shadows `ld` on PATH and exports DEVELOPER_DIR
    # into the nix store -- and /usr/bin/ld is only a shim that resolves
    # through DEVELOPER_DIR, so even `--ld-path=/usr/bin/ld` still landed
    # on nixpkgs' older ld64 there (bisected live: the identical link
    # command succeeds with DEVELOPER_DIR unset and fails with it set).
    # That older ld rejects the Objective-C message-send stubs modern
    # Clang emits for backend_native_macos.m ("objc class message stub
    # ... is not supported. Use ld, not ld_classic"), and the class-send
    # stubs have no codegen flag to turn them off (unlike the
    # instance-send ones; verified against Homebrew Clang 23). The CLT's
    # own ld binary is immune to both PATH and DEVELOPER_DIR; outside the
    # shell it is what /usr/bin/ld resolves to anyway.
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ld")
        add_link_options("--ld-path=/Library/Developer/CommandLineTools/usr/bin/ld")
    elseif(EXISTS "/usr/bin/ld")
        add_link_options("--ld-path=/usr/bin/ld")
    endif()
endif()

find_program(CCACHE_PROGRAM ccache)
if(CMAKE_C_COMPILER_ID STREQUAL "TinyCC")
    include(cmake/tinycc.cmake)
elseif(CCACHE_PROGRAM AND NOT DEFINED CMAKE_C_COMPILER_LAUNCHER)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
endif()

# Faster linker (BUILD_PERFORMANCE_PLAN.md Round 2): both mold and lld were
# tried; `auto` prefers **lld**, not mold, based on real measurements in
# this project/environment, not the other way around as originally assumed
# -- relinking `mep` (Debug, i.e. with debug info, the more linker-bound
# case) after touching main.cpp: bfd ~1.1s, mold ~0.59-0.60s, lld ~0.17-
# 0.19s, reproduced across 3 back-to-back runs each. mold is usually the
# fastest option for large parallel link jobs, but its fixed per-invocation
# overhead doesn't pay for itself at this project's link-job size in this
# particular sandboxed environment, where it ended up ~3.3x *slower* than
# lld and barely faster than plain bfd. mold stays fully wired up and
# selectable (-DMEP_LINKER=mold) since it's what was asked for first and
# may well win on a different machine/link job size -- just not the auto
# default here. Auto-detected and silently skipped if neither is installed
# (same pattern as ccache above -- every invocation path benefits with no
# per-caller wiring), and the check_c_compiler_flag calls below do a real
# trivial link, not just a flag-spelling check, so a mold/lld binary that's
# on PATH but not actually wired up to this compiler (e.g. too old to
# recognize -fuse-ld=lld) falls back to the default linker instead of
# breaking every link in the project. Linux-only: mepPackage/the devShell
# only provision either linker there.
# Link-time optimization: about 7% faster across the benchmarks, but relinking
# after any edit takes half a minute instead of a second -- for packages, not
# for development (flake.nix's release package turns it on). Clang and lld only.
option(MEP_LTO "Optimize across source files when linking (slow to relink)" OFF)
if(MEP_LTO)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang" OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "MEP_LTO needs Clang on Linux.")
    endif()
    add_compile_options(-flto=thin)
    add_link_options(-flto=thin -fuse-ld=lld)
endif()

set(MEP_LINKER "auto" CACHE STRING "Linker to use for mep's own build: auto, lld, mold, or default")
set_property(CACHE MEP_LINKER PROPERTY STRINGS auto lld mold default)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT MEP_LINKER STREQUAL "default" AND NOT CMAKE_C_COMPILER_ID STREQUAL "TinyCC")
    include(CheckCCompilerFlag)
    find_program(MOLD_PROGRAM mold)
    find_program(LLD_PROGRAM ld.lld)
    set(MEP_LINKER_FLAG "")
    if(LLD_PROGRAM AND MEP_LINKER MATCHES "^(auto|lld)$")
        check_c_compiler_flag("-fuse-ld=lld" MEP_HAVE_LLD_LINK)
        if(MEP_HAVE_LLD_LINK)
            set(MEP_LINKER_FLAG "-fuse-ld=lld")
        endif()
    endif()
    if(NOT MEP_LINKER_FLAG AND MOLD_PROGRAM AND MEP_LINKER MATCHES "^(auto|mold)$")
        check_c_compiler_flag("-fuse-ld=mold" MEP_HAVE_MOLD_LINK)
        if(MEP_HAVE_MOLD_LINK)
            set(MEP_LINKER_FLAG "-fuse-ld=mold")
        endif()
    endif()
    if(MEP_LINKER_FLAG)
        add_link_options(${MEP_LINKER_FLAG})
        # -fuse-ld bypasses Nix's own ld wrapper script -- the one that
        # normally post-processes every link, adding a -rpath for each -L
        # directory a library actually got resolved from (glibc, libgcc,
        # libstdc++, X11, GL, ALSA, OpenSSL, ...) -- so under a Nix
        # devShell/mepPackage build, a binary linked via -fuse-ld=lld/mold
        # builds fine but then fails at *runtime* with e.g.
        # "libstdc++.so.6: cannot open shared object file" or
        # "libX11.so.6: cannot open shared object file" for whichever
        # libraries that particular target happens to need (found live via
        # real `just test` failures -- first mep-html-doc-test needing
        # libstdc++, then mep-model3d-doc-test needing libX11, i.e. this is
        # a whole class of breakage, not a single missing library).
        # $NIX_LDFLAGS already carries the exact list of every devShell
        # package's lib/ directory as -L flags (that's how the normal
        # wrapper would have known what to rpath in the first place) -- add
        # all of them back as explicit rpaths rather than hand-picking
        # individual libraries one failure at a time. A no-op outside Nix
        # (the env var is unset there, so this block never runs) and
        # harmless even when over-broad (an unused rpath entry costs
        # nothing at runtime).
        set(MEP_RPATH_ARGS "")
        if(DEFINED ENV{NIX_LDFLAGS})
            separate_arguments(MEP_NIX_LDFLAGS_LIST NATIVE_COMMAND "$ENV{NIX_LDFLAGS}")
            foreach(MEP_LDFLAG ${MEP_NIX_LDFLAGS_LIST})
                if(MEP_LDFLAG MATCHES "^-L(.+)$")
                    list(APPEND MEP_RPATH_ARGS "-Wl,-rpath,${CMAKE_MATCH_1}")
                endif()
            endforeach()
        endif()
        # $NIX_LDFLAGS's -L list above is the devShell's own buildInputs
        # (X11, GL, ALSA, OpenSSL, ...) -- it does NOT include the
        # compiler's own runtime (libstdc++/libgcc_s/libc), which live in a
        # separate store path the cc-wrapper injects on every invocation
        # regardless of buildInputs. Ask the compiler itself where each one
        # actually resolves, rather than guessing the store path -- always
        # via `gcc`, not `${CMAKE_CXX_COMPILER}`: with Clang as the actual
        # compiler (BUILD_PERFORMANCE_PLAN.md Round 2 Phase D), `clang++
        # -print-file-name=libstdc++.so` doesn't resolve to a real path at
        # all (Clang still finds libstdc++'s *headers* fine via the
        # -isystem block above, and even links successfully via its own
        # separate default library search -- just doesn't know its on-disk
        # location for -print-file-name), so asking Clang specifically for
        # this leaves the exact same rpath gap this block exists to close.
        # `gcc` is always the one that actually owns these files here,
        # Clang or not.
        find_program(MEP_GCC_FOR_RPATH gcc)
        foreach(MEP_RUNTIME_LIB libgcc_s.so.1 libc.so.6)
            execute_process(
                COMMAND ${MEP_GCC_FOR_RPATH} -print-file-name=${MEP_RUNTIME_LIB}
                OUTPUT_VARIABLE MEP_RUNTIME_LIB_PATH
                OUTPUT_STRIP_TRAILING_WHITESPACE
            )
            if(MEP_RUNTIME_LIB_PATH AND NOT MEP_RUNTIME_LIB_PATH STREQUAL MEP_RUNTIME_LIB)
                get_filename_component(MEP_RUNTIME_LIB_DIR "${MEP_RUNTIME_LIB_PATH}" DIRECTORY)
                list(APPEND MEP_RPATH_ARGS "-Wl,-rpath,${MEP_RUNTIME_LIB_DIR}")
            endif()
        endforeach()
        list(REMOVE_DUPLICATES MEP_RPATH_ARGS)
        add_link_options(${MEP_RPATH_ARGS})
        message(STATUS "mep: linking with ${MEP_LINKER_FLAG}")
    elseif(NOT MEP_LINKER STREQUAL "auto")
        message(WARNING "mep: MEP_LINKER=${MEP_LINKER} requested but not usable with this compiler/toolchain; falling back to the default linker")
    endif()
endif()

# Strict warnings for mep's OWN targets only (mep_core, mep, mep-collabd,
# the collab/agent-rpc test binaries) -- deliberately NOT
# applied to vendored third-party targets (lua, tree_sitter) since we
# don't own that code and can't fix warnings inside it, nor to the ts_*
# grammar libs, whose parser.c is generated. Applied via
# target_compile_options(... PRIVATE ${MEP_STRICT_FLAGS}) on each of our
# own targets below, not injected globally through CMAKE_C_FLAGS.
set(MEP_STRICT_FLAGS
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wcast-align
    -Wconversion
    -Wsign-conversion
    -Wdouble-promotion
    -Wformat=2
    -Wimplicit-fallthrough
    # C only: every function has a prototype that
    # says what it takes, every external function was declared in a header
    # first, and no variable-length arrays (MSVC has none).
    $<$<COMPILE_LANGUAGE:C>:-Wstrict-prototypes>
    $<$<COMPILE_LANGUAGE:C>:-Wmissing-prototypes>
    $<$<COMPILE_LANGUAGE:C>:-Wvla>
)

if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    list(APPEND MEP_STRICT_FLAGS
        -Wmisleading-indentation
        -Wduplicated-cond
        -Wduplicated-branches
        -Wlogical-op
    )
endif()
# MSVC understands none of the GNU spellings above (cl would report each
# as an unknown option and carry on, so the warnings would silently not
# be enabled at all). /W4 is the closest equivalent of -Wall -Wextra. The
# four suppressions are categories MSVC reports that the GNU set above
# does not, and that fire in the thousands across code written against
# the GNU set rather than pointing at anything specific to fix.
if(MSVC)
    set(MEP_STRICT_FLAGS
        /W4
        # Unreferenced formal parameter -- the (void)x idiom this
        # codebase uses for deliberately-unused parameters does not quiet
        # it, unlike GCC's -Wunused-parameter.
        /wd4100
        # Conditional expression is constant: fires on every
        # `if constexpr`-shaped runtime check and on do/while(0) macros.
        /wd4127
        # 'this' used in a base member initializer list -- the pattern
        # NativeBackendSet and several document classes are built on.
        /wd4355
        # Decorated name length exceeded; purely informational, and
        # unavoidable with this much nested standard-library templating.
        /wd4503
        # Source is UTF-8 and so is the execution charset. Without this
        # MSVC reads the file in the system ANSI code page, which
        # mangles the non-ASCII literals in the icon/emoji font tables
        # and the box-drawing characters the terminal pane emits.
        /utf-8
        # This codebase has translation units well past the default
        # object-section limit (main.cpp, editor.cpp, the font tables).
        /bigobj
    )
endif()

if(WIN32)
    # Project-wide, because these are properties of <windows.h> rather
    # than of any one file that includes it -- and several do, directly or
    # through a system header.
    #
    #   NOMINMAX -- <windows.h> otherwise defines min() and max() as
    #     function-like macros, which turns every `std::max(a, b)` in this
    #     tree into `std::((a)>(b)?(a):(b))`. That is the single biggest
    #     source of nonsense syntax errors in a Windows port, and it
    #     strikes files that never mention Windows at all.
    #   WIN32_LEAN_AND_MEAN -- drops the old winsock.h from <windows.h>.
    #     Without it, any file that includes <windows.h> before
    #     <winsock2.h> gets the Winsock 1.1 declarations first and then a
    #     pile of redefinition errors from Winsock 2.
    #   _CRT_SECURE_NO_WARNINGS -- MSVC deprecates the standard C library
    #     in favour of its own _s variants. The warning fires on correct,
    #     portable code and there is nothing to fix in response to it.
    #   _USE_MATH_DEFINES -- <cmath> only defines M_PI and friends with it.
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
endif()
# Default OFF under MSVC: this tree is developed against GCC/Clang with
# the GNU warning set above, and /W4 flags a large, largely disjoint set
# of its own (signed/unsigned mismatches in code that is clean under
# -Wsign-conversion, unreachable-code findings from a different
# inliner, ...). Erroring on all of those would mean the Windows build
# only ever succeeding after a warning cleanup that has nothing to do
# with the port. Still opt-in-able with -DMEP_WARNINGS_AS_ERRORS=ON.
# Also OFF for Emscripten: the wasm-only branches (stubbed-out native
# features leaving unused parameters/variables, 32-bit size_t narrowing)
# aren't kept warning-clean by the day-to-day native builds, so -Werror
# there only ever means a web build that rots between releases.
if(MSVC OR EMSCRIPTEN OR CMAKE_C_COMPILER_ID STREQUAL "TinyCC")
    option(MEP_WARNINGS_AS_ERRORS "Treat mep's own strict compiler warnings as errors" OFF)
else()
    option(MEP_WARNINGS_AS_ERRORS "Treat mep's own strict compiler warnings as errors" ON)
endif()
if(CMAKE_C_COMPILER_ID STREQUAL "TinyCC")
    # TinyCC diagnoses unreachable fallthrough after noreturn functions.
    set(MEP_STRICT_FLAGS -Wimplicit-function-declaration)
endif()
if(MEP_WARNINGS_AS_ERRORS)
    if(MSVC)
        list(APPEND MEP_STRICT_FLAGS /WX)
    else()
        list(APPEND MEP_STRICT_FLAGS -Werror)
    endif()
endif()

# Optional AddressSanitizer + UndefinedBehaviorSanitizer build: configure
# with -DCMAKE_BUILD_TYPE=Sanitize. Same strict-warnings scoping applies
# (own targets only); sanitizer instrumentation is also own-targets-only
# since re-instrumenting fetched third-party static libs would require
# rebuilding them from source under the sanitizer flags too, which
# FetchContent's prebuilt/cached artifacts here don't do.
set(CMAKE_C_FLAGS_SANITIZE "-g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined" CACHE STRING "" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_SANITIZE "-fsanitize=address,undefined" CACHE STRING "" FORCE)
set(MEP_SANITIZE_FLAGS "")
if(CMAKE_BUILD_TYPE STREQUAL "Sanitize")
    set(MEP_SANITIZE_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1)
endif()

# --- The C base library ------------------------------------------------------
# src/base/: strings, arrays, hash maps,
# sorting, files and paths, threads -- what the C++ standard library was
# to the code being converted to C. Every target defined after this links
# it (link_libraries below), since units convert one at a time and any
# of the dozens of test binaries that compile sources directly may pick
# up a converted one; a static library only contributes what is used.
add_library(mep_base STATIC
    src/base/array.c
    src/base/fs.c
    src/base/map.c
    src/base/mem.c
    src/base/sort.c
    src/base/str.c
    src/base/thread.c
    src/base/umap.c
)
target_include_directories(mep_base PUBLIC src)
target_compile_options(mep_base PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
find_package(Threads REQUIRED)
target_link_libraries(mep_base PUBLIC Threads::Threads)
link_libraries(mep_base)

add_executable(mep-base-test EXCLUDE_FROM_ALL src/base/base_test.c)
target_compile_options(mep-base-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-base-test PRIVATE ${MEP_SANITIZE_FLAGS})

# Lua 5.4.7, vendored under third_party/lua (plans/DEPENDENCY_REMOVAL_PLAN.md:
# nothing is downloaded at configure time). Built as a static library by
# hand -- Lua has no official CMake build -- from every src/*.c; the two
# files with the standalone `lua`/`luac` executables' own main() were
# never copied in.
set(lua_SOURCE_DIR "${CMAKE_SOURCE_DIR}/third_party/lua")
file(GLOB LUA_SOURCES "${lua_SOURCE_DIR}/src/*.c")
add_library(lua STATIC ${LUA_SOURCES})
# SYSTEM (not just PUBLIC): makes every consumer's compiler see this as
# -isystem rather than -I, so mep's own MEP_STRICT_FLAGS/-Werror don't fire
# on Lua's own vendored headers pulled into our .cpp files (e.g.
# lauxlib.h's old-style casts) -- a real, if minor, pre-existing gap found
# under Clang (BUILD_PERFORMANCE_PLAN.md Round 2 Phase D): GCC happened not
# to warn on the exact same code, Clang's -Wold-style-cast did.
target_include_directories(lua SYSTEM PUBLIC "${lua_SOURCE_DIR}/src")

# The tree-sitter runtime, vendored under third_party/tree-sitter (no
# network at configure time; see third_party/README.md), and a small core
# set of grammars compiled into mep: C, C++, Lua (mep's own scripting/
# config language), Python, JavaScript, Markdown (+ its separate
# inline-formatting grammar), Org, R, Nix, justfiles, Common Lisp and mepml. All of
# them are mep's own (grammars/tree-sitter-<name>, mep_grammar below;
# plans/TREESITTER_GRAMMAR_PLAN.md). Deliberately small, not "as many as
# possible": every other language is loaded dynamically at runtime
# instead (see src/treesitter_dynamic.c and
# src/treesitter_queries.c) from a compiled `.so` the user already has -- via
# a Nix devShell (flake.nix demonstrates this:
# `pkgs.tree-sitter.withPlugins`, exported as MEP_TS_PARSER_PATH), the
# tree-sitter CLI's own build cache, an nvim-treesitter install, or mep's
# own ~/.config/mep/parsers/ -- rather than compiled into mep itself. That
# dynamic path is native-only (dlopen has no equivalent for the
# Emscripten/wasm build, which only ever has the core set available).
set(TS_RUNTIME_DIR "${CMAKE_SOURCE_DIR}/third_party/tree-sitter")
add_library(tree_sitter STATIC "${TS_RUNTIME_DIR}/src/lib.c")
target_include_directories(tree_sitter
    PUBLIC "${TS_RUNTIME_DIR}/include"
    PRIVATE "${TS_RUNTIME_DIR}/src"
)

set(TS_GRAMMAR_LIBS "")

# --- Embedded text ----------------------------------------------------------
# Text mep carries inside the binary -- Lua chunks, tree-sitter queries,
# shaders, helper scripts in Python/R/Java/C#, CSS/JS templates -- lives in
# real files and becomes a char array in a generated header at configure
# time. A byte array rather than a raw
# string literal: C has no raw strings, and MSVC caps a string literal at
# 64 KB. Each byte is a character literal ('\x41'), not an integer, since
# `char x[] = {0xe2}` is a narrowing error in C++.
#
# mep_embed_array(<out-var> <input-file> <symbol>) appends the definition
# of <symbol> to <out-var>; NUL-terminated, so it is usable wherever the
# raw string's `const char *` was. Under C++ it is `inline constexpr`, so
# a header included by several translation units still has one
# definition; under C it is `static const`. Re-runs configure when the
# input changes.
function(mep_embed_array out_var input symbol)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
    file(READ "${input}" hex HEX)
    # 16 bytes a line. (CMake's regex has no {n}, hence the spelled-out run.)
    string(REGEX REPLACE "([0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f])" "\\1\n" hex "${hex}")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "'\\\\x\\1'," bytes "${hex}")
    set(text "${${out_var}}#ifdef __cplusplus\ninline constexpr char ${symbol}[] = {\n#else\nstatic const char ${symbol}[] = {\n#endif\n${bytes}'\\0'};\n")
    set(${out_var} "${text}" PARENT_SCOPE)
endfunction()
# Writes <text> to <header> only when it differs, so an unchanged embed
# does not trigger a rebuild of everything that includes it.
function(mep_write_generated header text)
    file(WRITE "${header}.tmp" "${text}")
    file(COPY_FILE "${header}.tmp" "${header}" ONLY_IF_DIFFERENT)
    file(REMOVE "${header}.tmp")
endfunction()
# Every file under src/embed/ gets generated/embed/<same path>.h defining
# kEmbed_<path with every non-alphanumeric as _>; e.g.
# src/embed/lua/symbol_picker.lua -> #include "embed/lua/symbol_picker.lua.h"
# -> kEmbed_lua_symbol_picker_lua. Adding a file needs no edit here.
file(GLOB_RECURSE MEP_EMBED_FILES CONFIGURE_DEPENDS RELATIVE "${CMAKE_SOURCE_DIR}/src/embed"
     "${CMAKE_SOURCE_DIR}/src/embed/*")
list(REMOVE_ITEM MEP_EMBED_FILES README.md)
foreach(rel ${MEP_EMBED_FILES})
    string(MAKE_C_IDENTIFIER "${rel}" ident)
    set(guard "MEP_EMBED_${ident}_H")
    string(TOUPPER "${guard}" guard)
    set(text "// Generated by CMakeLists.txt from src/embed/${rel} -- do not edit.\n#ifndef ${guard}\n#define ${guard}\n")
    mep_embed_array(text "${CMAKE_SOURCE_DIR}/src/embed/${rel}" "kEmbed_${ident}")
    string(APPEND text "#endif\n")
    mep_write_generated("${CMAKE_BINARY_DIR}/generated/embed/${rel}.h" "${text}")
endforeach()
# The embedded fonts: assets/fonts/*.ttf (provenance and how to regenerate
# each in assets/fonts/README.md) become generated/<header> defining, per
# font, `static const unsigned char <symbol>[]` and `<symbol>Len`, for the
# src/embedded_fonts_*.c that include them.
#   mep_embed_fonts(<header> <font file> <symbol> [<font file> <symbol>]...)
function(mep_embed_fonts header)
    string(MAKE_C_IDENTIFIER "MEP_${header}" guard)
    string(TOUPPER "${guard}" guard)
    set(text "// Generated by CMakeLists.txt from assets/fonts -- do not edit.\n#ifndef ${guard}\n#define ${guard}\n")
    set(args ${ARGN})
    while(args)
        list(POP_FRONT args font symbol)
        set(input "${CMAKE_SOURCE_DIR}/assets/fonts/${font}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
        file(SIZE "${input}" size)
        file(READ "${input}" hex HEX)
        # 12 bytes a line. (CMake's regex has no {n}, hence the spelled-out run.)
        string(REGEX REPLACE "([0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f])" "\\1\n" hex "${hex}")
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
        string(APPEND text "\n// assets/fonts/${font}\nstatic const unsigned char ${symbol}[] = {\n${bytes}};\nstatic const unsigned int ${symbol}Len = ${size};\n")
    endwhile()
    string(APPEND text "\n#endif\n")
    mep_write_generated("${CMAKE_BINARY_DIR}/generated/${header}" "${text}")
endfunction()
mep_embed_fonts(font_data.h JetBrainsMono-Regular.ttf kJetBrainsMonoRegularTtf)
mep_embed_fonts(emoji_font_data.h NotoEmoji-Regular-subset.ttf kEmojiFontTtf)
mep_embed_fonts(icon_font_data.h SymbolsNerdFontMono-subset.ttf kIconFontTtf)
mep_embed_fonts(symbol_font_data.h NotoSansSymbols2-subset.ttf kSymbolFontTtf)
foreach(family Sans Serif Mono)
    string(TOLOWER "_${family}" suffix)
    if(family STREQUAL "Sans")
        set(suffix "")
    endif()
    mep_embed_fonts(office_font_data${suffix}.h
        Liberation${family}-Regular.ttf kLiberation${family}RegularTtf
        Liberation${family}-Bold.ttf kLiberation${family}BoldTtf
        Liberation${family}-Italic.ttf kLiberation${family}ItalicTtf
        Liberation${family}-BoldItalic.ttf kLiberation${family}BoldItalicTtf)
endforeach()
# Project-wide, not per target: the files that include these headers are
# compiled into mep_core, the LSP servers and dozens of test
# binaries, each of which would otherwise need it added by hand.
include_directories("${CMAKE_BINARY_DIR}/generated")

# Vendored single-header audio decoders (dr_mp3, dr_flac, stb_vorbis) for the
# music-player pane, in their own library compiled WITHOUT mep's strict
# -Wall/-Werror flags -- those public-domain decoders aren't warning-clean, the
# same reason lua/tree_sitter are kept out of the strict build above. The clean
# audio_decoders.h wrapper is all mep_core (via music_decode.c) sees.
add_library(mep_audiodec STATIC src/audio_decoders.c)
target_include_directories(mep_audiodec PUBLIC src)

# --- Converted units -----------------------------------------------------------
# Every unit turned into C, compiled as C, in one
# static library every later target links -- so a unit's .c file leaves
# the per-target source lists it was in (mep_core, the LSP servers, the
# test binaries that compile sources directly) and lives here instead, and
# its C++ callers keep reaching it through the C++ shim at the bottom of
# its header. A static library contributes only the objects a link uses.
# Keep the existing Lua literals intact. They fit the supported compilers'
# concatenated-literal limits, but can exceed the C17 guaranteed minimum.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(src/builtin_lua.c PROPERTIES COMPILE_OPTIONS -Wno-overlength-strings)
    # The agent socket's methods call editor functions still in C++
    # (editor_bridge.h); one that throws unwinds through these frames to
    # the dispatcher's catch in agent_rpc.h's C++ shim, which answers with
    # a JSON-RPC error as the C++ dispatcher did.
    set_source_files_properties(src/agent_rpc_methods.c src/agent_rpc_dump.c src/agent_rpc_cad.c
        src/agent_rpc_model.c src/agent_rpc_image.c src/agent_rpc_util.c PROPERTIES COMPILE_OPTIONS -fexceptions)
endif()
# The largest generated vocabulary tables are committed packed, as
# src/<name>.tar.zst (scripts/pack_parser.py src/<name>.c), and unpacked
# here at configure time into the build tree; MEP_SRC_<name> names the C
# file to compile. A freshly regenerated src/<name>.c takes precedence,
# so a generator's output builds before it is packed. Reconfigures when an
# archive changes.
set(MEP_PACKED_DIR "${CMAKE_BINARY_DIR}/generated/packed")
function(mep_packed_sources)
    foreach(name IN LISTS ARGN)
        set(archive "${CMAKE_SOURCE_DIR}/src/${name}.tar.zst")
        if(EXISTS "${archive}")
            # Also when src/<name>.c wins: packing it rewrites the archive.
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${archive}")
        endif()
        # Reconfigure when a generator writes src/<name>.c, or it is removed.
        file(GLOB unpacked CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/${name}.c")
        if(EXISTS "${CMAKE_SOURCE_DIR}/src/${name}.c" OR NOT EXISTS "${archive}")
            set(path "src/${name}.c")
        else()
            set(path "${MEP_PACKED_DIR}/${name}.c")
            if("${archive}" IS_NEWER_THAN "${path}")
                file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${MEP_PACKED_DIR}"
                     PATTERNS "${name}.c" TOUCH)
            endif()
            # Its own header is beside the archive, in src/.
            set_source_files_properties("${path}" PROPERTIES
                INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/src")
        endif()
        set(MEP_SRC_${name} "${path}" PARENT_SCOPE)
    endforeach()
endfunction()
mep_packed_sources(
    csharp_lsp_bcl go_lsp_vocab_data rust_lsp_vocab_data zig_lsp_vocab_data
    crystal_lsp_stdlib gap_lsp_vocab julia_lsp_vocab js_lsp_vocab
    c_lsp_std_names scheme_lsp_names haskell_lsp_stdlib clojure_lsp_core_names
    lua_lsp_vocab maxima_lsp_builtin_names tcl_lsp_vocab d_lsp_vocab_data)

# Large, rarely edited tables. In a TinyCC development build, keep these
# in a separate archive so editing a small C function does not rewrite
# tens of megabytes of unrelated data. Other builds keep a single archive.
set(MEP_C_TABLES
    src/embedded_fonts_sans.c
    src/embedded_fonts_mono.c
    src/embedded_fonts_serif.c
    src/embedded_fonts_icons.c
    src/embedded_fonts_text.c
    ${MEP_SRC_rust_lsp_vocab_data}
    ${MEP_SRC_go_lsp_vocab_data}
    ${MEP_SRC_gap_lsp_vocab}
    ${MEP_SRC_js_lsp_vocab}
    ${MEP_SRC_zig_lsp_vocab_data}
    ${MEP_SRC_c_lsp_std_names}
    ${MEP_SRC_scheme_lsp_names}
    src/python_lsp_vocab.c
    ${MEP_SRC_maxima_lsp_builtin_names}
    ${MEP_SRC_clojure_lsp_core_names}
    ${MEP_SRC_haskell_lsp_stdlib}
    ${MEP_SRC_lua_lsp_vocab}
)
if(CMAKE_C_COMPILER_ID STREQUAL "TinyCC")
    add_library(mep_c_tables STATIC ${MEP_C_TABLES})
    target_include_directories(mep_c_tables PRIVATE src third_party/tree-sitter/include)
    target_compile_options(mep_c_tables PRIVATE ${MEP_STRICT_FLAGS})
    set(MEP_C_TABLES "")
endif()
add_library(mep_c STATIC
    ${MEP_C_TABLES}
    src/ui_cad.c
    src/ui_click.c
    src/ui_geometry.c
    src/ui_globals.c
    src/ui_imgedit.c
    src/ui_math.c
    src/ui_media.c
    src/ui_model3d.c
    src/ui_office.c
    src/ui_orgview.c
    src/ui_overlays.c
    src/ui_parse.c
    src/ui_pdf.c
    src/ui_pres.c
    src/ui_sheet.c
    src/ui_terminal.c
    src/ui_text.c
    src/ui_textures.c
    src/editor_state.c
    src/editor_layout_state.c
    src/editor_buffer_core.c
    src/editor_decoration.c
    src/editor_notify.c
    src/editor_theme.c
    src/editor_term.c
    src/editor_image.c
    src/editor_imgedit.c
    src/editor_music.c
    src/editor_video.c
    src/editor_inline_video.c
    src/editor_youtube.c
    src/editor_youtube_playback.c
    src/editor_youtube_state.c
    src/editor_sheet.c
    src/editor_pres.c
    src/editor_office.c
    src/editor_pdf.c
    src/model3d_doc.c
    src/model3d_blend_import.c
    src/editor_model3d.c
    src/editor_cad.c
    src/agent_transport.c
    src/agent_rpc_methods.c
    src/agent_rpc_dump.c
    src/agent_rpc_cad.c
    src/agent_rpc_model.c
    src/agent_rpc_image.c
    src/agent_rpc_events.c
    src/agent_rpc_util.c
    src/editor_mepml.c
    src/editor_mepml_cards.c
    src/editor_mepml_folds.c
    src/editor_mepml_scan.c
    src/editor_mepml_include.c
    src/editor_mepml_settings.c
    src/editor_mepml_runs.c
    src/editor_mepml_guis.c
    src/editor_mepml_present.c
    src/editor_mepml_a11y.c
    src/editor_org_cards.c
    src/editor_org.c
    src/editor_org_render.c
    src/editor_orgview.c
    src/editor_notebook.c
    src/editor_exec.c
    src/editor_mail.c
    src/editor_collab.c
    src/editor_activity.c
    src/editor_git.c
    src/editor_fold.c
    src/editor_syntax.c
    src/editor_motion.c
    src/editor_normal.c
    src/editor_view.c
    src/editor_rows.c
    src/editor_insert.c
    src/editor_visual.c
    src/editor_cmdline.c
    src/editor_picker.c
    src/editor_register.c
    src/editor_file_preview.c
    src/editor_sidebar.c
    src/editor_complete.c
    src/editor_overlay.c
    src/editor_workspace.c
    src/editor_sheet_input.c
    src/bench_util.c
    src/csharp_parse_driver.c
    src/csharp_member_grammar.c
    src/csharp_variable_grammar.c
    src/csharp_statement_grammar.c
    src/csharp_expression_grammar.c
    src/csharp_pattern_grammar.c
    src/csharp_interpolation_grammar.c
    src/csharp_format_text.c
    src/csharp_format_driver.c
    src/csharp_format_rule_facts.c
    src/csharp_format_trivia_analysis.c
    src/csharp_format_runtime.c
    src/csharp_format_intervals.c
    src/csharp_format_indentation.c
    src/csharp_format_context.c
    src/csharp_format_index.c
    src/csharp_parser_directives.c
    src/csharp_source_index.c
    src/csharp_lsp_flow.c
    src/csharp_lsp_folds.c
    src/csharp_lsp_edits.c
    src/csharp_lsp_symbols.c
    src/csharp_lsp_doc_text.c
    src/csharp_lsp_document.c
    src/csharp_lsp_project.c
    src/csharp_lsp_scope.c
    src/csharp_lsp_signatures.c
    src/csharp_lsp_completion.c
    src/csharp_lsp_type_name.c
    src/csharp_lsp_source_tables.c
    src/csharp_lsp_inference.c
    src/csharp_lsp_bcl_index.c
    src/csharp_tree_diagnostics.c
    src/csharp_tree_positions.c
    src/csharp_syntax_tables.c
    src/csharp_syntax_text.c
    src/csharp_syntax_arena.c
    src/csharp_green_walk.c
    src/csharp_syntax_constructors.c
    src/csharp_syntax_metadata.c
    src/csharp_syntax_kind_facts.c
    src/csharp_syntax_unicode.c
    src/octave_ast.c
    src/octave_expr.c
    src/octave_format_analyze.c
    src/octave_format.c
    src/octave_format_lex.c
    src/octave_format_layout.c
    src/octave_lex_patterns.c
    src/octave_lexer.c
    src/octave_lsp_class.c
    src/octave_lsp_diagnostics.c
    src/octave_lsp_docs.c
    src/octave_lsp_document.c
    src/octave_lsp_format.c
    src/octave_lsp_help.c
    src/octave_lsp_navigation.c
    src/octave_lsp_outline.c
    src/octave_lsp_queries.c
    src/octave_lsp_paths.c
    src/octave_lsp_ranges.c
    src/octave_lsp_scope.c
    src/octave_lsp_signature.c
    src/octave_lsp_syntax.c
    src/octave_lsp_types.c
    src/octave_lsp_vocab.c
    src/octave_parser.c
    src/octave_scope.c
    src/pascal_format.c
    src/perl_format.c
    src/perl_lsp_syntax.c
    src/perl_lsp_pod.c
    src/perl_lsp_declaration.c
    src/perl_lsp_workspace.c
    src/perl_lsp_type.c
    src/perl_lsp_target.c
    src/perl_lsp_docs.c
    src/perl_lsp_completion.c
    src/perl_lsp_help.c
    src/perl_lsp_query.c
    src/perl_lsp_check.c
    src/perl_lsp_cli.c
    src/php_lex.c
    src/php_format_spacing.c
    src/php_format.c
    src/php_lsp_syntax.c
    src/php_lsp_workspace.c
    src/php_lsp_doc.c
    src/php_lsp_scan.c
    src/php_lsp_decl.c
    src/php_lsp_type.c
    src/php_lsp_document.c
    src/php_lsp_navigation.c
    src/lsp_workspace_files.c
    src/pascal_lexer.c
    src/pascal_lsp_doc.c
    src/pascal_lsp_document.c
    src/pascal_lsp_query.c
    src/pascal_lsp_decl.c
    src/pascal_lsp_extract.c
    src/pascal_lsp_resolve.c
    src/pascal_lsp_run.c
    src/pascal_lsp_syntax.c
    src/pascal_lsp_workspace.c
    src/apl_lex.c
    src/apl_format.c
    src/apl_control.c
    src/apl_lsp_vocab.c
    src/apl_lsp_index.c
    src/apl_lsp_diagnostics.c
    src/apl_lsp_docs.c
    src/apl_lsp_header.c
    src/apl_lsp_brackets.c
    src/apl_lsp_bindings.c
    src/apl_lsp_walk.c
    src/apl_lsp_analysis.c
    src/apl_lsp_hover.c
    src/apl_lsp_queries.c
    src/apl_lsp_edits.c
    src/apl_lsp_references.c
    src/apl_lsp_resolve.c
    src/apl_lsp_signature.c
    src/apl_lsp_completion.c
    src/apl_lsp_control.c
    src/cobol_syntax.c
    src/cobol_format_scan.c
    src/cobol_format_lines.c
    src/cobol_format_render.c
    src/cobol_format_layout.c
    src/cobol_format.c
    src/cobol_lsp_lex.c
    src/cobol_lsp_doc.c
    src/cobol_lsp_unit.c
    src/cobol_lsp_copy.c
    src/cobol_lsp_document.c
    src/cobol_lsp_nav.c
    src/cobol_lsp_report.c
    src/cobol_lsp_signature.c
    src/cobol_lsp_hover.c
    src/cobol_lsp_complete.c
    src/cpp_format_lex.c
    src/cpp_format_space.c
    src/cpp_format_annotate.c
    src/cpp_format_lines.c
    src/cpp_format_comments.c
    src/cpp_format_render.c
    src/cpp_format_emit.c
    src/cpp_format.c
    src/cpp_ast_lex.c
    src/cpp_ast_text.c
    src/cpp_frontend.c
    src/cpp_lsp_compile_db.c
    src/cpp_lsp_dispatch.c
    src/cpp_lsp_documents.c
    src/lsp_documents.c
    src/cpp_lsp_responses.c
    src/cpp_lsp_lookup.c
    src/cpp_lsp_navigation.c
    src/cpp_lsp_hover.c
    src/cpp_lsp_signature.c
    src/cpp_lsp_completion.c
    src/cpp_lsp_header.c
    src/cpp_lsp_vocab.c
    src/cpp_lsp_text.c
    src/cpp_lsp_fold.c
    src/cpp_lsp_file_diagnostics.c
    src/cpp_lsp_symbols.c
    src/cpp_parse_scan.c
    src/cpp_parse_expr.c
    src/cpp_parse_decl.c
    src/cpp_parse_stmt.c
    src/cpp_parse_tree.c
    src/cpp_pp_condition.c
    src/cpp_pp_directive.c
    src/cpp_pp_driver.c
    src/cpp_pp_include.c
    src/cpp_pp_expand.c
    src/cpp_pp_macros.c
    src/apl_lsp_symbols.c
    src/maxima_lex.c
    src/maxima_operators.c
    src/maxima_parser.c
    src/maxima_format.c
    src/maxima_format_source.c
    src/maxima_format_comments.c
    src/builtin_lua.c
    src/lisp_lsp_cl_names.c
    src/lisp_lsp_cl_lookup.c
    src/lisp_lsp_lambda.c
    src/lisp_lsp_features.c
    src/lisp_lsp_document.c
    src/lisp_lsp_package.c
    src/lisp_lsp_scope.c
    src/lisp_lsp_call.c
    src/lisp_lsp_definition_index.c
    src/lisp_lsp_local.c
    src/lisp_lsp_expression.c
    src/lisp_lsp_form.c
    src/lisp_lsp_binding.c
    src/lisp_lsp_diagnostics.c
    src/lisp_lsp_rename.c
    src/lisp_lsp_signature.c
    src/lisp_lsp_definition.c
    src/lisp_lsp_completion.c
    src/lisp_lsp_vocab.c
    src/lisp_lsp_library_doc.c
    src/lisp_lsp_library_asd.c
    src/lisp_lsp_library_source.c
    src/lisp_lsp_library_scan.c
    src/lisp_lsp_library_discover.c
    src/lisp_lsp_library_cache.c
    src/lisp_lsp_library_view.c
    src/lisp_lsp_library_query.c
    src/lisp_lsp_library_hover.c
    src/lisp_lsp_hover.c
    src/lisp_lsp_library_select.c
    src/lisp_lsp_library_path.c
    src/lisp_lsp_library.c
    src/lisp_format_lex.c
    src/lisp_format_methods.c
    src/lisp_format_scan.c
    src/lisp_format.c
    src/lisp_indent.c
    src/lisp_reader_tokens.c
    src/lisp_reader_scan.c
    src/lisp_reader_atoms.c
    src/lisp_reader_tree.c
    src/lisp_reader.c
    src/haskell_haddock.c
    src/haskell_lsp.c
    src/haskell_lsp_complete.c
    src/haskell_lsp_docs.c
    src/haskell_lsp_extract.c
    src/haskell_lsp_layout.c
    src/haskell_lsp_lookup.c
    src/haskell_lsp_outline.c
    src/haskell_lsp_signature.c
    src/haskell_lsp_lex.c
    src/haskell_lsp_syntax.c
    src/haskell_lsp_workspace.c
    src/haskell_format.c
    src/haskell_format_print.c
    src/haskell_format_expr.c
    src/haskell_format_decl.c
    src/haskell_format_fixity.c
    src/maxima_lsp_vocab.c
    src/maxima_lsp_position.c
    src/maxima_lsp_folds.c
    src/maxima_lsp_index.c
    src/maxima_lsp_walker.c
    src/maxima_lsp_diagnostics.c
    src/maxima_lsp_navigation.c
    src/maxima_lsp_signature.c
    src/maxima_lsp_presentation.c
    src/nim_format.c
    src/nim_ident.c
    src/nim_number.c
    src/nim_literal.c
    src/nim_lex.c
    src/nim_lsp.c
    src/nix_parse_tables.c
    src/nix_parse_driver.c
    src/nix_parse_lexer.c
    src/nix_parse_ast.c
    src/nix_parse_semantic.c
    src/nix_parse.c
    src/nix_lsp_resolve.c
    src/nix_lsp_navigation.c
    src/nix_lsp_text.c
    src/nix_lsp_outline.c
    src/nix_lsp_diagnostics.c
    src/nix_lsp_signature.c
    src/nix_lsp_inspect.c
    src/nix_lsp_document.c
    src/nix_lsp_docs.c
    src/nix_lsp_format.c
    src/nix_format_layout.c
    src/nix_format_trivia.c
    src/nix_format_token.c
    src/nix_format_string.c
    src/nix_format_expr.c
    src/nix_format_syntax.c
    src/nix_format_verify.c
    src/nix_format_parse.c
    src/nix_format_pretty.c
    src/nix_format.c
    src/nix_lsp_builtins.c
    src/objc_lsp_lex.c
    src/objc_lsp_doc.c
    src/objc_lsp_stream.c
    src/objc_lsp_expr.c
    src/objc_lsp_type.c
    src/objc_lsp_signature.c
    src/objc_lsp_completion.c
    src/objc_lsp_navigation.c
    src/objc_lsp_presentation.c
    src/objc_lsp_format_edits.c
    src/objc_lsp_clang_diagnostics.c
    src/objc_lsp_tools.c
    src/objc_lsp_index.c
    src/objc_lsp_workspace.c
    src/objc_lsp_decl.c
    src/objc_lsp_extract.c
    src/python_doc_format.c
    src/python_format_text.c
    src/python_format_lexer.c
    src/python_format_layout.c
    src/python_format_verify.c
    src/python_format_emit.c
    src/python_format.c
    src/python_lexer.c
    src/python_literals.c
    src/python_nodes.c
    src/python_node_queries.c
    src/python_ast.c
    src/ruby_lsp_vocab.c
    src/ruby_lsp_yard.c
    src/ruby_lsp_source.c
    src/ruby_lsp_paths.c
    src/ruby_lsp_extract.c
    src/ruby_lsp_world.c
    src/ruby_lsp_cache.c
    src/ruby_lsp_layout.c
    src/ruby_lsp_diagnostic.c
    src/ruby_lsp_locals.c
    src/ruby_lsp_outline.c
    src/ruby_lsp_cursor.c
    src/ruby_lsp_completion.c
    src/ruby_lsp_infer.c
    src/ruby_lsp_target.c
    src/ruby_lsp_navigation.c
    src/ruby_lsp_markdown.c
    src/ruby_lsp_doc.c
    src/ruby_lsp_signature.c
    src/ruby_lsp_suggest.c
    src/ruby_lsp_document.c
    src/rust_lsp_vocab_lookup.c
    src/rust_lsp_vocab_query.c
    src/ruby_format.c
    src/ruby_format_tokens.c
    src/r_lsp_vocab.c
    src/r_lsp_lex.c
    src/r_format_text.c
    src/r_format_lex.c
    src/r_format_output.c
    src/r_format.c
    src/r_format_ast.c
    src/r_format_parse_state.c
    src/r_lsp_parse_rules.c
    src/r_lsp_parse.c
    src/r_lsp_outline.c
    src/r_lsp_cursor.c
    src/r_lsp_diagnostics.c
    src/r_lsp_scope.c
    src/r_lsp_navigation.c
    src/r_lsp_flow.c
    src/r_lsp_analyze.c
    src/r_lsp.c
    src/r_lsp_signature.c
    src/r_lsp_hover.c
    src/r_lsp_completion.c
    src/r_lsp_base_names.c
    src/python_lsp_folds.c
    src/python_lsp_flow.c
    src/python_lsp_import.c
    src/python_lsp_call.c
    src/python_lsp_signature.c
    src/python_lsp_text.c
    src/python_lsp_source.c
    src/python_lsp_symbols.c
    src/python_lsp_diagnostics.c
    src/python_lsp_scope.c
    src/python_lsp_classes.c
    src/python_lsp_collect.c
    src/python_lsp.c
    src/python_lsp_analysis.c
    src/python_lsp_semantic.c
    src/python_lsp_refs.c
    src/python_lsp_types.c
    src/python_lsp_definition.c
    src/python_lsp_hover.c
    src/python_lsp_completion.c
    src/python_lsp_bindings.c
    src/prolog_lsp_builtins.c
    src/prolog_lsp_builtin_index.c
    src/prolog_lsp_index.c
    src/prolog_lsp_text.c
    src/prolog_lsp_workspace.c
    src/uint128.c
    src/c_lsp_vocab.c
    src/bash_lsp_vocab.c
    src/bash_lsp_index_scan.c
    src/bash_lsp_records.c
    src/fish_format.c
    src/fish_format_indent.c
    src/fish_format_words.c
    src/fish_lsp_bindings.c
    src/fish_lsp_completion.c
    src/fish_lsp_declaration.c
    src/fish_lsp_document.c
    src/fish_lsp_format.c
    src/fish_lsp_help.c
    src/fish_lsp_index.c
    src/fish_lsp_lint.c
    src/fish_lsp_navigation.c
    src/fish_lsp_outline.c
    src/fish_lsp_source.c
    src/fish_lsp_statement.c
    src/fish_lsp_vocab.c
    src/fish_parse_check.c
    src/fish_parse_diagnostics.c
    src/fish_parse_grammar.c
    src/fish_parse_lex.c
    src/fish_parse_token.c
    src/fish_parse_tree.c
    src/fish_parse_validation.c
    src/fish_tokenizer.c
    src/fish_unescape.c
    src/zig_check.c
    src/zig_check_literals.c
    src/zig_check_namespace.c
    src/zig_check_result.c
    src/zig_check_rules.c
    src/zig_check_scope.c
    src/zig_lsp_protocol.c
    src/zig_lsp_text.c
    src/zig_format_driver.c
    src/zig_format_indent.c
    src/zig_format_text.c
    src/zig_ast_core.c
    src/zig_ast_bounds.c
    src/zig_ast_diagnostics.c
    src/zig_ast_metadata.c
    src/zig_ast_records.c
    src/zig_parse_token.c
    src/zig_parse_state.c
    src/zig_parse_common.c
    src/zig_parse_expr.c
    src/zig_tokenizer.c
    src/go_lsp_vocab.c
    src/go_tabwriter.c
    src/go_token.c
    src/go_ast_walk.c
    src/go_ast_bounds.c
    src/go_ast_storage.c
    src/go_ast_nodes.c
    src/go_parse_state.c
    src/go_parse_expr.c
    src/go_parse_type.c
    src/go_parse_fields.c
    src/go_parse_params.c
    src/go_parse_stmt.c
    src/go_parse.c
    src/go_parse_cursor.c
    src/go_parse_tokens.c
    src/go_ast_list.c
    src/go_scan.c
    src/go_lines.c
    src/go_comment_text.c
    src/go_printer_build.c
    src/go_doc_comment.c
    src/go_print_text.c
    src/go_print_buffer.c
    src/go_print_comments.c
    src/go_print_layout.c
    src/go_print_emit.c
    src/go_print_expr.c
    src/go_printer.c
    src/go_printer_nodes.c
    src/go_format.c
    src/go_lsp_format.c
    src/go_lsp_analysis.c
    src/go_lsp_bind.c
    src/go_lsp_diagnostic.c
    src/go_lsp_features.c
    src/go_lsp_flow.c
    src/go_lsp_navigation.c
    src/go_lsp_scope.c
    src/go_lsp_source.c
    src/go_lsp_types.c
    src/go_pkg_doc.c
    src/go_pkg_index.c
    src/go_pkg_member.c
    src/go_pkg_resolve.c
    src/go_module.c
    src/java_format.c
    src/java_gjf_comments.c
    src/java_gjf_input.c
    src/java_gjf_layout.c
    src/java_gjf_ops.c
    src/java_gjf_output.c
    src/java_gjf_javadoc.c
    src/java_gjf_javadoc_lex.c
    src/java_javadoc_index.c
    src/java_javadoc_render.c
    src/java_lsp.c
    src/java_lsp_javadoc.c
    src/kotlin_format.c
    src/kotlin_types.c
    src/kotlin_psi.c
    src/kotlin_lsp.c
    src/kotlin_lex.c
    src/swift_format.c
    src/go_sort_imports.c
    src/bash_parse_arith.c
    src/bash_format_text.c
    src/bash_format_layout.c
    src/bash_parse_grammar.c
    src/bash_parse_lex.c
    src/bash_parse_quote.c
    src/bash_parse_recovery.c
    src/bash_parse_source.c
    src/c_lsp_folds.c
    src/c_lsp_header_completion.c
    src/c_lsp_include.c
    src/c_lsp_macros.c
    src/c_lsp_types.c
    src/c_lsp_scope.c
    src/c_lsp_order.c
    src/c_lsp_binding.c
    src/c_lsp_cursor.c
    src/c_lsp_references.c
    src/c_lsp_query.c
    src/c_lsp_completion.c
    src/c_lsp_diagnostics.c
    src/c_lsp_analyze.c
    src/c_lsp_flow_diagnostics.c
    src/c_lsp_signature.c
    src/c_lsp_symbols.c
    src/c_ast_number.c
    src/c_ast_source.c
    src/c_ast_lex.c
    src/c_ast_directive.c
    src/c_ast_condition.c
    src/c_ast_preprocessor.c
    src/c_ast_expression.c
    src/c_ast_fields.c
    src/c_ast_node.c
    src/c_ast_frontend.c
    src/c_ast_cursor.c
    src/c_ast_diagnostics.c
    src/c_ast_typedefs.c
    src/c_ast_parse_expression.c
    src/c_ast_parse_statement.c
    src/c_ast_parse_tag.c
    src/c_ast_parse_declarator.c
    src/c_ast_parse_declaration.c
    src/c_ast_parse_unit.c
    src/c_format_raw_lexer.c
    src/c_format_lex_support.c
    src/c_format_lex.c
    src/c_format_token_pool.c
    src/c_format_token_fields.c
    src/c_format_annotated_line.c
    src/c_format_layout_run.c
    src/c_format_style.c
    src/c_format_whitespace_runtime.c
    src/c_format_verify.c
    src/c_format_replacements.c
    src/c_format_whitespace.c
    src/c_format_branches.c
    src/c_format_cursor.c
    src/c_format_unwrapped.c
    src/c_format_delimiters.c
    src/c_format_statements.c
    src/c_format_blocks.c
    src/c_format_elements.c
    src/c_format_directives.c
    src/c_format_parser.c
    src/c_format_parser_setup.c
    src/c_format_token_traits.c
    src/c_format_expression.c
    src/c_format_break_rules.c
    src/c_format_spacing.c
    src/c_format_costs.c
    src/c_format_metrics.c
    src/c_format_decl_annotation.c
    src/c_format_annotation_pass.c
    src/c_format_annotation_setup.c
    src/c_format_annotation_parser.c
    src/c_format_directive_annotation.c
    src/c_format_annotating_token.c
    src/c_format_scope_annotation.c
    src/c_format_consume_annotation.c
    src/c_format_line_search.c
    src/c_format_line_layout.c
    src/c_format_line_runtime.c
    src/c_format_line_join.c
    src/c_format_break_text.c
    src/c_format_block_comment.c
    src/c_format_line_comment.c
    src/c_format_token_wrap.c
    src/c_format_overflow.c
    src/c_format_indent_break.c
    src/c_format_indent_scope.c
    src/c_format_indent_state.c
    src/c_format_continuation.c
    src/c_format_indent_place.c
    src/c_format_indent_list.c
    src/c_format.c
    src/c_ast_parse_specifiers.c
    src/c_ast_recovery.c
    src/cpp_lsp_std_names.c
    # Stage 3: codecs and containers
    src/aac_decoder.c
    src/h264_decoder.c
    src/h264_slice.c
    src/h264_mb.c
    src/h264_cabac.c
    src/h264_cabac_mb.c
    src/h264_deblock.c
    src/h264_tables.c
    src/deflate.c
    src/png_codec.c
    src/bmp_codec.c
    src/ccitt_codec.c
    src/gif_codec.c
    src/jpeg_codec.c
    src/mov_container.c
    # Music-player pane: the WAV path (wav_doc.c) + dispatch to the vendored
    # mp3/flac/ogg decoders in mep_audiodec (linked to mep_c just below).
    src/music_decode.c
    src/image_codec.c
    src/image_doc.c
    src/image_procgen.c
    src/wav_doc.c
    src/zip_archive.c
    src/zstd_decode.c
    src/xml_doc.c
    # Stage 4: process, network, VCS
    src/job.c
    src/vterm.c
    src/tcp_client.c
    src/http_server.c
    src/http_client.c
    src/collab_crdt.c
    src/youtube_player.c
    src/test_runner.c
    src/project_search.c
    # The email client's pure half and its vault crypto (the network half is
    # mep_mail, below mep_core).
    src/mail.c
    src/mail_crypto.c
    # The in-house git (DEPENDENCY_REMOVAL_PLAN.md Phase 4) and its job glue.
    src/git/sha1.c
    src/git/util.c
    src/git/object.c
    src/git/config.c
    src/git/odb.c
    src/git/repo.c
    src/git/index.c
    src/git/status.c
    src/git/diff.c
    src/git/log.c
    src/git/ops.c
    src/git/cli.c
    src/git/proc.c
    src/git/git_job.c
    src/workspace_git.c
    src/mp4_demux.c
    src/mp4_player.c
    # Stage 6: numerics and the CAD kernel
    src/num_sparse.c
    src/cad_dual.c
    src/cad_fem_methods.c
    src/cad_math.c
    src/cad_predicates.c
    src/cad_nurbs.c
    src/cad_curve.c
    src/fem_model.c
    src/fem_elem.c
    src/fem_solve.c
    src/fem_viz.c
    src/cad_step_parse.c
    src/cad_tessellate.c
    src/cad_sketch.c
    src/cad_step_write.c
    src/fem_mesh_size.c
    src/fem_mesh_surface.c
    src/fem_mesh_volume.c
    src/fem_mesh_curved.c
    src/fem_mesh_sweep.c
    src/fem_study.c
    src/fem_assemble.c
    src/fem_contact.c
    src/fem_map.c
    src/fem_plastic.c
    src/cad_validate.c
    src/fem_thermal.c
    src/fem_probe.c
    src/cad_boolean.c
    src/cad_constraint.c
    src/fem_static.c
    src/fem_result.c
    src/fem_modal.c
    src/fem_nonlinear.c
    src/fem_adapt.c
    src/cad_drawing.c
    src/fem_render.c
    src/fem_movie.c
    src/fem_animate.c
    src/cad_exchange_mesh.c
    src/cad_exchange_dxf.c
    src/cad_exchange_iges.c
    src/cad_modify.c
    src/cad_step_read.c
    src/cad_feature.c
    src/cad_pattern.c
    src/cad_assembly.c
    src/cad_doc.c
    # Part K's agent surface over the mesher, the solvers and
    # post-processing. Linked into mep itself rather than only the mep-fem
    # subprocess because `cad.*` and `fem.*` are answered on the editor's
    # own agent socket -- a document an agent builds has to be one the
    # human in the same editor can see.
    src/cad_fem_api.c
    # Stage 8: document formats
    src/sheet_doc.c
    src/sheet_view.c
    src/sheet_ods.c
    src/sheet_xlsx.c
    src/math_speech.c
    src/math_tex.c
    src/math_markup.c
    src/formula.c
    src/office_math.c
    src/office_doc.c
    src/office_odt.c
    src/office_rtf.c
    src/pres_doc.c
    src/pres_pptx.c
    src/pres_odp.c
    # The in-house .blend reader (model3d_blend_import.c's default importer).
    src/blend_file.c
    src/blend_scene.c
    src/notebook_doc.c
    src/a11y_file.c
    src/a11y_html.c
    src/a11y_doc.c
    src/mepml_a11y.c
    src/mepml_convert_format.c
    src/mepml_convert_notice.c
    src/mepml_import_office.c
    src/mepml_import_rtf.c
    src/mepml_import_text.c
    src/mepml_import_common.c
    src/mepml_import_html.c
    src/mepml_import_md.c
    src/mepml_import_org.c
    src/mepml_import_office_xml.c
    src/mepml_import.c
    src/doc_export.c
    src/mepml_export_text.c
    src/mepml_export_rtf.c
    src/mepml_export_docx.c
    src/mepml_export_odt.c
    src/mepml_export.c
    src/mepml_element.c
    src/mepml_style.c
    src/mepml_doc.c
    src/mepml_doc_parse.c
    src/mepml_doc_files.c
    src/mepml_doc_highlight.c
    src/mepml_doc_style.c
    src/mepml_doc_html.c
    src/mepml_doc_present.c
    src/mepml_format.c
    src/mepml_lsp.c
    src/mepml_slides.c
    # The DOM and CSS cascade (html_doc.h): html_doc.c parses and owns the
    # tree, html_css.c holds selectors and the cascade.
    src/html_doc.c
    src/html_css.c
    # Inline <svg> geometry (svg_doc.c) and an .svg file as a picture
    # (svg_raster.c, filled with gfx/rasterizer.c, text by gfx/truetype.c).
    src/svg_doc.c
    src/svg_raster.c
    # Stage 9: JavaScript
    # mep's own JavaScript language server, analysis half (js_lsp.h): js_lsp.c
    # diagnostics, js_lsp_scope.c scopes, js_lsp_features.c hover/completion/
    # navigation, js_lsp_dts.c the declaration files of the modules a document
    # loads. The wire half is the mep-js-lsp executable below.
    src/js_lsp.c
    src/js_lsp_scope.c
    src/js_lsp_features.c
    src/js_lsp_dts.c
    # mep's own JavaScript parser (js_parse.h): a port of acorn 8.15.0 plus
    # acorn-jsx 5.3.2 -- same tokens, ESTree tree and errors, with error
    # recovery on top; checked against acorn itself by tools/js_parse_check.py.
    # For mep-js-lsp and the JS formatter.
    src/js_parse.c
    src/js_parse_util.c
    src/js_parse_tokenize.c
    src/js_parse_unicode.c
    src/js_parse_statement.c
    src/js_parse_expression.c
    src/js_parse_regexp.c
    src/js_parse_jsx.c
    src/js_parse_ts.c
    src/js_parse_ts_statement.c
    src/js_parse_ts_expression.c
    # The browser pane's script engine (js_engine.h): a tree-walking
    # interpreter over its own parser, a mark-sweep conservative collector
    # (js_gc.c) and the DOM/BOM bindings.
    src/js_gc.c
    src/js_value.c
    src/js_lex.c
    src/js_parse_engine.c
    src/js_interp.c
    src/js_member.c
    src/js_eval.c
    src/js_dom.c
    src/js_globals.c
    src/js_runtime.c
    # mep's JavaScript formatter (js_format.h): a port of prettier 3.6.2's
    # estree printer and doc printer over js_parse's tree, self-checked by
    # re-parsing its output. Compared with prettier by tools/format_compare.py.
    src/js_format.c
    src/js_format_doc.c
    src/js_format_util.c
    src/js_format_comments.c
    src/js_format_print.c
    src/js_format_expr.c
    src/js_format_jsx.c
    src/js_format_ts.c
    src/pdf_encodings.c
    src/pdf_object.c
    src/pdf_crypt.c
    src/pdf_filters.c
    src/pdf_xref.c
    src/pdf_document.c
    src/pdf_font.c
    src/pdf_annots.c
    src/pdf_outline.c
    src/pdf_links.c
    src/pdf_struct.c
    src/pdf_content.c
    src/pdf_raster.c
    src/pdf_writer.c
    src/pdf_text.c
    src/a11y_pdf.c
    src/pdf_doc.c
    src/cad_surface.c
    src/cad_intersect.c
    src/org_doc.c
    src/org_lsp.c
    src/cad_mass.c
    src/cad_topology.c
    src/cad_arrangement.c
    src/cad_naming.c
    src/cad_pcurve.c
    src/cad_classify.c
    # Stage 10: language tools
    src/lua_parse.c
    src/lua_lsp_meta.c
    src/lua_lsp.c
    src/lua_format_cst.c
    src/lua_format.c
    src/lua_format_expr.c
    # Stage 7: graphics layer
    src/gfx/rasterizer.c
    src/gfx/truetype.c
    src/gfx/cff.c
    src/gfx/type1.c
    src/gfx/types.c
    src/gfx/vecmath.c
    src/gfx/model_read_util.c
    src/gfx/backend_native_model_obj.c
    src/gfx/backend_native_model_iqm.c
    src/gfx/backend_native_model_vox.c
    src/gfx/backend_native_model_m3d.c
    src/gfx/backend_native_model_gltf.c
    src/gfx/backend.c
    src/view_scene.c
    # Stage 2: leaf utilities
    src/base64.c
    src/folds.c
    src/frame_activity.c
    src/indent.c
    src/json.c
    src/line_edit.c
    src/m_dialect.c
    src/path_util.c
    src/persist.c
    src/pl_dialect.c
    src/platform_compat.c
    src/regex.c
    src/rpc_framing.c
    src/rpc_json.c
    src/rpc_stdio.c
    src/lsp_uri.c
    src/sql_lsp_server_core.c
    src/sql_lsp_schema.c
    src/tcl_format_storage.c
    src/tcl_format_lex.c
    src/tcl_format_expr.c
    src/tcl_format_words.c
    src/tcl_format_script.c
    src/tcl_format_builtin.c
    src/tcl_format.c
    src/tcl_lsp_analyze.c
    src/tcl_lsp_completion.c
    src/tcl_lsp_document.c
    src/vb_format.c
    src/vb_lsp_xml.c
    src/vb_lsp_source.c
    src/vb_lsp_syntax.c
    src/vb_lsp_edits.c
    src/vb_lsp_workspace.c
    src/vb_lsp_index.c
    src/vb_lsp_decls.c
    src/vb_lsp_chain.c
    src/vb_lsp_lookup.c
    src/vb_lsp_resolve.c
    src/vb_lsp_refs.c
    src/vb_lsp_complete.c
    src/vb_lsp_presentation.c
    src/vb_lsp_native.c
    src/vb_lsp_project.c
    src/vb_format_lex.c
    src/vb_format_rules.c
    src/tcl_lsp_help.c
    src/tcl_lsp_index.c
    src/tcl_lsp_lint.c
    src/tcl_lsp_text.c
    ${MEP_SRC_tcl_lsp_vocab}
    src/tcl_lsp_vocab_lookup.c
    src/tcl_lsp_walk.c
    src/tcl_lsp_workspace.c
    src/tcl_parse_scan.c
    src/tcl_format_print.c
    src/spell.c
    src/term_run_timer.c
    src/text_diff.c
    src/text_quality.c
    # Stage 8: the TeX switch's command table (its C++ callers use the shim)
    src/tex/tex_backend.c
    src/theme_recolor.c
    src/treesitter_dynamic.c
    src/treesitter_edit.c
    src/treesitter_predicates.c
    src/treesitter_parse_cache.c
    src/treesitter_row_cache.c
    src/treesitter_extract.c
    src/treesitter_queries.c
    src/treesitter_structure_queries.c
    src/url_util.c
)
target_include_directories(mep_c PUBLIC src PRIVATE third_party/tree-sitter/include)
target_compile_options(mep_c PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep_c PUBLIC mep_audiodec)
if(TARGET mep_c_tables)
    target_link_libraries(mep_c PUBLIC mep_c_tables)
endif()
if(NOT EMSCRIPTEN AND NOT WIN32)
    target_link_libraries(mep_c PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
# libm: C links need it named (a C++ link got it through libstdc++).
if(UNIX)
    target_link_libraries(mep_c PUBLIC m)
endif()

# mep's own grammars (grammars/tree-sitter-<name>: grammar.js, a
# hand-written src/scanner.c, and the parser.c mep-ts-generate produces
# from them, below). Each one's queries/*.scm are the one copy
# of its highlight/fold/structure queries: they are embedded into a
# generated <name>_queries.h (kHighlights<Camel>, kFolds<Camel>, and
# kStructure<Camel> when there is a structure.scm) at configure time,
# and re-embedded when they change, rather than pasted into
# treesitter_queries.h.
function(mep_grammar name camel)
    set(dir "${CMAKE_SOURCE_DIR}/grammars/tree-sitter-${name}")
    # Keep large generated tables compressed in source downloads. Extract each
    # independently at build time, so the jobs run in parallel on a clean build.
    set(archive "${dir}/src/parser.tar.zst")
    if(EXISTS "${archive}" AND NOT EXISTS "${dir}/src/parser.c")
        set(dest "${CMAKE_CURRENT_BINARY_DIR}/generated/parsers/${name}")
        set(sources "${dest}/parser.c")
        set(unpack "${CMAKE_SOURCE_DIR}/cmake/unpack_parser.cmake")
        add_custom_command(OUTPUT "${sources}"
            COMMAND "${CMAKE_COMMAND}" "-Darchive=${archive}" "-Ddestination=${dest}" -P "${unpack}"
            DEPENDS "${archive}" "${unpack}" VERBATIM)
    else()
        set(sources "${dir}/src/parser.c")
    endif()
    # An external scanner, for a grammar that needs one (C doesn't).
    if(EXISTS "${dir}/src/scanner.c")
        list(APPEND sources "${dir}/src/scanner.c")
    endif()
    add_library(ts_${name} STATIC ${sources})
    target_include_directories(ts_${name} PRIVATE "${dir}/src")
    # The external scanner is ours: the Sanitize build instruments it too (mep-mepml-ts-test's mutation run
    # exercises mepml's).
    target_compile_options(ts_${name} PRIVATE ${MEP_SANITIZE_FLAGS})
    set(TS_GRAMMAR_LIBS ${TS_GRAMMAR_LIBS} ts_${name} PARENT_SCOPE)
    set(text "// Generated by CMakeLists.txt from grammars/tree-sitter-${name}/queries -- do not edit.\n#pragma once\n")
    mep_embed_array(text "${dir}/queries/highlights.scm" kHighlights${camel})
    # The fold query (kFolds<Camel>), for a grammar mep folds by its tree;
    # Markdown's folds come from main.cpp's line-based provider instead.
    if(EXISTS "${dir}/queries/folds.scm")
        mep_embed_array(text "${dir}/queries/folds.scm" kFolds${camel})
    endif()
    # The structure sidebar's outline query (kStructure<Camel>), for a
    # grammar whose outline comes from its tree; mepml's is built from its
    # headings in Lua instead (main.cpp's mep_structure_mepml_items).
    if(EXISTS "${dir}/queries/structure.scm")
        mep_embed_array(text "${dir}/queries/structure.scm" kStructure${camel})
    endif()
    mep_write_generated("${CMAKE_BINARY_DIR}/generated/${name}_queries.h" "${text}")
endfunction()
mep_grammar(mepml Mepml)
mep_grammar(nix Nix)
mep_grammar(just Just)
mep_grammar(r R)
mep_grammar(lua Lua)
mep_grammar(c C)
mep_grammar(python Python)
mep_grammar(javascript Javascript)
mep_grammar(cpp Cpp)
mep_grammar(org Org)
mep_grammar(markdown Markdown)
mep_grammar(markdown_inline MarkdownInline)
mep_grammar(commonlisp Commonlisp)
mep_grammar(bash Bash)
mep_grammar(clojure Clojure)
mep_grammar(crystal Crystal)
mep_grammar(c_sharp CSharp)
mep_grammar(sql SQL)
mep_grammar(maxima Maxima)
mep_grammar(typescript Typescript)
mep_grammar(tsx Tsx)
mep_grammar(scheme Scheme)
mep_grammar(fish Fish)
mep_grammar(tcl Tcl)
mep_grammar(fortran Fortran)
mep_grammar(matlab Matlab)
mep_grammar(gap Gap)
mep_grammar(go Go)
mep_grammar(julia Julia)
mep_grammar(ruby Ruby)
mep_grammar(rust Rust)
mep_grammar(zig Zig)
mep_grammar(d D)
mep_grammar(java Java)
mep_grammar(nim Nim)
mep_grammar(cobol Cobol)
mep_grammar(apl Apl)
# Visual Basic (VB.NET): mep's own grammar.
mep_grammar(vb Vb)
# PHP: tree-sitter-php 0.24.2 (its `php` dialect), vendored.
mep_grammar(php Php)
# Perl: tree-sitter-perl 2.1.2 (tree-sitter-perl/tree-sitter-perl), vendored.
mep_grammar(perl Perl)
# Swift: tree-sitter-swift 0.7.4 (alex-pinkus/tree-sitter-swift), vendored.
mep_grammar(swift Swift)
# Pascal (Free Pascal, Delphi): tree-sitter-pascal 0.10.3 (Isopod/tree-sitter-pascal), vendored.
mep_grammar(pascal Pascal)
# Dart: tree-sitter-dart (UserNobody14/tree-sitter-dart, commit 0fc19c3), vendored.
mep_grammar(dart Dart)
# Haskell: tree-sitter-haskell 0.23.1 (tree-sitter/tree-sitter-haskell), vendored.
mep_grammar(haskell Haskell)
# Ada: tree-sitter-ada 0.9.0 (briot/tree-sitter-ada, commit 0a4c27d), vendored.
mep_grammar(ada Ada)
# Objective-C (.m, .mm, Objective-C .h): tree-sitter-objc 3.0.2 (tree-sitter-grammars/tree-sitter-objc) on tree-sitter-c 0.23.4, vendored.
mep_grammar(objc Objc)
# Prolog (.pro, .prolog, a Prolog .pl): tree-sitter-prolog 3.0.2 (codeberg.org/foxy/tree-sitter-prolog) with SWI-Prolog's operators, vendored.
mep_grammar(prolog Prolog)
# OCaml (.ml) and its interface dialect (.mli): tree-sitter-ocaml, vendored.
mep_grammar(ocaml Ocaml)
mep_grammar(ocaml_interface OcamlInterface)
# Kotlin (.kt, .kts): mep's own grammar with fwcd/tree-sitter-kotlin 0.3.8's node API.
mep_grammar(kotlin Kotlin)

# Standalone parsers have no editor dependencies. Let Ninja build their
# archives while mep_c is compiling.
link_libraries(mep_c)

# Regenerating a grammar needs neither the tree-sitter CLI nor Node
# (tools/ts_generate/README.md): mep-ts-generate runs grammar.js on mep's
# own JS engine (with tools/ts_generate/dsl.js) and writes what `tree-sitter
# generate` 0.25.10 does, byte for byte; mep-ts-corpus-test runs each
# grammar's test/corpus as `tree-sitter test` does. `just <name>-grammar`
# runs both; `just grammar-generate-check` regenerates every grammar and
# fails unless the result is identical to what is committed.
set(TS_GENERATE_DIR "${CMAKE_SOURCE_DIR}/tools/ts_generate")
set(TS_GENERATE_EMBED "// Generated by CMakeLists.txt from tools/ts_generate -- do not edit.\n#pragma once\n")
foreach(_embed "kTemplateAllocH:templates/alloc.h" "kTemplateArrayH:templates/array.h"
               "kTemplateParserH:templates/parser.h" "kDslJs:dsl.js")
    string(REPLACE ":" ";" _embed "${_embed}")
    list(GET _embed 0 _embed_name)
    list(GET _embed 1 _embed_file)
    mep_embed_array(TS_GENERATE_EMBED "${TS_GENERATE_DIR}/${_embed_file}" ${_embed_name})
endforeach()
mep_write_generated("${CMAKE_BINARY_DIR}/generated/ts_generate_embedded.h" "${TS_GENERATE_EMBED}")
add_executable(mep-ts-generate EXCLUDE_FROM_ALL
    tools/ts_generate/main.c tools/ts_generate/pipeline.c tools/ts_generate/normalize_input.c tools/ts_generate/grammar_js.c tools/ts_generate/parse_grammar.c tools/ts_generate/validate_grammar.c
    tools/ts_generate/intern_symbols.c tools/ts_generate/extract_tokens.c tools/ts_generate/expand_repeats.c tools/ts_generate/flatten_grammar.c tools/ts_generate/default_aliases.c tools/ts_generate/process_inlines.c tools/ts_generate/node_type_json.c tools/ts_generate/node_summary.c tools/ts_generate/token_conflicts.c tools/ts_generate/coincident_tokens.c tools/ts_generate/identify_keywords.c tools/ts_generate/following_tokens.c tools/ts_generate/table_tokens.c tools/ts_generate/external_lex_states.c tools/ts_generate/lex_groups.c tools/ts_generate/lex_dfa.c tools/ts_generate/lex_tables.c tools/ts_generate/minimize_lex.c tools/ts_generate/parse_state_groups.c tools/ts_generate/parse_compat.c tools/ts_generate/minimize_parse.c tools/ts_generate/parse_row_lex.c tools/ts_generate/parse_rows.c tools/ts_generate/unit_reductions.c tools/ts_generate/first_last.c tools/ts_generate/follow_closure.c tools/ts_generate/lr_items.c tools/ts_generate/parse_precedence.c tools/ts_generate/parse_item.c tools/ts_generate/production_info.c tools/ts_generate/parse_state_index.c tools/ts_generate/render_table.c tools/ts_generate/render_parse_table.c tools/ts_generate/render_lex_metadata.c tools/ts_generate/render_production.c tools/ts_generate/render_symbol_maps.c tools/ts_generate/render_lexer.c tools/ts_generate/render_language.c tools/ts_generate/render_symbols.c tools/ts_generate/build_tables.c
    tools/ts_generate/build_parse_table.c tools/ts_generate/render.c
    tools/ts_generate/character_set.c tools/ts_generate/token_set.c tools/ts_generate/nfa.c tools/ts_generate/nfa_build.c tools/ts_generate/json.c tools/ts_generate/regex_class.c
    tools/ts_generate/regex_unicode.c tools/ts_generate/regex_input.c tools/ts_generate/regex_hir.c tools/ts_generate/regex_ast.c
    tools/ts_generate/regex_translate.c tools/ts_generate/regex_parse.c tools/ts_generate/rust_sort.c)
target_include_directories(mep-ts-generate PRIVATE src tools/ts_generate "${CMAKE_BINARY_DIR}/generated")
target_compile_options(mep-ts-generate PRIVATE ${MEP_STRICT_FLAGS})
if(UNIX)
    target_link_libraries(mep-ts-generate PRIVATE m)
endif()

add_executable(mep-ts-corpus-test EXCLUDE_FROM_ALL tools/ts_generate/corpus_test.c)
target_link_libraries(mep-ts-corpus-test PRIVATE tree_sitter ${TS_GRAMMAR_LIBS})
target_compile_definitions(mep-ts-corpus-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-ts-corpus-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ts-corpus-test PRIVATE ${MEP_SANITIZE_FLAGS})

# mepml's default style sheet (assets/mepml/default.mepss: mep's whole
# default look for mepml documents, docs/mepml-spec/style.md) embedded for
# src/mepml_style.c the same way.
set(MEPML_DEFAULT_SHEET "${CMAKE_SOURCE_DIR}/assets/mepml/default.mepss")
set(MEPML_DEFAULT_SHEET_H "// Generated by CMakeLists.txt from assets/mepml/default.mepss -- do not edit.\n#pragma once\n")
mep_embed_array(MEPML_DEFAULT_SHEET_H "${MEPML_DEFAULT_SHEET}" kMepmlDefaultSheet)
mep_write_generated("${CMAKE_BINARY_DIR}/generated/mepml_default_style.h" "${MEPML_DEFAULT_SHEET_H}")

# The Tests panel's per-language drivers (assets/test_drivers: a pytest/
# unittest driver, a testthat driver, Jest/Vitest/node:test reporters), the
# same way: mep.test_driver_path (lua_env.cpp) writes one out under mep's
# data directory the first time a provider runs it.
set(MEP_TEST_DRIVERS python_driver.py testthat_driver.R jest_reporter.cjs vitest_reporter.mjs node_reporter.mjs)
set(MEP_TEST_DRIVERS_H "// Generated by CMakeLists.txt from assets/test_drivers -- do not edit.\n#pragma once\n")
set(MEP_TEST_DRIVERS_TABLE "")
foreach(driver ${MEP_TEST_DRIVERS})
    string(MAKE_C_IDENTIFIER "${driver}" driver_ident)
    mep_embed_array(MEP_TEST_DRIVERS_H "${CMAKE_SOURCE_DIR}/assets/test_drivers/${driver}" kMepTestDriver_${driver_ident})
    string(APPEND MEP_TEST_DRIVERS_TABLE "    {\"${driver}\", kMepTestDriver_${driver_ident}},\n")
endforeach()
string(APPEND MEP_TEST_DRIVERS_H "typedef struct MepTestDriver { const char *name; const char *text; } MepTestDriver;\n")
string(APPEND MEP_TEST_DRIVERS_H "static const MepTestDriver kMepTestDrivers[] = {\n${MEP_TEST_DRIVERS_TABLE}};\n")
# :Mail's browser sign-in ("Sign in with Google/Microsoft"): the OAuth
# client this build of mep presents to the provider -- registered once by
# whoever builds mep, so nobody using it has to make one (see help/mail.org,
# "A built-in client"). Passed at configure time and kept in the build
# directory's cache, never in the repository:
#   cmake -S . -B build/native -DMEP_GOOGLE_OAUTH_CLIENT_ID=... -DMEP_GOOGLE_OAUTH_CLIENT_SECRET=...
# Empty (the default) means mep asks for a client ID at setup instead.
set(MEP_GOOGLE_OAUTH_CLIENT_ID "" CACHE STRING "Google OAuth desktop client ID built into :Mail")
set(MEP_GOOGLE_OAUTH_CLIENT_SECRET "" CACHE STRING "Google OAuth desktop client secret built into :Mail")
set(MEP_MICROSOFT_OAUTH_CLIENT_ID "" CACHE STRING "Microsoft (Entra) application ID built into :Mail")
foreach(var MEP_GOOGLE_OAUTH_CLIENT_ID MEP_GOOGLE_OAUTH_CLIENT_SECRET MEP_MICROSOFT_OAUTH_CLIENT_ID)
    # Client IDs are plain tokens; anything that could break out of a C string goes.
    string(REGEX REPLACE "[^A-Za-z0-9._~-]" "" _mep_clean "${${var}}")
    string(APPEND MEP_OAUTH_CLIENTS_H "#define ${var} \"${_mep_clean}\"\n")
endforeach()
mep_write_generated("${CMAKE_BINARY_DIR}/generated/mail_oauth_clients.h" "${MEP_OAUTH_CLIENTS_H}")

mep_write_generated("${CMAKE_BINARY_DIR}/generated/test_drivers.h" "${MEP_TEST_DRIVERS_H}")

# Collaboration's WebSocket handshake needs SHA-1. OpenSSL is the one
# deliberate native-only dependency permitted for secure transport
# support; the framing, session protocol, and relay remain mep's own C++
# code.
#
# Detected here, well before the targets that consume it, because the
# answer picks which of two transport translation units every one of them
# compiles -- `mep` itself, mep-pure-c-editor-test, and the collab tests and
# relay further down. MEP_COLLAB_WEBSOCKET_SOURCE is that choice.
if(MEP_FAST)
    set(OpenSSL_FOUND FALSE)
    set(MEP_COLLAB_WEBSOCKET_SOURCE src/collab_websocket_stub.c)
elseif(NOT EMSCRIPTEN)
    # Homebrew's openssl@3 is keg-only (not in any default search prefix),
    # so FindOpenSSL can't see it without a hint. Only consulted when the
    # caller hasn't already pointed OPENSSL_ROOT_DIR somewhere.
    if(APPLE AND NOT DEFINED OPENSSL_ROOT_DIR AND NOT DEFINED ENV{OPENSSL_ROOT_DIR})
        execute_process(
            COMMAND brew --prefix openssl@3
            OUTPUT_VARIABLE MEP_BREW_OPENSSL_PREFIX
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
        if(MEP_BREW_OPENSSL_PREFIX AND EXISTS "${MEP_BREW_OPENSSL_PREFIX}")
            set(OPENSSL_ROOT_DIR "${MEP_BREW_OPENSSL_PREFIX}")
        endif()
    endif()
    # Required everywhere it is reliably present. On Windows there is no
    # system OpenSSL and no package manager this build assumes, so a
    # missing one degrades to the no-network stub
    # (src/collab_websocket_stub.c) rather than failing the configure:
    # collaboration is one optional feature, and making the whole Windows
    # build depend on the user having installed OpenSSL first would be a
    # steep entry price for it. An OpenSSL that *is* found (vcpkg, an
    # installer, -DOPENSSL_ROOT_DIR=...) is used normally, so this is a
    # fallback, not a Windows policy.
    if(WIN32)
        find_package(OpenSSL)
    else()
        find_package(OpenSSL REQUIRED)
    endif()
    if(OpenSSL_FOUND)
        set(MEP_COLLAB_WEBSOCKET_SOURCE src/collab_websocket.c)
    else()
        set(MEP_COLLAB_WEBSOCKET_SOURCE src/collab_websocket_stub.c)
        message(STATUS
            "mep: OpenSSL not found -- building without collaboration transport. "
            "The :collab command will report a connection failure. Install OpenSSL "
            "(or pass -DOPENSSL_ROOT_DIR=...) and reconfigure to enable it.")
    endif()
endif()

# The in-house OpenGL gfx:: backend: mep_core's rendering/windowing/input/
# audio/model-import layer, and (below) four standalone smoke-test
# executables that exercise it independently of the full app.
#
# Windowing/input/GL-context creation is platform-specific and selected
# here: native desktop links gfx/backend_native.cpp, a hand-written X11/
# GLX implementation (mep owns this dependency directly -- no GLFW at
# all, see GLFW_REMOVAL_PLAN.md); Emscripten links
# gfx/backend_native_emscripten.cpp instead, written straight against
# emscripten/html5.h (DOM input/resize events) and
# emscripten_webgl_create_context (a WebGL 2 context) -- no
# `-sUSE_GLFW=3` emulation layer (DEPENDENCY_REMOVAL_PLAN.md Phase 8).
# Neither needs find_package/target_link_libraries for its windowing
# pieces specifically (X11/OpenGL are found below for the native case;
# the html5/WebGL glue is part of Emscripten's runtime). Declared before
# mep_core below since mep_core links these
# sources in directly.
set(MEP_GFX_NATIVE_SOURCES
    src/gfx/gl_loader.c
    src/gfx/gl_shader.c
    src/gfx/backend_native_audio.c
    src/gfx/backend_native_renderer2d.c
    src/gfx/backend_native_renderer3d.c
    src/gfx/backend_native_text.c
)
if(EMSCRIPTEN)
    list(APPEND MEP_GFX_NATIVE_SOURCES src/gfx/backend_native_emscripten.c src/gfx/backend_native_set.c)
elseif(WIN32)
    # The Win32/WGL implementor -- the Windows counterpart of
    # backend_native.c's X11/GLX layer (C; backend_native_set.c builds the
    # set from it as on X11). OpenGL::GL is opengl32 here,
    # which exports GL 1.1 directly and everything above it through
    # wglGetProcAddress (see that file's load_proc_address_win32 for the
    # fallback both halves need). No find_package for the windowing
    # pieces: user32/gdi32 are core Win32 and are linked by name below.
    list(APPEND MEP_GFX_NATIVE_SOURCES src/gfx/backend_native_win32.c src/gfx/backend_native_set.c)
    find_package(OpenGL REQUIRED)
elseif(APPLE)
    # The Cocoa/NSOpenGL implementor (Objective-C, manual reference
    # counting as before: no -fobjc-arc) -- the macOS counterpart of
    # backend_native.c's X11/GLX layer; backend_native_set.c builds the set
    # from it. OpenGL::GL here
    # is the OpenGL.framework (deprecated by Apple but fully functional,
    # GL 4.1 core -- a superset of the 3.3 core the renderers use).
    enable_language(OBJC)
    list(APPEND MEP_GFX_NATIVE_SOURCES src/gfx/backend_native_macos.m src/gfx/backend_native_set.c)
    find_package(OpenGL REQUIRED)
else()
    # backend_software.cpp: the CPU renderer backend_native.cpp falls back
    # on when the machine has no usable OpenGL.
    list(APPEND MEP_GFX_NATIVE_SOURCES src/gfx/backend_native.c src/gfx/backend_native_set.c src/gfx/backend_software.c)
    # libGL is not linked: backend_native.cpp dlopen()s it at InitWindow so
    # mep still starts (and draws on the CPU) where there is none. Found
    # here only to hand that dlopen the build's own copy by absolute path
    # (a Nix build's runpath won't list a library nothing links).
    if(NOT MEP_FAST)
        find_package(OpenGL)
    endif()
    set(MEP_LIBGL_PATH "")
    foreach(MEP_GL_CANDIDATE ${OPENGL_gl_LIBRARY} ${OPENGL_glx_LIBRARY})
        if(NOT MEP_LIBGL_PATH AND MEP_GL_CANDIDATE AND EXISTS "${MEP_GL_CANDIDATE}" AND MEP_GL_CANDIDATE MATCHES "\\.so")
            set(MEP_LIBGL_PATH "${MEP_GL_CANDIDATE}")
        endif()
    endforeach()
    if(MEP_LIBGL_PATH AND NOT MEP_FAST)
        set_property(SOURCE src/gfx/backend_native.c APPEND PROPERTY
            COMPILE_DEFINITIONS "MEP_LIBGL_PATH=\"${MEP_LIBGL_PATH}\"")
    endif()
    # Xi: not called directly by any mep code (agent_ui_input.h's own
    # comment explains why XInput2 was deliberately not used for
    # synthetic scroll), but CMake's FindX11 module models Xtst's
    # IMPORTED target as linking Xi (libXtst.so really is linked against
    # libXi.so.6 on this distro) -- a real transitive dependency, not
    # just CMake bookkeeping, so it must be requested too or
    # X11::Xtst's own target fails to configure.
    if(MEP_FAST)
        find_package(X11 REQUIRED)
    else()
        find_package(X11 REQUIRED COMPONENTS Xtst Xi)
    endif()
    # On Nix, X11::X11 can expose only xorgproto's include directory.
    # TinyCC has no stdenv wrapper to supply the separate Xlib headers.
    if(CMAKE_C_COMPILER_ID STREQUAL "TinyCC" AND X11_Xlib_INCLUDE_PATH)
        set_property(TARGET X11::X11 APPEND PROPERTY INTERFACE_INCLUDE_DIRECTORIES "${X11_Xlib_INCLUDE_PATH}")
    endif()
    # A Mesa to fall back on when the host has no GL driver mep's libGL can
    # load: Nix's libglvnd only looks in /run/opengl-driver, which exists
    # on NixOS alone, so on any other distro no GLX vendor loads and
    # glXChooseFBConfig finds nothing. The flake points this at its own
    # pkgs.mesa; a distro build leaves it empty and uses the system's.
    # backend_native.c (mep) and webview_gtk_main.c (mep-webview's
    # EGL) both read it.
    set(MEP_MESA_DIR "$ENV{MEP_MESA}" CACHE PATH "Mesa install mep falls back on when the host has no GL driver for it")
    if(MEP_MESA_DIR AND NOT MEP_FAST)
        set_property(SOURCE src/gfx/backend_native.c src/webview_gtk_main.c APPEND PROPERTY
            COMPILE_DEFINITIONS "MEP_MESA_DIR=\"${MEP_MESA_DIR}\"")
    endif()
endif()

# Every logical module (editor, lua_env, job, agent_rpc, vterm, treesitter,
# regex, image_doc, pdf_doc, office_doc/office_odt, formula, sheet_doc/
# sheet_xlsx/sheet_ods, html_doc, js_engine, doc_export, org_doc) is its own
# translation unit, built here as a static library so touching one module
# only recompiles that module + relinks, instead of the whole application.
# The driver and UI link against this library in both build modes.

# mep's port of the Crystal compiler's lexer and parser, and of its
# formatter: shared by mep (mep.format_crystal) and mep-crystal-lsp.
if(NOT DEFINED MEP_CRYSTAL_SYNTAX_SOURCES)
    set(MEP_CRYSTAL_SYNTAX_SOURCES src/crystal_syntax.c src/crystal_token.c src/crystal_lex_text.c src/crystal_lex_number.c src/crystal_ast.c src/crystal_ast_storage.c src/crystal_parser.c src/crystal_parse_operator.c)
endif()
if(NOT DEFINED MEP_SCHEME_FORMAT_SOURCES)
    set(MEP_SCHEME_FORMAT_SOURCES src/scheme_format.c src/indexed_lsp_text.c)
endif()
# mep's own Fortran formatter (fprettify 0.3.7's layout; free form only).
if(NOT DEFINED MEP_FORTRAN_FORMAT_SOURCES)
    set(MEP_FORTRAN_FORMAT_SOURCES src/fortran_format_text.c)
endif()
if(NOT DEFINED MEP_GAP_FORMAT_SOURCES)
    set(MEP_GAP_FORMAT_SOURCES src/gap_format.c src/gap_scan.c src/gap_cursor.c src/gap_expression.c src/gap_tree.c)
endif()
# mep's JuliaSyntax 0.4.10 port: the Julia formatter (a Runic port) walks its
# green trees, and mep-julia-lsp below gets it through MEP_JULIA_FORMAT_SOURCES.
if(NOT DEFINED MEP_JULIA_PARSE_SOURCES)
    set(MEP_JULIA_PARSE_SOURCES src/julia_green_tree.c src/julia_literals.c src/julia_parse_buffer.c
        src/julia_parse_blocks.c src/julia_parse_imports.c src/julia_parse_operators.c src/julia_parse_strings.c src/julia_parse_kinds.c src/julia_unicode.c src/julia_tokenize.c src/julia_parse_stream.c)
endif()
if(NOT DEFINED MEP_JULIA_FORMAT_SOURCES)
    set(MEP_JULIA_FORMAT_SOURCES src/julia_format.c
        ${MEP_JULIA_PARSE_SOURCES})
endif()
if(NOT DEFINED MEP_RUST_PARSE_SOURCES)
    # The rustc_lexer + rustc_parse port (rust_lex, rust_ast, rust_parse*),
    # shared by the Rust formatter and mep-rust-lsp through MEP_RUST_FORMAT_SOURCES.
    set(MEP_RUST_PARSE_SOURCES src/rust_lex.c src/rust_lex_text.c src/rust_lex_keyword.c src/rust_lex_scan.c src/rust_lex_escape.c
        src/rust_lex_token.c src/rust_lex_validate.c src/rust_lex_cook.c src/rust_lex_stream.c
        src/rust_ast.c src/rust_ast_arena.c src/rust_ast_kinds.c src/rust_parse.c src/rust_parse_token.c src/rust_parse_expr.c src/rust_parse_operator.c src/rust_parse_recovery.c
        src/rust_parse_item_nodes.c src/rust_parse_item.c src/rust_parse_stmt.c src/rust_parse_attr_nodes.c src/rust_parse_attr.c src/rust_parse_pat_nodes.c src/rust_parse_pat.c
        src/rust_parse_ty_nodes.c src/rust_parse_ty.c src/rust_parse_path_nodes.c src/rust_parse_path.c src/rust_parse_generics_nodes.c src/rust_parse_generics.c)
endif()
if(NOT DEFINED MEP_RUST_FORMAT_SOURCES)
    # rustfmt's port (one rust_format_<module>.cpp per rustfmt module, see
    # src/rust_format_internal.h) over the rustc_parse port.
    set(MEP_RUST_FORMAT_SOURCES src/rust_format.c src/rust_format_core.c src/rust_format_utils.c src/rust_format_spelling.c src/rust_format_shape.c src/rust_format_check.c src/rust_format_token_check.c src/rust_format_comment.c src/rust_format_comment_scan.c src/rust_format_comment_layout.c src/rust_format_string.c src/rust_format_attr.c src/rust_format_attr_core.c src/rust_format_lists.c src/rust_format_list_layout.c src/rust_format_overflow.c src/rust_format_overflow_core.c src/rust_format_pairs.c src/rust_format_expr.c src/rust_format_expr_core.c src/rust_format_stmt.c src/rust_format_matches.c src/rust_format_match_core.c src/rust_format_chains.c src/rust_format_chain_core.c src/rust_format_closures.c src/rust_format_closure_core.c src/rust_format_patterns.c src/rust_format_pattern_core.c src/rust_format_types.c src/rust_format_type_core.c src/rust_format_items.c src/rust_format_visitor.c src/rust_format_visitor_core.c src/rust_format_missed_spans.c src/rust_format_text.c src/rust_format_imports.c src/rust_format_use_order.c src/rust_format_reorder.c src/rust_format_reorder_core.c src/rust_format_macros.c src/rust_format_macro_core.c
        ${MEP_RUST_PARSE_SOURCES})
endif()
if(NOT DEFINED MEP_D_FORMAT_SOURCES)
    # dfmt's port over a libdparse-compatible lexer and tree-sitter-d.
    set(MEP_D_FORMAT_SOURCES src/d_format.c src/d_format_lex.c src/d_format_ast.c)
endif()
if(NOT DEFINED MEP_OCAML_FORMAT_SOURCES)
    set(MEP_OCAML_FORMAT_SOURCES src/ocaml_lex.c src/ocaml_format_spacing.c
        src/ocaml_format_render.c src/ocaml_format_indent.c src/ocaml_format_core.c)
endif()
if(NOT DEFINED MEP_CRYSTAL_FORMAT_SOURCES)
    set(MEP_CRYSTAL_FORMAT_SOURCES src/crystal_format_check.c src/crystal_format.c src/crystal_format_output.c src/crystal_format_text.c src/crystal_format_layout.c src/crystal_format_visit.c src/crystal_format_call.c)
endif()

# mep's own C# parser: a method-for-method translation of Roslyn's lexer and
# parsers over the green trees of csharp_syntax.c. The node
# factories and kind/error tables generated from Roslyn's own Syntax.xml,
# SyntaxKind.cs and resources by tools/gen_csharp_syntax.py and committed).
# The same trees and syntax errors as Roslyn, checked against it on a corpus
# (tools/csharp_oracle). Shared by mep-csharp-lsp and mep (the C# formatter below).
if(NOT DEFINED MEP_CSHARP_SYNTAX_SOURCES)
set(MEP_CSHARP_SYNTAX_SOURCES
    src/csharp_syntax.c src/csharp_syntax_parser.c src/csharp_parser_cursor.c
    src/csharp_lexer.c src/csharp_lexer_state.c src/csharp_lexer_cursor.c
    src/csharp_lexer_xml.c src/csharp_lexer_xml_scan.c src/csharp_lexer_string.c
    src/csharp_directives.c src/csharp_directive_state.c src/csharp_directive_parser.c
    src/csharp_doc_parser.c src/csharp_doc_grammar.c src/csharp_parser.c
    src/csharp_parser_a.c src/csharp_parser_b.c src/csharp_parser_c.c src/csharp_parser_d.c
    src/csharp_parser_e.c src/csharp_parser_f.c src/csharp_parser_f2.c)
endif()
# mep's own C# formatter (csharp_format.h): a port of Roslyn's formatting
# engine and C# rules (attribution in csharp_format_internal.h) over the
# parser above; shared by mep (mep.format_csharp), mep-csharp-lsp and
# mep-csharp-format-test.
if(NOT DEFINED MEP_CSHARP_FORMAT_SOURCES)
    set(MEP_CSHARP_FORMAT_SOURCES src/csharp_format.c src/csharp_format_engine.c src/csharp_format_trivia.c
        src/csharp_format_rules.c)
endif()

file(GLOB MEP_EDITOR_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/pure_c/*.c")
set(MEP_UI_SOURCES ${MEP_EDITOR_SOURCES})
list(FILTER MEP_UI_SOURCES INCLUDE REGEX "/(main|ui_[^/]*)[.]c$")
list(FILTER MEP_EDITOR_SOURCES EXCLUDE REGEX "/(main|ui_[^/]*)[.]c$")

# The C portions of the mixed language engines remain part of the C build.
set(MEP_BASH_FORMAT_SOURCES src/bash_parse.c src/bash_walk.c src/bash_format.c src/bash_format_print.c src/bash_format_verify.c)
set(MEP_SQL_FORMAT_SOURCES src/sql_format.c src/sql_format_core.c src/sql_parse.c src/sql_parse_core.c src/sql_lex.c)
set(MEP_FORMATTER_SOURCES
    src/lua_bind_crystal.c
    src/lua_bind_rust.c
    ${MEP_RUST_FORMAT_SOURCES}
    ${MEP_CRYSTAL_SYNTAX_SOURCES} ${MEP_CRYSTAL_FORMAT_SOURCES}
    ${MEP_CSHARP_SYNTAX_SOURCES} ${MEP_CSHARP_FORMAT_SOURCES})

add_library(mep_core STATIC
    ${MEP_EDITOR_SOURCES}
    ${MEP_FORMATTER_SOURCES}
    src/lua_env.c
    src/editor_html.c src/lua_bind_html.c
    src/lua_bind_image.c
    src/lua_bind_youtube.c
    src/lua_bind_sheet.c
    src/lua_bind_activity.c
    src/lua_bind_collab.c
    src/lua_bind_workspace.c
    src/lua_bind_git.c
    src/lua_bind_syntax.c
    src/lua_bind_exec.c
    src/lua_bind_terminal.c
    src/lua_bind_notify.c
    src/lua_bind_theme.c
    src/lua_bind_complete.c
    src/lua_bind_overlay.c
    src/lua_bind_sidebar.c
    src/lua_bind_picker.c
    src/lua_bind_edit.c
    src/lua_bind_layout.c
    src/lua_bind_buffer.c
    src/lua_bind_spell.c
    src/lua_bind_hooks.c
    src/lua_bind_misc.c
    src/lua_bind_format.c
    src/lua_bind_decoration.c
    src/lua_bind_job.c
    src/lua_bind_http.c
    src/lua_bind_pres.c
    src/lua_bind_office.c
    src/lua_bind_lsp.c
    src/lua_bind_model3d.c
    src/lua_bind_cad.c
    src/lua_bind_notebook.c
    src/lua_bind_pdf.c
    src/lua_bind_org.c
    src/lua_bind_org_babel.c
    src/lua_bind_mepml.c
    src/lua_bind_mepml_export.c
    src/lua_bind_fs.c
    src/lua_bind_ref.c
    src/lua_bind_test.c
    src/lua_bind_git_repo.c
    src/lua_bind_settings.c
    src/lua_bind_prompt.c
    src/lua_bind_lines.c
    src/lua_bind_keymap.c
    src/lua_bind_panels.c
    src/lua_bind_runtime.c
    src/lua_bind_textutil.c
    src/lua_bind_lsp_util.c
    src/lua_bind_register.c
    src/lua_json.c
    # Another program's window inside the document (mepml exec-gui):
    # gui_embed.c is the platform-free half, gui_embed_x11.c the X11
    # implementor (compiled to nothing without MEP_GUI_EMBED_X11), and
    # gui_embed_webview_x11.c :Browser's web view there -- the mep-webview
    # program below, adopted like any other (also nothing without it).
    # C, but here rather than in mep_c: the
    # backend gui_embed.c picks follows mep_core's MEP_GUI_EMBED_*
    # definitions, and on macOS its implementors are mep_core's .m files.
    src/gui_embed.c
    src/gui_embed_x11.c
    src/gui_embed_webview_x11.c
    src/lua_bind_csharp.c
    src/lua_bind_bash.c ${MEP_BASH_FORMAT_SOURCES}
    src/lua_bind_scheme.c ${MEP_SCHEME_FORMAT_SOURCES}
    src/lua_bind_sql.c ${MEP_SQL_FORMAT_SOURCES}
    src/clojure_format.c src/clojure_reader.c src/clojure_reader_token.c src/clojure_reader_tree.c
    ${MEP_OCAML_FORMAT_SOURCES}
    # mep.format_d: mep's own D formatter.
    src/lua_bind_d.c ${MEP_D_FORMAT_SOURCES}
    # mep.format_haskell: mep's own Haskell formatter (src/haskell_format*.c, in mep_c).
    src/lua_bind_haskell.c
    ${MEP_JULIA_FORMAT_SOURCES}
    ${MEP_GAP_FORMAT_SOURCES}
    ${MEP_FORTRAN_FORMAT_SOURCES}
    ${MEP_GFX_NATIVE_SOURCES}
)
target_include_directories(mep_core PUBLIC src "${CMAKE_BINARY_DIR}/generated")
option(MEP_SOURCE_FALLBACKS "Look for help and assets in the source tree during development" ON)
if(MEP_SOURCE_FALLBACKS)
    target_compile_definitions(mep_core PRIVATE MEP_SOURCE_HELP_DIR="${CMAKE_SOURCE_DIR}/help")
endif()
target_compile_options(mep_core PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep_core PRIVATE ${MEP_SANITIZE_FLAGS})


# Unity/jumbo build (BUILD_PERFORMANCE_PLAN.md Round 2 Phase C): CMake's
# own native UNITY_BUILD, batching mep_core's ~49 translation units into
# groups so each batch is compiled (and its headers parsed) once instead
# of once per file -- a real clean-build win, but it comes straight out of
# incremental-rebuild speed (touching any one file now forces recompiling
# its whole batch, not just itself), the same tradeoff Round 1 above
# weighed and initially skipped. Opt-in (`-DMEP_UNITY_BUILD=ON`, its own
# `build-native-unity` build dir via the justfile -- never build-native/
# build-native-dev, which stay the ones `just test`/day-to-day iteration
# use) rather than the default, so nobody's ordinary edit/rebuild loop
# pays this cost. mep_core specifically (not `mep`, whose only two source
# files are already effectively one "batch"): it's the target with by far
# the most translation units to batch.
option(MEP_UNITY_BUILD "Batch mep_core's translation units for a faster clean build at the cost of incremental-rebuild speed" OFF)
set(MEP_UNITY_BATCH_SIZE "8" CACHE STRING "Files per unity batch when MEP_UNITY_BUILD is ON -- smaller preserves more build parallelism, larger shares more header-parse cost")
if(MEP_UNITY_BUILD)
    set_target_properties(mep_core PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE ${MEP_UNITY_BATCH_SIZE})
endif()
target_link_libraries(mep_core PUBLIC mep_c lua tree_sitter mep_audiodec ${TS_GRAMMAR_LIBS})
if(NOT EMSCRIPTEN)
    if(APPLE)
        # Cocoa: gfx/backend_native_macos.m's windowing/input layer;
        # AudioToolbox: gfx/backend_native_audio.c's CoreAudio output.
        target_link_libraries(mep_core PUBLIC OpenGL::GL "-framework Cocoa" "-framework AudioToolbox")
    elseif(WIN32)
        # gfx/backend_native_win32.c's window/input/WGL-context layer:
        # user32 for the window and message pump, gdi32 for the pixel
        # format and SwapBuffers, opengl32 (OpenGL::GL) for WGL itself.
        target_link_libraries(mep_core PUBLIC OpenGL::GL user32 gdi32 winmm)
    else()
        # X11::X11: gfx/backend_native.cpp's own X11/GLX window/input/context
        # implementation (GLFW_REMOVAL_PLAN.md). libGL (GLX and GL both) is
        # dlopen()ed at runtime rather than linked -- see MEP_LIBGL_PATH.
        target_link_libraries(mep_core PUBLIC X11::X11 ${CMAKE_DL_LIBS})
    endif()
endif()
# The email client's network half (mail_net.c, mail_imap.c): its own
# library, like mep_audio_capture, since it needs OpenSSL and platform
# libraries the rest of mep_c doesn't.
add_library(mep_mail STATIC src/mail_net.c src/mail_imap.c)
target_compile_options(mep_mail PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep_mail PUBLIC mep_c Threads::Threads)
if(APPLE)
    # :Mail's Keychain items, made by mep itself so they trust mep alone.
    target_sources(mep_mail PRIVATE src/mail_keychain_macos.c)
    target_link_libraries(mep_mail PUBLIC "-framework Security" "-framework CoreFoundation")
elseif(WIN32)
    # mail_net.c keeps mail passwords DPAPI-encrypted (CryptProtectData)
    # and listens on 127.0.0.1 for the browser sign-in's redirect;
    # mail_crypto.c (in mep_c) draws randomness from BCryptGenRandom.
    target_link_libraries(mep_mail PUBLIC crypt32 ws2_32 bcrypt)
endif()
# Mail's own pooled IMAP connections (mail_imap.c) need OpenSSL for TLS;
# without it (or on Windows, whose sockets it does not speak) every IMAP
# operation goes through curl as before.
if(NOT EMSCRIPTEN AND NOT WIN32 AND OpenSSL_FOUND)
    target_compile_definitions(mep_mail PRIVATE MEP_MAIL_NATIVE_IMAP=1)
    target_link_libraries(mep_mail PUBLIC OpenSSL::SSL OpenSSL::Crypto)
endif()
target_link_libraries(mep_core PUBLIC mep_mail)
if(NOT EMSCRIPTEN AND NOT WIN32 AND NOT APPLE)
    # gui_embed.h's X11 implementor, same condition as the gfx backend's.
    target_compile_definitions(mep_core PRIVATE MEP_GUI_EMBED_X11=1)
    # :Browser's web view on X11 (gui_embed_webview_x11.c) is mep-webview,
    # a WebKitGTK program of its own that mep starts from its own bin
    # directory and adopts the window of -- see webview_gtk_main.c's
    # header for why a process rather than a widget in mep. Built when
    # WebKitGTK 6 (the GTK 4 one) is installed; without it mep still
    # builds, and :Browser says what is missing (then falls back to
    # launcher/browser.ts's external window, main.cpp's mep.browser_command).
    if(NOT MEP_FAST)
        find_package(PkgConfig QUIET)
    endif()
    if(NOT MEP_FAST AND PkgConfig_FOUND)
        pkg_check_modules(MEP_WEBKITGTK QUIET IMPORTED_TARGET webkitgtk-6.0 gtk4)
    endif()
    if(NOT MEP_FAST AND MEP_WEBKITGTK_FOUND)
        add_executable(mep-webview src/webview_gtk_main.c)
        target_include_directories(mep-webview PRIVATE src)
        # (Not MEP_STRICT_FLAGS: GTK's own cast macros -- G_CALLBACK,
        # GTK_WINDOW and the rest -- are old-style casts, every one.)
        target_compile_options(mep-webview PRIVATE -Wall -Wextra -Wshadow ${MEP_SANITIZE_FLAGS})
        if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND NOT APPLE)
            # GTK's graphene includes <xmmintrin.h>, and the GCC include
            # directory Nix's clang wrapper adds as -isystem holds GCC's copy,
            # which Clang cannot compile (GCC-only builtins). Clang's own
            # copies have to come first: a plain -I is searched before any
            # -isystem -- but naming Clang's resource directory itself in a
            # -I is ignored (it is deduplicated against the builtin entry,
            # which stays last), and -nobuiltininc breaks limits.h's
            # include_next chain. So: a directory of links to just the
            # intrinsics headers, which is a directory of its own.
            execute_process(COMMAND ${CMAKE_C_COMPILER} -print-resource-dir OUTPUT_VARIABLE MEP_CLANG_RESOURCE_DIR
                            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(MEP_CLANG_RESOURCE_DIR AND IS_DIRECTORY "${MEP_CLANG_RESOURCE_DIR}/include")
                set(MEP_CLANG_INTRINSICS_DIR "${CMAKE_BINARY_DIR}/generated/clang-intrinsics")
                file(MAKE_DIRECTORY "${MEP_CLANG_INTRINSICS_DIR}")
                file(GLOB MEP_CLANG_INTRINSICS "${MEP_CLANG_RESOURCE_DIR}/include/*intrin*.h" "${MEP_CLANG_RESOURCE_DIR}/include/mm_malloc.h")
                foreach(header ${MEP_CLANG_INTRINSICS})
                    get_filename_component(name "${header}" NAME)
                    file(CREATE_LINK "${header}" "${MEP_CLANG_INTRINSICS_DIR}/${name}" SYMBOLIC)
                endforeach()
                target_compile_options(mep-webview PRIVATE "-I${MEP_CLANG_INTRINSICS_DIR}")
            endif()
        endif()
        target_link_options(mep-webview PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-webview PRIVATE PkgConfig::MEP_WEBKITGTK)
        # Where GIO's TLS module (glib-networking) lives, when GIO cannot
        # find it by itself: under Nix nothing installs it into glib's own
        # module directory, so without this every https:// page fails with
        # "TLS support is not available". The flake sets it (the devShell
        # as $MEP_GIO_MODULES, the package as a cmake flag); a distro that
        # installs glib-networking next to glib needs nothing.
        set(MEP_GIO_MODULES_DIR "$ENV{MEP_GIO_MODULES}" CACHE PATH "GIO modules directory mep-webview adds to GIO_EXTRA_MODULES")
        if(MEP_GIO_MODULES_DIR)
            target_compile_definitions(mep-webview PRIVATE "MEP_GIO_MODULES_DIR=\"${MEP_GIO_MODULES_DIR}\"")
        endif()
        install(TARGETS mep-webview RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    else()
        message(STATUS "webkitgtk-6.0 / gtk4 not found: mep-webview is not built, so :Browser has no web view in the pane")
    endif()
endif()
if(APPLE)
    # gui_embed.h's macOS implementor (plain Objective-C, ARC, on the C
    # API): Accessibility and CGWindowList from
    # ApplicationServices, pictures from ScreenCaptureKit (weak: its
    # screenshot API is macOS 14+, checked at run time). WebKit is
    # :Browser's web view in mep's own window (gui_embed_webkit_macos.m).
    enable_language(OBJC)
    target_sources(mep_core PRIVATE src/gui_embed_macos.m src/gui_embed_webkit_macos.m)
    set_source_files_properties(src/gui_embed_macos.m src/gui_embed_webkit_macos.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_compile_definitions(mep_core PRIVATE MEP_GUI_EMBED_MACOS=1)
    target_link_libraries(mep_core PUBLIC "-framework ApplicationServices" "-weak_framework ScreenCaptureKit" "-framework WebKit")
    # X11 programs on a private Xvfb each (gui_embed_xvfb.c), layered
    # under the Accessibility backend. Only Xlib's headers are needed to
    # build it (XQuartz's): the libraries are loaded at run time, so mep
    # still starts without XQuartz.
    find_path(MEP_XLIB_INCLUDE_DIR X11/extensions/Xdamage.h PATHS /opt/X11/include NO_DEFAULT_PATH)
    if(MEP_XLIB_INCLUDE_DIR)
        target_sources(mep_core PRIVATE src/gui_embed_xvfb.c)
        set_source_files_properties(src/gui_embed_xvfb.c PROPERTIES INCLUDE_DIRECTORIES "${MEP_XLIB_INCLUDE_DIR}")
        target_compile_definitions(mep_core PRIVATE MEP_GUI_EMBED_XVFB=1)
    else()
        message(STATUS "Xlib headers not found (install XQuartz): X11 programs will not embed without Accessibility")
    endif()
endif()
# file_dialog.h (in mep_c): NSOpenPanel on
# macOS -- plain Objective-C now its header is C -- and elsewhere the
# Windows common dialog (comdlg32) or the no-dialog stub.
if(APPLE)
    enable_language(OBJC)
    target_sources(mep_c PRIVATE src/file_dialog_macos.m)
    set_source_files_properties(src/file_dialog_macos.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(mep_c PUBLIC "-framework Cocoa")
else()
    target_sources(mep_c PRIVATE src/file_dialog.c)
    if(WIN32)
        target_link_libraries(mep_c PUBLIC comdlg32)
    endif()
endif()
if(WIN32)
    # mail_crypto.c's randomness (BCryptGenRandom).
    target_link_libraries(mep_c PUBLIC bcrypt)
endif()
if(NOT EMSCRIPTEN AND NOT WIN32)
    # cad_predicates.c's exact arithmetic assumes every floating-point
# operation is individually rounded to double. Contracting a multiply and an
# add into an FMA would break the error terms it is built from, so
# contraction is disabled for that one translation unit -- everywhere it is
# compiled. See src/cad_predicates.h's build note: as written the primitives
# survive contraction anyway (verified), but that argument has to be re-made
# after any edit to them, and a silent loss of exactness is close to
# undebuggable from its symptoms.
#
# The rest of the CAD kernel gets the same treatment. Its tolerances and
# tie-breaks were all settled on x86-64, where a baseline build never emits
# FMA; arm64 clang contracts by default, and the shifted rounding alone was
# enough to leave a tilted-prism fillet unwatertight and to miscount a hidden
# edge in mep-cad-feature-test / mep-cad-exchange-test on Apple Silicon.
file(GLOB MEP_FP_EXACT_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/cad_*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cad_*.c)
set_source_files_properties(${MEP_FP_EXACT_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

find_package(Threads REQUIRED)
    target_link_libraries(mep_core PUBLIC Threads::Threads)
    target_link_libraries(mep_core PUBLIC ${CMAKE_DL_LIBS})
endif()
if(NOT MEP_FAST AND NOT EMSCRIPTEN AND NOT WIN32 AND NOT APPLE)
    # In-house ALSA audio backend (gfx/backend_native_audio.c, see
    # MINIAUDIO_REMOVAL_PLAN.md) -- Linux only, matching every other
    # Linux-first gfx:: native-backend subsystem.
    find_package(ALSA REQUIRED)
    set(MEP_AUDIO_LIB ALSA::ALSA)
    target_link_libraries(mep_core PUBLIC ${MEP_AUDIO_LIB})
endif()

# Defines one gfx-native smoke-test executable (${main_src} plus the
# shared MEP_GFX_NATIVE_SOURCES above), wired for whichever of native
# desktop or Emscripten this configure is targeting.
function(mep_add_gfx_native_smoke name main_src)
    # src/wav_doc.c: gfx/backend_native_audio.c's own WAV decode
    # (see MINIAUDIO_REMOVAL_PLAN.md). src/deflate.c: gfx/backend_native_
    # model_m3d.c's own zlib-wrapped inflate for M3D's compressed body
    # (see MINIZ_REMOVAL_PLAN.md). src/{png,jpeg,bmp,gif,image}_codec.cpp:
    # gfx/backend_native_renderer2d.cpp's/backend_native_model_obj.c's/
    # backend_native_model_gltf.c's image decode/encode (see
    # STB_IMAGE_REMOVAL_PLAN.md). None of these are part of
    # MEP_GFX_NATIVE_SOURCES itself since mep_core already lists them all
    # separately (each is also used outside the gfx:: backend -- wav_doc.c
    # by html_doc.c's media playback, deflate.c by office_doc.c/
    # doc_export.c's ZIP support, image_codec.c by image_doc.c's
    # image-editor document model) and listing them twice there would
    # double-compile them.
    # EXCLUDE_FROM_ALL (BUILD_PERFORMANCE_PLAN.md Round 3): a smoke test,
    # not something `mep` needs -- see that plan's own note on the `tests`
    # aggregate target these are collected into below, right after all
    # three of these get created.
    add_executable(${name} EXCLUDE_FROM_ALL ${main_src} ${MEP_GFX_NATIVE_SOURCES}
       )
    target_include_directories(${name} PRIVATE src)
    target_compile_options(${name} PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    if(EMSCRIPTEN)
        target_link_options(${name} PRIVATE "-sMAX_WEBGL_VERSION=2" "-sMIN_WEBGL_VERSION=2" "-sFULL_ES3=1" "-sALLOW_MEMORY_GROWTH=1")
    else()
        target_link_options(${name} PRIVATE ${MEP_SANITIZE_FLAGS})
        if(APPLE)
            target_link_libraries(${name} PRIVATE OpenGL::GL "-framework Cocoa" "-framework AudioToolbox" Threads::Threads)
        elseif(WIN32)
            target_link_libraries(${name} PRIVATE OpenGL::GL user32 gdi32 winmm)
        else()
            target_link_libraries(${name} PRIVATE X11::X11 ${CMAKE_DL_LIBS})
        endif()
        if(NOT WIN32 AND NOT APPLE)
            target_link_libraries(${name} PRIVATE Threads::Threads m ${MEP_AUDIO_LIB})
        endif()
    endif()
endfunction()

# (The original B1 walking-skeleton smoke test, mep-gfx-native-smoke,
# opened a window via raw GLFW calls directly -- separately from and
# before gfx::backend_native.cpp's own window/context creation existed --
# to verify the windowing/GL-context foundation in isolation. Retired
# once GLFW was removed (GLFW_REMOVAL_PLAN.md): windowing/context
# creation now lives only inside backend_native.cpp itself, so there's no
# longer a lower-level "raw" path to test separately, and
# mep-gfx-native-integration-smoke below already verifies the real
# gfx::InitWindow path end to end.)

# Integration smoke test: exercises the actual gfx:: facade (2D
# primitives, textures, text) against the native backend, not raw GL.
mep_add_gfx_native_smoke(mep-gfx-native-integration-smoke src/gfx/native_gfx_smoke_main.c)

# Audio lifecycle smoke test (device init, load, play/pause/resume,
# IsSoundPlaying, volume, unload) -- see gfx/native_audio_smoke_main.cpp.
mep_add_gfx_native_smoke(mep-gfx-native-audio-smoke src/gfx/native_audio_smoke_main.c)

# Microphone capture (audio_capture.h): its own
# small library rather than mep_c, so only what records audio links the
# platform audio stack -- AudioQueue/AVFoundation (audio_capture_macos.m),
# WASAPI (ole32) or ALSA. mep-audio-capture-test needs no microphone
# (resampler, WAV writer, segment writer) and runs under ctest;
# mep-audio-capture-smoke records from the real default input and prints
# peak/RMS per segment.
add_library(mep_audio_capture STATIC src/audio_capture.c)
target_compile_options(mep_audio_capture PRIVATE ${MEP_STRICT_FLAGS})
target_link_libraries(mep_audio_capture PUBLIC Threads::Threads)
if(APPLE)
    target_sources(mep_audio_capture PRIVATE src/audio_capture_macos.m)
    set_source_files_properties(src/audio_capture_macos.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(mep_audio_capture PUBLIC "-framework AudioToolbox" "-framework AVFoundation" "-framework Foundation")
elseif(WIN32)
    target_link_libraries(mep_audio_capture PUBLIC ole32)
elseif(MEP_AUDIO_LIB)
    target_link_libraries(mep_audio_capture PUBLIC ${MEP_AUDIO_LIB})
endif()
target_link_libraries(mep_core PUBLIC mep_audio_capture)
foreach(t mep-audio-capture-test mep-audio-capture-smoke)
    if(t STREQUAL "mep-audio-capture-test")
        add_executable(${t} EXCLUDE_FROM_ALL src/audio_capture_test.c)
    else()
        add_executable(${t} EXCLUDE_FROM_ALL src/audio_capture_smoke_main.c)
    endif()
    target_include_directories(${t} PRIVATE src)
    target_compile_options(${t} PRIVATE ${MEP_STRICT_FLAGS})
    target_link_libraries(${t} PRIVATE mep_audio_capture)
endforeach()
if(APPLE)
    # An embedded Info.plist with NSMicrophoneUsageDescription, so macOS can
    # show its permission prompt for the bare smoke-test binary.
    target_link_options(mep-audio-capture-smoke PRIVATE
        "LINKER:-sectcreate,__TEXT,__info_plist,${CMAKE_SOURCE_DIR}/scripts/audio-capture-smoke-Info.plist")
endif()

# Music-player decoder smoke test: decodes wav/mp3/flac/ogg via DecodeAudioFile
# (no audio device). Links the vendored-decoder lib + the WAV path directly.
add_executable(mep-music-decode-smoke EXCLUDE_FROM_ALL src/music_decode_smoke_main.c)
target_include_directories(mep-music-decode-smoke PRIVATE src)
target_link_libraries(mep-music-decode-smoke PRIVATE mep_audiodec)
target_compile_options(mep-music-decode-smoke PRIVATE ${MEP_STRICT_FLAGS})

# Music-player playback smoke test: the full decode -> LoadSoundFromPcm ->
# play/pause/resume path against the native ALSA backend (the same transport
# calls the pane's buttons make). Uses the gfx-native smoke scaffold, plus
# music_decode.c + the vendored-decoder lib.
mep_add_gfx_native_smoke(mep-music-playback-smoke src/gfx/native_music_playback_smoke_main.c)
target_link_libraries(mep-music-playback-smoke PRIVATE mep_audiodec)

# Model-import smoke test (Stage B8): loads a real model file and
# renders it, see gfx/native_model_smoke_main.cpp.
mep_add_gfx_native_smoke(mep-gfx-native-model-smoke src/gfx/native_model_smoke_main.c)
# 32-bit mesh indices (plans/CAD_FEM_PLAN.md Part 0.4): draws one indexed
# mesh with more than 65,536 vertices and checks the framebuffer for the
# specific scrambling a 16-bit index wraparound would produce. Nothing
# else in the tree builds a large indexed mesh -- every importer sidesteps
# indexing entirely -- so without this the widened type would be untested.
mep_add_gfx_native_smoke(mep-gfx-native-index32-smoke src/gfx/native_index32_smoke_main.c)

# The Part 0.6 vertical slice on screen: mesh -> solve -> colour -> draw,
# with a framebuffer check that the result really is a contour plot. The
# FEM units it uses are C now, in mep_c.
mep_add_gfx_native_smoke(mep-gfx-native-fem-smoke src/gfx/native_fem_smoke_main.c)

# Part B.5 on screen: B-rep solids tessellated and drawn. Catches what a
# volume check cannot -- a misplaced seam, a pinched pole, an inverted
# normal -- all of which are obvious in a picture and invisible in a number.
mep_add_gfx_native_smoke(mep-gfx-native-brep-smoke src/gfx/native_brep_smoke_main.c)
target_sources(mep-gfx-native-brep-smoke PRIVATE
    )

# BUILD_PERFORMANCE_PLAN.md Round 3: a production build only needs `mep`
# itself plus its two companion tools (mep-mcp, mep-collabd, both real
# deliverables users run directly -- not test infrastructure). Every test/
# smoke/benchmark binary below is marked EXCLUDE_FROM_ALL so a plain
# `cmake --build .`/`nix build` (the default `all` target) skips all of
# them, and collected into this one `tests` target instead so `just test`/
# `bench`/`test-gui` can build exactly what each of them needs in one
# `cmake --build . --target tests` (or an explicit smaller target list)
# rather than relying on `all` to have built everything as a side effect.
add_custom_target(tests)
add_dependencies(tests mep-base-test)
add_dependencies(tests mep-gfx-native-integration-smoke mep-gfx-native-audio-smoke mep-gfx-native-model-smoke
    mep-gfx-native-index32-smoke mep-gfx-native-fem-smoke mep-gfx-native-brep-smoke
    mep-music-decode-smoke mep-music-playback-smoke mep-audio-capture-test mep-audio-capture-smoke)

add_executable(mep ${MEP_UI_SOURCES} src/agent_ui_input.c)
if(WIN32)
    # Launch from Explorer/Start Menu without allocating a console window.
    # Keep the CRT's main entry point so argument parsing and initialization
    # still use the existing main(argc, argv), including headless commands.
    set_target_properties(mep PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MSVC)
        target_link_options(mep PRIVATE /ENTRY:mainCRTStartup)
    else()
        target_link_options(mep PRIVATE -Wl,--entry,mainCRTStartup)
    endif()
endif()
target_include_directories(mep PRIVATE src)
if(MEP_SOURCE_FALLBACKS)
    target_compile_definitions(mep PRIVATE MEP_SOURCE_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets")
endif()
target_compile_options(mep PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep PRIVATE ${MEP_SANITIZE_FLAGS})
function(mep_link_editor target)
    target_link_libraries(${target} PRIVATE mep_core)
    if(CMAKE_C_COMPILER_ID STREQUAL "TinyCC")
        # TinyCC scans archives once. Editor calls into mep_c introduce
        # callbacks into the editor before the grammar and mail libraries.
        target_link_libraries(${target} PRIVATE mep_c mep_core)
    endif()
endfunction()
mep_link_editor(mep)
install(TARGETS mep RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY help/ DESTINATION ${CMAKE_INSTALL_DATADIR}/mep/help
        FILES_MATCHING PATTERN "*.html")
install(FILES assets/mep-light.png assets/mep-dark.png
        DESTINATION ${CMAKE_INSTALL_DATADIR}/mep/assets)
# The bundled spell-check wordlist (SCOWL-derived; see
# third_party_licenses/SCOWL-wordlist-LICENSE.txt). Resolved at runtime by
# DashboardAssetPath("spell/en_US.words") (main.cpp) the same way the dashboard
# PNGs are -- installed here, or read from MEP_SOURCE_ASSETS_DIR in dev builds.
install(FILES assets/spell/en_US.words
        DESTINATION ${CMAKE_INSTALL_DATADIR}/mep/assets/spell)
# Same PCH as mep_core (defined above) -- main.cpp is the single largest
# translation unit in the whole project (~27k lines) and uses this same
# set of standard headers throughout.
if(EMSCRIPTEN)
    target_sources(mep PRIVATE src/collab_session.c)
endif()
if(APPLE)
    # agent_ui_input.h's macOS half: NSEvents posted to mep's own queue.
    target_sources(mep PRIVATE src/agent_ui_input_macos.m)
    set_source_files_properties(src/agent_ui_input_macos.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
endif()
# The fast profile ends here, before the helper executables and test suite.
if(MEP_FAST)
    target_sources(mep PRIVATE src/collab_session.c ${MEP_COLLAB_WEBSOCKET_SOURCE})
    return()
endif()
if(NOT EMSCRIPTEN AND NOT WIN32 AND NOT APPLE)
    # agent_ui_input.c's synthetic-input backend: XTest for injecting
    # mouse/keyboard events (the agent-control socket's "ui.*" methods,
    # main.cpp). X11::X11 already comes in transitively via mep_core's own
    # PUBLIC link above; listed again here for clarity since this file
    # uses it directly too.
    target_link_libraries(mep PRIVATE X11::Xtst X11::X11)
endif()

# Build/dev host tools (DEPENDENCY_REMOVAL_PLAN.md Phase 9): small C++
# replacements for the Python scripts the build, `just test` and the
# routine `just` recipes used to need, so Python is not required to build
# or test mep. All EXCLUDE_FROM_ALL -- the recipes build each on demand
# (`cmake --build build/native --target <tool>`). MEP_SOURCE_DIR
# is the default repository root the help tools read help/ and src/ from.
#   mep-check-help              `just help-check` / `just test` (was scripts/check_help.py)
#   mep-gen-reference-pages     `just help` (was scripts/gen_reference_pages.py)

#   mep-filter-compile-commands `just lint-cppcheck` (was scripts/filter_compile_commands.py)
add_executable(mep-gen-reference-pages EXCLUDE_FROM_ALL tools/gen_reference_pages.c)
target_compile_options(mep-gen-reference-pages PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-gen-reference-pages PRIVATE ${MEP_SANITIZE_FLAGS})
target_compile_definitions(mep-gen-reference-pages PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

add_executable(mep-check-help EXCLUDE_FROM_ALL tools/check_help.c)
target_compile_definitions(mep-check-help PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-check-help PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-check-help PRIVATE ${MEP_SANITIZE_FLAGS})
if(NOT WIN32)
    target_link_libraries(mep-check-help PRIVATE m)
endif()

add_executable(mep-filter-compile-commands EXCLUDE_FROM_ALL tools/filter_compile_commands.c)
target_compile_definitions(mep-filter-compile-commands PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-filter-compile-commands PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-filter-compile-commands PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-filter-compile-commands PRIVATE mep_c)
if(NOT WIN32)
    target_link_libraries(mep-filter-compile-commands PRIVATE m)
endif()

# Part K.4: writes the generated halves of the CAD/FEM reference into
# MEP_AGENT_API.md and help/cad-fem.org. Links the method table and
# nothing else, so `just cad-fem-docs` cannot fail for an unrelated
# reason.
add_executable(mep-cad-fem-docs EXCLUDE_FROM_ALL src/cad_fem_docs_main.c)
target_include_directories(mep-cad-fem-docs PRIVATE src)
target_compile_options(mep-cad-fem-docs PRIVATE ${MEP_STRICT_FLAGS})

# Dependency-free MCP bridge (see src/mcp_bridge.c's own top comment):
# a plain external client of mep's agent socket, same as `socat`, so it
# needs none of mep_core -- just json.h/persist.h/rpc_framing.h and POSIX
# sockets (plus the CAD/FEM method table its tool list is generated
# from). Skipped on Emscripten/Windows for the same reason agent_rpc.h's
# socket support itself is (see that header's own comment). Its live
# end-to-end test is mep-mcp-live-test, further down.
if(NOT EMSCRIPTEN AND NOT WIN32)
    add_executable(mep-mcp src/mcp_bridge.c)
    target_include_directories(mep-mcp PRIVATE src)
    # A C executable: the C driver does not link libm by itself.
    target_link_libraries(mep-mcp PRIVATE m)
    target_compile_options(mep-mcp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-mcp PRIVATE ${MEP_SANITIZE_FLAGS})
endif()

# mep's in-house TeX toolchain (plans/TEX_ENGINE_PLAN.md): the helper the
# `builtin` TeX backends run -- today `mep-tex pdf-to-png`, the in-house
# pdftoppm. Spawned out of mep's own bin directory (mep.bundled_tool, as
# mep-org-lsp below is), so it is built with mep (add_dependencies) and
# installed beside it. Its PDF side is the low-level stack mep-pdf-probe
# links, not the pdf_doc.h facade.
# mep's TeX engine itself (plans/TEX_ENGINE_PLAN.md): tex.web translated to
# C by tools/web2c (src/tex/gen/, regenerated by `just tex-gen`) on the
# hand-written runtime it calls. The generated files are built without
# mep's strict warnings, like the vendored decoders below: they are
# Pascal's integer arithmetic transcribed, so -Wconversion and friends
# would flag TeX's every line without pointing at anything to fix.
file(GLOB MEP_TEX_GEN_SOURCES CONFIGURE_DEPENDS src/tex/gen/*.c)
add_library(mep_tex_gen STATIC ${MEP_TEX_GEN_SOURCES})
target_include_directories(mep_tex_gen PUBLIC src PRIVATE src/tex/gen)
# Pascal's integers wrap where TeX lets them overflow (\advance past 2^31-1,
# an hbox wider than that): defined here, as the C++ build did in practice.
if(NOT MSVC)
    target_compile_options(mep_tex_gen PRIVATE -fwrapv)
endif()
add_library(mep_tex_engine STATIC src/tex/tex_runtime.c src/tex/tex_system.c src/tex/tex_resolver.c
    src/tex/tex_time.c src/tex/tex_etex.c src/tex/tex_microtype.c src/tex/tex_pdf.c src/tex/tex_regex.c src/tex/tex_pdf_out.c)
target_include_directories(mep_tex_engine PUBLIC src)
target_compile_options(mep_tex_engine PRIVATE ${MEP_STRICT_FLAGS})
target_link_libraries(mep_tex_engine PUBLIC mep_tex_gen)
# The C math library: C++ links brought it along with libstdc++; mep-tex is C now.
if(UNIX)
    target_link_libraries(mep_tex_engine PUBLIC m)
endif()
target_link_libraries(mep_tex_gen PUBLIC mep_tex_engine)

if(NOT EMSCRIPTEN)
    add_executable(mep-tex src/tex/tex_main.c src/tex/tex_compile.c src/tex/tex_bundle.c)
    target_include_directories(mep-tex PRIVATE src)
    target_compile_options(mep-tex PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-tex PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-tex PRIVATE mep_tex_engine)
    install(TARGETS mep-tex RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    # mep-tex's TeX bundle (`just tex-bundle` puts it in the build directory;
    # the flake installs its own): found at ../share/mep/tex beside mep-tex.
    install(FILES "${CMAKE_BINARY_DIR}/tex-bundle.mtb" DESTINATION ${CMAKE_INSTALL_DATADIR}/mep/tex OPTIONAL)
    add_dependencies(mep mep-tex)
endif()
# The TeX switch's command table (tex/tex_backend.c, in mep_c) driven directly.
add_executable(mep-tex-backend-test EXCLUDE_FROM_ALL src/tex/tex_backend_test.c)
target_include_directories(mep-tex-backend-test PRIVATE src)
target_compile_options(mep-tex-backend-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-tex-backend-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-tex-backend-test)

# mep's own org-mode language server (src/org_lsp_server.c + the pure
# analysis half in src/org_lsp.c, in mep_c). Like mep-mcp above it needs none of
# mep_core -- just json.h/rpc_framing.h plus org_doc.c's outline reader
# -- and it is built by default rather than EXCLUDE_FROM_ALL because
# kBuiltinLsp's `org_ls` registry entry spawns it out of mep's own bin
# directory (mep.bundled_tool / l_bundled_tool, lua_env.cpp), so a `mep`
# without it sitting beside it silently has no org diagnostics. Skipped on
# Emscripten, which cannot spawn a subprocess at all (the whole LSP client
# is inert there).
if(NOT EMSCRIPTEN)
    add_executable(mep-org-lsp src/org_lsp_server.c)
    target_include_directories(mep-org-lsp PRIVATE src)
    # A C executable: the C driver does not link libm by itself (org_doc.c's ceilf).
    if(UNIX)
        target_link_libraries(mep-org-lsp PRIVATE m)
    endif()
    target_compile_options(mep-org-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-org-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-org-lsp)
endif()

# The org language server's analysis half (diagnostics, completion, hover,
# symbols, folding, definition) driven directly -- no process, no JSON-RPC
# client. Same CHECK()-based shape as mep-org-doc-test.
add_executable(mep-org-lsp-test EXCLUDE_FROM_ALL src/org_lsp_test.c)
target_include_directories(mep-org-lsp-test PRIVATE src)
target_compile_options(mep-org-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-org-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-org-lsp-test)

# mep's own mepml language server (src/mepml_lsp_server.c on the wire,
# the analysis in mepml_lsp.c over mepml_doc.c's parser -- the same one
# the editor renders from). Same deal as mep-org-lsp above: no mep_core, no
# raylib, built by default because kBuiltinLsp's `mepml_ls` entry spawns it
# out of mep's own bin directory. org_lsp.c (mep_c) comes along for its babel
# language and header-argument vocabularies (code block completion).
if(NOT EMSCRIPTEN)
    add_executable(mep-mepml-lsp src/mepml_lsp_server.c)
    target_include_directories(mep-mepml-lsp PRIVATE src)
    # A C executable: the C driver does not link libm by itself (mepml_doc's ceil, lroundf).
    if(UNIX)
        target_link_libraries(mep-mepml-lsp PRIVATE m)
    endif()
    target_compile_options(mep-mepml-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-mepml-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-mepml-lsp)
endif()

# Its analysis half driven directly, the same CHECK()-based shape as
# mep-org-lsp-test.
add_executable(mep-mepml-lsp-test EXCLUDE_FROM_ALL src/mepml_lsp_test.c)
target_include_directories(mep-mepml-lsp-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep-mepml-lsp-test PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml")
target_compile_options(mep-mepml-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-lsp-test)

# mep's own R language server (src/r_lsp_server.c on the wire, with the
# analysis in r_lsp.c, the hand-written R reader in r_lsp_parse.c, the
# curated signature/documentation tables in r_lsp_vocab.c and the
# generated base-R name list in r_lsp_base_names.c). Same deal as
# mep-org-lsp above: no mep_core, no raylib, built by default because
# kBuiltinLsp's `r_ls` entry spawns it out of mep's own bin directory.
#
# Analysis runs without R installed. The wire server optionally reads installed
# package help through Rscript; generated base names and curated docs still work
# without it, and the build itself needs no R.
if(NOT EMSCRIPTEN)
    add_executable(mep-r-lsp src/r_lsp_server.c src/r_lsp_help.c)
    target_include_directories(mep-r-lsp PRIVATE src)
    target_compile_options(mep-r-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-r-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-r-lsp)
endif()

# The R language server's analysis half (the parser, then diagnostics,
# completion, hover, symbols, folding, definition, references and
# signature help) driven directly -- no process, no JSON-RPC client.
add_executable(mep-r-lsp-test EXCLUDE_FROM_ALL src/r_lsp_test.c)
target_include_directories(mep-r-lsp-test PRIVATE src)
target_compile_options(mep-r-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-r-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-r-lsp-test)

# mep's own Python language server: the wire half (src/python_lsp_server.c)
# over the analysis half (src/python_lsp.c), its baked-in standard-library
# vocabulary (src/python_lsp_vocab.c) and the tokenizer/parser under both
# (src/python_ast.c). Same reasoning as mep-org-lsp above, point for
# point: no mep_core, built by default rather than EXCLUDE_FROM_ALL because
# kBuiltinLsp's `python_ls` entry spawns it out of mep's own bin directory,
# and skipped on Emscripten, which cannot spawn a subprocess at all.
if(NOT EMSCRIPTEN)
    add_executable(mep-python-lsp src/python_lsp_server.c
        src/python_lsp_responses.c src/python_lsp_interpreter.c src/python_lsp_external.c)
    target_include_directories(mep-python-lsp PRIVATE src)
    target_compile_options(mep-python-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-python-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-python-lsp)
endif()

# The Python language server's parser and analysis halves driven directly --
# no process, no JSON-RPC client, no Python installation. Same CHECK()-based
# shape as mep-org-lsp-test.
add_executable(mep-python-lsp-test EXCLUDE_FROM_ALL src/python_lsp_test.c)
target_include_directories(mep-python-lsp-test PRIVATE src)
target_compile_options(mep-python-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-python-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-python-lsp-test)

# The auto-indent policy (src/indent.c) driven directly -- pure string->string
# helpers, no mep_core, no editor, no display. Same CHECK()-based shape.
add_executable(mep-indent-test EXCLUDE_FROM_ALL src/indent_test.c)
target_include_directories(mep-indent-test PRIVATE src)
target_compile_options(mep-indent-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-indent-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-indent-test)

# The ctest parsing behind the Tests sidebar (src/test_runner.c): pure
# string functions, checked against verbatim ctest output. No mep_core.
add_executable(mep-test-runner-test EXCLUDE_FROM_ALL src/test_runner_test.c)
target_include_directories(mep-test-runner-test PRIVATE src)
target_compile_options(mep-test-runner-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-test-runner-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-test-runner-test)

# The syntax-highlighting queries (src/treesitter_queries.h) and the span
# pipeline TreesitterHighlight runs them through: which capture each token ends
# up wearing, per language. Uses the C highlighter and compiled-in grammars.
add_executable(mep-treesitter-test EXCLUDE_FROM_ALL src/treesitter_test.c)
target_include_directories(mep-treesitter-test PRIVATE src third_party/tree-sitter/include)
target_link_libraries(mep-treesitter-test PRIVATE tree_sitter ${TS_GRAMMAR_LIBS})
target_compile_options(mep-treesitter-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-treesitter-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-treesitter-test)

# --- CAD kernel + FEM foundations (plans/CAD_FEM_PLAN.md Part 0) ------------
# All four are pure CPU with no backend at all -- no gfx, no X11, no GL -- so
# unlike mep-model3d-doc-test they link nothing but their own sources.

# Part 0.1: the double-precision math core.
add_executable(mep-cad-math-test EXCLUDE_FROM_ALL src/cad_math_test.c)
target_include_directories(mep-cad-math-test PRIVATE src)
target_compile_options(mep-cad-math-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-math-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-math-test)

# Part 0.2: exact geometric predicates. Inherits the -ffp-contract=off
# source property set above, and PredicatesSelfTest() fails loudly at
# startup if it is ever lost.
add_executable(mep-cad-predicates-test EXCLUDE_FROM_ALL src/cad_predicates_test.c)
target_include_directories(mep-cad-predicates-test PRIVATE src)
target_compile_options(mep-cad-predicates-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-predicates-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-predicates-test)

# Part A.2/A.3: the B-spline and NURBS engine -- knot vectors, basis
# functions, evaluation, the shape-preserving operations and fitting.
add_executable(mep-cad-nurbs-test EXCLUDE_FROM_ALL src/cad_nurbs_test.c)
target_include_directories(mep-cad-nurbs-test PRIVATE src)
target_compile_options(mep-cad-nurbs-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-nurbs-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-nurbs-test)

# Part A.1/A.5: the curve interface, the analytic families, and point
# inversion.
add_executable(mep-cad-curve-test EXCLUDE_FROM_ALL src/cad_curve_test.c
    )
target_include_directories(mep-cad-curve-test PRIVATE src)
target_compile_options(mep-cad-curve-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-curve-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-curve-test)

# Part A.1/A.3/A.4: the surface interface, the analytic families, the
# derived surfaces and the loft/sweep construction operations.
add_executable(mep-cad-surface-test EXCLUDE_FROM_ALL src/cad_surface_test.c
    )
target_include_directories(mep-cad-surface-test PRIVATE src)
target_compile_options(mep-cad-surface-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-surface-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-surface-test)

# Part A.6: mass properties by the divergence theorem -- the volume check
# every later operation is verified against.
add_executable(mep-cad-mass-test EXCLUDE_FROM_ALL src/cad_mass_test.c
    )
target_include_directories(mep-cad-mass-test PRIVATE src)
target_compile_options(mep-cad-mass-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-mass-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-mass-test)

# Part B: the boundary representation -- topology, p-curves, the validity
# checker, tessellation and persistent naming. Links cad_predicates.cpp
# because the tessellator's Delaunay runs on the exact predicates.
add_executable(mep-cad-topology-test EXCLUDE_FROM_ALL src/cad_topology_test.c
    )
target_include_directories(mep-cad-topology-test PRIVATE src)
target_compile_options(mep-cad-topology-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-topology-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-topology-test)

# Part C.1/C.2 plus the classification third of C.4: curve-curve and
# curve-surface intersection, the analytic surface-surface table, and
# point-in-solid classification by ray parity.
add_executable(mep-cad-intersect-test EXCLUDE_FROM_ALL src/cad_intersect_test.c
    )
target_include_directories(mep-cad-intersect-test PRIVATE src)
target_compile_options(mep-cad-intersect-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-intersect-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-intersect-test)

# Part C.4/C.5: boolean operations -- imprint, classify, stitch -- and the
# algebraic identities they have to satisfy.
add_executable(mep-cad-boolean-test EXCLUDE_FROM_ALL src/cad_boolean_test.c
    )
target_include_directories(mep-cad-boolean-test PRIVATE src)
target_compile_options(mep-cad-boolean-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-boolean-test PRIVATE ${MEP_SANITIZE_FLAGS})
set_source_files_properties(src/cad_predicates.c PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
add_dependencies(tests mep-cad-boolean-test)

# Part D: the sketcher -- 2D geometry, the constraint solver, its
# diagnosis, and profile extraction.
add_executable(mep-cad-sketch-test EXCLUDE_FROM_ALL src/cad_sketch_test.c
    )
target_include_directories(mep-cad-sketch-test PRIVATE src)
target_compile_options(mep-cad-sketch-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-sketch-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-sketch-test)

# Part E.1/E.2: the feature tree and the sketch-based features -- extrude,
# revolve and loft, each with its boolean variants.
add_executable(mep-cad-feature-test EXCLUDE_FROM_ALL src/cad_feature_test.c
    )
target_include_directories(mep-cad-feature-test PRIVATE src)
target_compile_options(mep-cad-feature-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-feature-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-feature-test)

# Part E.4: offset, draft, shell and thicken.
add_executable(mep-cad-modify-test EXCLUDE_FROM_ALL src/cad_modify_test.c
    )
target_include_directories(mep-cad-modify-test PRIVATE src)
target_compile_options(mep-cad-modify-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-modify-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-modify-test)

# Part E.5: patterns and transforms.
add_executable(mep-cad-pattern-test EXCLUDE_FROM_ALL src/cad_pattern_test.c
    )
target_include_directories(mep-cad-pattern-test PRIVATE src)
target_compile_options(mep-cad-pattern-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-pattern-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-pattern-test)

# Part E.6: datums and assemblies.
add_executable(mep-cad-assembly-test EXCLUDE_FROM_ALL src/cad_assembly_test.c
    )
target_include_directories(mep-cad-assembly-test PRIVATE src)
target_compile_options(mep-cad-assembly-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-assembly-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-assembly-test)

# Part F.1: the native .mepcad document.
add_executable(mep-cad-doc-test EXCLUDE_FROM_ALL src/cad_doc_test.c
    )
target_include_directories(mep-cad-doc-test PRIVATE src)
target_compile_options(mep-cad-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-doc-test)

# Parts F.2 and F.3: STEP read and write.
add_executable(mep-cad-step-test EXCLUDE_FROM_ALL src/cad_step_test.c
    )
target_include_directories(mep-cad-step-test PRIVATE src)
target_compile_options(mep-cad-step-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-step-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-step-test)

# Part F.4: STL/OBJ/glTF export, DXF both ways, IGES in, drawing views.
add_executable(mep-cad-exchange-test EXCLUDE_FROM_ALL src/cad_exchange_test.c
    )
target_include_directories(mep-cad-exchange-test PRIVATE src)
target_compile_options(mep-cad-exchange-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-exchange-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-exchange-test)

# Part G: the mesher.
add_executable(mep-fem-mesh-test EXCLUDE_FROM_ALL src/fem_mesh_test.c)
target_include_directories(mep-fem-mesh-test PRIVATE src)
target_compile_options(mep-fem-mesh-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-mesh-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-mesh-test)

# Part H.1: the element library, held to the identities an element obeys.
add_executable(mep-fem-elem-test EXCLUDE_FROM_ALL src/fem_elem_test.c)
target_include_directories(mep-fem-elem-test PRIVATE src)
target_compile_options(mep-fem-elem-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-elem-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-elem-test)

# Part H.2: the analysis model, bound to named CAD faces rather than to
# node numbers. Links the CAD side because that is the whole point.
add_executable(mep-fem-study-test EXCLUDE_FROM_ALL src/fem_study_test.c
    )
target_include_directories(mep-fem-study-test PRIVATE src)
target_compile_options(mep-fem-study-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-study-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-study-test)

# Part H.3: assembly -- the symbolic pattern, the numeric fill, and the
# three ways a constraint can be applied.
add_executable(mep-fem-assemble-test EXCLUDE_FROM_ALL src/fem_assemble_test.c
    )
target_include_directories(mep-fem-assemble-test PRIVATE src)
target_compile_options(mep-fem-assemble-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-assemble-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-assemble-test)

# Part H.6: linear static, verified against a manufactured solution.
add_executable(mep-fem-static-test EXCLUDE_FROM_ALL src/fem_static_test.c
    )
target_include_directories(mep-fem-static-test PRIVATE src)
target_compile_options(mep-fem-static-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-static-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-static-test)

add_executable(mep-fem-result-test EXCLUDE_FROM_ALL src/fem_result_test.c
    )
target_include_directories(mep-fem-result-test PRIVATE src)
target_compile_options(mep-fem-result-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-result-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-result-test)

add_executable(mep-fem-adapt-test EXCLUDE_FROM_ALL src/fem_adapt_test.c)
target_include_directories(mep-fem-adapt-test PRIVATE src)
target_compile_options(mep-fem-adapt-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-adapt-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-adapt-test)

add_executable(mep-fem-nafems-test EXCLUDE_FROM_ALL src/fem_nafems_test.c
    )
target_include_directories(mep-fem-nafems-test PRIVATE src)
target_compile_options(mep-fem-nafems-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-nafems-test PRIVATE ${MEP_SANITIZE_FLAGS})
if(UNIX)
    target_link_libraries(mep-fem-nafems-test PRIVATE m)
endif()
add_dependencies(tests mep-fem-nafems-test)


add_executable(mep-cad-fem-api-test EXCLUDE_FROM_ALL src/cad_fem_api_test.c
    )
target_include_directories(mep-cad-fem-api-test PRIVATE src)
target_compile_options(mep-cad-fem-api-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-fem-api-test PRIVATE ${MEP_SANITIZE_FLAGS})
# So the documentation check can find MEP_AGENT_API.md and help/ wherever
# the build tree happens to be.
target_compile_definitions(mep-cad-fem-api-test PRIVATE MEP_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
add_dependencies(tests mep-cad-fem-api-test)



add_executable(mep-fem-render-test EXCLUDE_FROM_ALL src/fem_render_test.c
    )
target_include_directories(mep-fem-render-test PRIVATE src)
target_compile_options(mep-fem-render-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-render-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-render-test)

add_executable(mep-nafems-examples EXCLUDE_FROM_ALL src/nafems_examples_main.c)
target_include_directories(mep-nafems-examples PRIVATE src)
target_compile_options(mep-nafems-examples PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-nafems-examples PRIVATE ${MEP_SANITIZE_FLAGS})
if(UNIX)
    target_link_libraries(mep-nafems-examples PRIVATE m)
endif()

add_executable(mep-view-scene-test EXCLUDE_FROM_ALL src/view_scene_test.c
    )
target_include_directories(mep-view-scene-test PRIVATE src)
target_compile_options(mep-view-scene-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-view-scene-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-view-scene-test)

add_executable(mep-fem-movie-test EXCLUDE_FROM_ALL src/fem_movie_test.c
    )
target_include_directories(mep-fem-movie-test PRIVATE src)
target_compile_options(mep-fem-movie-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-movie-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-movie-test)

add_executable(mep-fem-report-test EXCLUDE_FROM_ALL src/fem_report_test.c
    )
target_include_directories(mep-fem-report-test PRIVATE src)
target_compile_options(mep-fem-report-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-report-test PRIVATE ${MEP_SANITIZE_FLAGS})
if(UNIX)
    target_link_libraries(mep-fem-report-test PRIVATE m)
endif()
add_dependencies(tests mep-fem-report-test)




# Part I.1: steady-state heat conduction.
add_executable(mep-fem-thermal-test EXCLUDE_FROM_ALL src/fem_thermal_test.c)
target_include_directories(mep-fem-thermal-test PRIVATE src)
target_compile_options(mep-fem-thermal-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-thermal-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-thermal-test)

# Part I.3: thermal-structural coupling, and the field mapping it needs.
add_executable(mep-fem-couple-test EXCLUDE_FROM_ALL src/fem_couple_test.c
    )
target_include_directories(mep-fem-couple-test PRIVATE src)
target_compile_options(mep-fem-couple-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-couple-test PRIVATE ${MEP_SANITIZE_FLAGS})
if(UNIX)
    target_link_libraries(mep-fem-couple-test PRIVATE m)
endif()
add_dependencies(tests mep-fem-couple-test)

# Part I.4: modal analysis.
add_executable(mep-fem-modal-test EXCLUDE_FROM_ALL src/fem_modal_test.c)
target_include_directories(mep-fem-modal-test PRIVATE src)
target_compile_options(mep-fem-modal-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-modal-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-modal-test)

# Parts I.6 to I.8: nonlinearity and contact.
add_executable(mep-fem-nonlinear-test EXCLUDE_FROM_ALL src/fem_nonlinear_test.c)
target_include_directories(mep-fem-nonlinear-test PRIVATE src)
target_compile_options(mep-fem-nonlinear-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-nonlinear-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-nonlinear-test)

# Part H.6: the cross-check against CalculiX. Needs CalculiX, so it takes
# the path as an argument and is not part of `tests`, same as the mesher's
# Gmsh comparison.
add_executable(mep-fem-static-compare-test EXCLUDE_FROM_ALL src/fem_static_compare_test.c
    )
target_include_directories(mep-fem-static-compare-test PRIVATE src)
target_compile_options(mep-fem-static-compare-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-static-compare-test PRIVATE ${MEP_SANITIZE_FLAGS})
if(UNIX)
    target_link_libraries(mep-fem-static-compare-test PRIVATE m)
endif()

# Part G.7: the same bodies meshed by Gmsh, for a second opinion. Needs
# Gmsh on the machine, so it takes the path to it as an argument and is
# not part of `tests` -- the same arrangement the live tests use.
add_executable(mep-fem-mesh-compare-test EXCLUDE_FROM_ALL src/fem_mesh_compare_test.c
    )
target_include_directories(mep-fem-mesh-compare-test PRIVATE src)
target_compile_options(mep-fem-mesh-compare-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-mesh-compare-test PRIVATE ${MEP_SANITIZE_FLAGS})
if(UNIX)
    target_link_libraries(mep-fem-mesh-compare-test PRIVATE m)
endif()

# Part 0.3: sparse linear algebra. Links cad_math.cpp only for the dense
# cross-check the test does against it.
add_executable(mep-num-sparse-test EXCLUDE_FROM_ALL src/num_sparse_test.c)
target_include_directories(mep-num-sparse-test PRIVATE src)
target_compile_options(mep-num-sparse-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-num-sparse-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-num-sparse-test)

# Part 0.6: the linear static solver, including the element patch test.
add_executable(mep-fem-test EXCLUDE_FROM_ALL src/fem_test.c)
target_include_directories(mep-fem-test PRIVATE src)
target_compile_options(mep-fem-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-test PRIVATE ${MEP_SANITIZE_FLAGS})
if(UNIX)
    target_link_libraries(mep-fem-test PRIVATE m)
endif()
add_dependencies(tests mep-fem-test)

# Part 0.5: the mep-fem solver binary. Built by default (not
# EXCLUDE_FROM_ALL) because the editor spawns it out of its own bin
# directory, exactly as it does the language servers; and skipped on
# Emscripten, which has no subprocesses -- same reasoning as those targets.
if(NOT EMSCRIPTEN)
    add_executable(mep-fem src/fem_server.c)
    target_include_directories(mep-fem PRIVATE src)
    # A C executable: the C driver does not link libm by itself (fem_solve.c's sqrt).
    if(UNIX)
        target_link_libraries(mep-fem PRIVATE m)
    endif()
    target_compile_options(mep-fem PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-fem PRIVATE ${MEP_SANITIZE_FLAGS})
endif()

# mep's own C++ language server: the wire half (src/cpp_lsp_server.c) over
# the C index, diagnostics and features in mep_c, its vocabulary (src/cpp_lsp_vocab.c plus the
# generated src/cpp_lsp_std_names.c, which scripts/gen_cpp_std_names.sh
# refreshes from the real standard headers) and the front end under all of it
# in src/cpp_frontend.c.
# Same reasoning as mep-python-lsp above, point for point: no mep_core, built
# by default rather than EXCLUDE_FROM_ALL because kBuiltinLsp's `cpp_ls` entry
# spawns it out of mep's own bin directory, and skipped on Emscripten, which
# cannot spawn a subprocess at all.
if(NOT EMSCRIPTEN)
    add_executable(mep-cpp-lsp src/cpp_lsp_server.c src/cpp_lsp_server_analysis.c)
    target_include_directories(mep-cpp-lsp PRIVATE src)
    target_compile_options(mep-cpp-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-cpp-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-cpp-lsp)
endif()

# The C++ language server's front end and analysis halves driven directly --
# no process, no JSON-RPC client, no compiler. Same CHECK()-based shape as
# mep-python-lsp-test.
add_executable(mep-cpp-lsp-test EXCLUDE_FROM_ALL src/cpp_lsp_test.c)
target_include_directories(mep-cpp-lsp-test PRIVATE src)
target_compile_options(mep-cpp-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cpp-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cpp-lsp-test)

# mep's own C language server links its C analysis, frontend and generated
# standard-library declarations from mep_c. The source tables are committed,
# so building mep does not need a compiler's headers to generate them.
# Same reasoning as mep-org-lsp above, point for point: no mep_core, built
# by default rather than EXCLUDE_FROM_ALL because kBuiltinLsp's `c_ls` entry
# spawns it out of mep's own bin directory, and skipped on Emscripten, which
# cannot spawn a subprocess at all.
if(NOT EMSCRIPTEN)
    add_executable(mep-c-lsp src/c_lsp_server.c src/c_lsp_server_responses.c)
    target_include_directories(mep-c-lsp PRIVATE src)
    target_compile_options(mep-c-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-c-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-c-lsp)
endif()

# The C language server's parser and analysis halves driven directly -- no
# process, no JSON-RPC client, no compiler. Same CHECK()-based shape as
# mep-org-lsp-test.
add_executable(mep-c-lsp-test EXCLUDE_FROM_ALL src/c_lsp_test.c)
target_include_directories(mep-c-lsp-test PRIVATE src)
target_compile_options(mep-c-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-c-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-c-lsp-test)

# mep's own Maxima language server: the wire half (src/maxima_lsp_server.c)
# over the C analysis in mep_c and the hand-written reader
# (src/maxima_parser.c -- Pratt parser using Maxima's own
# binding powers), the prose vocabulary (src/maxima_lsp_vocab.c) and the
# generated name/signature table (src/maxima_lsp_builtin_names.c, produced
# by scripts/gen_maxima_names.py from a real Maxima's documentation index and
# committed, so building mep never needs Maxima installed). Same reasoning as
# mep-org-lsp above, point for point: no mep_core, built by default rather
# than EXCLUDE_FROM_ALL because kBuiltinLsp's `maxima_ls` entry spawns it out
# of mep's own bin directory, and skipped on Emscripten, which cannot spawn a
# subprocess at all.
if(NOT EMSCRIPTEN)
    add_executable(mep-maxima-lsp src/maxima_lsp_server.c)
    target_include_directories(mep-maxima-lsp PRIVATE src)
    target_compile_options(mep-maxima-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-maxima-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-maxima-lsp)
endif()

# The Maxima language server's reader and analysis halves driven directly --
# no process, no JSON-RPC client, no Maxima. Same CHECK()-based shape as
# mep-org-lsp-test.
add_executable(mep-maxima-lsp-test EXCLUDE_FROM_ALL src/maxima_lsp_test.c)
target_include_directories(mep-maxima-lsp-test PRIVATE src)
target_compile_options(mep-maxima-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-maxima-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-maxima-lsp-test)

# mep's own Common Lisp language server and linter: the wire half
# (src/lisp_lsp_server.c, which is also `mep-lisp-lsp --lint FILE...`)
# over the C analyzer, the hand-written standard
# reader under both (src/lisp_reader.c), the indenter shared with the
# editor's Enter key (src/lisp_indent.c), the prose vocabulary
# (src/lisp_lsp_vocab.c) and the generated COMMON-LISP symbol table
# (src/lisp_lsp_cl_names.c, produced by scripts/gen_cl_names.py from a
# live SBCL and committed, so building mep never needs a Lisp). Same
# reasoning as mep-maxima-lsp above: no mep_core, built by default because
# kBuiltinLsp's `lisp_ls` entry spawns it out of mep's own bin directory,
# skipped on Emscripten.
if(NOT EMSCRIPTEN)
    add_executable(mep-lisp-lsp src/lisp_lsp_server.c)
    target_link_libraries(mep-lisp-lsp PRIVATE mep_c)
    target_include_directories(mep-lisp-lsp PRIVATE src)
    target_compile_options(mep-lisp-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-lisp-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-lisp-lsp)
endif()

# The Common Lisp reader, indenter and analysis halves driven directly --
# no process, no JSON-RPC client, no Lisp. Same CHECK()-based shape as
# mep-maxima-lsp-test.
add_executable(mep-lisp-lsp-test EXCLUDE_FROM_ALL src/lisp_lsp_test.c)
target_include_directories(mep-lisp-lsp-test PRIVATE src)
target_compile_options(mep-lisp-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-lisp-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-lisp-lsp-test)

# mep's own Bash language server and linter: the wire half
# (src/bash_lsp_server.c, also `mep-bash-lsp --lint FILE...`) over the
# analysis half (src/bash_lsp*.c) and a hand-written Bash parser
# (src/bash_parse.c) whose syntax errors agree with `bash -n`. Same
# reasoning as mep-lisp-lsp above: no mep_core, built by default because
# kBuiltinLsp's `bash_ls` entry spawns it out of mep's own bin directory,
# skipped on Emscripten.
set(MEP_BASH_LSP_SOURCES src/bash_lsp.c src/bash_lsp_diagnostics.c src/bash_lsp_completion.c
    src/bash_lsp_index.c src/indexed_lsp_text.c ${MEP_BASH_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-bash-lsp src/bash_lsp_server.c src/bash_lsp_server_analysis.c ${MEP_BASH_LSP_SOURCES})
    target_include_directories(mep-bash-lsp PRIVATE src)
    target_compile_options(mep-bash-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-bash-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-bash-lsp)
endif()

# The Bash parser and analysis driven directly: no process, no client, no
# bash. Same CHECK()-based shape as mep-lisp-lsp-test.
add_executable(mep-bash-lsp-test EXCLUDE_FROM_ALL src/bash_lsp_test.c ${MEP_BASH_LSP_SOURCES})
target_include_directories(mep-bash-lsp-test PRIVATE src)
target_compile_options(mep-bash-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-bash-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-bash-lsp-test)

# mep's own SQL language server and linter (SQLite's dialect): the wire
# half (src/sql_lsp_server.c, also `mep-sql-lsp --lint FILE...` and
# `--describe NAME`) over the analysis half (src/sql_lsp*.c) and a
# hand-written SQLite parser (src/sql_lex.c, src/sql_parse.c) whose
# syntax errors are sqlite3_prepare's own (tools/sql_parse_check.py).
# Same reasoning as mep-bash-lsp above: no mep_core, built by default
# because kBuiltinLsp's `sql_ls` entry spawns it, skipped on Emscripten.
set(MEP_SQL_LSP_SOURCES ${MEP_SQL_FORMAT_SOURCES} src/indexed_lsp_text.c
    src/sql_lsp_analysis.c src/sql_lsp_index_core.c src/sql_lsp_features.c src/sql_lsp_completion.c
    src/sql_lsp_objects.c src/sql_lsp_vocab.c src/sql_lsp_names.c)
if(NOT EMSCRIPTEN)
    add_executable(mep-sql-lsp src/sql_lsp_server.c src/sql_lsp_server_bridge.c ${MEP_SQL_LSP_SOURCES})
    target_include_directories(mep-sql-lsp PRIVATE src)
    target_compile_options(mep-sql-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-sql-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-sql-lsp)
endif()

# The SQL parser and analysis driven directly: no process, no client, no
# SQLite.
add_executable(mep-sql-lsp-test EXCLUDE_FROM_ALL src/sql_lsp_test.c ${MEP_SQL_LSP_SOURCES})
target_include_directories(mep-sql-lsp-test PRIVATE src)
target_compile_options(mep-sql-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-sql-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-sql-lsp-test)

# mep's own Lua language server and linter: the wire half
# (src/lua_lsp_server.c, also `mep-lua-lsp --lint FILE...`) over the
# analysis half (src/lua_lsp.c, in mep_c). Same reasoning as mep-nix-lsp above.
if(NOT EMSCRIPTEN)
    add_executable(mep-lua-lsp src/lua_lsp_server.c)
    target_include_directories(mep-lua-lsp PRIVATE src)
    # A C executable: the C driver does not link libm by itself (the formatter's and the JSON writer's maths).
    if(UNIX)
        target_link_libraries(mep-lua-lsp PRIVATE m)
    endif()
    target_compile_options(mep-lua-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-lua-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-lua-lsp)
endif()

add_executable(mep-lua-lsp-test EXCLUDE_FROM_ALL src/lua_lsp_test.c)
target_include_directories(mep-lua-lsp-test PRIVATE src)
target_compile_options(mep-lua-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-lua-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-lua-lsp-test)

# mep's own JavaScript language server and linter: the wire half
# (src/js_lsp_server.c, also `mep-js-lsp --lint FILE...`) over the
# analysis half (src/js_lsp.c diagnostics, js_lsp_scope.c scopes,
# js_lsp_features.c hover/completion/navigation, js_lsp_dts.c the
# declaration files of the modules a document loads; all in mep_c) on
# js_parse.h. Same reasoning as mep-nix-lsp above.
if(NOT EMSCRIPTEN)
    add_executable(mep-js-lsp src/js_lsp_server.c)
    target_include_directories(mep-js-lsp PRIVATE src)
    # A C executable: the C driver does not link libm by itself (the lints' and the JSON writer's maths).
    if(UNIX)
        target_link_libraries(mep-js-lsp PRIVATE m)
    endif()
    target_compile_options(mep-js-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-js-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-js-lsp)
endif()

add_executable(mep-js-lsp-test EXCLUDE_FROM_ALL src/js_lsp_test.c)
target_include_directories(mep-js-lsp-test PRIVATE src)
target_compile_options(mep-js-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-js-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-js-lsp-test)

# mep's own Scheme language server and linter: the wire half
# (src/indexed_lsp_server.c, also `mep-scheme-lsp --lint FILE...`) over the
# analysis half (src/scheme_lsp_analysis.c). Same reasoning as mep-nix-lsp above.
set(MEP_SCHEME_LSP_SOURCES src/scheme_reader.c src/scheme_lsp_analysis.c src/scheme_lsp_features.c
    src/scheme_lsp_modules.c src/scheme_lsp_symbols.c ${MEP_SCHEME_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-scheme-lsp src/indexed_lsp_server.c src/indexed_lsp_responses.c src/scheme_lsp_cli.c ${MEP_SCHEME_LSP_SOURCES})
    target_include_directories(mep-scheme-lsp PRIVATE src)
    target_compile_options(mep-scheme-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-scheme-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-scheme-lsp)
endif()

add_executable(mep-scheme-lsp-test EXCLUDE_FROM_ALL src/scheme_lsp_test.c ${MEP_SCHEME_LSP_SOURCES})
target_include_directories(mep-scheme-lsp-test PRIVATE src)
target_compile_options(mep-scheme-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-scheme-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-scheme-lsp-test)

# mep's own Fish language server and linter: the wire half
# The wire handlers and CLI sit over the native Fish analysis in mep_c.
if(NOT EMSCRIPTEN)
    add_executable(mep-fish-lsp src/fish_lsp_main.c src/fish_lsp_server.c)
    target_include_directories(mep-fish-lsp PRIVATE src)
    target_compile_options(mep-fish-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-fish-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-fish-lsp PRIVATE mep_c)
    mep_install_lsp(mep-fish-lsp)
endif()

add_executable(mep-fish-lsp-test EXCLUDE_FROM_ALL src/fish_lsp_test.c)
target_include_directories(mep-fish-lsp-test PRIVATE src)
target_compile_options(mep-fish-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fish-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-fish-lsp-test PRIVATE mep_c)
add_dependencies(tests mep-fish-lsp-test)

# mep's own Fortran language server and linter: the wire half
# (src/fortran_lsp_server.c, also `mep-fortran-lsp --lint FILE...` and
# `--gfortran-check FILE...`) over the analysis half (src/fortran_lsp_document.c)
# and mep's Fortran reader (src/fortran_parse*.c: free and fixed form,
# the preprocessor model). Same reasoning as mep-nix-lsp.
set(MEP_FORTRAN_LSP_SOURCES src/fortran_lsp_call.c src/fortran_lsp_complete.c src/fortran_lsp_decl.c src/fortran_lsp_diagnostics.c src/fortran_lsp_document.c src/fortran_lsp_doc.c src/fortran_lsp_format.c src/fortran_lsp_indexes.c src/fortran_lsp_lint.c src/fortran_lsp_lookup.c src/fortran_lsp_members.c src/fortran_lsp_model.c src/fortran_lsp_name_index.c src/fortran_lsp_outline.c src/fortran_lsp_query.c src/fortran_lsp_refs.c src/fortran_lsp_render.c src/fortran_lsp_resolve.c src/fortran_lsp_scope.c src/fortran_lsp_symbols.c src/fortran_lsp_text.c src/fortran_lsp_use.c src/fortran_lsp_workspace.c src/fortran_lsp_module_files.c src/fortran_lsp_module_index.c src/fortran_lsp_vocab.c src/fortran_parse_tokens.c src/fortran_parse_condition.c src/fortran_parse_assembly.c
    src/fortran_parse_decl.c src/fortran_parse_dispatch.c src/fortran_parse_entities.c src/fortran_parse_expr.c src/fortran_parse_fixed.c src/fortran_parse_flow.c src/fortran_parse_pass.c src/fortran_parse_reader.c src/fortran_parse_references.c src/fortran_parse_source.c src/fortran_parse_statement.c src/fortran_parse_structure.c src/fortran_parse_unit.c src/fortran_stmt_kinds.c ${MEP_FORTRAN_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-fortran-lsp src/fortran_lsp_main.c src/fortran_lsp_wire.c src/fortran_lsp_wire_results.c src/fortran_lsp_server.c ${MEP_FORTRAN_LSP_SOURCES})
    target_include_directories(mep-fortran-lsp PRIVATE src)
    target_compile_options(mep-fortran-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-fortran-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-fortran-lsp)
endif()

add_executable(mep-fortran-lsp-test EXCLUDE_FROM_ALL src/fortran_lsp_test_support.c src/fortran_lsp_test_workspace.c ${MEP_FORTRAN_LSP_SOURCES})
target_include_directories(mep-fortran-lsp-test PRIVATE src)
target_compile_options(mep-fortran-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fortran-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fortran-lsp-test)

# mep's own Tcl language server and linter: the wire half
# (src/tcl_lsp_server.c, also `mep-tcl-lsp --lint FILE...`) over the
# analysis half (src/tcl_lsp.c). Same reasoning as mep-nix-lsp above.
set(MEP_TCL_LSP_SOURCES src/tcl_lsp_cli.c src/tcl_lsp.c src/tcl_lsp_responses.c)
if(NOT EMSCRIPTEN)
    add_executable(mep-tcl-lsp src/tcl_lsp_server.c ${MEP_TCL_LSP_SOURCES})
    target_include_directories(mep-tcl-lsp PRIVATE src)
    target_compile_options(mep-tcl-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-tcl-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-tcl-lsp)
endif()

add_executable(mep-tcl-lsp-test EXCLUDE_FROM_ALL src/tcl_lsp_test.c ${MEP_TCL_LSP_SOURCES})
target_include_directories(mep-tcl-lsp-test PRIVATE src)
target_compile_options(mep-tcl-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-tcl-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-tcl-lsp-test)

# mep's own Octave language server and linter: the wire half
# (src/octave_lsp_server.c, also `mep-octave-lsp --lint FILE...` and
# `--octave-check FILE...`) over the C analysis modules, the
# Octave reader (src/octave_parser.c) and the generated vocabulary.
if(NOT EMSCRIPTEN)
    add_executable(mep-octave-lsp src/octave_lsp_server.c src/octave_lsp_cli.c src/octave_lsp_responses.c)
    target_include_directories(mep-octave-lsp PRIVATE src)
    target_compile_options(mep-octave-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-octave-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-octave-lsp)
endif()

add_executable(mep-octave-lsp-test EXCLUDE_FROM_ALL src/octave_lsp_test.c)
target_include_directories(mep-octave-lsp-test PRIVATE src)
target_compile_options(mep-octave-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-octave-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-octave-lsp-test)

# mep's own Julia language server and linter: the wire half
# (src/julia_lsp_server.c, also `mep-julia-lsp --lint FILE...` and
# `--julia-check FILE...`) over the analysis half (src/julia_lsp.c) and
# mep's JuliaSyntax port. Same reasoning as mep-nix-lsp below.
# (MEP_JULIA_PARSE_SOURCES is set with MEP_JULIA_FORMAT_SOURCES, which carries it.)
set(MEP_JULIA_LSP_SOURCES src/julia_lsp_lint.c src/julia_lsp_scope.c src/julia_lsp_diagnostics.c src/julia_lsp_syntax.c src/julia_lsp_folds.c src/julia_lsp_format.c src/julia_lsp_outline.c src/julia_lsp_navigation.c src/julia_lsp_document.c src/julia_lsp.c src/julia_package_collect.c src/julia_package_index.c src/julia_package_paths.c ${MEP_SRC_julia_lsp_vocab}
    ${MEP_JULIA_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-julia-lsp src/julia_lsp_server.c src/julia_lsp_responses.c ${MEP_JULIA_LSP_SOURCES})
    target_include_directories(mep-julia-lsp PRIVATE src)
    target_compile_options(mep-julia-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-julia-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-julia-lsp PRIVATE mep_c)
    mep_install_lsp(mep-julia-lsp)
endif()

add_executable(mep-julia-lsp-test EXCLUDE_FROM_ALL src/julia_lsp_test.c ${MEP_JULIA_LSP_SOURCES})
target_include_directories(mep-julia-lsp-test PRIVATE src)
target_compile_options(mep-julia-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-julia-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-julia-lsp-test PRIVATE mep_base)
add_dependencies(tests mep-julia-lsp-test)

# The JuliaSyntax port's unit tests; `--tree FILE` / `--diag FILE` dump the
# green tree / diagnostics for tools/julia_parse_check.py.
add_executable(mep-julia-parse-test EXCLUDE_FROM_ALL src/julia_parse_test.c ${MEP_JULIA_PARSE_SOURCES})
target_include_directories(mep-julia-parse-test PRIVATE src)
target_compile_options(mep-julia-parse-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-julia-parse-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-julia-parse-test PRIVATE mep_base)
add_dependencies(tests mep-julia-parse-test)

# The rustc_parse port's unit tests; `--check FILE...` / `--dump FILE` for
# tools/rust_parse_check.py (`just rust-parse-check`).
add_executable(mep-rust-parse-test EXCLUDE_FROM_ALL src/rust_parse_test.c src/rust_format_core.c src/rust_format_comment_scan.c src/rust_format_text.c ${MEP_RUST_PARSE_SOURCES})
target_include_directories(mep-rust-parse-test PRIVATE src)
target_compile_options(mep-rust-parse-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-rust-parse-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-rust-parse-test PRIVATE mep_c)
add_dependencies(tests mep-rust-parse-test)

# mep's own GAP language server and linter: the wire half
# (src/gap_lsp_server.c, also `mep-gap-lsp --lint FILE...` and
# `--gap-check FILE...`) over the analysis half (src/gap_lsp_document.c) and its
# GAP reader (src/gap_expression.c). Same reasoning as mep-nix-lsp below.
set(MEP_GAP_LSP_SOURCES src/gap_lsp_format.c src/gap_lsp_source.c src/gap_lsp_queries.c src/gap_lsp_names.c src/gap_lsp_bindings.c src/gap_lsp_scope.c src/gap_lsp_navigation.c src/gap_lsp_diagnostics.c src/gap_lsp_completion.c src/gap_lsp_hover.c src/gap_lsp_document.c ${MEP_GAP_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-gap-lsp src/gap_lsp_main.c src/gap_lsp_lint.c src/gap_lsp_workspace.c src/gap_lsp_server.c ${MEP_GAP_LSP_SOURCES})
    target_include_directories(mep-gap-lsp PRIVATE src)
    target_compile_options(mep-gap-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-gap-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-gap-lsp)
endif()

add_executable(mep-gap-lsp-test EXCLUDE_FROM_ALL src/gap_lsp_test.c ${MEP_GAP_LSP_SOURCES})
target_include_directories(mep-gap-lsp-test PRIVATE src)
target_compile_options(mep-gap-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-gap-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-gap-lsp-test)

# mep's own Go language server and linter: the wire half
# (src/go_lsp_server.c, also `mep-go-lsp --lint FILE...`) over the
# C analysis, features, and package documentation in mep_c.
if(NOT EMSCRIPTEN)
    add_executable(mep-go-lsp src/go_lsp_server.c)
    target_include_directories(mep-go-lsp PRIVATE src)
    target_compile_options(mep-go-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-go-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-go-lsp PRIVATE mep_c)
    if(NOT WIN32)
        target_link_libraries(mep-go-lsp PRIVATE m)
    endif()
    mep_install_lsp(mep-go-lsp)
endif()

add_executable(mep-go-lsp-test EXCLUDE_FROM_ALL src/go_lsp_test.c)
target_include_directories(mep-go-lsp-test PRIVATE src)
target_compile_options(mep-go-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-go-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-go-lsp-test PRIVATE mep_c)
add_dependencies(tests mep-go-lsp-test)

# mep's own Rust language server and linter: the wire half
# (src/rust_lsp_server.c, also `mep-rust-lsp --lint FILE...`) over the
# analysis half (src/rust_lsp.c). Same reasoning as mep-nix-lsp above.
set(MEP_RUST_LSP_SOURCES src/rust_lsp.c src/rust_lsp_index.c src/rust_lsp_index_scan.c src/rust_lsp_cargo.c src/rust_lsp_workspace.c src/rust_lsp_vocab.c ${MEP_RUST_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-rust-lsp src/rust_lsp_server.c ${MEP_RUST_LSP_SOURCES})
    target_include_directories(mep-rust-lsp PRIVATE src)
    target_compile_options(mep-rust-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-rust-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-rust-lsp PRIVATE mep_c)
    mep_install_lsp(mep-rust-lsp)
endif()

add_executable(mep-rust-lsp-test EXCLUDE_FROM_ALL src/rust_lsp_test.c ${MEP_RUST_LSP_SOURCES})
target_include_directories(mep-rust-lsp-test PRIVATE src)
target_compile_options(mep-rust-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-rust-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-rust-lsp-test PRIVATE mep_c)
add_dependencies(tests mep-rust-lsp-test)

# The generated std vocabulary (tools/gen_rust_vocab.py) on its own: no
# parser, no server.
add_executable(mep-rust-vocab-test EXCLUDE_FROM_ALL src/rust_lsp_vocab_test.c)
target_include_directories(mep-rust-vocab-test PRIVATE src)
target_compile_options(mep-rust-vocab-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-rust-vocab-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-rust-vocab-test)

# mep's own Zig language server and linter: the wire half
# (src/zig_lsp_server.c, also `mep-zig-lsp --lint FILE...`) over the
# analysis and formatting adapter, the AstGen checks (src/zig_check.c) and
# the generated vocabulary (src/zig_lsp_vocab_data.c).
# Same reasoning as mep-nix-lsp above.
set(MEP_ZIG_LSP_SOURCES src/zig_lsp_format.c)
if(NOT EMSCRIPTEN)
    add_executable(mep-zig-lsp src/zig_lsp_main.c src/zig_lsp_server.c ${MEP_ZIG_LSP_SOURCES})
    target_include_directories(mep-zig-lsp PRIVATE src)
    target_compile_options(mep-zig-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-zig-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-zig-lsp PRIVATE mep_c)
    mep_install_lsp(mep-zig-lsp)
endif()

add_executable(mep-zig-lsp-test EXCLUDE_FROM_ALL src/zig_lsp_test.c ${MEP_ZIG_LSP_SOURCES})
target_include_directories(mep-zig-lsp-test PRIVATE src)
target_compile_options(mep-zig-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-zig-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-zig-lsp-test PRIVATE mep_c)
add_dependencies(tests mep-zig-lsp-test)

# mep's own Kotlin language server and linter: the wire half
# (src/kotlin_lsp_server.c, also `mep-kotlin-lsp --lint FILE...`) over the
# analysis half (src/kotlin_lsp.c). Same reasoning as mep-nix-lsp above.
if(NOT EMSCRIPTEN)
    add_executable(mep-kotlin-lsp src/kotlin_lsp_server.c)
    target_include_directories(mep-kotlin-lsp PRIVATE src)
    target_compile_options(mep-kotlin-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-kotlin-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-kotlin-lsp PRIVATE mep_c)
    mep_install_lsp(mep-kotlin-lsp)
endif()

add_executable(mep-kotlin-lsp-test EXCLUDE_FROM_ALL src/kotlin_lsp_test.c)
target_include_directories(mep-kotlin-lsp-test PRIVATE src)
target_compile_options(mep-kotlin-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-kotlin-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-kotlin-lsp-test PRIVATE mep_c)
add_dependencies(tests mep-kotlin-lsp-test)

# mep's own Java language server and linter: the wire half
# (src/java_lsp_server.c, also `mep-java-lsp --lint FILE...`) over the
# analysis half (src/java_lsp.c). Same reasoning as mep-nix-lsp above.
if(NOT EMSCRIPTEN)
    add_executable(mep-java-lsp src/java_lsp_server.c)
    target_include_directories(mep-java-lsp PRIVATE src)
    target_compile_options(mep-java-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-java-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-java-lsp PRIVATE mep_c)
    mep_install_lsp(mep-java-lsp)
endif()

add_executable(mep-java-lsp-test EXCLUDE_FROM_ALL src/java_lsp_test.c)
target_include_directories(mep-java-lsp-test PRIVATE src)
target_compile_options(mep-java-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-java-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-java-lsp-test PRIVATE mep_c)
add_dependencies(tests mep-java-lsp-test)

# mep's own Nim language server and linter: the wire half
# (src/nim_lsp_server.c, also `mep-nim-lsp --lint FILE...`) over the
# analysis half (src/nim_lsp.c). Same reasoning as mep-nix-lsp above.
if(NOT EMSCRIPTEN)
    add_executable(mep-nim-lsp src/nim_lsp_server.c)
    target_include_directories(mep-nim-lsp PRIVATE src)
    target_compile_options(mep-nim-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-nim-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-nim-lsp)
endif()

add_executable(mep-nim-lsp-test EXCLUDE_FROM_ALL src/nim_lsp_test.c)
target_include_directories(mep-nim-lsp-test PRIVATE src)
target_compile_options(mep-nim-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-nim-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-nim-lsp-test)

# mep's own COBOL language server and linter: the wire half
# (src/cobol_lsp_server.c, also `mep-cobol-lsp --lint FILE...` and
# `--hover FILE LINE COL`) over the analysis half (src/cobol_lsp.h) and
# the line structure it shares with the formatter (src/cobol_syntax.c);
# textDocument/formatting is src/cobol_format.c. It reads the copybooks a program COPYs -- with
# rosetta's `*>>` doc comments, hover on a `CALL "dm_x"` literal -- and
# never runs cobc. Same reasoning as mep-nix-lsp above.
if(NOT EMSCRIPTEN)
    add_executable(mep-cobol-lsp src/cobol_lsp_server.c)
    target_include_directories(mep-cobol-lsp PRIVATE src)
    target_compile_options(mep-cobol-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-cobol-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-cobol-lsp)
endif()

add_executable(mep-cobol-lsp-test EXCLUDE_FROM_ALL src/cobol_lsp_test.c)
target_include_directories(mep-cobol-lsp-test PRIVATE src)
target_compile_options(mep-cobol-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cobol-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cobol-lsp-test)

add_executable(mep-cobol-format-test EXCLUDE_FROM_ALL src/cobol_format_test.c)
target_include_directories(mep-cobol-format-test PRIVATE src)
target_compile_options(mep-cobol-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cobol-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cobol-format-test)

# mep's own Ruby language server and linter: the wire half
# (src/ruby_lsp_server.c, also `mep-ruby-lsp --lint FILE...` and
# `--doc NAME`) over the C analysis and its windowless test suite.
# The C analysis includes the following modules.
# ruby_lsp_document.c: definitions, the load path and require resolution;
# ruby_lsp_yard.c: YARD doc comments; ruby_lsp_vocab.c: Ruby core.
# Ruby is read with the vendored tree-sitter grammar (ts_ruby), the
# formatter's parser too. No mep_core, like mep-nix-lsp above.
if(NOT EMSCRIPTEN)
    add_executable(mep-ruby-lsp src/ruby_lsp_server.c src/ruby_lsp_cli.c src/ruby_lsp_responses.c src/ruby_lsp_wire.c)
    target_include_directories(mep-ruby-lsp PRIVATE src)
    target_link_libraries(mep-ruby-lsp PRIVATE tree_sitter ts_ruby)
    target_compile_options(mep-ruby-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-ruby-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-ruby-lsp)
endif()

add_executable(mep-ruby-lsp-test EXCLUDE_FROM_ALL src/ruby_lsp_test.c)
target_include_directories(mep-ruby-lsp-test PRIVATE src)
target_link_libraries(mep-ruby-lsp-test PRIVATE tree_sitter ts_ruby)
target_compile_definitions(mep-ruby-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-ruby-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ruby-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ruby-lsp-test)

# Visual Basic language server and CLI over the C analysis engine.
if(NOT EMSCRIPTEN)
    add_executable(mep-vb-lsp src/vb_lsp_server.c src/vb_lsp_stdio.c src/vb_lsp_responses.c)
    target_include_directories(mep-vb-lsp PRIVATE src)
    target_link_libraries(mep-vb-lsp PRIVATE tree_sitter ts_vb)
    target_compile_options(mep-vb-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-vb-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-vb-lsp)
endif()

add_executable(mep-vb-lsp-test EXCLUDE_FROM_ALL src/vb_lsp_test.c)
target_include_directories(mep-vb-lsp-test PRIVATE src)
target_link_libraries(mep-vb-lsp-test PRIVATE tree_sitter ts_vb)
target_compile_definitions(mep-vb-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-vb-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-vb-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-vb-lsp-test)

# Native PHP language server and CLI (lint, documentation, outline, format).
if(NOT EMSCRIPTEN)
    add_executable(mep-php-lsp src/php_lsp_server.c src/php_lsp_cli.c)
    target_include_directories(mep-php-lsp PRIVATE src)
    target_link_libraries(mep-php-lsp PRIVATE tree_sitter ts_php)
    target_compile_options(mep-php-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-php-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-php-lsp)
endif()

add_executable(mep-php-lsp-test EXCLUDE_FROM_ALL src/php_lsp_test.c)
target_include_directories(mep-php-lsp-test PRIVATE src)
target_link_libraries(mep-php-lsp-test PRIVATE tree_sitter ts_php)
target_compile_definitions(mep-php-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-php-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-php-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-php-lsp-test)

# Native Perl language server and CLI (lint, documentation, outline, format).
if(NOT EMSCRIPTEN)
    add_executable(mep-perl-lsp src/perl_lsp_server.c)
    target_include_directories(mep-perl-lsp PRIVATE src)
    target_link_libraries(mep-perl-lsp PRIVATE tree_sitter ts_perl)
    target_compile_options(mep-perl-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-perl-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-perl-lsp)
endif()

add_executable(mep-perl-lsp-test EXCLUDE_FROM_ALL src/perl_lsp_test.c)
target_include_directories(mep-perl-lsp-test PRIVATE src)
target_link_libraries(mep-perl-lsp-test PRIVATE tree_sitter ts_perl)
target_compile_definitions(mep-perl-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-perl-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-perl-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-perl-lsp-test)

set(MEP_INDEXED_LSP_WIRE src/indexed_lsp_server.c src/indexed_lsp_cli.c src/indexed_lsp_responses.c)
set(MEP_INDEXED_LSP_COMMON src/indexed_lsp_text.c src/indexed_lsp_scan.c src/indexed_lsp_process.c)

# mep's own Swift language server: the wire half (src/indexed_lsp_server.c, also
# `mep-swift-lsp --lint FILE...`, `--doc NAME [FILE]`, `--outline FILE` and
# `--format FILE...`) over the analysis half (src/swift_lsp.c: a token walk
# over swift_format.h's lexer for declarations, DocC comments and locals, the
# tree-sitter-swift tree for syntax errors, the workspace/MEP_SWIFT_PATH
# index) and the formatter (src/swift_format.c, in mep_c).
set(MEP_SWIFT_LSP_SOURCES ${MEP_INDEXED_LSP_COMMON}
    src/swift_lsp.c src/swift_lsp_extract.c src/swift_lsp_doc.c src/swift_lsp_interpolation.c
    src/swift_lsp_types.c src/swift_lsp_resolve.c src/swift_lsp_navigation.c src/swift_lsp_features.c
    src/swift_lsp_format.c src/swift_lsp_diagnostics.c src/indexed_lsp_diagnostics.c src/indexed_lsp_format.c)
if(NOT EMSCRIPTEN)
    add_executable(mep-swift-lsp ${MEP_INDEXED_LSP_WIRE} ${MEP_SWIFT_LSP_SOURCES})
    target_include_directories(mep-swift-lsp PRIVATE src)
    target_link_libraries(mep-swift-lsp PRIVATE tree_sitter ts_swift mep_c)
    target_compile_options(mep-swift-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-swift-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-swift-lsp)
endif()

add_executable(mep-swift-lsp-test EXCLUDE_FROM_ALL src/swift_lsp_test.c ${MEP_SWIFT_LSP_SOURCES})
target_include_directories(mep-swift-lsp-test PRIVATE src)
target_link_libraries(mep-swift-lsp-test PRIVATE tree_sitter ts_swift mep_c)
target_compile_definitions(mep-swift-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-swift-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-swift-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-swift-lsp-test)

# mep's own Pascal language server (Free Pascal, Delphi): the wire half
# (src/pascal_lsp_server.c, also `mep-pascal-lsp --lint FILE...`, `--doc NAME
# [FILE]`, `--outline FILE`, `--format FILE...` and `--run FILE`) over the
# analysis half (src/pascal_lsp_extract.c: a token walk over the native Pascal lexer
# for declarations, XML doc comments and locals, the tree-sitter-pascal tree for
# syntax errors and folds, the workspace/MEP_PASCAL_PATH index) and the
# formatter (src/pascal_format.c).
if(NOT EMSCRIPTEN)
    add_executable(mep-pascal-lsp src/pascal_lsp_server.c src/pascal_lsp_cli.c)
    target_include_directories(mep-pascal-lsp PRIVATE src)
    target_link_libraries(mep-pascal-lsp PRIVATE tree_sitter ts_pascal)
    if(NOT WIN32)
        target_link_libraries(mep-pascal-lsp PRIVATE m)
    endif()
    target_compile_options(mep-pascal-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-pascal-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-pascal-lsp)
endif()

add_executable(mep-pascal-lsp-test EXCLUDE_FROM_ALL src/pascal_lsp_test.c)
target_include_directories(mep-pascal-lsp-test PRIVATE src)
target_link_libraries(mep-pascal-lsp-test PRIVATE tree_sitter ts_pascal)
if(NOT WIN32)
    target_link_libraries(mep-pascal-lsp-test PRIVATE m)
endif()
target_compile_definitions(mep-pascal-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-pascal-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pascal-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pascal-lsp-test)

# mep's own Haskell language server: the wire half (src/haskell_lsp_server.c,
# also `mep-haskell-lsp --lint FILE...`, `--doc NAME`, `--outline FILE`) and the
# analysis half (src/haskell_lsp.c: a layout-aware token walk for declarations,
# imports, Haddock comments and locals, the tree-sitter-haskell tree for syntax
# errors and folds, the workspace/MEP_HASKELL_PATH index; src/haskell_lsp_stdlib.c:
# the Prelude/base/containers names, generated by tools/gen_haskell_vocab.py).
if(NOT EMSCRIPTEN)
    add_executable(mep-haskell-lsp src/haskell_lsp_server.c)
    target_include_directories(mep-haskell-lsp PRIVATE src)
    target_link_libraries(mep-haskell-lsp PRIVATE tree_sitter ts_haskell)
    target_compile_options(mep-haskell-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-haskell-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-haskell-lsp)
endif()

add_executable(mep-haskell-lsp-test EXCLUDE_FROM_ALL src/haskell_lsp_test.c)
target_include_directories(mep-haskell-lsp-test PRIVATE src)
target_link_libraries(mep-haskell-lsp-test PRIVATE tree_sitter ts_haskell)
target_compile_definitions(mep-haskell-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-haskell-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-haskell-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-haskell-lsp-test)

# mep's Haskell formatter (src/haskell_format*.c, in mep_c), ormolu's style;
# `--format FILE...` prints each file formatted, for tools/format_compare.py.
add_executable(mep-haskell-format-test EXCLUDE_FROM_ALL src/haskell_format_test.c)
target_include_directories(mep-haskell-format-test PRIVATE src)
target_link_libraries(mep-haskell-format-test PRIVATE tree_sitter ts_haskell)
target_compile_options(mep-haskell-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-haskell-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-haskell-format-test)

# mep's own Dart language server: the wire half (src/indexed_lsp_server.c, also
# `mep-dart-lsp --lint FILE...`, `--doc NAME`, `--outline FILE`, `--format FILE`)
# and the analysis half (src/dart_lsp.c: a token walk for declarations,
# dartdoc comments, imports and locals, the tree-sitter-dart tree for syntax
# errors, the workspace/MEP_DART_PATH index, package: imports through
# package_config.json, `dart analyze` and `dart format` when dart is on PATH).
set(MEP_DART_LSP_SOURCES ${MEP_INDEXED_LSP_COMMON}
    src/indexed_lsp_format.c src/indexed_lsp_diagnostics.c src/dart_lsp.c src/dart_lsp_doc.c
    src/dart_lsp_extract.c src/dart_lsp_lex.c src/dart_lsp_packages.c src/dart_lsp_resolve.c
    src/dart_lsp_types.c src/dart_lsp_tools.c src/dart_lsp_features.c src/dart_lsp_navigation.c)
if(NOT EMSCRIPTEN)
    add_executable(mep-dart-lsp ${MEP_INDEXED_LSP_WIRE} ${MEP_DART_LSP_SOURCES})
    target_include_directories(mep-dart-lsp PRIVATE src)
    target_link_libraries(mep-dart-lsp PRIVATE tree_sitter ts_dart mep_c)
    target_compile_options(mep-dart-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-dart-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-dart-lsp)
endif()

add_executable(mep-dart-lsp-test EXCLUDE_FROM_ALL src/dart_lsp_test.c ${MEP_DART_LSP_SOURCES})
target_include_directories(mep-dart-lsp-test PRIVATE src)
target_link_libraries(mep-dart-lsp-test PRIVATE tree_sitter ts_dart mep_c)
target_compile_definitions(mep-dart-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-dart-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-dart-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-dart-lsp-test)

# mep's own Ada language server: the wire half (src/indexed_lsp_server.c, also
# `mep-ada-lsp --lint FILE...`, `--doc NAME`, `--outline FILE`) and the analysis
# half (src/ada_lsp.c: a token walk for declarations, GNATdoc comments and
# locals, case-insensitive lookups, the tree-sitter-ada tree for syntax errors
# and folds, the workspace/MEP_ADA_PATH index, `gcc -c -gnats` when GNAT is
# found). No formatter.
set(MEP_ADA_LSP_SOURCES ${MEP_INDEXED_LSP_COMMON}
    src/ada_lsp.c src/ada_lsp_lex.c src/ada_lsp_doc.c src/ada_lsp_extract.c
    src/ada_lsp_resolve.c src/ada_lsp_diagnostics.c src/indexed_lsp_diagnostics.c src/ada_lsp_features.c src/ada_lsp_folds.c)
if(NOT EMSCRIPTEN)
    add_executable(mep-ada-lsp ${MEP_INDEXED_LSP_WIRE} ${MEP_ADA_LSP_SOURCES})
    target_include_directories(mep-ada-lsp PRIVATE src)
    target_link_libraries(mep-ada-lsp PRIVATE mep_c tree_sitter ts_ada)
    target_compile_options(mep-ada-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-ada-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-ada-lsp)
endif()

add_executable(mep-ada-lsp-test EXCLUDE_FROM_ALL src/ada_lsp_test.c ${MEP_ADA_LSP_SOURCES})
target_include_directories(mep-ada-lsp-test PRIVATE src)
target_link_libraries(mep-ada-lsp-test PRIVATE tree_sitter ts_ada)
target_compile_definitions(mep-ada-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-ada-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ada-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ada-lsp-test)

# mep's own Objective-C language server: the wire half
# (src/objc_lsp_transport.c, also `mep-objc-lsp --lint FILE...`, `--doc NAME`,
# `--outline FILE`, `--format FILE`, `--run FILE`) and the analysis half
# (src/objc_lsp_document.c: a token walk for declarations, doc comments, #imports
# and locals, receiver typing for message sends, a built-in Foundation
# vocabulary, the tree-sitter-objc tree for syntax errors, the
# workspace/MEP_OBJC_PATH index, `clang -fsyntax-only` with MEP_OBJC_LINT=1,
# clang-format when it is on PATH). src/m_dialect.h tells its .m and .h
# files from Octave's and C's.
set(MEP_OBJC_LSP_SOURCES src/objc_lsp_syntax.c src/objc_lsp_query.c src/objc_lsp_document.c)
if(NOT EMSCRIPTEN)
    # The run cache key: the portable C hash. (objc_lsp_run_key.c and
    # objc_lsp_libcpp_key.c reproduce the keys of the old C++ builds,
    # libstdc++'s and libc++'s std::hash; nothing selects them any more.)
    set(MEP_OBJC_RUN_KEY_SOURCE src/objc_lsp_fallback_key.c)
    add_executable(mep-objc-lsp src/objc_lsp_transport.c src/objc_lsp_server_documents.c
        src/objc_lsp_server_responses.c src/objc_lsp_cli.c ${MEP_OBJC_RUN_KEY_SOURCE} ${MEP_OBJC_LSP_SOURCES})
    target_include_directories(mep-objc-lsp PRIVATE src)
    target_link_libraries(mep-objc-lsp PRIVATE tree_sitter ts_objc)
    if(UNIX)
        target_link_libraries(mep-objc-lsp PRIVATE m)
    endif()
    target_compile_options(mep-objc-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-objc-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-objc-lsp)
endif()

add_executable(mep-objc-lsp-test EXCLUDE_FROM_ALL src/objc_lsp_test.c ${MEP_OBJC_RUN_KEY_SOURCE} ${MEP_OBJC_LSP_SOURCES})
target_include_directories(mep-objc-lsp-test PRIVATE src)
target_link_libraries(mep-objc-lsp-test PRIVATE tree_sitter ts_objc)
if(UNIX)
    target_link_libraries(mep-objc-lsp-test PRIVATE m)
endif()
target_compile_definitions(mep-objc-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-objc-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-objc-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-objc-lsp-test)

# mep's own Prolog language server: the wire half (src/prolog_lsp_server.c,
# also `mep-prolog-lsp --lint FILE...`, `--doc NAME`, `--outline FILE`) and the
# analysis half (src/prolog_lsp_document.c: the tree-sitter-prolog tree for clauses,
# directives, imports, PlDoc comments, variables and syntax errors, the
# workspace/MEP_PROLOG_PATH index, SWI-Prolog's reader as the syntax check when
# swipl is on PATH; src/prolog_lsp_builtins.c: SWI-Prolog's built-in and
# library predicates, generated by tools/gen_prolog_vocab.py). src/pl_dialect.h
# tells its .pl files from Perl's.
set(MEP_PROLOG_LSP_SOURCES src/prolog_lsp_tree.c src/prolog_lsp_source.c src/prolog_lsp_diagnostics.c src/prolog_lsp_decl.c src/prolog_lsp_outline.c src/prolog_lsp_files.c src/prolog_lsp_document.c src/prolog_lsp_resolve.c src/prolog_lsp_help.c src/prolog_lsp_navigation.c src/prolog_lsp_signature.c src/prolog_lsp_completion.c src/prolog_lsp_swipl.c)
if(NOT EMSCRIPTEN)
    add_executable(mep-prolog-lsp src/prolog_lsp_server.c src/prolog_lsp_cli.c ${MEP_PROLOG_LSP_SOURCES})
    target_include_directories(mep-prolog-lsp PRIVATE src)
    target_link_libraries(mep-prolog-lsp PRIVATE tree_sitter ts_prolog)
    target_compile_options(mep-prolog-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-prolog-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-prolog-lsp)
endif()

add_executable(mep-prolog-lsp-test EXCLUDE_FROM_ALL src/prolog_lsp_test.c ${MEP_PROLOG_LSP_SOURCES})
target_include_directories(mep-prolog-lsp-test PRIVATE src)
target_link_libraries(mep-prolog-lsp-test PRIVATE tree_sitter ts_prolog)
target_compile_definitions(mep-prolog-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-prolog-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-prolog-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-prolog-lsp-test)

# mep's own APL language server and linter (GNU APL and Dyalog): the wire
# half (src/apl_lsp_server.c, with `mep-apl-lsp --lint FILE...` and
# `--doc NAME`, the APL UI mode's Help tab) over the analysis half
# (src/apl_lsp_analysis.c), the glyph/⎕name vocabulary (src/apl_lsp_vocab.c) and
# the workspace/MEP_APL_PATH index (src/apl_lsp_index.c); formatting is
# src/apl_format.c (help/apl-lsp.org).
if(NOT EMSCRIPTEN)
    add_executable(mep-apl-lsp src/apl_lsp_main.c src/apl_lsp_server.c src/apl_lsp_cli.c)
    target_include_directories(mep-apl-lsp PRIVATE src)
    target_compile_options(mep-apl-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-apl-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-apl-lsp)
endif()

add_executable(mep-apl-lsp-test EXCLUDE_FROM_ALL src/apl_lsp_test.c)
target_include_directories(mep-apl-lsp-test PRIVATE src)
target_compile_options(mep-apl-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-apl-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-apl-lsp-test)

# mep's own OCaml language server and linter: the wire half
# (src/ocaml_lsp_server.c, also `mep-ocaml-lsp --lint FILE...` and
# `--doc NAME`) over the analysis half (src/ocaml_lsp_analysis.c: features;
# ocaml_lsp_index.c: module indexing; ocaml_lsp_odoc.c:
# odoc comments; ocaml_lsp_vocab.c: keywords and the stdlib fallback).
# OCaml is read with the vendored tree-sitter grammars (ts_ocaml for .ml,
# ts_ocaml_interface for .mli). help/ocaml-lsp.org.
set(MEP_OCAML_LSP_SOURCES src/ocaml_lsp_analysis.c src/ocaml_lsp_odoc.c src/ocaml_lsp_vocab.c
    src/ocaml_lsp_source.c src/ocaml_lsp_type.c src/ocaml_lsp_loadpath.c src/ocaml_lsp_cache.c
    src/ocaml_lsp_bindings.c src/ocaml_lsp_call.c src/ocaml_lsp_edits.c src/ocaml_lsp_syntax.c src/ocaml_lsp_diagnostics.c src/ocaml_lsp_completion.c src/ocaml_lsp_outline.c src/ocaml_lsp_document.c src/ocaml_lsp_target.c src/ocaml_lsp_navigation.c src/ocaml_lsp_query.c src/ocaml_lsp_declaration.c src/ocaml_lsp_index.c src/ocaml_lsp_resolve.c ${MEP_OCAML_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-ocaml-lsp src/ocaml_lsp_server.c src/ocaml_lsp_cli.c ${MEP_OCAML_LSP_SOURCES})
    target_include_directories(mep-ocaml-lsp PRIVATE src)
    target_link_libraries(mep-ocaml-lsp PRIVATE tree_sitter ts_ocaml ts_ocaml_interface)
    target_compile_options(mep-ocaml-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-ocaml-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-ocaml-lsp)
endif()

add_executable(mep-ocaml-lsp-test EXCLUDE_FROM_ALL src/ocaml_lsp_test.c ${MEP_OCAML_LSP_SOURCES})
target_include_directories(mep-ocaml-lsp-test PRIVATE src)
target_link_libraries(mep-ocaml-lsp-test PRIVATE tree_sitter ts_ocaml ts_ocaml_interface)
target_compile_definitions(mep-ocaml-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-ocaml-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ocaml-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ocaml-lsp-test)

# mep's own D language server and linter: the wire half
# (src/d_lsp_server.c, also `mep-d-lsp --lint FILE...`) over the
# analysis half (src/d_lsp.c). Same reasoning as mep-nix-lsp above.
set(MEP_D_LSP_SOURCES src/d_lsp.c src/d_lsp_index.c ${MEP_SRC_d_lsp_vocab_data} ${MEP_D_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-d-lsp src/d_lsp_server.c ${MEP_D_LSP_SOURCES})
    target_include_directories(mep-d-lsp PRIVATE src)
    target_compile_options(mep-d-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-d-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-d-lsp PRIVATE tree_sitter ts_d mep_c)
    mep_install_lsp(mep-d-lsp)
endif()

add_executable(mep-d-lsp-test EXCLUDE_FROM_ALL src/d_lsp_test.c ${MEP_D_LSP_SOURCES})
target_include_directories(mep-d-lsp-test PRIVATE src)
target_compile_options(mep-d-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-d-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-d-lsp-test PRIVATE tree_sitter ts_d mep_c)
add_dependencies(tests mep-d-lsp-test)

# mep's own Nix language server and linter: the wire half
# (src/nix_lsp_server.c, also `mep-nix-lsp --lint FILE...` and
# `--nix-check FILE...`) over the analysis modules in mep_c and a
# parser built from Nix's own lexer rules and LALR tables
# (src/nix_parse.c, src/nix_parse_tables.h from tools/nix_lalr.py) whose
# errors are `nix-instantiate --parse`'s (tools/nix_parse_check.py).
# Formatting reuses the nixfmt port. Same reasoning as mep-sql-lsp above.
if(NOT EMSCRIPTEN)
    add_executable(mep-nix-lsp src/nix_lsp_server.c src/nix_lsp_cli.c)
    target_include_directories(mep-nix-lsp PRIVATE src)
    target_compile_options(mep-nix-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-nix-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-nix-lsp)
endif()

add_executable(mep-nix-lsp-test EXCLUDE_FROM_ALL src/nix_lsp_test.c)
target_include_directories(mep-nix-lsp-test PRIVATE src)
target_compile_options(mep-nix-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-nix-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-nix-lsp-test)

# mep's own SQL formatter (sql_format.c). `--format FILE...` prints each
# file formatted, for checking it against a corpus.
add_executable(mep-sql-format-test EXCLUDE_FROM_ALL src/sql_format_test.c ${MEP_SQL_FORMAT_SOURCES})
target_include_directories(mep-sql-format-test PRIVATE src)
target_compile_options(mep-sql-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-sql-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-sql-format-test)

# Pure DOM/CSS test: intentionally links only html_doc (now C, in mep_c), so selector and
# cascade behavior can be verified without opening a window.
add_executable(mep-html-doc-test EXCLUDE_FROM_ALL src/html_doc_test.c)
target_include_directories(mep-html-doc-test PRIVATE src)
target_compile_options(mep-html-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-html-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-html-doc-test)

# An SVG drawn into pixels (svg_raster.c, in mep_c) -- the inline-image path for
# .svg files -- checked pixel by pixel, without a window.
add_executable(mep-svg-raster-test EXCLUDE_FROM_ALL src/svg_raster_test.c)
target_include_directories(mep-svg-raster-test PRIVATE src)
target_compile_options(mep-svg-raster-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-svg-raster-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-svg-raster-test)

# Org outline helpers (org_doc.c, in mep_c, is dependency-free): the Todo-panel
# <-> TODO.org sync (OrgTodoListItems/OrgTodoListApply), same windowless
# model as mep-html-doc-test above.
# Networking for the browser pane (url_util.h, http_client, http_server) plus
# the examples/web capability ladder run headlessly through html_doc/js_engine.
# The unit checks gate; the ladder is a report (pass --strict to gate on it).
add_executable(mep-web-ladder-test EXCLUDE_FROM_ALL src/web_ladder_test.c)
target_include_directories(mep-web-ladder-test PRIVATE src)
target_compile_definitions(mep-web-ladder-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-web-ladder-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-web-ladder-test PRIVATE ${MEP_SANITIZE_FLAGS})
find_package(Threads REQUIRED)
target_link_libraries(mep-web-ladder-test PRIVATE Threads::Threads)
if(NOT WIN32)
    target_link_libraries(mep-web-ladder-test PRIVATE m)
endif()
add_dependencies(tests mep-web-ladder-test)

# mep's LaTeX-math parser (src/math_tex.c) -- the pure half of the math
# engine behind org/HTML `$..$` spans, split out of main.cpp precisely so it
# could be tested: the layout half needs font metrics, this half does not.
add_executable(mep-math-tex-test EXCLUDE_FROM_ALL src/math_tex_test.c)
target_include_directories(mep-math-tex-test PRIVATE src)
target_compile_options(mep-math-tex-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-math-tex-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-math-tex-test)

add_executable(mep-org-doc-test EXCLUDE_FROM_ALL src/org_doc_test.c)
target_include_directories(mep-org-doc-test PRIVATE src)
target_compile_options(mep-org-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-org-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-org-doc-test)

# mepml (src/mepml_doc.c): parser, editor highlight spans, HTML export and
# code-result splicing, all pure. Same CHECK()-based shape as
# mep-org-doc-test; also parses the repo's own test.mepml reference file.
# gui_embed.h's abstraction (EmbeddedApp) through a fake windowing backend:
# real child processes, no display needed.
if(NOT EMSCRIPTEN AND NOT WIN32)
    add_executable(mep-gui-embed-test EXCLUDE_FROM_ALL src/gui_embed_test.c src/gui_embed.c)
    target_include_directories(mep-gui-embed-test PRIVATE src)
    target_compile_options(mep-gui-embed-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-gui-embed-test PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-gui-embed-test PRIVATE Threads::Threads util)
    add_dependencies(tests mep-gui-embed-test)
endif()

# mepml style sheets (src/mepml_style.c): the .mepss parser, selector
# matching and the cascade, against docs/mepml-spec/style.md.
add_executable(mep-mepml-style-test EXCLUDE_FROM_ALL src/mepml_style_test.c)
target_include_directories(mep-mepml-style-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep-mepml-style-test PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml"
    MEPML_SPEC_DIR="${CMAKE_SOURCE_DIR}/docs/mepml-spec")
target_compile_options(mep-mepml-style-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-style-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-style-test)

add_executable(mep-mepml-doc-test EXCLUDE_FROM_ALL src/mepml_doc_test.c)
target_include_directories(mep-mepml-doc-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep-mepml-doc-test PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml")
target_compile_options(mep-mepml-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-doc-test)

# mep's mepml formatter (src/mepml_format.c, gf in a .mepml buffer): unit
# cases, then every .mepml file in the repository at several widths --
# self-checked, idempotent, and the same document after as before.
add_executable(mep-mepml-format-test EXCLUDE_FROM_ALL src/mepml_format_test.c)
target_include_directories(mep-mepml-format-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep-mepml-format-test PRIVATE MEPML_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-mepml-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-format-test)

# mepml's tree-sitter grammar against mep's own parser: same blocks, same
# inline constructs on test.mepml, and a mutation run over the external
# scanner (see the file's own comment).
# org_doc.c and the org grammar agree on the repository's .org files.
add_executable(mep-org-ts-test EXCLUDE_FROM_ALL src/org_ts_test.c)
target_include_directories(mep-org-ts-test PRIVATE src)
target_link_libraries(mep-org-ts-test PRIVATE tree_sitter ts_org)
if(UNIX AND NOT APPLE)
    target_link_libraries(mep-org-ts-test PRIVATE m)
endif()
target_compile_definitions(mep-org-ts-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-org-ts-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-org-ts-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-org-ts-test)

add_executable(mep-mepml-ts-test EXCLUDE_FROM_ALL src/mepml_ts_test.c)
target_include_directories(mep-mepml-ts-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(mep-mepml-ts-test PRIVATE tree_sitter ts_mepml)
if(UNIX AND NOT APPLE)
    target_link_libraries(mep-mepml-ts-test PRIVATE m)
endif()
target_compile_definitions(mep-mepml-ts-test PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml")
target_compile_options(mep-mepml-ts-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-ts-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-ts-test)

# Every grammar's test/corpus (defined with mep-ts-generate above).
add_dependencies(tests mep-ts-corpus-test)

# The presentation editor's model and its .pptx/.odp readers and writers
# (src/pres_doc.h) -- no window.
add_executable(mep-pres-test EXCLUDE_FROM_ALL src/pres_doc_test.c)
target_include_directories(mep-pres-test PRIVATE src)
target_compile_options(mep-pres-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pres-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pres-test)

# mepml's converters (import and export) and accessibility (src/a11y_doc.h)
# are C, in mep_c.
# `mep-mepml convert IN OUT`: every mepml conversion from the command line
# (built by default and installed beside mep, like mep-org-lsp);
# `mep-mepml a11y FILE` reads a document the way a screen reader would.
add_executable(mep-mepml src/mepml_tool.c)
if(NOT WIN32)
    target_link_libraries(mep-mepml PRIVATE m)
endif()
target_include_directories(mep-mepml PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_options(mep-mepml PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml PRIVATE ${MEP_SANITIZE_FLAGS})
install(TARGETS mep-mepml RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
add_executable(mep-mepml-convert-test EXCLUDE_FROM_ALL src/mepml_convert_test.c)
target_include_directories(mep-mepml-convert-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep-mepml-convert-test PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml")
target_compile_options(mep-mepml-convert-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-convert-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-convert-test)
# Accessibility: the model's reading / outline / checks, mepml and HTML into
# it, the PDF structure-tree reader over synthetic tagged PDFs, and -- when
# tectonic is on PATH -- a mepml document through its tagged PDF export and
# back (src/a11y_test.c).
add_executable(mep-a11y-test EXCLUDE_FROM_ALL src/a11y_test.c src/a11y_test_convert.c)
target_include_directories(mep-a11y-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_options(mep-a11y-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-a11y-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-a11y-test)
if(TARGET mep-tex)
    add_dependencies(mep-a11y-test mep-tex)
endif()
# `just bench-mepml`: timed runs of every headless mepml path -- parser,
# highlight spans, exporters, importers, language-server analyses and the
# tree-sitter grammar -- over generated corpora (plans/MEPML_PERFORMANCE_PLAN.md).
# Results go to bench_results/history.jsonl like the other bench binaries.
add_executable(mep-mepml-bench EXCLUDE_FROM_ALL src/mepml_bench.c)
target_include_directories(mep-mepml-bench PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(mep-mepml-bench PRIVATE tree_sitter ts_mepml)
if(NOT WIN32)
    target_link_libraries(mep-mepml-bench PRIVATE m)
endif()
target_compile_definitions(mep-mepml-bench PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml")
target_compile_options(mep-mepml-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-bench PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-bench)

# :terminal's VT emulator (vterm.cpp is dependency-free): Unicode width
# classification (VTermCharWidth), zero-width drops, and wide (CJK/emoji)
# lead+continuation pair integrity across overwrite/wrap/erase/shift/
# resize. Same CHECK()-based shape as mep-org-doc-test.
add_executable(mep-vterm-test EXCLUDE_FROM_ALL src/vterm_test.c)
target_include_directories(mep-vterm-test PRIVATE src)
target_compile_options(mep-vterm-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-vterm-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-vterm-test)

# The terminal run timer's state machine (term_run_timer.h, header-only):
# sent -> running -> finished from samples of the PTY's foreground, and the
# elapsed-time formatting.
add_executable(mep-term-run-timer-test EXCLUDE_FROM_ALL src/term_run_timer_test.c)
target_include_directories(mep-term-run-timer-test PRIVATE src)
target_compile_options(mep-term-run-timer-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-term-run-timer-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-term-run-timer-test)

# mep's own R formatter (r_format.c): lexer, parser and width-driven
# printer for the `gf` binding on R buffers, with no external `air`/
# `styler`/R installation involved. The test links the formatter through mep_c.
add_executable(mep-r-format-test EXCLUDE_FROM_ALL src/r_format_test.c)
target_include_directories(mep-r-format-test PRIVATE src)
target_compile_options(mep-r-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-r-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-r-format-test)

# mep's Maxima formatter uses the C reader in mep_c.
add_executable(mep-maxima-format-test EXCLUDE_FROM_ALL src/maxima_format_test.c)
target_include_directories(mep-maxima-format-test PRIVATE src)
target_compile_options(mep-maxima-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-maxima-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-maxima-format-test)

# mep's own Bash formatter (bash_format.c), over the Bash language
# server's parser. `--format FILE...` prints each file formatted, for
# checking it against a corpus.
add_executable(mep-bash-format-test EXCLUDE_FROM_ALL src/bash_format_test.c src/indexed_lsp_text.c
               ${MEP_BASH_FORMAT_SOURCES})
target_include_directories(mep-bash-format-test PRIVATE src)
target_compile_options(mep-bash-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-bash-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-bash-format-test)

# mep's own Clojure language server and linter: the wire half
# (src/clojure_lsp_server.c, also `mep-clojure-lsp --lint FILE...`) over
# the analysis (src/clojure_lsp*.c), a hand-written reader whose errors
# are the JVM reader's (src/clojure_reader.c), the generated vocabulary
# of clojure.core and the namespaces shipped with it
# (src/clojure_lsp_core_names.c, from tools/gen_clojure_vocab.clj and a
# real Clojure, committed so building mep never needs a JVM), and the
# cljfmt-shaped formatter (src/clojure_format.c). No mep_core; built by
# default because kBuiltinLsp's `clojure_ls` entry spawns it.
set(MEP_CLOJURE_LSP_SOURCES src/clojure_lsp.c src/clojure_lsp_analysis.c src/clojure_lsp_diagnostics.c
    src/clojure_reader.c src/clojure_reader_token.c src/clojure_reader_tree.c)
if(NOT EMSCRIPTEN)
    add_executable(mep-clojure-lsp src/clojure_lsp_server.c src/clojure_format.c ${MEP_CLOJURE_LSP_SOURCES})
    target_include_directories(mep-clojure-lsp PRIVATE src)
    target_link_libraries(mep-clojure-lsp PRIVATE mep_c)
    target_compile_options(mep-clojure-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-clojure-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    mep_install_lsp(mep-clojure-lsp)
endif()

# The reader, analysis and features driven directly; `--read-check` reads
# the files named on stdin and prints each one's first reader error, as
# tools/clojure_reader_check.clj does with the JVM's reader.
add_executable(mep-clojure-lsp-test EXCLUDE_FROM_ALL src/clojure_lsp_test.c ${MEP_CLOJURE_LSP_SOURCES})
target_include_directories(mep-clojure-lsp-test PRIVATE src)
target_link_libraries(mep-clojure-lsp-test PRIVATE mep_c)
target_compile_options(mep-clojure-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-clojure-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-clojure-lsp-test)

add_executable(mep-crystal-parse-test EXCLUDE_FROM_ALL src/crystal_parser_test.c
    src/crystal_lsp_test_driver.c src/crystal_format_check.c src/crystal_format_text.c ${MEP_CRYSTAL_SYNTAX_SOURCES})
target_include_directories(mep-crystal-parse-test PRIVATE src)
target_compile_options(mep-crystal-parse-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-crystal-parse-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-crystal-parse-test PRIVATE mep_base)
add_dependencies(tests mep-crystal-parse-test)

# mep's own Crystal language server and linter: the wire half
# (src/crystal_lsp_server_entry.c, also `mep-crystal-lsp --lint FILE...`) over
# the analysis (src/crystal_lsp*.c), mep's port of the Crystal compiler's
# lexer and parser (MEP_CRYSTAL_SYNTAX_SOURCES: the compiler's syntax
# errors, word for word), the standard library's API table
# (src/crystal_lsp_stdlib.c, generated by tools/gen_crystal_vocab.py from
# `crystal docs` and committed, so building mep never needs Crystal), and
# the formatter (MEP_CRYSTAL_FORMAT_SOURCES). No mep_core; built by default
# because kBuiltinLsp's `crystal_ls` entry spawns it.
set(MEP_CRYSTAL_LSP_SOURCES src/crystal_lsp.c src/crystal_lsp_analysis.c src/crystal_lsp_diagnostics.c
    src/crystal_lsp_format.c src/crystal_lsp_folds.c src/crystal_lsp_positions.c src/crystal_lsp_outline.c src/crystal_lsp_references.c src/crystal_lsp_stdlib_lookup.c src/crystal_lsp_type_text.c src/crystal_lsp_bindings.c src/crystal_lsp_recovery.c src/crystal_lsp_walk.c src/crystal_lsp_completion.c src/crystal_lsp_project.c ${MEP_SRC_crystal_lsp_stdlib} ${MEP_CRYSTAL_SYNTAX_SOURCES} ${MEP_CRYSTAL_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-crystal-lsp src/crystal_lsp_server_entry.c src/lsp_documents.c ${MEP_CRYSTAL_LSP_SOURCES})
    target_include_directories(mep-crystal-lsp PRIVATE src)
    target_compile_options(mep-crystal-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-crystal-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-crystal-lsp PRIVATE mep_c)
    mep_install_lsp(mep-crystal-lsp)
endif()

# The parser, analysis and features driven directly; `--parse FILE...`
# prints each file's tree in tools/crystal_ast_dump.cr's format (the
# compiler-checked oracle for the parser).
add_executable(mep-crystal-lsp-test EXCLUDE_FROM_ALL src/crystal_lsp_test_driver.c src/crystal_lsp_test.c ${MEP_CRYSTAL_LSP_SOURCES})
target_include_directories(mep-crystal-lsp-test PRIVATE src)
target_compile_options(mep-crystal-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-crystal-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-crystal-lsp-test PRIVATE mep_base)
add_dependencies(tests mep-crystal-lsp-test)

# The Crystal formatter (a port of `crystal tool format`); `--format
# FILE...` prints each file formatted, for comparing with the compiler's
# formatter on a corpus.
add_executable(mep-crystal-format-test EXCLUDE_FROM_ALL src/crystal_format_test.c ${MEP_CRYSTAL_SYNTAX_SOURCES}
               ${MEP_CRYSTAL_FORMAT_SOURCES})
target_include_directories(mep-crystal-format-test PRIVATE src)
target_compile_options(mep-crystal-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-crystal-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-crystal-format-test PRIVATE mep_base)
add_dependencies(tests mep-crystal-format-test)

# (MEP_CSHARP_SYNTAX_SOURCES, mep's port of Roslyn's C# parser, is defined
# with the formatter sources near the top: mep links it too.)

find_package(Threads REQUIRED)

# mep's own C# language server and linter: the wire half
# (src/csharp_lsp_server.c, also `mep-csharp-lsp --lint FILE...`) over the
# analysis (src/csharp_lsp*.c), the parser above (Roslyn's syntax errors,
# word for word), and the .NET base class library's API table
# (src/csharp_lsp_bcl.c, generated by tools/csharp_vocab from the SDK's
# reference assemblies and XML docs and committed, so building mep never
# needs .NET). No mep_core; built by default because kBuiltinLsp's
# `csharp_ls` entry spawns it.
# The standalone server and test drivers use the same compiler settings.
add_library(mep-csharp-syntax-format OBJECT EXCLUDE_FROM_ALL
    ${MEP_CSHARP_SYNTAX_SOURCES} ${MEP_CSHARP_FORMAT_SOURCES})
target_include_directories(mep-csharp-syntax-format PRIVATE src)
target_compile_options(mep-csharp-syntax-format PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-csharp-syntax-format PRIVATE Threads::Threads)

add_library(mep-csharp-lsp-analysis OBJECT EXCLUDE_FROM_ALL
    src/csharp_lsp.c src/csharp_lsp_analysis.c src/csharp_lsp_types.c ${MEP_SRC_csharp_lsp_bcl})
target_include_directories(mep-csharp-lsp-analysis PRIVATE src)
target_compile_options(mep-csharp-lsp-analysis PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-csharp-lsp-analysis PRIVATE Threads::Threads)
if(NOT EMSCRIPTEN)
    add_executable(mep-csharp-lsp src/csharp_lsp_server.c src/csharp_lsp_server_responses.c)
    target_include_directories(mep-csharp-lsp PRIVATE src)
    target_compile_options(mep-csharp-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-csharp-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-csharp-lsp PRIVATE mep-csharp-lsp-analysis mep-csharp-syntax-format Threads::Threads)
    mep_install_lsp(mep-csharp-lsp)
endif()

# The parser, analysis and features driven directly; `--parse FILE...` prints
# each file's tree in tools/csharp_oracle/DUMP.md's format (the oracle for
# the parser is Roslyn itself: `csharp-oracle dump`).
add_executable(mep-csharp-lsp-test EXCLUDE_FROM_ALL src/csharp_lsp_test.c)
target_include_directories(mep-csharp-lsp-test PRIVATE src)
target_compile_options(mep-csharp-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-csharp-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-csharp-lsp-test PRIVATE mep-csharp-lsp-analysis mep-csharp-syntax-format Threads::Threads)
add_dependencies(tests mep-csharp-lsp-test)

# The C# formatter (a port of Roslyn's, `dotnet format whitespace`'s layout):
# cases from Roslyn's own formatting tests; `--format FILE...` prints each
# file formatted, for comparing with `csharp-oracle format` on a corpus.
add_executable(mep-csharp-format-test EXCLUDE_FROM_ALL src/csharp_format_test.c
    src/csharp_format_test_scramble.c src/csharp_format_test_scramble_edit.c)
target_include_directories(mep-csharp-format-test PRIVATE src)
target_compile_options(mep-csharp-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-csharp-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-csharp-format-test PRIVATE mep-csharp-syntax-format Threads::Threads)
add_dependencies(tests mep-csharp-format-test)

# The Clojure formatter (cljfmt's layout); `--format FILE...` prints each
# file formatted, for comparing with cljfmt on a corpus.
# The Lua formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-lua-format-test EXCLUDE_FROM_ALL src/lua_format_test.c)
target_include_directories(mep-lua-format-test PRIVATE src)
target_compile_options(mep-lua-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-lua-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-lua-format-test)

# The JavaScript parser's unit tests; `--json [--module|--script] [--jsx] FILE`
# prints acorn-shaped JSON for tools/js_parse_check.py.
add_executable(mep-js-parse-test EXCLUDE_FROM_ALL src/js_parse_test.c)
target_include_directories(mep-js-parse-test PRIVATE src)
target_compile_options(mep-js-parse-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-js-parse-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-js-parse-test)

# The JavaScript formatter's unit tests; `--format [-w N] [--tabs] [--no-semi]
# [--single-quote] FILE...` prints each file formatted, for format_compare.py.
add_executable(mep-js-format-test EXCLUDE_FROM_ALL src/js_format_test.c)
target_include_directories(mep-js-format-test PRIVATE src)
target_compile_options(mep-js-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-js-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-js-format-test)

# The Scheme formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-scheme-format-test EXCLUDE_FROM_ALL src/scheme_format_test.c ${MEP_SCHEME_FORMAT_SOURCES})
target_include_directories(mep-scheme-format-test PRIVATE src)
target_compile_options(mep-scheme-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-scheme-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-scheme-format-test)

# The Fish formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py (against fish_indent).
add_executable(mep-fish-format-test EXCLUDE_FROM_ALL src/fish_format_test.c)
target_include_directories(mep-fish-format-test PRIVATE src)
target_compile_options(mep-fish-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fish-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-fish-format-test PRIVATE mep_c)
add_dependencies(tests mep-fish-format-test)

# The Fortran formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py (against fprettify).
add_executable(mep-fortran-format-test EXCLUDE_FROM_ALL src/fortran_format_test.c src/fortran_format_text.c)
target_include_directories(mep-fortran-format-test PRIVATE src)
target_compile_options(mep-fortran-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fortran-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fortran-format-test)

# The Tcl formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-tcl-format-test EXCLUDE_FROM_ALL src/tcl_format_test.c)
target_include_directories(mep-tcl-format-test PRIVATE src)
target_compile_options(mep-tcl-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-tcl-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-tcl-format-test)

# The Octave formatter (MISS_HIT mh_style's layout); `--format FILE...`
# prints each file formatted, for tools/format_compare.py.
add_executable(mep-octave-format-test EXCLUDE_FROM_ALL src/octave_format_test.c)
target_include_directories(mep-octave-format-test PRIVATE src)
target_compile_options(mep-octave-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-octave-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-octave-format-test)

# The Julia formatter (Runic's layout); `--format FILE...` prints each file
# formatted, for tools/format_compare.py (against Runic).
add_executable(mep-julia-format-test EXCLUDE_FROM_ALL src/julia_format_test.c ${MEP_JULIA_FORMAT_SOURCES})
target_include_directories(mep-julia-format-test PRIVATE src)
target_compile_options(mep-julia-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-julia-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-julia-format-test PRIVATE mep_base)
add_dependencies(tests mep-julia-format-test)

# The GAP formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-gap-format-test EXCLUDE_FROM_ALL src/gap_format_test.c ${MEP_GAP_FORMAT_SOURCES})
target_include_directories(mep-gap-format-test PRIVATE src)
target_compile_options(mep-gap-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-gap-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-gap-format-test)

# The Go formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-go-format-test EXCLUDE_FROM_ALL src/go_format_test.c)
target_include_directories(mep-go-format-test PRIVATE src)
target_compile_options(mep-go-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-go-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-go-format-test PRIVATE mep_c)
if(UNIX)
    target_link_libraries(mep-go-format-test PRIVATE m)
endif()
add_dependencies(tests mep-go-format-test)

# The Rust formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
# (MEP_RUST_FORMAT_SOURCES holds the parser's sources too; listing them
# again here is harmless.)
add_executable(mep-rust-format-test EXCLUDE_FROM_ALL src/rust_format_test.c ${MEP_RUST_FORMAT_SOURCES}
    ${MEP_RUST_PARSE_SOURCES})
target_include_directories(mep-rust-format-test PRIVATE src)
target_compile_options(mep-rust-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-rust-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-rust-format-test PRIVATE mep_c)
add_dependencies(tests mep-rust-format-test)

# The Zig formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-zig-format-test EXCLUDE_FROM_ALL src/zig_format_test.c)
target_include_directories(mep-zig-format-test PRIVATE src)
target_compile_options(mep-zig-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-zig-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-zig-format-test)

# The Kotlin formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-kotlin-format-test EXCLUDE_FROM_ALL src/kotlin_format_test.c)
target_include_directories(mep-kotlin-format-test PRIVATE src)
target_compile_options(mep-kotlin-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-kotlin-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-kotlin-format-test PRIVATE mep_c)
add_dependencies(tests mep-kotlin-format-test)

# The Java formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-java-format-test EXCLUDE_FROM_ALL src/java_format_test.c)
target_include_directories(mep-java-format-test PRIVATE src)
target_compile_options(mep-java-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-java-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-java-format-test PRIVATE mep_c)
add_dependencies(tests mep-java-format-test)

# The Nim formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-nim-format-test EXCLUDE_FROM_ALL src/nim_format_test.c)
target_include_directories(mep-nim-format-test PRIVATE src)
target_compile_options(mep-nim-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-nim-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-nim-format-test)

# The Ruby formatter (over the tree-sitter grammar); `--format FILE...`
# prints each file formatted, `--check FILE...` verifies a corpus.
add_executable(mep-ruby-format-test EXCLUDE_FROM_ALL src/ruby_format_test.c)
target_include_directories(mep-ruby-format-test PRIVATE src)
target_link_libraries(mep-ruby-format-test PRIVATE tree_sitter ts_ruby)
target_compile_definitions(mep-ruby-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-ruby-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ruby-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ruby-format-test)

# The Visual Basic formatter (lexer-based); `--format FILE...` prints each
# file formatted.
add_executable(mep-vb-format-test EXCLUDE_FROM_ALL src/vb_format_test.c)
target_include_directories(mep-vb-format-test PRIVATE src)
target_compile_definitions(mep-vb-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-vb-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-vb-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-vb-format-test)

# The PHP formatter (lexer-based); `--format FILE...` prints each file
# formatted, `--check FILE...` reports changed lines and fixed points.
add_executable(mep-php-format-test EXCLUDE_FROM_ALL src/php_format_test.c)
target_include_directories(mep-php-format-test PRIVATE src)
target_compile_definitions(mep-php-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-php-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-php-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-php-format-test)

add_executable(mep-swift-format-test EXCLUDE_FROM_ALL src/swift_format_test.c)
target_include_directories(mep-swift-format-test PRIVATE src)
target_link_libraries(mep-swift-format-test PRIVATE mep_c)
target_compile_definitions(mep-swift-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-swift-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-swift-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-swift-format-test)

add_executable(mep-pascal-format-test EXCLUDE_FROM_ALL src/pascal_format_test.c)
target_include_directories(mep-pascal-format-test PRIVATE src)
target_compile_definitions(mep-pascal-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-pascal-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pascal-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pascal-format-test)

# The Perl formatter (over tree-sitter-perl); `--format FILE...` prints each
# file formatted, `--check FILE...` reports changed lines and fixed points.
add_executable(mep-perl-format-test EXCLUDE_FROM_ALL src/perl_format_test.c)
target_include_directories(mep-perl-format-test PRIVATE src)
target_link_libraries(mep-perl-format-test PRIVATE tree_sitter ts_perl)
target_compile_definitions(mep-perl-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-perl-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-perl-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-perl-format-test)

# The APL formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-apl-format-test EXCLUDE_FROM_ALL src/apl_format_test.c)
target_include_directories(mep-apl-format-test PRIVATE src)
target_compile_options(mep-apl-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-apl-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-apl-format-test)

# The OCaml formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-ocaml-format-test EXCLUDE_FROM_ALL src/ocaml_format_test.c ${MEP_OCAML_FORMAT_SOURCES})
target_include_directories(mep-ocaml-format-test PRIVATE src)
target_compile_options(mep-ocaml-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ocaml-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ocaml-format-test)

# The D formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-d-format-test EXCLUDE_FROM_ALL src/d_format_test.c ${MEP_D_FORMAT_SOURCES})
target_include_directories(mep-d-format-test PRIVATE src)
target_compile_options(mep-d-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-d-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-d-format-test PRIVATE tree_sitter ts_d mep_c)
add_dependencies(tests mep-d-format-test)

# The Nix formatter (nixfmt's layout); `--format FILE...` prints each file
# formatted, for comparing with nixfmt on a corpus.
add_executable(mep-nix-format-test EXCLUDE_FROM_ALL src/nix_format_test.c)
target_include_directories(mep-nix-format-test PRIVATE src)
target_compile_options(mep-nix-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-nix-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-nix-format-test)

add_executable(mep-clojure-format-test EXCLUDE_FROM_ALL src/clojure_format_test.c src/clojure_format.c
               src/clojure_reader.c src/clojure_reader_token.c src/clojure_reader_tree.c)
target_include_directories(mep-clojure-format-test PRIVATE src)
target_link_libraries(mep-clojure-format-test PRIVATE mep_base)
target_compile_options(mep-clojure-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-clojure-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-clojure-format-test)

# The Common Lisp formatter (Emacs's common-lisp-indent-function layout);
# `--format FILE...` prints each file formatted, for comparing with Emacs
# on a corpus (tools/cl_format_compare.py).
add_executable(mep-lisp-format-test EXCLUDE_FROM_ALL src/lisp_format_test.c)
target_include_directories(mep-lisp-format-test PRIVATE src)
target_compile_options(mep-lisp-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-lisp-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-lisp-format-test PRIVATE mep_c)
add_dependencies(tests mep-lisp-format-test)

# The C formatter (clang-format's LLVM layout); `--format FILE...` prints
# each file formatted, for comparing with clang-format on a corpus.
add_executable(mep-c-format-test EXCLUDE_FROM_ALL src/c_format_test.c)
target_include_directories(mep-c-format-test PRIVATE src)
target_compile_options(mep-c-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-c-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-c-format-test)

# The dependency-free spell checker (spell.c): edit-distance/Soundex
# helpers, case-insensitive IsMisspelled with its skip rules and personal
# good/wrong overrides, Suggest ranking + capitalization, and spellfile
# persistence. Same CHECK()-based shape as mep-org-doc-test.
add_executable(mep-spell-test EXCLUDE_FROM_ALL src/spell_test.c)
target_include_directories(mep-spell-test PRIVATE src)
target_compile_options(mep-spell-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-spell-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-spell-test)

# The in-house Python formatter (python_format.c uses the C base library -- it
# includes <string> and <vector> and nothing else, and shells out to nothing):
# the tokenizer and the errors it has to refuse on, the spacing table,
# statement and bracket splitting with their trailing-comma rules, blank-line
# placement, and the token-equivalence check that backs the whole thing. Same
# CHECK()-based shape as mep-org-doc-test.
add_executable(mep-python-format-test EXCLUDE_FROM_ALL src/python_format_test.c)
target_include_directories(mep-python-format-test PRIVATE src)
target_compile_options(mep-python-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-python-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-python-format-test)

add_executable(mep-python-doc-format-test EXCLUDE_FROM_ALL src/python_doc_format_test.c)
target_include_directories(mep-python-doc-format-test PRIVATE src)
target_compile_options(mep-python-doc-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-python-doc-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-python-doc-format-test)

# The in-house C++ formatter: the lexer and the inputs it has to refuse
# on, the spacing table and the pointer/template/brace guesses behind it,
# unwrapped-line splitting and indentation, the bracket/operator/assignment
# splitter, preprocessor handling, and the token-equivalence check that backs
# the whole thing. Same CHECK()-based shape as mep-org-doc-test.
add_executable(mep-cpp-format-test EXCLUDE_FROM_ALL src/cpp_format_test.c)
target_include_directories(mep-cpp-format-test PRIVATE src)
target_compile_options(mep-cpp-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cpp-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cpp-format-test)

# Jupyter notebook helpers (notebook_doc.c is dependency-free apart from
# the header-only json.h): nbformat parse/serialize round trips, the
# percent-format text view and cell re-matching, output display/slot
# math, and the kernel wire protocol. Same CHECK()-based shape as
# mep-org-doc-test.
# The office editor's RTF loader and saver (src/office_rtf.c): a
# Word-shaped RTF into the paragraph/span model and back. office_doc.c
# for the model's helpers and image sniffing, image_doc for a picture's
# size; neither needs a window.
add_executable(mep-office-rtf-test EXCLUDE_FROM_ALL src/office_rtf_test.c)
target_include_directories(mep-office-rtf-test PRIVATE src)
target_compile_options(mep-office-rtf-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-office-rtf-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-office-rtf-test)

# The spreadsheet pane's view layer: the display order (filter + sort with
# the frozen header rows held out of both), the geometry that
# Editor::ResizeSheetViewport and main.cpp's grid renderer now BOTH read
# instead of each dividing by a constant of their own, the column stats,
# find-in-grid, and the apply-the-view-order-to-the-data rewrite. Pure
# CPU-side -- no window, no font, no GL context -- the same windowless
# model as mep-notebook-doc-test below. Links regex.c (via mep_c) for the regex
# filter.
add_executable(mep-sheet-view-test EXCLUDE_FROM_ALL src/sheet_view_test.c)
target_include_directories(mep-sheet-view-test PRIVATE src)
target_compile_options(mep-sheet-view-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-sheet-view-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-sheet-view-test)

add_executable(mep-notebook-doc-test EXCLUDE_FROM_ALL src/notebook_doc_test.c)
target_include_directories(mep-notebook-doc-test PRIVATE src)
target_compile_options(mep-notebook-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-notebook-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-notebook-doc-test)

# CHESS_SET_BENCHMARK_PLAN.md Phase 3: procedural texture generation
# (value noise/fBm, gradients, wood, marble, box blur) -- pure
# std::vector<unsigned char> buffer code, no GL context needed, so this
# links only image_procgen.c + png_codec.c (to dump sample PNGs for
# visual inspection) + deflate.c (png_codec's zlib dependency), same
# windowless model as mep-html-doc-test above.
add_executable(mep-image-procgen-test EXCLUDE_FROM_ALL src/image_procgen_test.c)
target_include_directories(mep-image-procgen-test PRIVATE src)
target_compile_options(mep-image-procgen-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-image-procgen-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-image-procgen-test)

# ANIMATION_VIDEO_PLAN.md Phase 2: jpeg_codec.h's new Encode(), round-
# tripped through its own pre-existing Decode(). Pure std::string/
# std::vector<unsigned char> buffer code, no GL context needed -- same
# windowless model as mep-image-procgen-test above. Links only
# jpeg_codec.c itself (Encode/Decode have no dependency on the rest of
# the image codec stack).
add_executable(mep-jpeg-codec-test EXCLUDE_FROM_ALL src/jpeg_encoder_test.c)
target_include_directories(mep-jpeg-codec-test PRIVATE src)
target_compile_options(mep-jpeg-codec-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-jpeg-codec-test PRIVATE ${MEP_SANITIZE_FLAGS})
if(UNIX)
    target_link_libraries(mep-jpeg-codec-test PRIVATE m)
endif()
add_dependencies(tests mep-jpeg-codec-test)

# image_codec.h's header-only dimension sniffer (Dimensions/
# DimensionsFile), checked against a full Decode of the same bytes --
# org inline images size themselves from it (Buffer::org_image_rows ->
# OrgImageLayoutFor), once per figure per rescan, which is what makes
# skipping the decode worth having. Links the whole codec dispatcher
# (image_codec.c calls into all four decoders, and deflate.c is
# png_codec's zlib), same windowless pure-buffer shape as
# mep-jpeg-codec-test above.
add_executable(mep-image-codec-test EXCLUDE_FROM_ALL src/image_codec_test.c
   )
target_include_directories(mep-image-codec-test PRIVATE src)
target_compile_options(mep-image-codec-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-image-codec-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-image-codec-test)

# PDFIUM_REMOVAL_PLAN.md Phase 2: pdf_object.h/.cpp's object-model
# parser/tokenizer, standalone -- no xref/document context needed yet.
# Same windowless, pure-buffer-parsing shape as mep-jpeg-codec-test above.
add_executable(mep-pdf-object-test EXCLUDE_FROM_ALL src/pdf_object_test.c)
target_include_directories(mep-pdf-object-test PRIVATE src)
target_compile_options(mep-pdf-object-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-object-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-object-test)

# PDFIUM_REMOVAL_PLAN.md Phase 3: pdf_xref.h/.cpp's cross-reference
# table/trailer parser + recovery, and pdf_filters.h/.cpp's FlateDecode/
# Predictor (landed early in Phase 3 -- see pdf_filters.h's own doc
# comment). Needs deflate.c (FlateDecode's own dependency, and used
# by this test to build synthetic compressed fixtures), pdf_object.cpp,
# and jpeg_codec.c (pdf_filters.cpp's DCTDecode, added in Phase 4,
# pulls this in transitively even though this test doesn't exercise it
# directly). Same windowless, pure-buffer-parsing shape as
# mep-pdf-object-test above.
add_executable(mep-pdf-xref-test EXCLUDE_FROM_ALL src/pdf_xref_test.c)
target_include_directories(mep-pdf-xref-test PRIVATE src)
target_compile_options(mep-pdf-xref-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-xref-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-xref-test)

# PDFIUM_REMOVAL_PLAN.md Phase 12: pdf_crypt.h/.cpp's hand-rolled MD5/
# RC4/AES-128 primitives and Standard Security Handler key derivation --
# deliberately dependency-free (see pdf_crypt.h's own "Scoping decision
# -- no OpenSSL"), so this needs nothing beyond pdf_object.cpp (the
# Object type SetupStandardSecurityHandler reads /Filter/V/R/O/U/P/
# Length/CF from). Pure computational module otherwise, same windowless
# shape as mep-pdf-object-test above.
add_executable(mep-pdf-crypt-test EXCLUDE_FROM_ALL src/pdf_crypt_test.c)
target_include_directories(mep-pdf-crypt-test PRIVATE src)
target_compile_options(mep-pdf-crypt-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-crypt-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-crypt-test)

# text_diff.h/.cpp's Myers diff -- the git gutter's hunk engine, and
# the one place in this codebase whose cost is quadratic in its input if
# left unbounded (see text_diff.h's kMaxEditDistance note). The
# randomized round-trip in this test is what guards the trimmed
# backtracking trace that bound made possible.
add_executable(mep-text-diff-test EXCLUDE_FROM_ALL src/text_diff_test.c)
target_include_directories(mep-text-diff-test PRIVATE src)
target_compile_options(mep-text-diff-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-text-diff-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-text-diff-test)

# ccitt_codec.h/.cpp's Group 3/Group 4 fax decoder, against strips
# libtiff encoded (see that test's own header). Standalone: the codec
# deliberately depends on nothing but the standard library.
add_executable(mep-ccitt-codec-test EXCLUDE_FROM_ALL src/ccitt_codec_test.c)
target_include_directories(mep-ccitt-codec-test PRIVATE src)
target_compile_options(mep-ccitt-codec-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ccitt-codec-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ccitt-codec-test)

# PDFIUM_REMOVAL_PLAN.md Phase 4: pdf_filters.h/.cpp's remaining stream
# filters (ASCIIHex/ASCII85/RunLength/LZW/DCT/CCITTFax) and the /Filter-array
# chain dispatcher -- FlateDecode+Predictor already covered by
# mep-pdf-xref-test in Phase 3. Needs jpeg_codec.c (DCTDecode's own
# dependency, and jpeg::Encode to build this test's synthetic JPEG) and
# deflate.c (FlateDecode, exercised via DecodeStream's chain test).
add_executable(mep-pdf-filters-test EXCLUDE_FROM_ALL src/pdf_filters_test.c)
target_include_directories(mep-pdf-filters-test PRIVATE src)
target_compile_options(mep-pdf-filters-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-filters-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-filters-test)

# PDFIUM_REMOVAL_PLAN.md Phase 5: pdf_document.h/.cpp's page-tree
# flattening (inheritance of /Resources/MediaBox/Rotate, cycle
# protection). Needs pdf_xref.cpp/pdf_filters.cpp/pdf_object.cpp/
# deflate.c/jpeg_codec.c transitively (pdf_document.cpp resolves
# objects through pdf_xref.h, same as mep-pdf-xref-test above).
add_executable(mep-pdf-document-test EXCLUDE_FROM_ALL src/pdf_document_test.c)
target_include_directories(mep-pdf-document-test PRIVATE src)
target_compile_options(mep-pdf-document-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-document-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-document-test)

# pdf_outline.h/.cpp's PDF /Outlines (bookmarks) tree reader -- the
# Structure sidebar's PDF-buffer support, an independent successor to
# PDFIUM_REMOVAL_PLAN.md's own 14 phases. Same dependency set as
# mep-pdf-document-test above (pdf_outline.cpp only needs pdf_document.h
# for the page-index lookup, no rendering/font/text-extraction stack).
add_executable(mep-pdf-outline-test EXCLUDE_FROM_ALL src/pdf_outline_test.c)
target_include_directories(mep-pdf-outline-test PRIVATE src)
target_compile_options(mep-pdf-outline-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-outline-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-outline-test)

# pdf_links.h/.cpp's PDF Link-annotation reader -- the hint system's PDF
# hyperlink targets (HINT_SYSTEM.md). Same dependency set as
# mep-pdf-outline-test (whose ResolveDestPage it reuses directly) plus
# pdf_outline.cpp itself; no rendering/font/text-extraction stack needed
# (pdf_links.cpp keeps its own tiny page-to-device transform rather than
# linking pdf_content.cpp for it -- see that file's own comment).
add_executable(mep-pdf-links-test EXCLUDE_FROM_ALL src/pdf_links_test.c)
target_include_directories(mep-pdf-links-test PRIVATE src)
target_compile_options(mep-pdf-links-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-links-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-links-test)

# Markup-annotation reader (pdf_annots.cpp): /Highlight + /Text into a
# point-space model, a fork of pdf_links.cpp -- same minimal dependency set.
add_executable(mep-pdf-annots-test EXCLUDE_FROM_ALL src/pdf_annots_test.c)
target_include_directories(mep-pdf-annots-test PRIVATE src)
target_compile_options(mep-pdf-annots-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-annots-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-annots-test)

# PDF writer (pdf_writer.cpp): object serializer + incremental-update
# builder. Needs pdf_annots.cpp for the annotation model plus the parse/
# xref/filter stack it round-trips against.
add_executable(mep-pdf-writer-test EXCLUDE_FROM_ALL src/pdf_writer_test.c)
target_include_directories(mep-pdf-writer-test PRIVATE src)
target_compile_options(mep-pdf-writer-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-writer-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-writer-test)

# PDFIUM_REMOVAL_PLAN.md Phase 6: gfx/rasterizer.h/.cpp's even-odd fill
# rule and cubic Bezier flattening -- the two additions on top of the
# pure extraction from truetype.c (verified separately via live
# glyph-rendering screenshots, since glyph rendering itself only
# exercises the nonzero rule + quadratic flattening). Pure computational
# module, no other dependencies.
add_executable(mep-rasterizer-test EXCLUDE_FROM_ALL src/gfx/rasterizer_test.c)
target_include_directories(mep-rasterizer-test PRIVATE src)
target_compile_options(mep-rasterizer-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-rasterizer-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-rasterizer-test)

# PDFIUM_REMOVAL_PLAN.md Phase 7 (graphics state, paths, clipping,
# color, Form XObjects) + Phase 10 (pdf_font.cpp's text-showing
# operators, added to this same target rather than a separate one since
# text rendering can only be verified meaningfully through the full
# RenderContentStream pipeline -- a font's glyph bitmap in isolation,
# covered by mep-pdf-font-test, doesn't prove it draws in the right
# place). Needs the full pdf_* + gfx/cff.c + gfx/truetype.c +
# gfx/rasterizer.c + deflate.c/jpeg_codec.c stack.
add_executable(mep-pdf-content-test EXCLUDE_FROM_ALL src/pdf_content_test.c)
target_include_directories(mep-pdf-content-test PRIVATE src)
target_compile_options(mep-pdf-content-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-content-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-content-test)

# PDFIUM_REMOVAL_PLAN.md Phase 11: pdf_text.h/.c's document-wide
# Search/MatchRectsForPage, built on pdf_content.cpp's
# ExtractContentStreamText -- same "standalone test target only" pattern,
# not yet wired into mep_core/the live app (Phase 13's job).
add_executable(mep-pdf-text-test EXCLUDE_FROM_ALL src/pdf_text_test.c)
target_include_directories(mep-pdf-text-test PRIVATE src)
target_compile_options(mep-pdf-text-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-text-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-text-test)

# mep-pdf-probe: a headless CLI over the PDF stack, so extraction/render
# behaviour is measurable from a script (tools/pdf_accuracy.py) over a
# corpus of real files. Same link set as mep-pdf-text-test plus the PNG
# encoder for `render`. Not a test -- it asserts nothing; it reports.
add_executable(mep-pdf-probe EXCLUDE_FROM_ALL src/pdf_probe_main.c)
target_include_directories(mep-pdf-probe PRIVATE src)
# A C executable: the C driver does not link libm by itself.
if(UNIX)
    target_link_libraries(mep-pdf-probe PRIVATE m)
endif()
target_compile_options(mep-pdf-probe PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-probe PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-probe)

# mep-pdf-bench: timings for the PDF paths a reader waits on -- page
# rasterization and per-page text extraction. Nothing timed the PDF
# stack before; MEP_PDF_PROF=1 only reports frames already over 100ms.
# Appends to bench_results/history.jsonl like every other bench here.
add_executable(mep-pdf-bench EXCLUDE_FROM_ALL src/pdf_bench_main.c)
target_include_directories(mep-pdf-bench PRIVATE src)
target_compile_options(mep-pdf-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-bench PRIVATE ${MEP_SANITIZE_FLAGS})
if(NOT WIN32)
    target_link_libraries(mep-pdf-bench PRIVATE m)
endif()
add_dependencies(tests mep-pdf-bench)

# mep-theme-recolor-test: the night-mode recolour's numeric invariants
# (a light theme is a no-op; a dark theme preserves perceived ink).
# Header-only, so it links nothing.
add_executable(mep-theme-recolor-test EXCLUDE_FROM_ALL src/theme_recolor_test.c)
target_include_directories(mep-theme-recolor-test PRIVATE src)
target_compile_options(mep-theme-recolor-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-theme-recolor-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-theme-recolor-test)

# mep-text-quality-test: the threshold that decides whether asking a
# model about a PDF page quotes its text or sends the page as an image.
# Header-only, so it links nothing.
add_executable(mep-text-quality-test EXCLUDE_FROM_ALL src/text_quality_test.c)
target_include_directories(mep-text-quality-test PRIVATE src)
target_compile_options(mep-text-quality-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-text-quality-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-text-quality-test)

# PDFIUM_REMOVAL_PLAN.md Phase 9: gfx/cff.h/.cpp's CFF/Type2-charstring
# outline engine -- not yet wired into mep_core/the live app (that's
# Phase 13's swap-in job), same "standalone test target only" pattern
# every other pdf_*.cpp module has followed throughout this plan. Needs
# rasterizer.c for the shared scanline fill.
add_executable(mep-cff-test EXCLUDE_FROM_ALL src/gfx/cff_test.c)
target_include_directories(mep-cff-test PRIVATE src)
target_compile_options(mep-cff-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cff-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cff-test)

# gfx/type1.h/.cpp's Type 1 font program parser + charstring
# interpreter (the /FontFile sibling of gfx/cff.c -- what pdflatex
# embeds for every Computer Modern font). Builds its own synthetic,
# eexec-encrypted fonts in the test, so it needs only the shared
# rasterizer.
add_executable(mep-type1-test EXCLUDE_FROM_ALL src/gfx/type1_test.c)
target_include_directories(mep-type1-test PRIVATE src)
target_compile_options(mep-type1-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-type1-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-type1-test)

# PDFIUM_REMOVAL_PLAN.md Phase 10: pdf_encodings.h/.cpp's Standard/
# WinAnsi/MacRoman encoding tables, AGL-subset name->Unicode resolver,
# and CFF standard-strings table. Pure static-data module, no other
# dependencies.
add_executable(mep-pdf-encodings-test EXCLUDE_FROM_ALL src/pdf_encodings_test.c)
target_include_directories(mep-pdf-encodings-test PRIVATE src)
target_compile_options(mep-pdf-encodings-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-encodings-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-encodings-test)

# PDFIUM_REMOVAL_PLAN.md Phase 10: pdf_font.h/.cpp's font-dict wiring
# (simple + composite, standard-14 substitution). Needs the full pdf_*
# + gfx/cff.c + gfx/truetype.c + gfx/rasterizer.c + deflate.c/
# jpeg_codec.c stack (font-dict resolution walks Resources/Font,
# decodes embedded FontFile2/3 streams, and falls back to mep's own
# vendored Liberation fonts via office_font_data*.h).
add_executable(mep-pdf-font-test EXCLUDE_FROM_ALL src/pdf_font_test.c)
target_include_directories(mep-pdf-font-test PRIVATE src)
target_compile_options(mep-pdf-font-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-font-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-font-test)

# ANIMATION_VIDEO_PLAN.md Phase 3: mov_container.h's WriteMovFile/
# OpenMovFile/ReadMovFrameJpeg, round-tripped against jpeg_codec.h-
# encoded synthetic frames. Same windowless, pure-file-I/O shape as
# mep-jpeg-codec-test above.
add_executable(mep-mov-container-test EXCLUDE_FROM_ALL src/mov_container_test.c)
target_include_directories(mep-mov-container-test PRIVATE src)
target_compile_options(mep-mov-container-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mov-container-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mov-container-test)

# In-pane YouTube player (Mode::Youtube): youtube_player.h's pure helpers
# -- InnerTube request bodies, player/search response parsing, format
# choice, the curl command lines -- with no network or display, same shape
# as mep-mov-container-test above.
add_executable(mep-youtube-player-test EXCLUDE_FROM_ALL src/youtube_player_test.c)
target_include_directories(mep-youtube-player-test PRIVATE src)
target_compile_options(mep-youtube-player-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-youtube-player-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-youtube-player-test)

# The email client's pure half (mail.h): encodings, MIME, addresses,
# dates, drafts, the outgoing message, IMAP responses and curl traces,
# accounts, and the vault's crypto against its RFC test vectors -- no
# network, no display.
add_executable(mep-mail-test EXCLUDE_FROM_ALL src/mail_test.c)
target_include_directories(mep-mail-test PRIVATE src)
target_compile_options(mep-mail-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mail-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mail-test)

# The YouTube player's in-house media stack (mp4_player.h): the MP4
# demuxer (progressive and fragmented, built box by box in the test), the
# AAC-LC decoder and the H.264 decoder (Baseline/Main/High, CAVLC and
# CABAC). Each test is self-contained -- synthetic or embedded streams --
# and optionally takes real files as arguments.
add_executable(mep-mp4-demux-test EXCLUDE_FROM_ALL src/mp4_demux_test.c)
add_executable(mep-aac-decoder-test EXCLUDE_FROM_ALL src/aac_decoder_test.c)
add_executable(mep-h264-decoder-test EXCLUDE_FROM_ALL src/h264_decoder_test.c)
foreach(t mep-mp4-demux-test mep-aac-decoder-test mep-h264-decoder-test)
    target_include_directories(${t} PRIVATE src)
    target_compile_options(${t} PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(${t} PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests ${t})
endforeach()

# NVIM_PARITY_PLAN.md Part I Phase 5: folds.h's NormalizeFoldList -- the
# fold-set invariants (ranges inside the file, no duplicate ranges, nesting
# never crossing) whose violation is what "the fold broke and I can't open
# it" actually is. Header-only and std-only, so this links nothing at all:
# the same windowless model as mep-html-doc-test above.
add_executable(mep-fold-test EXCLUDE_FROM_ALL src/fold_test.c)
target_include_directories(mep-fold-test PRIVATE src)
target_compile_options(mep-fold-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fold-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fold-test)

if(NOT EMSCRIPTEN)
    function(mep_editor_test target)
        add_executable(${target} EXCLUDE_FROM_ALL ${ARGN} src/bench/editor_ui_stubs.c
            src/collab_session.c ${MEP_COLLAB_WEBSOCKET_SOURCE})
        mep_link_editor(${target})
        target_include_directories(${target} PRIVATE src)
        target_compile_options(${target} PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(${target} PRIVATE ${MEP_SANITIZE_FLAGS})
        if(OpenSSL_FOUND)
            target_link_libraries(${target} PRIVATE OpenSSL::SSL OpenSSL::Crypto)
        endif()
        if(WIN32)
            target_link_libraries(${target} PRIVATE ws2_32)
        else()
            target_link_libraries(${target} PRIVATE Threads::Threads)
        endif()
        add_dependencies(tests ${target})
    endfunction()
    mep_editor_test(mep-pure-c-editor-test src/pure_c/tests/editor_test.c)
    mep_editor_test(mep-editor-mail-test src/editor_mail_test.c src/pure_c/tests/fixture.c)
    mep_editor_test(mep-editor-fold-test src/editor_fold_test.c src/pure_c/tests/fixture.c)
    mep_editor_test(mep-editor-reload-test src/editor_reload_test.c src/pure_c/tests/fixture.c)
    # Annotate mode's keyboard caret on real PDFs: in view on entry, on
    # screen after every key, every row visited in reading order, plus a
    # printed smoothness report. Takes PDF paths; defaults to the local
    # twocolumn_header.pdf fixture (`just pdf-fixtures`), skipped if absent.
    mep_editor_test(mep-pdf-caret-test src/pdf_caret_test.c src/pure_c/tests/fixture.c)
    mep_editor_test(mep-editor-text-object-test src/editor_text_object_test.c src/pure_c/tests/fixture.c)
    mep_editor_test(mep-editor-block-settings-test src/editor_block_settings_test.c src/pure_c/tests/fixture.c)
endif()

# mep-bench (plans/PERFORMANCE_PLAN.md): the headless benchmark suite for
# mep's own libraries -- editor core, syntax, codecs, regex, search, git,
# documents. The suites register their workloads with the C harness.
# Links mep_core like mep-pure-c-editor-test, since the editor benchmarks
# drive a real windowless Editor. Run through tools/bench.py / `just bench`.
if(NOT EMSCRIPTEN AND NOT WIN32)
    add_executable(mep-bench EXCLUDE_FROM_ALL src/bench/mep_bench_main.c src/bench/bench_core.c
        src/bench/bench_syntax.c src/bench/bench_editor.c src/bench/editor_ui_stubs.c src/bench/bench_project.c src/bench/bench_docs.c
        src/bench/bench_libs.c src/bench/bench_format.c src/bench/bench_compute.c src/bench/fixtures.c
        src/collab_session.c ${MEP_COLLAB_WEBSOCKET_SOURCE})
    mep_link_editor(mep-bench)
    target_link_libraries(mep-bench PRIVATE Threads::Threads)
    target_include_directories(mep-bench PRIVATE src)
    target_compile_definitions(mep-bench PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    set_source_files_properties(src/bench_util.c PROPERTIES COMPILE_DEFINITIONS
        "MEP_BENCH_BUILD=\"${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION} ${CMAKE_BUILD_TYPE}\"")
    target_compile_options(mep-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-bench PRIVATE ${MEP_SANITIZE_FLAGS})
    if(OpenSSL_FOUND)
        target_link_libraries(mep-bench PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()
    add_dependencies(tests mep-bench)
endif()

# WORKSPACES_PLAN.md Phase 12: pure-helper test (worktree dir derivation,
# porcelain parsing, name validation, session JSON round trip). Links only
# workspace_git.c, same windowless model as mep-html-doc-test above.
if(NOT EMSCRIPTEN)
    # Job teardown: every shape of child that used to leave a Job's
    # destructor blocked (see src/job_test.c's header). Windowless, so it
    # runs with the rest of `just test` rather than in test-gui.
    if(WIN32)
        add_executable(mep-job-test EXCLUDE_FROM_ALL src/job_win_test.c src/job_win_test_child.c)
        target_compile_definitions(mep-job-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
        add_dependencies(mep-job-test mep-c-lsp)
    else()
        add_executable(mep-job-test EXCLUDE_FROM_ALL src/job_test.c)
    endif()
    target_include_directories(mep-job-test PRIVATE src)
    target_compile_options(mep-job-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-job-test PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-job-test PRIVATE Threads::Threads)
    add_dependencies(tests mep-job-test)

    # The builtin ripgrep (project_search.h) and the in-process Job it runs as.
    add_executable(mep-project-search-test EXCLUDE_FROM_ALL src/project_search_test.c
                  )
    target_include_directories(mep-project-search-test PRIVATE src)
    target_compile_options(mep-project-search-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-project-search-test PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-project-search-test PRIVATE Threads::Threads)
    add_dependencies(tests mep-project-search-test)

    add_executable(mep-workspace-test EXCLUDE_FROM_ALL src/workspace_test.c)
    target_include_directories(mep-workspace-test PRIVATE src)
    target_compile_options(mep-workspace-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-workspace-test PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-workspace-test)

    # The in-house git (src/git/, DEPENDENCY_REMOVAL_PLAN.md Phase 4),
    # cross-checked against the real git CLI -- a *test* dependency only:
    # it builds the scratch repositories and is the oracle. Also runs
    # status/log against this source tree (MEP_SOURCE_DIR) as a perf check.
    add_executable(mep-git-test EXCLUDE_FROM_ALL src/git/git_test.c)
    target_include_directories(mep-git-test PRIVATE src)
    target_compile_definitions(mep-git-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_compile_options(mep-git-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-git-test PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-git-test)
endif()

# MODEL3D.md: covers Scene bookkeeping and the glTF exporter -- the half of
# model3d_doc.cpp that's pure CPU logic. Deliberately does NOT exercise
# LoadModel3DFile/AddPrimitiveToScene (both need a live GL context via
# gfx::UploadMesh, the one thing this windowless binary avoids) or open a
# window -- but still links the full native gfx:: backend (not just
# gfx/backend.cpp) since model3d_doc.cpp references its symbols even in
# the functions this test never calls, and calls gfx::SetBackends() at
# startup so the pure-CPU calls it does exercise (GenImageColor/
# ExportImage/LoadImage/ImageFormat/UnloadImage, none of which touch GL --
# see backend_native_renderer2d.cpp) have a backend installed. Native-only,
# matching mep-workspace-test's own gating above (the feature itself is
# native-only regardless, see MODEL3D_PLAN.md).
if(NOT EMSCRIPTEN)
    set(MEP_MODEL3D_TEST_GFX_SOURCES ${MEP_GFX_NATIVE_SOURCES})
    add_executable(mep-model3d-doc-test EXCLUDE_FROM_ALL src/model3d_doc_test.c
        ${MEP_MODEL3D_TEST_GFX_SOURCES})
    target_include_directories(mep-model3d-doc-test PRIVATE src)
    target_link_libraries(mep-model3d-doc-test PRIVATE mep_c mep_base)
    target_compile_definitions(mep-model3d-doc-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    if(APPLE)
        target_link_libraries(mep-model3d-doc-test PRIVATE OpenGL::GL "-framework Cocoa" "-framework AudioToolbox" Threads::Threads)
    elseif(WIN32)
        target_link_libraries(mep-model3d-doc-test PRIVATE OpenGL::GL user32 gdi32 winmm)
    else()
        target_link_libraries(mep-model3d-doc-test PRIVATE X11::X11 ${CMAKE_DL_LIBS})
    endif()
    if(NOT WIN32 AND NOT APPLE)
        target_link_libraries(mep-model3d-doc-test PRIVATE Threads::Threads m ${MEP_AUDIO_LIB})
    endif()
    target_compile_options(mep-model3d-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-model3d-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-model3d-doc-test)
endif()

# The in-house .blend reader (blend_file.c: header/blocks/SDNA,
# blend_scene.c: meshes/materials/transforms) and the zstd decoder
# compressed .blend files need. Pure CPU, links nothing but its own
# sources; reads the committed fixtures under test/fixtures/.
add_executable(mep-blend-import-test EXCLUDE_FROM_ALL src/blend_import_test.c)
target_include_directories(mep-blend-import-test PRIVATE src)
target_compile_definitions(mep-blend-import-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-blend-import-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-blend-import-test PRIVATE ${MEP_SANITIZE_FLAGS})
if(NOT WIN32)
    target_link_libraries(mep-blend-import-test PRIVATE m)
endif()
add_dependencies(tests mep-blend-import-test)

# Collaboration's WebSocket handshake needs SHA-1.  OpenSSL is the one
# deliberate native-only dependency permitted for secure transport support;
# the framing, session protocol, and relay remain mep's own C++ code.
if(NOT EMSCRIPTEN)
    # OpenSSL itself is detected much earlier (see the MEP_COLLAB_WEBSOCKET_SOURCE
    # block above mep_core): several test targets below `mep` need to know
    # which of the two transport sources they are linking before this point
    # in the file is reached.
    target_sources(mep PRIVATE src/collab_session.c ${MEP_COLLAB_WEBSOCKET_SOURCE})
    if(OpenSSL_FOUND)
        target_link_libraries(mep PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()
    if(WIN32)
        # collab_websocket.c's own winsock half (and the stub's absence
        # of one) still leaves CollabSession needing the socket library
        # on this platform.
        target_link_libraries(mep PRIVATE ws2_32)
    endif()
endif()

# The collaboration relay and its tests, which exist only when there is a
# real transport to build them against -- unlike `mep` above, none of them
# has a useful meaning linked against the stub.
if(NOT EMSCRIPTEN AND OpenSSL_FOUND)
    add_executable(mep-collabd src/collab_relay.c src/collab_websocket.c)
    target_include_directories(mep-collabd PRIVATE src)
    target_compile_options(mep-collabd PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-collabd PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-collabd PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    if(NOT WIN32)
        target_link_libraries(mep-collabd PRIVATE Threads::Threads)
    else()
        target_link_libraries(mep-collabd PRIVATE ws2_32)
    endif()
    add_executable(mep-collab-crdt-test EXCLUDE_FROM_ALL src/collab_crdt_test.c)
    target_include_directories(mep-collab-crdt-test PRIVATE src)
    target_compile_options(mep-collab-crdt-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-collab-crdt-test PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-collab-crdt-test)
    # CRDT_PERFORMANCE_PLAN.md Phase 1: persistent benchmarks (`just
    # bench`), not part of `just test` -- these write timed results to
    # bench_results/history.jsonl rather than asserting pass/fail.
    add_executable(mep-crdt-bench EXCLUDE_FROM_ALL src/text_crdt_bench.c)
    target_include_directories(mep-crdt-bench PRIVATE src)
    target_compile_options(mep-crdt-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-crdt-bench PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-crdt-bench)
    # How fast a :terminal pane swallows child output (src/vterm_bench.c
    # -- the scrolling path is what a chatty child spends mep's main
    # thread on).
    add_executable(mep-vterm-bench EXCLUDE_FROM_ALL src/vterm_bench.c)
    target_include_directories(mep-vterm-bench PRIVATE src)
    target_compile_options(mep-vterm-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-vterm-bench PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-vterm-bench)

    add_executable(mep-buffer-bench EXCLUDE_FROM_ALL src/text_buffer_bench.c)
    target_include_directories(mep-buffer-bench PRIVATE src)
    target_compile_options(mep-buffer-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-buffer-bench PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-buffer-bench)
    # Links only against `lua` (not mep_core/editor.cpp) -- see the bench
    # file's own top comment for why a bare lua_State is enough to measure
    # the mep.on_frame dispatch cost this guards (FIX_PERFORMANCE_ISSUES).
    add_executable(mep-lua-frame-hook-bench EXCLUDE_FROM_ALL src/lua_frame_hook_bench.c)
    target_include_directories(mep-lua-frame-hook-bench PRIVATE src)
    target_compile_options(mep-lua-frame-hook-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-lua-frame-hook-bench PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-lua-frame-hook-bench PRIVATE lua)
    if(NOT WIN32)
        target_link_libraries(mep-lua-frame-hook-bench PRIVATE m)
    endif()
    add_dependencies(tests mep-lua-frame-hook-bench)
    add_executable(mep-collab-session-test EXCLUDE_FROM_ALL src/collab_session_test.c src/collab_session.c src/collab_websocket.c)
    target_include_directories(mep-collab-session-test PRIVATE src)
    target_compile_options(mep-collab-session-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-collab-session-test PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-collab-session-test PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    add_dependencies(mep-collab-session-test mep-collabd)
    add_dependencies(tests mep-collab-session-test)
    if(NOT WIN32)
        target_link_libraries(mep-collab-session-test PRIVATE Threads::Threads)
    else()
        target_link_libraries(mep-collab-session-test PRIVATE ws2_32)
    endif()
    if(NOT WIN32)
        # Unlike the collab tests above, this spawns the real native `mep`
        # binary (path given as argv[1]) and needs a live display -- run by
        # hand (`./mep-agent-rpc-test ./mep`), not wired into an automated
        # ctest suite, matching how the collab tests here aren't either.
        add_executable(mep-agent-rpc-test EXCLUDE_FROM_ALL src/agent_rpc_test.c src/agent_rpc_test_harness.c)
        target_include_directories(mep-agent-rpc-test PRIVATE src)
        target_compile_options(mep-agent-rpc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-agent-rpc-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-agent-rpc-test PRIVATE Threads::Threads m)
        add_dependencies(tests mep-agent-rpc-test)

        # WORKSPACES_PLAN.md Phase 10's other half: session *restore*, which
        # only exists in a second process reading the first one's session
        # file, so it needs two real mep instances rather than one. Same
        # spawn-and-drive shape and harness as mep-agent-rpc-test above; run
        # by hand the same way: `./mep-session-restore-test ./mep`. Links
        # workspace_git.c for WorkspaceStatePath, so the test looks for the
        # session file where mep actually writes it instead of rebuilding
        # that slug-and-hash convention by hand.
        add_executable(mep-session-restore-test EXCLUDE_FROM_ALL src/session_restore_test.c src/agent_rpc_test_harness.c)
        target_include_directories(mep-session-restore-test PRIVATE src)
        target_compile_options(mep-session-restore-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-session-restore-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-session-restore-test PRIVATE Threads::Threads m)
        add_dependencies(tests mep-session-restore-test)

        # Part D.5: the same "spawn a real mep and drive its socket" shape,
        # for the sketcher's whole stack -- RPC dispatch, the Editor
        # methods the keyboard also calls, the solver, and back out as
        # JSON. Run by hand the same way:
        # `./mep-cad-sketch-live-test ./mep`.
        add_executable(mep-cad-sketch-live-test EXCLUDE_FROM_ALL src/cad_sketch_live_test.c src/agent_rpc_test_harness.c)
        target_include_directories(mep-cad-sketch-live-test PRIVATE src)
        target_compile_options(mep-cad-sketch-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-cad-sketch-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        # A C executable: the C driver does not link libm by itself.
        target_link_libraries(mep-cad-sketch-live-test PRIVATE Threads::Threads m)
        add_dependencies(tests mep-cad-sketch-live-test)

        # Part F.5: the CAD part pane, driven through a live mep's agent
        # socket. Same shape and same requirement as the sketcher's live
        # test above: `./mep-cad-live-test ./mep`.
        add_executable(mep-viewer-live-test EXCLUDE_FROM_ALL src/viewer_live_test.c src/agent_rpc_test_harness.c)
        target_include_directories(mep-viewer-live-test PRIVATE src)
        target_compile_options(mep-viewer-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-viewer-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        # A C executable: the C driver does not link libm by itself.
        target_link_libraries(mep-viewer-live-test PRIVATE Threads::Threads m)
        add_dependencies(tests mep-viewer-live-test)

        # :qa! really ends the process -- the shutdown-hang regression
        # test (see the file's own header). Same shape and requirement as
        # the live tests above: `./mep-quit-live-test ./mep`.
        add_executable(mep-quit-live-test EXCLUDE_FROM_ALL src/quit_live_test.c src/agent_rpc_test_harness.c)
        target_include_directories(mep-quit-live-test PRIVATE src)
        target_compile_options(mep-quit-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-quit-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        # A C executable: the C driver does not link libm by itself.
        target_link_libraries(mep-quit-live-test PRIVATE Threads::Threads m)
        add_dependencies(tests mep-quit-live-test)

        # The MCP bridge end to end: spawns a real mep and a real mep-mcp
        # wrapping it, and drives the bridge over its stdio transport the
        # way an MCP client does. `./mep-mcp-live-test ./mep` (finds
        # ./mep-mcp beside it, so build that target too).
        add_executable(mep-mcp-live-test EXCLUDE_FROM_ALL src/mcp_live_test.c src/agent_rpc_test_harness.c)
        target_include_directories(mep-mcp-live-test PRIVATE src)
        target_compile_options(mep-mcp-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-mcp-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-mcp-live-test PRIVATE Threads::Threads m)
        add_dependencies(mep-mcp-live-test mep-mcp)
        add_dependencies(tests mep-mcp-live-test)

add_executable(mep-cad-live-test EXCLUDE_FROM_ALL src/cad_live_test.c src/agent_rpc_test_harness.c)
        target_include_directories(mep-cad-live-test PRIVATE src)
        target_compile_options(mep-cad-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-cad-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        # A C executable: the C driver does not link libm by itself.
        target_link_libraries(mep-cad-live-test PRIVATE Threads::Threads m)
        add_dependencies(tests mep-cad-live-test)

add_executable(mep-cad-fem-api-live-test EXCLUDE_FROM_ALL src/cad_fem_api_live_test.c src/agent_rpc_test_harness.c)
        target_include_directories(mep-cad-fem-api-live-test PRIVATE src)
        target_compile_options(mep-cad-fem-api-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-cad-fem-api-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        # A C executable: the C driver does not link libm by itself.
        target_link_libraries(mep-cad-fem-api-live-test PRIVATE Threads::Threads m)
        add_dependencies(tests mep-cad-fem-api-live-test)

    endif()
endif()

if(EMSCRIPTEN)
    set(CMAKE_EXECUTABLE_SUFFIX ".html")
    # Keep room for the formatter's bounded recursive parser and printer.
    target_link_options(mep-nix-format-test PRIVATE "-sSTACK_SIZE=2097152")
    target_link_options(mep-go-format-test PRIVATE "-sSTACK_SIZE=2097152")
    # Exercise the bounded language-server parser with the editor's stack budget.
    target_link_options(mep-cpp-lsp-test PRIVATE "-sSTACK_SIZE=2097152")
    target_link_options(mep-c-lsp-test PRIVATE "-sSTACK_SIZE=2097152")
    target_link_options(mep PRIVATE
        "-sSTACK_SIZE=2097152"
        # WebGL 2 (GLES 3): gl_shader.c's shaders are "#version 300 es"
        # and backend_native_emscripten.cpp asks for a version-2 context,
        # which Emscripten's GL library only supports when linked for it.
        # (Before these flags the GLFW-era build got a WebGL 1 context,
        # every shader failed to compile and the page stayed blank.)
        "-sMAX_WEBGL_VERSION=2"
        "-sMIN_WEBGL_VERSION=2"
        "-sFULL_ES3=1"
        # No -sASYNCIFY: the editor's file-bridge calls use synchronous
        # XHR (blocking the JS main thread directly) rather than an
        # awaited fetch(), specifically to avoid linking Asyncify at all --
        # see the comment above mep_js_read_file in editor.cpp for the
        # severe memory leak that caused (Asyncify instruments the entire
        # reachable call graph, including the per-frame Lua polling loop,
        # not just the functions that actually need to suspend).
        "-sALLOW_MEMORY_GROWTH=1"
        # Embeds the .wasm as base64 inside mep.js so the launcher can open
        # the build with a plain file:// URL instead of running a local
        # HTTP server (see launcher/serve.ts for why that mattered).
        "-sSINGLE_FILE=1"
        "--shell-file=${CMAKE_SOURCE_DIR}/web/shell.html"
    )
    # Emscripten 4.0.18 switched SINGLE_FILE's wasm embedding from base64
    # to raw bytes in a UTF-8 string literal. mep's data segments contain
    # literal "</script>" text (HTML export templates), which ends the
    # inline <script> element early, so the page dies with "'' literal not
    # terminated". Keep the base64 encoding, which can't contain '<'.
    if(EMSCRIPTEN_VERSION VERSION_GREATER_EQUAL 4.0.18)
        target_link_options(mep PRIVATE "-sSINGLE_FILE_BINARY_ENCODE=0")
    endif()
endif()

# --- ctest registration ----------------------------------------------------
# Every windowless test binary `just test` runs, registered with ctest under
# its own target name, so `ctest --test-dir build/native` (and the Tests
# sidebar, which lists `ctest --show-only=json-v1` and runs one test with
# `cmake --build --target <name> && ctest -R ^<name>$`) see the same suite.
# The binaries stay EXCLUDE_FROM_ALL: build them with the `tests` target (or
# one at a time) first, or ctest reports the unbuilt ones as "Not Run".
# Run from the source root, as `just test` does -- several tests open
# fixtures by repo-relative path. Left out: mep-collab-session-test (needs a
# live ws:// relay URL) and the test-gui binaries (need a display and a
# path to mep itself).
if(NOT EMSCRIPTEN)
    enable_testing()
    set(MEP_CTEST_TARGETS
        mep-crystal-lsp-test
        mep-crystal-format-test
        mep-crystal-parse-test
        mep-editor-mail-test mep-editor-fold-test mep-editor-reload-test mep-pdf-caret-test mep-editor-text-object-test mep-editor-block-settings-test
        mep-cad-fem-api-test mep-fem-elem-test mep-fem-study-test mep-fem-assemble-test mep-fem-static-test
        mep-fem-result-test mep-fem-render-test mep-view-scene-test mep-gui-embed-test mep-tex-backend-test
        mep-image-codec-test mep-pres-test mep-theme-recolor-test mep-text-quality-test mep-c-format-test
        mep-pure-c-editor-test mep-clojure-lsp-test mep-clojure-format-test
        mep-csharp-lsp-test mep-csharp-format-test
        mep-base-test
        mep-test-runner-test
        mep-job-test mep-project-search-test mep-cad-math-test mep-cad-predicates-test mep-cad-nurbs-test
        mep-cad-curve-test mep-cad-surface-test mep-cad-mass-test mep-cad-topology-test mep-cad-intersect-test
        mep-cad-boolean-test mep-cad-sketch-test mep-cad-feature-test mep-cad-modify-test mep-cad-pattern-test
        mep-cad-assembly-test mep-cad-doc-test mep-cad-step-test mep-cad-exchange-test mep-fem-mesh-test
        mep-fem-adapt-test mep-fem-modal-test mep-fem-thermal-test mep-fem-nonlinear-test
        mep-fem-movie-test mep-num-sparse-test mep-fem-test mep-html-doc-test mep-svg-raster-test
        mep-web-ladder-test mep-math-tex-test mep-org-doc-test mep-mepml-doc-test mep-mepml-format-test mep-mepml-style-test
        mep-a11y-test mep-mepml-ts-test mep-mepml-convert-test mep-org-lsp-test mep-mepml-lsp-test mep-python-lsp-test
        mep-cpp-lsp-test mep-r-lsp-test mep-c-lsp-test mep-maxima-lsp-test mep-lisp-lsp-test mep-bash-lsp-test mep-bash-format-test mep-sql-lsp-test mep-sql-format-test mep-nix-format-test mep-nix-lsp-test mep-d-lsp-test mep-d-format-test mep-ocaml-lsp-test mep-ocaml-format-test mep-apl-lsp-test mep-apl-format-test mep-ruby-lsp-test mep-ruby-format-test mep-vb-lsp-test mep-vb-format-test mep-php-lsp-test mep-php-format-test mep-perl-lsp-test mep-perl-format-test mep-swift-lsp-test mep-swift-format-test mep-pascal-lsp-test mep-pascal-format-test mep-haskell-lsp-test mep-haskell-format-test mep-dart-lsp-test mep-ada-lsp-test mep-objc-lsp-test mep-prolog-lsp-test mep-cobol-lsp-test mep-cobol-format-test mep-nim-lsp-test mep-nim-format-test mep-java-lsp-test mep-java-format-test mep-kotlin-lsp-test mep-kotlin-format-test mep-zig-lsp-test mep-zig-format-test mep-rust-lsp-test mep-rust-vocab-test mep-rust-format-test mep-rust-parse-test mep-go-lsp-test mep-go-format-test mep-gap-lsp-test mep-gap-format-test mep-julia-parse-test mep-julia-lsp-test mep-julia-format-test mep-tcl-lsp-test mep-tcl-format-test mep-octave-lsp-test mep-octave-format-test mep-fish-lsp-test mep-fish-format-test mep-fortran-lsp-test mep-fortran-format-test mep-scheme-lsp-test mep-scheme-format-test mep-lua-lsp-test mep-lua-format-test mep-js-parse-test mep-js-format-test mep-js-lsp-test mep-vterm-test mep-term-run-timer-test mep-spell-test
        mep-indent-test mep-treesitter-test mep-python-format-test mep-python-doc-format-test mep-r-format-test mep-lisp-format-test mep-cpp-format-test
        mep-maxima-format-test mep-notebook-doc-test mep-sheet-view-test mep-office-rtf-test mep-workspace-test mep-git-test mep-fold-test
        mep-model3d-doc-test mep-blend-import-test mep-image-procgen-test
        mep-jpeg-codec-test mep-ccitt-codec-test mep-text-diff-test mep-pdf-object-test mep-pdf-xref-test
        mep-pdf-crypt-test mep-pdf-filters-test mep-pdf-document-test mep-pdf-outline-test mep-pdf-links-test
        mep-pdf-annots-test mep-pdf-writer-test mep-rasterizer-test mep-pdf-content-test mep-cff-test
        mep-type1-test mep-pdf-encodings-test mep-pdf-font-test mep-pdf-text-test mep-mov-container-test
        mep-youtube-player-test mep-mp4-demux-test mep-aac-decoder-test mep-h264-decoder-test
        mep-collab-crdt-test mep-mail-test mep-audio-capture-test)
    # Each test also carries the area it covers, as a second label: the
    # Tests panel groups ctest tests by label (one every test shares, like
    # `unit`, groups nothing), and `ctest -L cad` runs one area.
    function(mep_test_area name out)
        if(name MATCHES "^mep-cad-")
            set(area cad)
        elseif(name MATCHES "^mep-(fem-|num-)")
            set(area fem)
        elseif(name MATCHES "^mep-(pdf-|rasterizer-|cff-|type1-)")
            set(area pdf)
        elseif(name MATCHES "^mep-mepml-")
            set(area mepml)
        elseif(name MATCHES "-lsp-test$")
            set(area lsp)
        elseif(name MATCHES "(-format-|^mep-indent-|^mep-treesitter-|-fold-|^mep-editor-|^mep-spell-|^mep-text-diff-)")
            set(area editing)
        elseif(name MATCHES "^mep-(html-|svg-|web-|math-|org-|notebook-|office-|model3d-|blend-)")
            set(area documents)
        elseif(name MATCHES "^mep-(image-|jpeg-|ccitt-|mov-|youtube-|mp4-|aac-|h264-)")
            set(area media)
        else()
            set(area core)
        endif()
        set(${out} ${area} PARENT_SCOPE)
    endfunction()
    add_custom_target(mep-unit-tests)
    foreach(t IN LISTS MEP_CTEST_TARGETS)
        # if(TARGET): a few of these are platform-gated above.
        if(TARGET ${t})
            add_dependencies(mep-unit-tests ${t})
            mep_test_area(${t} area)
            add_test(NAME ${t} COMMAND ${t})
            set_tests_properties(${t} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "unit;${area}")
        endif()
    endforeach()
    # The Git suite measures wall time for status on the source tree.
    if(TEST mep-git-test)
        set_tests_properties(mep-git-test PROPERTIES RUN_SERIAL TRUE)
    endif()
endif()

# Stateful C++ UI: test the actual crepl process and embedded Lua panel bridge.
if(NOT EMSCRIPTEN)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    find_program(MEP_CREPL_EXECUTABLE NAMES crepl)
    find_program(MEP_LUA_EXECUTABLE NAMES lua lua5.4)
    if(Python3_Interpreter_FOUND AND MEP_LUA_EXECUTABLE)
        add_test(NAME mep-mepml-run-test
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/mepml_run_check.py --lua ${MEP_LUA_EXECUTABLE})
        set_tests_properties(mep-mepml-run-test PROPERTIES LABELS "unit;mepml" TIMEOUT 20)
    endif()
    # Native `just install` needs the same sibling executable as the Nix package.
    # An optional component also permits installing/verifying this runtime alone.
    if(MEP_CREPL_EXECUTABLE)
        install(PROGRAMS ${MEP_CREPL_EXECUTABLE} DESTINATION ${CMAKE_INSTALL_BINDIR}
                RENAME crepl COMPONENT cpp-repl)
    endif()
    if(Python3_Interpreter_FOUND AND MEP_CREPL_EXECUTABLE)
        set(MEP_CPP_UI_LUA_ARGS "")
        if(MEP_LUA_EXECUTABLE)
            list(APPEND MEP_CPP_UI_LUA_ARGS --lua ${MEP_LUA_EXECUTABLE})
        endif()
        add_test(NAME mep-cpp-ui-test
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/cpp_ui_check.py
                    --crepl ${MEP_CREPL_EXECUTABLE} ${MEP_CPP_UI_LUA_ARGS})
        set_tests_properties(mep-cpp-ui-test PROPERTIES LABELS "integration;languages" TIMEOUT 90)
    endif()
endif()

# Exercise all C translation units, including those from optional tools.
if(NOT EMSCRIPTEN)
    if(CMAKE_C_COMPILER_ID STREQUAL "TinyCC")
        # Cover portable C implementations that have not replaced the C++
        # ones yet, plus alternative backends that must not be linked together.
        add_library(mep-alternate-objects OBJECT EXCLUDE_FROM_ALL
            src/objc_lsp_run_key.c src/objc_lsp_libcpp_key.c
            ${MEP_SRC_csharp_lsp_bcl} src/csharp_lsp_server.c src/csharp_lsp_server_responses.c
            src/csharp_format_test.c src/csharp_format_test_scramble_edit.c
            src/ui_popups.c src/collab_websocket_stub.c
        )
        target_link_libraries(mep-alternate-objects PRIVATE mep_core)
    endif()
    get_property(c_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    set(c_objects "")
    foreach(t IN LISTS c_targets)
        get_target_property(kind ${t} TYPE)
        if(kind MATCHES "^(OBJECT_LIBRARY|EXECUTABLE|STATIC_LIBRARY|SHARED_LIBRARY)$")
            list(APPEND c_objects "$<TARGET_OBJECTS:${t}>")
        endif()
    endforeach()
    add_custom_target(mep-c-objects DEPENDS ${c_objects})
endif()
