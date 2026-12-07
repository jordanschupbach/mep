cmake_minimum_required(VERSION 3.28)

# macOS: pin the deployment target to the host's own OS version, BEFORE
# project() (where CMake would otherwise initialize it from the
# MACOSX_DEPLOYMENT_TARGET environment variable). The Nix devShell
# exports that variable (14.0, for its own toolchain's benefit), and a
# mep build inherits it with fatal results: Homebrew Clang emits
# Objective-C class-message-send stubs for backend_native_macos.mm at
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

project(mep LANGUAGES C CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Emscripten's CMake platform file points C++ module dependency scanning at
# `emscan-deps`, but some emscripten packages (nixpkgs' 6.0.x) ship only
# `emscan-deps.py` without the shell wrapper every other em* tool gets
# (which sets EM_CACHE before running the Python). Generate that wrapper
# in the build tree when it is missing, so scanning works either way.
if(EMSCRIPTEN AND CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS
   AND NOT EXISTS "${CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS}"
   AND EXISTS "${CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS}.py")
    set(MEP_EMSCAN_DEPS_WRAPPER "${CMAKE_BINARY_DIR}/emscan-deps")
    set(MEP_EMSCAN_DEPS_SETUP "")
    if(EXISTS "${EMSCRIPTEN_ROOT_PATH}/locate_cache.sh")
        set(MEP_EMSCAN_DEPS_SETUP ". \"${EMSCRIPTEN_ROOT_PATH}/locate_cache.sh\"\n")
    endif()
    file(WRITE "${MEP_EMSCAN_DEPS_WRAPPER}"
        "#!/bin/sh\n${MEP_EMSCAN_DEPS_SETUP}exec \"${CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS}.py\" \"$@\"\n")
    file(CHMOD "${MEP_EMSCAN_DEPS_WRAPPER}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
    # Compiler/Clang-CXX.cmake already baked the old path into the scan
    # rule during project(), so swap it there as well.
    string(REPLACE "${CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS}" "${MEP_EMSCAN_DEPS_WRAPPER}"
        CMAKE_CXX_SCANDEP_SOURCE "${CMAKE_CXX_SCANDEP_SOURCE}")
    set(CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS "${MEP_EMSCAN_DEPS_WRAPPER}")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# BUILD_PERFORMANCE_PLAN.md Round 2 Phase D: Clang is this project's
# default compiler (see flake.nix's `mepStdenv`, switched from GCC
# specifically to get real, working C++20 modules -- GCC 15's own module
# support was verified broken here). Clang on Linux still depends on a
# GCC installation for libstdc++'s headers/runtime (no libc++ toolchain
# is set up for this project), and ordinary compilation auto-discovers
# that fine -- but `clang-scan-deps` (the tool CMake's own C++ module
# dependency scanning shells out to) does NOT inherit the same implicit
# search paths, in a plain `nix develop` shell *or* one built on
# `clangStdenv` (both verified live: a trivial one-module toy project
# failed dependency scanning with "'string' file not found" either way).
# Reuses the exact same discovery trick justfile's lint-iwyu recipe
# already established for the same "Clang needs GCC's own headers
# spelled out" problem (`gcc -E -v -xc++ /dev/null`, parsed for the
# `#include <...> search starts here` block) -- applied globally via
# add_compile_options rather than per-recipe since every target's C++
# module scanning needs it, not just one lint tool's own invocation.
# A no-op when the compiler isn't Clang (GCC needs none of this), and
# Linux-only: on macOS `gcc` is Apple Clang, whose libc++ headers belong
# to a different toolchain than the Homebrew LLVM this project builds
# with there (see the APPLE branch of the gfx backend selection below) --
# injecting them would mix two libc++ header versions, and macOS Clang's
# own clang-scan-deps finds its headers fine without any of this.
# Never for Emscripten either: emcc reports itself as Clang and APPLE is
# false there, but it compiles against its own sysroot's libc++ -- GCC's
# (or, on a macOS host, the Apple SDK's) headers injected here break every
# wasm compile ("Unsupported architecture").
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND NOT APPLE AND NOT EMSCRIPTEN)
    execute_process(
        COMMAND gcc -E -v -xc++ /dev/null
        ERROR_VARIABLE MEP_GCC_VERBOSE_OUTPUT
        OUTPUT_QUIET
    )
    if(MEP_GCC_VERBOSE_OUTPUT MATCHES "#include <\\.\\.\\.> search starts here:\n(.*)\nEnd of search list")
        string(STRIP "${CMAKE_MATCH_1}" MEP_GCC_ISYSTEM_BLOCK)
        string(REPLACE "\n" ";" MEP_GCC_ISYSTEM_DIRS "${MEP_GCC_ISYSTEM_BLOCK}")
        foreach(MEP_GCC_ISYSTEM_DIR ${MEP_GCC_ISYSTEM_DIRS})
            string(STRIP "${MEP_GCC_ISYSTEM_DIR}" MEP_GCC_ISYSTEM_DIR)
            if(MEP_GCC_ISYSTEM_DIR)
                add_compile_options("-isystem${MEP_GCC_ISYSTEM_DIR}")
            endif()
        endforeach()
    endif()
    # The Clang wrapper's own injected dirs too (alsa-lib, openssl, libx11, ...):
    # they're in CMake's implicit list, so no target ever passes them, and the
    # gcc first on PATH (gfortran's, in a shell with several toolchains) may not
    # report them -- then clang-scan-deps fails on e.g. <alsa/asoundlib.h>.
    foreach(MEP_IMPLICIT_DIR ${CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES})
        if(NOT MEP_IMPLICIT_DIR IN_LIST MEP_GCC_ISYSTEM_DIRS)
            add_compile_options("-isystem${MEP_IMPLICIT_DIR}")
        endif()
    endforeach()
endif()

# ccache (BUILD_PERFORMANCE_PLAN.md): auto-detected, not opt-in -- every
# invocation path (the justfile, `nix build`'s mepPackage, a manual
# `cmake -S -B` a dev runs by hand) picks this up automatically with no
# per-caller wiring, and it's a silent no-op if ccache isn't installed
# (`find_program` just returns NOTFOUND). Real payoff here isn't just
# "rebuild a file identically" (unrelated single-file touches rarely
# regenerate a byte-identical preprocessed TU) -- this codebase's own
# CMakeLists.txt already compiles several .cpp files (model3d_doc.cpp,
# wav_doc.cpp, deflate.cpp, the *_codec.cpp files, ...) into *multiple*
# separate targets (mep_core, several of the mep-*-test binaries, the
# gfx-native smoke tests) with identical flags -- ccache turns every one
# of those repeat compiles, across the *same* build directory and across
# a from-scratch `rm -rf build && rebuild`, into a cache hit.
# macOS: no precompiled headers. The PCH and the C++20-module BMIs
# interact badly under the Homebrew Clang used there (a BMI compiled
# against one target's PCH, imported into a TU holding a different
# target's PCH, fails with "'std::basic_string_view' from module '' is
# not present in definition of 'std::string_view' provided earlier" --
# mep_core's and mep's PCHs are built from the same header list but
# under different flags, so they are different serialized ASTs). With no
# PCH anywhere, every TU and every BMI parses libc++ textually and
# Clang merges the declarations fine. Costs clean-build time on macOS
# only; Linux keeps the PCH.
if(APPLE)
    set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
    # js_engine.cpp's generator coroutines use the POSIX ucontext
    # routines; macOS's <ucontext.h> hard-errors unless _XOPEN_SOURCE is
    # defined (they're deprecated-but-present there). _DARWIN_C_SOURCE
    # keeps the BSD extensions visible that _XOPEN_SOURCE would
    # otherwise hide from the rest of the file's headers.
    # -Wno-deprecated-declarations: with _XOPEN_SOURCE defined the
    # routines exist but still carry Apple's deprecation attribute, which
    # -Werror would otherwise turn fatal.
    set_source_files_properties(src/js_engine.cpp PROPERTIES
        COMPILE_DEFINITIONS "_XOPEN_SOURCE=600;_DARWIN_C_SOURCE"
        COMPILE_OPTIONS "-Wno-deprecated-declarations")
    # Link with the real system linker, by concrete absolute path. The
    # Nix devShell both shadows `ld` on PATH and exports DEVELOPER_DIR
    # into the nix store -- and /usr/bin/ld is only a shim that resolves
    # through DEVELOPER_DIR, so even `--ld-path=/usr/bin/ld` still landed
    # on nixpkgs' older ld64 there (bisected live: the identical link
    # command succeeds with DEVELOPER_DIR unset and fails with it set).
    # That older ld rejects the Objective-C message-send stubs modern
    # Clang emits for backend_native_macos.mm ("objc class message stub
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
if(CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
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
# per-caller wiring), and the check_cxx_compiler_flag calls below do a real
# trivial link, not just a flag-spelling check, so a mold/lld binary that's
# on PATH but not actually wired up to this compiler (e.g. too old to
# recognize -fuse-ld=lld) falls back to the default linker instead of
# breaking every link in the project. Linux-only: mepPackage/the devShell
# only provision either linker there.
set(MEP_LINKER "auto" CACHE STRING "Linker to use for mep's own build: auto, lld, mold, or default")
set_property(CACHE MEP_LINKER PROPERTY STRINGS auto lld mold default)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT MEP_LINKER STREQUAL "default")
    include(CheckCXXCompilerFlag)
    find_program(MOLD_PROGRAM mold)
    find_program(LLD_PROGRAM ld.lld)
    set(MEP_LINKER_FLAG "")
    if(LLD_PROGRAM AND MEP_LINKER MATCHES "^(auto|lld)$")
        check_cxx_compiler_flag("-fuse-ld=lld" MEP_HAVE_LLD_LINK)
        if(MEP_HAVE_LLD_LINK)
            set(MEP_LINKER_FLAG "-fuse-ld=lld")
        endif()
    endif()
    if(NOT MEP_LINKER_FLAG AND MOLD_PROGRAM AND MEP_LINKER MATCHES "^(auto|mold)$")
        check_cxx_compiler_flag("-fuse-ld=mold" MEP_HAVE_MOLD_LINK)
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
        foreach(MEP_RUNTIME_LIB libstdc++.so libgcc_s.so.1 libc.so.6)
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
# the collab/agent-rpc test binaries, mep-amalgam) -- deliberately NOT
# applied to vendored third-party targets (lua, tree_sitter) since we
# don't own that code and can't fix warnings inside it, nor to the ts_*
# grammar libs, whose parser.c is generated. Applied via
# target_compile_options(... PRIVATE ${MEP_STRICT_FLAGS}) on each of our
# own targets below, not injected globally through CMAKE_CXX_FLAGS.
set(MEP_STRICT_FLAGS
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wnon-virtual-dtor
    -Wold-style-cast
    -Wcast-align
    -Woverloaded-virtual
    -Wconversion
    -Wsign-conversion
    -Wdouble-promotion
    -Wformat=2
    -Wimplicit-fallthrough
)
# -Wnull-dereference deliberately dropped (BUILD_PERFORMANCE_PLAN.md Round 2
# Phase D, the C++17->C++20 bump for modules): GCC 15 produces real,
# reproducible false positives from it under -std=gnu++20 -O3 specifically
# -- confirmed twice, in unrelated code (a hand-rolled LZW decoder in
# gif_codec.cpp, and libstdc++'s own vector<string>::assign in
# office_doc.cpp), both flagging a plain container destructor several
# levels deep through inlining, with no pointer/null anywhere near the
# actual logic. Root cause looks like C++20 making much of <string>/
# <vector> constexpr, which changes the shape of what gets inlined enough
# to trip up -Wnull-dereference's analysis; identical code was clean under
# C++17. Given it already surfaced in two unrelated files on the very
# first C++20 build, pragma-suppressing it file-by-file as more turn up
# isn't a good tradeoff against the actual point of this phase (modules) --
# dropped project-wide instead of chased one file at a time.

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    list(APPEND MEP_STRICT_FLAGS
        -Wuseless-cast
        -Wmisleading-indentation
        -Wduplicated-cond
        -Wduplicated-branches
        -Wlogical-op
    )
endif()
# MSVC understands none of the GNU spellings above (cl would report each
# as an unknown option and carry on, so the warnings would silently not
# be enabled at all). /W4 is the closest equivalent of -Wall -Wextra;
# /permissive- turns on real two-phase name lookup, which is what makes
# this GCC/Clang-developed template code mean the same thing here. The
# four suppressions are categories MSVC reports that the GNU set above
# does not, and that fire in the thousands across code written against
# the GNU set rather than pointing at anything specific to fix.
if(MSVC)
    set(MEP_STRICT_FLAGS
        /W4
        /permissive-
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
# Emscripten's Clang hits the same PCH-vs-module-BMI mismatch as macOS
# above (identical "'std::basic_string_view' from module '' is not
# present" errors), so the web build goes without PCH too.
if(EMSCRIPTEN)
    set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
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
if(MSVC OR EMSCRIPTEN)
    option(MEP_WARNINGS_AS_ERRORS "Treat mep's own strict compiler warnings as errors" OFF)
else()
    option(MEP_WARNINGS_AS_ERRORS "Treat mep's own strict compiler warnings as errors" ON)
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
set(CMAKE_CXX_FLAGS_SANITIZE "-g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined" CACHE STRING "" FORCE)
set(CMAKE_C_FLAGS_SANITIZE "-g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined" CACHE STRING "" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_SANITIZE "-fsanitize=address,undefined" CACHE STRING "" FORCE)
set(MEP_SANITIZE_FLAGS "")
if(CMAKE_BUILD_TYPE STREQUAL "Sanitize")
    set(MEP_SANITIZE_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1)
endif()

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
# instead (see src/treesitter.cpp's LoadDynamicLanguage/
# TS_DYNAMIC_LANGUAGES) from a compiled `.so` the user already has -- via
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
    set(sources "${dir}/src/parser.c")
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
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/queries/highlights.scm")
    file(READ "${dir}/queries/highlights.scm" highlights_scm)
    # The fold query (kFolds<Camel>), for a grammar mep folds by its tree;
    # Markdown's folds come from main.cpp's line-based provider instead.
    set(folds_decl "")
    if(EXISTS "${dir}/queries/folds.scm")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/queries/folds.scm")
        file(READ "${dir}/queries/folds.scm" folds_scm)
        set(folds_decl "static const char *kFolds${camel} = R\"TSQ(${folds_scm})TSQ\";\n")
    endif()
    # The structure sidebar's outline query (kStructure<Camel>), for a
    # grammar whose outline comes from its tree; mepml's is built from its
    # headings in Lua instead (main.cpp's mep_structure_mepml_items).
    set(structure_decl "")
    if(EXISTS "${dir}/queries/structure.scm")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/queries/structure.scm")
        file(READ "${dir}/queries/structure.scm" structure_scm)
        set(structure_decl "static const char *kStructure${camel} = R\"TSQ(${structure_scm})TSQ\";\n")
    endif()
    file(WRITE "${CMAKE_BINARY_DIR}/generated/${name}_queries.h.tmp"
        "// Generated by CMakeLists.txt from grammars/tree-sitter-${name}/queries -- do not edit.\n"
        "#pragma once\n"
        "static const char *kHighlights${camel} = R\"TSQ(${highlights_scm})TSQ\";\n"
        "${folds_decl}"
        "${structure_decl}")
    file(COPY_FILE "${CMAKE_BINARY_DIR}/generated/${name}_queries.h.tmp"
         "${CMAKE_BINARY_DIR}/generated/${name}_queries.h" ONLY_IF_DIFFERENT)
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
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${TS_GENERATE_DIR}/${_embed_file}")
    file(READ "${TS_GENERATE_DIR}/${_embed_file}" _embed_text)
    string(APPEND TS_GENERATE_EMBED "inline constexpr const char ${_embed_name}[] = R\"__TSGEN__(${_embed_text})__TSGEN__\";\n")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/generated/ts_generate_embedded.h.tmp" "${TS_GENERATE_EMBED}")
file(COPY_FILE "${CMAKE_BINARY_DIR}/generated/ts_generate_embedded.h.tmp"
     "${CMAKE_BINARY_DIR}/generated/ts_generate_embedded.h" ONLY_IF_DIFFERENT)
add_executable(mep-ts-generate EXCLUDE_FROM_ALL
    tools/ts_generate/main.cpp tools/ts_generate/grammar_js.cpp tools/ts_generate/parse_grammar.cpp
    tools/ts_generate/prepare_grammar.cpp tools/ts_generate/node_types.cpp tools/ts_generate/build_tables.cpp
    tools/ts_generate/build_lex_table.cpp tools/ts_generate/build_parse_table.cpp tools/ts_generate/render.cpp
    tools/ts_generate/core.cpp tools/ts_generate/json.cpp tools/ts_generate/regex.cpp
    src/html_doc.cpp src/js_engine.cpp src/regex.cpp src/svg_doc.cpp src/wav_doc.cpp)
target_include_directories(mep-ts-generate PRIVATE src tools/ts_generate "${CMAKE_BINARY_DIR}/generated")
target_compile_options(mep-ts-generate PRIVATE ${MEP_STRICT_FLAGS})

add_executable(mep-ts-corpus-test EXCLUDE_FROM_ALL tools/ts_generate/corpus_test.cpp)
target_link_libraries(mep-ts-corpus-test PRIVATE tree_sitter ${TS_GRAMMAR_LIBS})
target_compile_definitions(mep-ts-corpus-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-ts-corpus-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ts-corpus-test PRIVATE ${MEP_SANITIZE_FLAGS})

# mepml's default style sheet (assets/mepml/default.mepss: mep's whole
# default look for mepml documents, docs/mepml-spec/style.md) embedded for
# src/mepml_style.cpp the same way.
set(MEPML_DEFAULT_SHEET "${CMAKE_SOURCE_DIR}/assets/mepml/default.mepss")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MEPML_DEFAULT_SHEET}")
file(READ "${MEPML_DEFAULT_SHEET}" MEPML_DEFAULT_SHEET_TEXT)
file(WRITE "${CMAKE_BINARY_DIR}/generated/mepml_default_style.h.tmp"
    "// Generated by CMakeLists.txt from assets/mepml/default.mepss -- do not edit.\n"
    "#pragma once\n"
    "static const char *kMepmlDefaultSheet = R\"MEPSS(${MEPML_DEFAULT_SHEET_TEXT})MEPSS\";\n")
file(COPY_FILE "${CMAKE_BINARY_DIR}/generated/mepml_default_style.h.tmp"
     "${CMAKE_BINARY_DIR}/generated/mepml_default_style.h" ONLY_IF_DIFFERENT)

# The Tests panel's per-language drivers (assets/test_drivers: a pytest/
# unittest driver, a testthat driver, Jest/Vitest/node:test reporters), the
# same way: mep.test_driver_path (lua_env.cpp) writes one out under mep's
# data directory the first time a provider runs it.
set(MEP_TEST_DRIVERS python_driver.py testthat_driver.R jest_reporter.cjs vitest_reporter.mjs node_reporter.mjs)
set(MEP_TEST_DRIVERS_H "// Generated by CMakeLists.txt from assets/test_drivers -- do not edit.\n#pragma once\n")
string(APPEND MEP_TEST_DRIVERS_H "struct MepTestDriver { const char *name; const char *text; };\n")
string(APPEND MEP_TEST_DRIVERS_H "static const MepTestDriver kMepTestDrivers[] = {\n")
foreach(driver ${MEP_TEST_DRIVERS})
    set(driver_path "${CMAKE_SOURCE_DIR}/assets/test_drivers/${driver}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${driver_path}")
    file(READ "${driver_path}" driver_text)
    string(APPEND MEP_TEST_DRIVERS_H "    {\"${driver}\", R\"MEPDRV(${driver_text})MEPDRV\"},\n")
endforeach()
string(APPEND MEP_TEST_DRIVERS_H "};\n")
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
file(WRITE "${CMAKE_BINARY_DIR}/generated/mail_oauth_clients.h.tmp" "${MEP_OAUTH_CLIENTS_H}")
file(COPY_FILE "${CMAKE_BINARY_DIR}/generated/mail_oauth_clients.h.tmp"
     "${CMAKE_BINARY_DIR}/generated/mail_oauth_clients.h" ONLY_IF_DIFFERENT)

file(WRITE "${CMAKE_BINARY_DIR}/generated/test_drivers.h.tmp" "${MEP_TEST_DRIVERS_H}")
file(COPY_FILE "${CMAKE_BINARY_DIR}/generated/test_drivers.h.tmp"
     "${CMAKE_BINARY_DIR}/generated/test_drivers.h" ONLY_IF_DIFFERENT)

# Collaboration's WebSocket handshake needs SHA-1. OpenSSL is the one
# deliberate native-only dependency permitted for secure transport
# support; the framing, session protocol, and relay remain mep's own C++
# code.
#
# Detected here, well before the targets that consume it, because the
# answer picks which of two transport translation units every one of them
# compiles -- `mep` itself, mep-editor-fold-test, and the collab tests and
# relay further down. MEP_COLLAB_WEBSOCKET_SOURCE is that choice.
if(NOT EMSCRIPTEN)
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
    # (src/collab_websocket_stub.cpp) rather than failing the configure:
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
        set(MEP_COLLAB_WEBSOCKET_SOURCE src/collab_websocket.cpp)
    else()
        set(MEP_COLLAB_WEBSOCKET_SOURCE src/collab_websocket_stub.cpp)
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
    src/gfx/gl_loader.cpp
    src/gfx/gl_shader.cpp
    src/gfx/backend_native_audio.cpp
    src/gfx/backend_native_renderer2d.cpp
    src/gfx/backend_native_renderer3d.cpp
    src/gfx/backend_native_model_obj.cpp
    src/gfx/backend_native_model_iqm.cpp
    src/gfx/backend_native_model_vox.cpp
    src/gfx/backend_native_model_m3d.cpp
    src/gfx/backend_native_model_gltf.cpp
    src/gfx/backend_native_text.cpp
    src/gfx/truetype.cpp
    src/gfx/rasterizer.cpp
    src/gfx/backend.cpp
)
if(EMSCRIPTEN)
    list(APPEND MEP_GFX_NATIVE_SOURCES src/gfx/backend_native_emscripten.cpp)
elseif(WIN32)
    # The Win32/WGL implementor -- the Windows counterpart of
    # backend_native.cpp's X11/GLX layer. OpenGL::GL is opengl32 here,
    # which exports GL 1.1 directly and everything above it through
    # wglGetProcAddress (see that file's LoadProcAddressWin32 for the
    # fallback both halves need). No find_package for the windowing
    # pieces: user32/gdi32 are core Win32 and are linked by name below.
    list(APPEND MEP_GFX_NATIVE_SOURCES src/gfx/backend_native_win32.cpp)
    find_package(OpenGL REQUIRED)
elseif(APPLE)
    # The Cocoa/NSOpenGL implementor (Objective-C++) -- the macOS
    # counterpart of backend_native.cpp's X11/GLX layer. OpenGL::GL here
    # is the OpenGL.framework (deprecated by Apple but fully functional,
    # GL 4.1 core -- a superset of the 3.3 core the renderers use).
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    list(APPEND MEP_GFX_NATIVE_SOURCES src/gfx/backend_native_macos.mm)
    find_package(OpenGL REQUIRED)
else()
    # backend_software.cpp: the CPU renderer backend_native.cpp falls back
    # on when the machine has no usable OpenGL.
    list(APPEND MEP_GFX_NATIVE_SOURCES src/gfx/backend_native.cpp src/gfx/backend_software.cpp)
    # libGL is not linked: backend_native.cpp dlopen()s it at InitWindow so
    # mep still starts (and draws on the CPU) where there is none. Found
    # here only to hand that dlopen the build's own copy by absolute path
    # (a Nix build's runpath won't list a library nothing links).
    find_package(OpenGL)
    set(MEP_LIBGL_PATH "")
    foreach(MEP_GL_CANDIDATE ${OPENGL_gl_LIBRARY} ${OPENGL_glx_LIBRARY})
        if(NOT MEP_LIBGL_PATH AND MEP_GL_CANDIDATE AND EXISTS "${MEP_GL_CANDIDATE}" AND MEP_GL_CANDIDATE MATCHES "\\.so")
            set(MEP_LIBGL_PATH "${MEP_GL_CANDIDATE}")
        endif()
    endforeach()
    if(MEP_LIBGL_PATH)
        set_property(SOURCE src/gfx/backend_native.cpp APPEND PROPERTY
            COMPILE_DEFINITIONS "MEP_LIBGL_PATH=\"${MEP_LIBGL_PATH}\"")
    endif()
    # Xi: not called directly by any mep code (agent_ui_input.h's own
    # comment explains why XInput2 was deliberately not used for
    # synthetic scroll), but CMake's FindX11 module models Xtst's
    # IMPORTED target as linking Xi (libXtst.so really is linked against
    # libXi.so.6 on this distro) -- a real transitive dependency, not
    # just CMake bookkeeping, so it must be requested too or
    # X11::Xtst's own target fails to configure.
    find_package(X11 REQUIRED COMPONENTS Xtst Xi)
    # A Mesa to fall back on when the host has no GL driver mep's libGL can
    # load: Nix's libglvnd only looks in /run/opengl-driver, which exists
    # on NixOS alone, so on any other distro no GLX vendor loads and
    # glXChooseFBConfig finds nothing. The flake points this at its own
    # pkgs.mesa; a distro build leaves it empty and uses the system's.
    # backend_native.cpp (mep) and webview_gtk_main.cpp (mep-webview's
    # EGL) both read it.
    set(MEP_MESA_DIR "$ENV{MEP_MESA}" CACHE PATH "Mesa install mep falls back on when the host has no GL driver for it")
    if(MEP_MESA_DIR)
        set_property(SOURCE src/gfx/backend_native.cpp src/webview_gtk_main.cpp APPEND PROPERTY
            COMPILE_DEFINITIONS "MEP_MESA_DIR=\"${MEP_MESA_DIR}\"")
    endif()
endif()

# Every logical module (editor, lua_env, job, agent_rpc, vterm, treesitter,
# regex, image_doc, pdf_doc, office_doc/office_odt, formula, sheet_doc/
# sheet_xlsx/sheet_ods, html_doc, js_engine, doc_export, org_doc) is its own
# translation unit, built here as a static library so touching one module
# only recompiles that module + relinks, instead of the whole application.
# main.cpp itself stays a separate translation unit (the driver) linked
# against this library. See tools/amalgamate.cpp / the `mep-amalgam` target
# below for an optional single-translation-unit build of the same sources.
# The in-house git (DEPENDENCY_REMOVAL_PLAN.md Phase 4): no Editor/Lua/
# JobManager dependency, so mep-git-test links these alone (plus
# deflate.cpp); git_job.cpp (the JobManager glue) is mep_core-only.
set(MEP_GIT_SOURCES
    src/git/sha1.cpp
    src/git/util.cpp
    src/git/object.cpp
    src/git/config.cpp
    src/git/odb.cpp
    src/git/repo.cpp
    src/git/index.cpp
    src/git/status.cpp
    src/git/diff.cpp
    src/git/log.cpp
    src/git/ops.cpp
    src/git/cli.cpp
    src/git/proc.cpp
)

# mep's port of the Crystal compiler's lexer and parser, and of its
# formatter: shared by mep (mep.format_crystal) and mep-crystal-lsp.
if(NOT DEFINED MEP_CRYSTAL_SYNTAX_SOURCES)
    set(MEP_CRYSTAL_SYNTAX_SOURCES src/crystal_syntax.cpp src/crystal_ast.cpp src/crystal_parser.cpp)
endif()
if(NOT DEFINED MEP_LUA_FORMAT_SOURCES)
    set(MEP_LUA_FORMAT_SOURCES src/lua_format.cpp src/lua_format_cst.cpp src/lua_format_expr.cpp)
endif()
if(NOT DEFINED MEP_SCHEME_FORMAT_SOURCES)
    set(MEP_SCHEME_FORMAT_SOURCES src/scheme_format.cpp src/scheme_reader.cpp)
endif()
# mep's own Fish formatter (fish_indent's layout) over mep's fish reader.
if(NOT DEFINED MEP_FISH_FORMAT_SOURCES)
    set(MEP_FISH_FORMAT_SOURCES src/fish_format.cpp src/fish_parse.cpp src/fish_parse_errors.cpp)
endif()
if(NOT DEFINED MEP_TCL_FORMAT_SOURCES)
    set(MEP_TCL_FORMAT_SOURCES src/tcl_format.cpp src/tcl_format_parse.cpp)
endif()
# mep's own Fortran formatter (fprettify 0.3.7's layout; free form only).
if(NOT DEFINED MEP_FORTRAN_FORMAT_SOURCES)
    set(MEP_FORTRAN_FORMAT_SOURCES src/fortran_format.cpp)
endif()
# mep's own COBOL formatter (re-indents fixed and free format; cobol_format.h).
if(NOT DEFINED MEP_COBOL_FORMAT_SOURCES)
    set(MEP_COBOL_FORMAT_SOURCES src/cobol_format.cpp src/cobol_syntax.cpp)
endif()
if(NOT DEFINED MEP_OCTAVE_FORMAT_SOURCES)
    set(MEP_OCTAVE_FORMAT_SOURCES src/octave_format.cpp src/octave_parse.cpp)
endif()
if(NOT DEFINED MEP_GAP_FORMAT_SOURCES)
    set(MEP_GAP_FORMAT_SOURCES src/gap_format.cpp src/gap_parse.cpp)
endif()
# mep's JuliaSyntax 0.4.10 port: the Julia formatter (a Runic port) walks its
# green trees, and mep-julia-lsp below gets it through MEP_JULIA_FORMAT_SOURCES.
if(NOT DEFINED MEP_JULIA_PARSE_SOURCES)
    set(MEP_JULIA_PARSE_SOURCES src/julia_parse_kinds.cpp src/julia_tokenize.cpp src/julia_parse_stream.cpp
        src/julia_parser.cpp)
endif()
if(NOT DEFINED MEP_JULIA_FORMAT_SOURCES)
    set(MEP_JULIA_FORMAT_SOURCES src/julia_format.cpp src/julia_format_passes.cpp src/julia_format_indent.cpp
        ${MEP_JULIA_PARSE_SOURCES})
endif()
if(NOT DEFINED MEP_GO_FORMAT_SOURCES)
    # gofmt's port (go_printer*, go_doc_comment, go_tabwriter, go_sort_imports) over the
    # go/parser port (go_parse, go_ast), which mep-go-lsp shares through this list.
    set(MEP_GO_FORMAT_SOURCES src/go_format.cpp src/go_printer.cpp src/go_printer_nodes.cpp
        src/go_printer_build.cpp src/go_sort_imports.cpp src/go_doc_comment.cpp src/go_tabwriter.cpp
        src/go_parse.cpp src/go_ast.cpp)
endif()
if(NOT DEFINED MEP_RUST_PARSE_SOURCES)
    # The rustc_lexer + rustc_parse port (rust_lex, rust_ast, rust_parse*),
    # shared by the Rust formatter and mep-rust-lsp through MEP_RUST_FORMAT_SOURCES.
    set(MEP_RUST_PARSE_SOURCES src/rust_lex.cpp src/rust_ast.cpp src/rust_parse.cpp src/rust_parse_expr.cpp
        src/rust_parse_item.cpp src/rust_parse_stmt.cpp src/rust_parse_attr.cpp src/rust_parse_pat.cpp
        src/rust_parse_ty.cpp src/rust_parse_path.cpp src/rust_parse_generics.cpp)
endif()
if(NOT DEFINED MEP_RUST_FORMAT_SOURCES)
    # rustfmt's port (one rust_format_<module>.cpp per rustfmt module, see
    # src/rust_format_internal.h) over the rustc_parse port.
    set(MEP_RUST_FORMAT_SOURCES src/rust_format.cpp src/rust_format_utils.cpp src/rust_format_check.cpp
        src/rust_format_comment.cpp src/rust_format_attr.cpp src/rust_format_lists.cpp
        src/rust_format_overflow.cpp src/rust_format_pairs.cpp src/rust_format_expr.cpp
        src/rust_format_stmt.cpp src/rust_format_matches.cpp src/rust_format_chains.cpp
        src/rust_format_closures.cpp src/rust_format_patterns.cpp src/rust_format_types.cpp
        src/rust_format_items.cpp src/rust_format_visitor.cpp src/rust_format_missed_spans.cpp
        src/rust_format_imports.cpp src/rust_format_reorder.cpp src/rust_format_macros.cpp
        ${MEP_RUST_PARSE_SOURCES})
    # src/rust_format_stubs.cpp and src/rust_format_parse_stubs.cpp (weak
    # placeholders from the port's early days) are left out: every stub has a
    # real definition by now, and in mep_core -- a static library -- an
    # already-pulled stub object's weak rust::lex satisfied rust_parse's
    # reference, so rust_lex.o was never linked and `gf` in a Rust buffer
    # crashed the editor in the parser.
endif()
if(NOT DEFINED MEP_ZIG_FORMAT_SOURCES)
    # The formatter (a port of `zig fmt`'s Ast/Render.zig) over the port of
    # Zig's own tokenizer and parser, which mep-zig-lsp shares.
    set(MEP_ZIG_FORMAT_SOURCES src/zig_format.cpp src/zig_ast.cpp src/zig_parse.cpp src/zig_tokenizer.cpp)
endif()
if(NOT DEFINED MEP_KOTLIN_FORMAT_SOURCES)
    set(MEP_KOTLIN_FORMAT_SOURCES src/kotlin_format.cpp)
endif()
if(NOT DEFINED MEP_JAVA_FORMAT_SOURCES)
    set(MEP_JAVA_FORMAT_SOURCES src/java_format.cpp)
endif()
if(NOT DEFINED MEP_NIM_FORMAT_SOURCES)
    set(MEP_NIM_FORMAT_SOURCES src/nim_format.cpp)
endif()
if(NOT DEFINED MEP_RUBY_FORMAT_SOURCES)
    set(MEP_RUBY_FORMAT_SOURCES src/ruby_format.cpp)
endif()
if(NOT DEFINED MEP_VB_FORMAT_SOURCES)
    set(MEP_VB_FORMAT_SOURCES src/vb_format.cpp)
endif()
if(NOT DEFINED MEP_PHP_FORMAT_SOURCES)
    set(MEP_PHP_FORMAT_SOURCES src/php_format.cpp)
endif()
if(NOT DEFINED MEP_PERL_FORMAT_SOURCES)
    set(MEP_PERL_FORMAT_SOURCES src/perl_format.cpp)
endif()
if(NOT DEFINED MEP_SWIFT_FORMAT_SOURCES)
    set(MEP_SWIFT_FORMAT_SOURCES src/swift_format.cpp)
endif()
if(NOT DEFINED MEP_PASCAL_FORMAT_SOURCES)
    set(MEP_PASCAL_FORMAT_SOURCES src/pascal_format.cpp)
endif()
if(NOT DEFINED MEP_APL_FORMAT_SOURCES)
    set(MEP_APL_FORMAT_SOURCES src/apl_format.cpp src/apl_lex.cpp)
endif()
if(NOT DEFINED MEP_OCAML_FORMAT_SOURCES)
    set(MEP_OCAML_FORMAT_SOURCES src/ocaml_format.cpp)
endif()
if(NOT DEFINED MEP_NIX_FORMAT_SOURCES)
    set(MEP_NIX_FORMAT_SOURCES src/nix_format.cpp src/nix_format_parse.cpp src/nix_format_pretty.cpp
        src/nix_format_layout.cpp)
endif()
if(NOT DEFINED MEP_CRYSTAL_FORMAT_SOURCES)
    set(MEP_CRYSTAL_FORMAT_SOURCES src/crystal_format.cpp src/crystal_format_visit.cpp src/crystal_format_call.cpp)
endif()
# mep's own JavaScript parser (js_parse.h): a port of acorn 8.15.0 plus
# acorn-jsx 5.3.2 -- same tokens, ESTree tree and errors, with error
# recovery on top; checked against acorn itself by tools/js_parse_check.py.
# For mep-js-lsp and the JS formatter.
if(NOT DEFINED MEP_JS_PARSE_SOURCES)
    set(MEP_JS_PARSE_SOURCES src/js_parse.cpp src/js_parse_tokenize.cpp src/js_parse_unicode.cpp
        src/js_parse_statement.cpp src/js_parse_expression.cpp src/js_parse_regexp.cpp src/js_parse_jsx.cpp
        src/js_parse_ts.cpp src/js_parse_ts_statement.cpp src/js_parse_ts_expression.cpp)
endif()
# mep's JavaScript formatter (js_format.h): a port of prettier 3.6.2's
# estree printer and doc printer over js_parse's tree, self-checked by
# re-parsing its output. Compared with prettier by tools/format_compare.py.
if(NOT DEFINED MEP_JS_FORMAT_SOURCES)
    set(MEP_JS_FORMAT_SOURCES src/js_format.cpp src/js_format_doc.cpp src/js_format_util.cpp
        src/js_format_comments.cpp src/js_format_print.cpp src/js_format_expr.cpp src/js_format_jsx.cpp
        src/js_format_ts.cpp)
endif()

# mep's own C# parser: a method-for-method translation of Roslyn's lexer and
# parsers (src/csharp_lexer*.cpp, csharp_parser_*.cpp, csharp_directive_parser.cpp,
# csharp_doc_parser.cpp over the green trees of csharp_syntax.cpp; the node
# factories and kind/error tables generated from Roslyn's own Syntax.xml,
# SyntaxKind.cs and resources by tools/gen_csharp_syntax.py and committed).
# The same trees and syntax errors as Roslyn, checked against it on a corpus
# (tools/csharp_oracle). Shared by mep-csharp-lsp and mep (the C# formatter below).
if(NOT DEFINED MEP_CSHARP_SYNTAX_SOURCES)
set(MEP_CSHARP_SYNTAX_SOURCES src/csharp_syntax.cpp src/csharp_syntax_factory.cpp src/csharp_syntax_facts.cpp
    src/csharp_syntax_parser.cpp src/csharp_lexer.cpp src/csharp_lexer_xml.cpp src/csharp_lexer_string.cpp
    src/csharp_directives.cpp src/csharp_directive_parser.cpp src/csharp_doc_parser.cpp src/csharp_parser_a.cpp
    src/csharp_parser_b.cpp src/csharp_parser_c.cpp src/csharp_parser_d.cpp src/csharp_parser_e.cpp
    src/csharp_parser_f.cpp src/csharp_parser_f2.cpp src/csharp_parser.cpp)
endif()
# mep's own C# formatter (csharp_format.h): a port of Roslyn's formatting
# engine and C# rules (attribution in csharp_format_internal.h) over the
# parser above; shared by mep (mep.format_csharp), mep-csharp-lsp and
# mep-csharp-format-test.
if(NOT DEFINED MEP_CSHARP_FORMAT_SOURCES)
    set(MEP_CSHARP_FORMAT_SOURCES src/csharp_format.cpp src/csharp_format_engine.cpp src/csharp_format_trivia.cpp
        src/csharp_format_rules.cpp)
endif()

# mep's own C formatter (c_format.h): clang-format's lexer, unwrapped-line
# parser, token annotator, line-break search and whitespace pass, ported
# and restricted to C (attribution in c_format_internal.h). Dependency-free;
# shared by mep (mep.format_c), mep-c-lsp and mep-c-format-test.
set(MEP_C_FORMAT_SOURCES src/c_format.cpp src/c_format_lexer.cpp src/c_format_parser.cpp
    src/c_format_annotator.cpp src/c_format_indenter.cpp src/c_format_line_formatter.cpp
    src/c_format_whitespace.cpp)

add_library(mep_core STATIC
    src/vterm.cpp
    src/regex.cpp
    src/treesitter.cpp
    src/image_doc.cpp
    src/image_procgen.cpp
    src/model3d_doc.cpp
    src/model3d_blend_import.cpp
    # In-house .blend reader (model3d_blend_import.cpp's default importer)
    # and the zstd decoder it needs for compressed .blend files.
    src/blend_file.cpp
    src/blend_scene.cpp
    src/zstd_decode.cpp
    # CAD kernel + FEM foundations (plans/CAD_FEM_PLAN.md Part 0). Compiled
    # into mep_core so the editor links them directly; the mep-fem solver
    # binary below compiles the solver half again rather than linking
    # mep_core, same reasoning as the language-server targets.
    src/cad_math.cpp
    src/cad_nurbs.cpp
    src/cad_curve.cpp
    src/cad_surface.cpp
    src/cad_mass.cpp
    src/cad_topology.cpp
    src/cad_pcurve.cpp
    src/cad_validate.cpp
    src/cad_tessellate.cpp
    src/cad_naming.cpp
    src/cad_intersect.cpp
    src/cad_classify.cpp
    src/cad_arrangement.cpp
    src/cad_boolean.cpp
    src/cad_sketch.cpp
    src/cad_constraint.cpp
    src/cad_feature.cpp
    src/cad_modify.cpp
    src/cad_pattern.cpp
    src/cad_assembly.cpp
    src/cad_doc.cpp
    src/cad_step_parse.cpp
    src/cad_step_read.cpp
    src/cad_step_write.cpp
    src/cad_exchange_mesh.cpp
    src/cad_exchange_dxf.cpp
    src/cad_exchange_iges.cpp
    src/cad_drawing.cpp
    src/cad_predicates.cpp
    src/num_sparse.cpp
    src/fem_model.cpp
    src/fem_solve.cpp
    src/fem_elem.cpp
    src/fem_viz.cpp
    # Parts G to K: the mesher, the solvers, post-processing and the agent
    # surface that Part K exposes them through. In mep_core rather than
    # only in the mep-fem subprocess because `cad.*` and `fem.*` are
    # answered on the editor's own agent socket -- a document an agent
    # builds has to be one the human in the same editor can see.
    src/fem_mesh_size.cpp
    src/fem_mesh_surface.cpp
    src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp
    src/fem_mesh_sweep.cpp
    src/fem_study.cpp
    src/fem_assemble.cpp
    src/fem_static.cpp
    src/fem_result.cpp
    src/fem_thermal.cpp
    src/fem_map.cpp
    src/fem_modal.cpp
    src/fem_nonlinear.cpp
    src/fem_plastic.cpp
    src/fem_contact.cpp
    src/fem_render.cpp
    src/fem_movie.cpp
    src/view_scene.cpp
    src/fem_animate.cpp
    src/fem_probe.cpp
    src/fem_adapt.cpp
    src/cad_fem_api.cpp
    src/cad_fem_methods.cpp
    src/wav_doc.cpp
    # In-house microphone capture + 16 kHz WAV segments for speech-to-text
    # (DEPENDENCY_REMOVAL_PLAN.md Phase 5); its macOS backend, the .mm,
    # is added in the APPLE block below.
    src/audio_capture.cpp
    # Music-player pane: the WAV path (via wav_doc.cpp above) + dispatch to the
    # vendored mp3/flac/ogg decoders in the mep_audiodec lib below. Strict-clean
    # (it only touches clean headers), so it stays in mep_core.
    src/music_decode.cpp
    src/svg_doc.cpp
    # An .svg as an inline image: svg_doc's shapes filled on the CPU with
    # gfx/rasterizer.cpp, its text drawn with gfx/truetype.cpp (both in
    # MEP_GFX_NATIVE_SOURCES).
    src/svg_raster.cpp
    src/pdf_doc.cpp
    src/pdf_raster.cpp
    src/tex/tex_backend.cpp
    # PDFIUM_REMOVAL_PLAN.md Phase 13: pdf_doc.cpp's own backend, swapped
    # from PDFium to this in-house parser/interpreter/rasterizer stack
    # (Phases 2-12). gfx/truetype.cpp and gfx/rasterizer.cpp are NOT
    # listed again here -- they're already part of MEP_GFX_NATIVE_SOURCES
    # below (mep's own native UI text rendering uses the same TrueType
    # engine Phase 9 extracted these from); gfx/cff.cpp and jpeg_codec.cpp
    # are the only ones of this stack shared with nothing else already in
    # this list (deflate.cpp already is, for zip_archive.cpp/png_codec.cpp).
    src/pdf_object.cpp
    src/pdf_xref.cpp
    src/pdf_crypt.cpp
    src/pdf_filters.cpp
    # pdf_filters.cpp's CCITTFaxDecode stage (ccitt_codec.h).
    src/ccitt_codec.cpp
    src/pdf_document.cpp
    src/pdf_content.cpp
    src/pdf_encodings.cpp
    src/pdf_font.cpp
    src/pdf_text.cpp
    src/pdf_outline.cpp
    src/pdf_links.cpp
    src/pdf_annots.cpp
    src/pdf_writer.cpp
    # Accessibility: a PDF's structure tree, and any document as a screen
    # reader meets it (src/a11y_doc.h).
    src/pdf_struct.cpp
    src/a11y_doc.cpp
    src/a11y_pdf.cpp
    src/a11y_html.cpp
    src/a11y_file.cpp
    src/mepml_a11y.cpp
    src/gfx/cff.cpp
    src/gfx/type1.cpp
    src/formula.cpp
    src/html_doc.cpp
    src/job.cpp
    src/project_search.cpp
    src/tcp_client.cpp
    src/org_doc.cpp
    src/mepml_doc.cpp
    src/mepml_format.cpp
    src/mepml_style.cpp
    src/mepml_export.cpp
    src/mepml_slides.cpp
    src/mepml_import.cpp
    src/notebook_doc.cpp
    src/text_diff.cpp
    src/agent_rpc.cpp
    src/lua_env.cpp
    src/test_runner.cpp
    src/xml_doc.cpp
    src/deflate.cpp
    src/zip_archive.cpp
    src/png_codec.cpp
    src/jpeg_codec.cpp
    src/bmp_codec.cpp
    src/gif_codec.cpp
    src/image_codec.cpp
    src/mov_container.cpp
    src/youtube_player.cpp
    src/mp4_demux.cpp
    src/mp4_player.cpp
    src/aac_decoder.cpp
    src/h264_decoder.cpp
    src/h264_slice.cpp
    src/h264_cabac.cpp
    src/h264_cabac_mb.cpp
    src/h264_mb.cpp
    src/h264_deblock.cpp
    src/h264_tables.cpp
    src/office_doc.cpp
    src/office_odt.cpp
    src/office_rtf.cpp
    src/doc_export.cpp
    src/sheet_doc.cpp
    src/sheet_view.cpp
    src/sheet_xlsx.cpp
    src/sheet_ods.cpp
    src/office_math.cpp
    src/pres_doc.cpp
    src/pres_pptx.cpp
    src/pres_odp.cpp
    src/js_engine.cpp
    src/http_client.cpp
    src/http_server.cpp
    src/editor.cpp
    src/editor_mepml.cpp
    src/editor_exec.cpp
    src/editor_file_preview.cpp
    src/editor_mail.cpp
    src/mail.cpp
    src/mail_net.cpp
    src/mail_imap.cpp
    src/mail_crypto.cpp
    src/editor_pres.cpp
    # Another program's window inside the document (mepml exec-gui):
    # gui_embed.cpp is the platform-free half, gui_embed_x11.cpp the X11
    # implementor (compiled to nothing without MEP_GUI_EMBED_X11), and
    # gui_embed_webview_x11.cpp :Browser's web view there -- the mep-webview
    # program below, adopted like any other (also nothing without it).
    src/gui_embed.cpp
    src/gui_embed_x11.cpp
    src/gui_embed_webview_x11.cpp
    # POSIX-shaped shims for the Windows build, and the few helpers whose
    # correct implementation genuinely differs per platform (see the
    # header's own scope note).
    src/platform_compat.cpp
    src/spell.cpp
    src/indent.cpp
    src/r_format.cpp
    src/python_format.cpp
    src/python_doc_format.cpp
    src/cpp_format.cpp
    src/maxima_format.cpp
    src/maxima_ast.cpp
    # mep's own Bash formatter (mep.format_bash), over the Bash language
    # server's parser.
    src/bash_format.cpp
    src/bash_parse.cpp
    # mep's own SQL formatter (mep.format_sql), over the SQL language
    # server's SQLite parser.
    src/sql_format.cpp
    src/sql_parse.cpp
    src/sql_lex.cpp
    # mep's own Clojure formatter (mep.format_clojure), over its reader.
    src/clojure_format.cpp
    src/clojure_reader.cpp
    # mep's own Nix formatter (mep.format_nix): a port of nixfmt's lexer,
    # parser, printer and layout engine.
    ${MEP_NIX_FORMAT_SOURCES}
    # mep.format_ocaml: mep's own OCaml formatter.
    ${MEP_OCAML_FORMAT_SOURCES}
    # mep.format_apl: mep's own APL formatter.
    ${MEP_APL_FORMAT_SOURCES}
    # mep.format_ruby: mep's own Ruby formatter.
    ${MEP_RUBY_FORMAT_SOURCES}
    # mep.format_vb: mep's own Visual Basic formatter.
    ${MEP_VB_FORMAT_SOURCES}
    # mep.format_php: mep's own PHP formatter.
    ${MEP_PHP_FORMAT_SOURCES}
    # mep.format_perl: mep's own Perl formatter (over tree-sitter-perl).
    ${MEP_PERL_FORMAT_SOURCES}
    # mep.format_swift: mep's own Swift formatter.
    ${MEP_SWIFT_FORMAT_SOURCES}
    # mep.format_pascal: mep's own Pascal formatter.
    ${MEP_PASCAL_FORMAT_SOURCES}
    # mep.format_nim: mep's own Nim formatter.
    ${MEP_NIM_FORMAT_SOURCES}
    # mep.format_java: mep's own Java formatter.
    ${MEP_JAVA_FORMAT_SOURCES}
    # mep.format_kotlin: mep's own Kotlin formatter.
    ${MEP_KOTLIN_FORMAT_SOURCES}
    # mep.format_zig: mep's own Zig formatter.
    ${MEP_ZIG_FORMAT_SOURCES}
    # mep.format_rust: mep's own Rust formatter.
    ${MEP_RUST_FORMAT_SOURCES}
    # mep.format_go: mep's own Go formatter.
    ${MEP_GO_FORMAT_SOURCES}
    # mep.format_julia: mep's own Julia formatter (a port of Runic) over its
    # JuliaSyntax port.
    ${MEP_JULIA_FORMAT_SOURCES}
    # mep.format_tcl: mep's own Tcl formatter.
    ${MEP_TCL_FORMAT_SOURCES}
    # mep.format_octave: mep's own Octave formatter, over its Octave reader.
    ${MEP_OCTAVE_FORMAT_SOURCES}
    # mep.format_gap: mep's own GAP formatter, over its GAP reader.
    ${MEP_GAP_FORMAT_SOURCES}
    # mep.format_scheme: mep's own Scheme formatter.
    ${MEP_SCHEME_FORMAT_SOURCES}
    # mep.format_fish: mep's own Fish formatter.
    ${MEP_FISH_FORMAT_SOURCES}
    # mep.format_fortran: mep's own Fortran formatter (fprettify's layout).
    ${MEP_FORTRAN_FORMAT_SOURCES}
    # mep.format_lua: mep's own Lua formatter.
    ${MEP_LUA_FORMAT_SOURCES}
    # mep.format_js: mep's own JavaScript formatter (a port of Prettier) and
    # the acorn port it formats from.
    ${MEP_JS_FORMAT_SOURCES}
    ${MEP_JS_PARSE_SOURCES}
    # mep's own C formatter (mep.format_c): a port of clang-format's
    # pipeline in its LLVM style.
    ${MEP_C_FORMAT_SOURCES}
    # mep's own Crystal formatter (mep.format_crystal): a port of the
    # compiler's, over mep's port of its lexer and parser.
    ${MEP_CRYSTAL_SYNTAX_SOURCES}
    ${MEP_CRYSTAL_FORMAT_SOURCES}
    # mep's own C# formatter (mep.format_csharp): a port of Roslyn's
    # formatting engine, over mep's port of Roslyn's parser.
    ${MEP_CSHARP_SYNTAX_SOURCES}
    ${MEP_CSHARP_FORMAT_SOURCES}
    # Common Lisp indentation for Enter-key auto-indent (editor.cpp), over
    # mep's own Common Lisp formatter (mep.format_lisp, Emacs's
    # common-lisp-indent-function layout) -- the same code mep-lisp-lsp
    # formats with, and no dependency on the Lisp reader or the
    # COMMON-LISP name table.
    src/lisp_indent.cpp
    src/lisp_format.cpp
    # COBOL line structure (shared with mep-cobol-lsp) and mep.format_cobol,
    # mep's own COBOL formatter. (Highlighting is grammars/tree-sitter-cobol.)
    src/cobol_syntax.cpp
    src/cobol_format.cpp
    src/math_tex.cpp
    src/math_speech.cpp
    src/math_markup.cpp
    src/workspace_git.cpp
    ${MEP_GIT_SOURCES}
    src/git/git_job.cpp
    ${MEP_GFX_NATIVE_SOURCES}
)
# C++20 module (BUILD_PERFORMANCE_PLAN.md Round 2 Phase D): the interface
# unit (text_diff.cppm, `export module mep.diff;`) goes in its own FILE_SET
# so CMake knows up front what module it provides and can propagate that to
# anything linking mep_core (PUBLIC -- `mep`'s own target_sources(mep
# PRIVATE ... src/collab_session.cpp) importing mep.diff needs this, since
# collab_session.cpp isn't compiled as part of mep_core itself). The
# implementation unit (text_diff.cpp, `module mep.diff;`, no `export`)
# stays a plain source above -- only interface units need their own
# FILE_SET entry; Ninja's own module dependency scanning discovers
# implementation units' module membership from their content.
target_sources(mep_core PUBLIC FILE_SET CXX_MODULES FILES src/text_diff.cppm src/path_util.cppm src/gfx/model_read_util.cppm)
target_include_directories(mep_core PUBLIC src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep_core PRIVATE MEP_SOURCE_HELP_DIR="${CMAKE_SOURCE_DIR}/help")
target_compile_options(mep_core PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep_core PRIVATE ${MEP_SANITIZE_FLAGS})

# Precompiled headers (BUILD_PERFORMANCE_PLAN.md Round 2 Phase B): this
# exact list -- <memory>/<vector>/<functional>/<fstream>/<cmath>/<iterator>/
# ... -- came from a one-off ClangBuildAnalyzer profiling run (`-ftime-trace`
# over a Clang build of this same mep_core target; Clang-only, this
# project's actual default compiler stays GCC, see MEP_LINKER/CMAKE_CXX_
# COMPILER above), which found these as the most expensive-to-parse
# standard headers across mep_core's ~49 translation units -- together
# roughly a quarter of total frontend parse time. Deliberately does NOT
# include editor.h, despite it costing even more per-include (747ms avg,
# ClangBuildAnalyzer's own "Expensive headers" report): it's only included
# by 4 of mep_core's ~49 files, so forcing every other TU to carry it would
# likely cost more than it saves, and it's large/macro-heavy enough
# (9k+ lines) that verifying it's actually safe to force-include into files
# that never asked for it wasn't attempted this round -- see this phase's
# own notes for the numbers this traded off against.
set(MEP_PCH_HEADERS
    <string>
    <vector>
    <memory>
    <functional>
    <unordered_map>
    <map>
    <algorithm>
    <fstream>
    <sstream>
    <cmath>
    <iterator>
)
target_precompile_headers(mep_core PRIVATE ${MEP_PCH_HEADERS})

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
# Vendored single-header audio decoders (dr_mp3, dr_flac, stb_vorbis) for the
# music-player pane, in their own library compiled WITHOUT mep's strict
# -Wall/-Werror flags -- those public-domain decoders aren't warning-clean, the
# same reason lua/tree_sitter are kept out of the strict build above. The clean
# audio_decoders.h wrapper is all mep_core (via music_decode.cpp) sees.
add_library(mep_audiodec STATIC src/audio_decoders.cpp)
target_include_directories(mep_audiodec PUBLIC src)
target_link_libraries(mep_core PUBLIC lua tree_sitter mep_audiodec ${TS_GRAMMAR_LIBS})
if(NOT EMSCRIPTEN)
    if(APPLE)
        # Cocoa: gfx/backend_native_macos.mm's windowing/input layer;
        # AudioToolbox: gfx/backend_native_audio.cpp's CoreAudio output.
        target_link_libraries(mep_core PUBLIC OpenGL::GL "-framework Cocoa" "-framework AudioToolbox")
        # :Mail's Keychain items, made by mep itself so they trust mep alone.
        target_sources(mep_core PRIVATE src/mail_keychain_macos.cpp)
        target_link_libraries(mep_core PUBLIC "-framework Security" "-framework CoreFoundation")
        # audio_capture_macos.mm: AudioQueue input; AVFoundation only for the
        # microphone-permission check (AVCaptureDevice authorization).
        target_sources(mep_core PRIVATE src/audio_capture_macos.mm)
        set_source_files_properties(src/audio_capture_macos.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        target_link_libraries(mep_core PUBLIC "-framework AVFoundation")
    elseif(WIN32)
        # gfx/backend_native_win32.cpp's window/input/WGL-context layer:
        # user32 for the window and message pump, gdi32 for the pixel
        # format and SwapBuffers, opengl32 (OpenGL::GL) for WGL itself.
        target_link_libraries(mep_core PUBLIC OpenGL::GL user32 gdi32 winmm)
        # mail_net.cpp keeps mail passwords DPAPI-encrypted (CryptProtectData)
        # and listens on 127.0.0.1 for the browser sign-in's redirect.
        target_link_libraries(mep_core PUBLIC crypt32 ws2_32 bcrypt)
        # audio_capture.cpp's WASAPI capture (CoCreateInstance & co).
        target_link_libraries(mep_core PUBLIC ole32)
    else()
        # X11::X11: gfx/backend_native.cpp's own X11/GLX window/input/context
        # implementation (GLFW_REMOVAL_PLAN.md). libGL (GLX and GL both) is
        # dlopen()ed at runtime rather than linked -- see MEP_LIBGL_PATH.
        target_link_libraries(mep_core PUBLIC X11::X11 ${CMAKE_DL_LIBS})
    endif()
endif()
# Mail's own pooled IMAP connections (mail_imap.cpp) need OpenSSL for
# TLS; without it (or on Windows, whose sockets it does not speak) every
# IMAP operation goes through curl as before.
if(NOT EMSCRIPTEN AND NOT WIN32 AND OpenSSL_FOUND)
    target_compile_definitions(mep_core PRIVATE MEP_MAIL_NATIVE_IMAP=1)
    target_link_libraries(mep_core PUBLIC OpenSSL::SSL OpenSSL::Crypto)
endif()
if(NOT EMSCRIPTEN AND NOT WIN32 AND NOT APPLE)
    # gui_embed.h's X11 implementor, same condition as the gfx backend's.
    target_compile_definitions(mep_core PRIVATE MEP_GUI_EMBED_X11=1)
    # :Browser's web view on X11 (gui_embed_webview_x11.cpp) is mep-webview,
    # a WebKitGTK program of its own that mep starts from its own bin
    # directory and adopts the window of -- see webview_gtk_main.cpp's
    # header for why a process rather than a widget in mep. Built when
    # WebKitGTK 6 (the GTK 4 one) is installed; without it mep still
    # builds, and :Browser says what is missing (then falls back to
    # launcher/browser.ts's external window, main.cpp's mep.browser_command).
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(MEP_WEBKITGTK QUIET IMPORTED_TARGET webkitgtk-6.0 gtk4)
    endif()
    if(MEP_WEBKITGTK_FOUND)
        add_executable(mep-webview src/webview_gtk_main.cpp)
        target_include_directories(mep-webview PRIVATE src)
        # (Not MEP_STRICT_FLAGS: GTK's own cast macros -- G_CALLBACK,
        # GTK_WINDOW and the rest -- are old-style casts, every one.)
        target_compile_options(mep-webview PRIVATE -Wall -Wextra -Wshadow ${MEP_SANITIZE_FLAGS})
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND NOT APPLE)
            # GTK's graphene includes <xmmintrin.h>, and the GCC include
            # directory the Clang-modules workaround at the top adds as
            # -isystem (Nix's clang wrapper adds it too) holds GCC's copy,
            # which Clang cannot compile (GCC-only builtins). Clang's own
            # copies have to come first: a plain -I is searched before any
            # -isystem -- but naming Clang's resource directory itself in a
            # -I is ignored (it is deduplicated against the builtin entry,
            # which stays last), and -nobuiltininc breaks limits.h's
            # include_next chain. So: a directory of links to just the
            # intrinsics headers, which is a directory of its own.
            execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-resource-dir OUTPUT_VARIABLE MEP_CLANG_RESOURCE_DIR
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
    # gui_embed.h's macOS implementor (Objective-C++, ARC -- the one .mm
    # that holds Cocoa objects in C++ members): Accessibility and
    # CGWindowList from ApplicationServices, pictures from ScreenCaptureKit
    # (weak: its screenshot API is macOS 14+, checked at run time). WebKit
    # is :Browser's web view in mep's own window (gui_embed_webkit_macos.mm).
    target_sources(mep_core PRIVATE src/gui_embed_macos.mm src/gui_embed_webkit_macos.mm src/file_dialog_macos.mm)
    set_source_files_properties(src/gui_embed_macos.mm src/gui_embed_webkit_macos.mm src/file_dialog_macos.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_compile_definitions(mep_core PRIVATE MEP_GUI_EMBED_MACOS=1)
    target_link_libraries(mep_core PUBLIC "-framework ApplicationServices" "-weak_framework ScreenCaptureKit" "-framework WebKit")
    # X11 programs on a private Xvfb each (gui_embed_xvfb.cpp), layered
    # under the Accessibility backend. Only Xlib's headers are needed to
    # build it (XQuartz's): the libraries are loaded at run time, so mep
    # still starts without XQuartz.
    find_path(MEP_XLIB_INCLUDE_DIR X11/extensions/Xdamage.h PATHS /opt/X11/include NO_DEFAULT_PATH)
    if(MEP_XLIB_INCLUDE_DIR)
        target_sources(mep_core PRIVATE src/gui_embed_xvfb.cpp)
        set_source_files_properties(src/gui_embed_xvfb.cpp PROPERTIES INCLUDE_DIRECTORIES "${MEP_XLIB_INCLUDE_DIR}")
        target_compile_definitions(mep_core PRIVATE MEP_GUI_EMBED_XVFB=1)
    else()
        message(STATUS "Xlib headers not found (install XQuartz): X11 programs will not embed without Accessibility")
    endif()
endif()
if(NOT APPLE)
    # file_dialog.h's Windows common dialog (comdlg32), and its no-dialog stub elsewhere.
    target_sources(mep_core PRIVATE src/file_dialog.cpp)
    if(WIN32)
        target_link_libraries(mep_core PUBLIC comdlg32)
    endif()
endif()
if(NOT EMSCRIPTEN AND NOT WIN32)
    # cad_predicates.cpp's exact arithmetic assumes every floating-point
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
file(GLOB MEP_FP_EXACT_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/cad_*.cpp)
set_source_files_properties(${MEP_FP_EXACT_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

find_package(Threads REQUIRED)
    target_link_libraries(mep_core PUBLIC Threads::Threads)
    # dlopen/dlsym for the dynamic-grammar-loading path (treesitter.cpp).
    # Emscripten/wasm has no filesystem access to arbitrary shared
    # libraries, so that whole path is compiled out there instead of
    # linked against a (nonexistent) libdl.
    target_link_libraries(mep_core PUBLIC ${CMAKE_DL_LIBS})
endif()
if(NOT EMSCRIPTEN AND NOT WIN32 AND NOT APPLE)
    # In-house ALSA audio backend (gfx/backend_native_audio.cpp, see
    # MINIAUDIO_REMOVAL_PLAN.md) -- Linux only, matching every other
    # Linux-first gfx:: native-backend subsystem.
    find_package(ALSA REQUIRED)
    target_link_libraries(mep_core PUBLIC ALSA::ALSA)
endif()

# Defines one gfx-native smoke-test executable (${main_src} plus the
# shared MEP_GFX_NATIVE_SOURCES above), wired for whichever of native
# desktop or Emscripten this configure is targeting.
function(mep_add_gfx_native_smoke name main_src)
    # src/wav_doc.cpp: gfx/backend_native_audio.cpp's own WAV decode
    # (see MINIAUDIO_REMOVAL_PLAN.md). src/deflate.cpp: gfx/backend_native_
    # model_m3d.cpp's own zlib-wrapped inflate for M3D's compressed body
    # (see MINIZ_REMOVAL_PLAN.md). src/{png,jpeg,bmp,gif,image}_codec.cpp:
    # gfx/backend_native_renderer2d.cpp's/backend_native_model_obj.cpp's/
    # backend_native_model_gltf.cpp's image decode/encode (see
    # STB_IMAGE_REMOVAL_PLAN.md). None of these are part of
    # MEP_GFX_NATIVE_SOURCES itself since mep_core already lists them all
    # separately (each is also used outside the gfx:: backend -- wav_doc.cpp
    # by html_doc.cpp's media playback, deflate.cpp by office_doc.cpp/
    # doc_export.cpp's ZIP support, image_codec.cpp by image_doc.cpp's
    # image-editor document model) and listing them twice there would
    # double-compile them.
    # EXCLUDE_FROM_ALL (BUILD_PERFORMANCE_PLAN.md Round 3): a smoke test,
    # not something `mep` needs -- see that plan's own note on the `tests`
    # aggregate target these are collected into below, right after all
    # three of these get created.
    add_executable(${name} EXCLUDE_FROM_ALL ${main_src} ${MEP_GFX_NATIVE_SOURCES} src/wav_doc.cpp src/deflate.cpp
        src/png_codec.cpp src/jpeg_codec.cpp src/bmp_codec.cpp src/gif_codec.cpp src/image_codec.cpp)
    # This target compiles the gfx model loaders (part of
    # MEP_GFX_NATIVE_SOURCES) directly rather than linking mep_core, so
    # (like mep-collab-session-test/mep.diff above) it needs its own copy
    # of mep.gfx.model_read_util's interface FILE_SET.
    target_sources(${name} PUBLIC FILE_SET CXX_MODULES FILES src/gfx/model_read_util.cppm)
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
            target_link_libraries(${name} PRIVATE Threads::Threads m ALSA::ALSA)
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
mep_add_gfx_native_smoke(mep-gfx-native-integration-smoke src/gfx/native_gfx_smoke_main.cpp)

# Audio lifecycle smoke test (device init, load, play/pause/resume,
# IsSoundPlaying, volume, unload) -- see gfx/native_audio_smoke_main.cpp.
mep_add_gfx_native_smoke(mep-gfx-native-audio-smoke src/gfx/native_audio_smoke_main.cpp)

# Microphone capture: mep::audio (audio_capture.h) on its own, outside
# mep_core. mep-audio-capture-test needs no microphone (resampler, WAV
# writer, segment writer) and runs under ctest; mep-audio-capture-smoke
# records from the real default input and prints peak/RMS per segment.
set(MEP_AUDIO_CAPTURE_SOURCES src/audio_capture.cpp src/wav_doc.cpp)
if(APPLE)
    list(APPEND MEP_AUDIO_CAPTURE_SOURCES src/audio_capture_macos.mm)
endif()
foreach(t mep-audio-capture-test mep-audio-capture-smoke)
    if(t STREQUAL "mep-audio-capture-test")
        add_executable(${t} EXCLUDE_FROM_ALL src/audio_capture_test.cpp ${MEP_AUDIO_CAPTURE_SOURCES})
    else()
        add_executable(${t} EXCLUDE_FROM_ALL src/audio_capture_smoke_main.cpp ${MEP_AUDIO_CAPTURE_SOURCES})
    endif()
    target_include_directories(${t} PRIVATE src)
    target_compile_options(${t} PRIVATE ${MEP_STRICT_FLAGS})
    target_link_libraries(${t} PRIVATE Threads::Threads)
    if(APPLE)
        target_link_libraries(${t} PRIVATE "-framework AudioToolbox" "-framework AVFoundation" "-framework Foundation")
    elseif(WIN32)
        target_link_libraries(${t} PRIVATE ole32)
    elseif(NOT EMSCRIPTEN)
        target_link_libraries(${t} PRIVATE ALSA::ALSA)
    endif()
endforeach()
if(APPLE)
    # An embedded Info.plist with NSMicrophoneUsageDescription, so macOS can
    # show its permission prompt for the bare smoke-test binary.
    target_link_options(mep-audio-capture-smoke PRIVATE
        "LINKER:-sectcreate,__TEXT,__info_plist,${CMAKE_SOURCE_DIR}/scripts/audio-capture-smoke-Info.plist")
endif()

# Music-player decoder smoke test: decodes wav/mp3/flac/ogg via DecodeAudioFile
# (no audio device). Links the vendored-decoder lib + the WAV path directly.
add_executable(mep-music-decode-smoke EXCLUDE_FROM_ALL src/music_decode_smoke_main.cpp src/music_decode.cpp src/wav_doc.cpp)
target_include_directories(mep-music-decode-smoke PRIVATE src)
target_link_libraries(mep-music-decode-smoke PRIVATE mep_audiodec)
target_compile_options(mep-music-decode-smoke PRIVATE ${MEP_STRICT_FLAGS})

# Music-player playback smoke test: the full decode -> LoadSoundFromPcm ->
# play/pause/resume path against the native ALSA backend (the same transport
# calls the pane's buttons make). Uses the gfx-native smoke scaffold, plus
# music_decode.cpp + the vendored-decoder lib.
mep_add_gfx_native_smoke(mep-music-playback-smoke src/gfx/native_music_playback_smoke_main.cpp)
target_sources(mep-music-playback-smoke PRIVATE src/music_decode.cpp)
target_link_libraries(mep-music-playback-smoke PRIVATE mep_audiodec)

# Model-import smoke test (Stage B8): loads a real model file and
# renders it, see gfx/native_model_smoke_main.cpp.
mep_add_gfx_native_smoke(mep-gfx-native-model-smoke src/gfx/native_model_smoke_main.cpp)
# 32-bit mesh indices (plans/CAD_FEM_PLAN.md Part 0.4): draws one indexed
# mesh with more than 65,536 vertices and checks the framebuffer for the
# specific scrambling a 16-bit index wraparound would produce. Nothing
# else in the tree builds a large indexed mesh -- every importer sidesteps
# indexing entirely -- so without this the widened type would be untested.
mep_add_gfx_native_smoke(mep-gfx-native-index32-smoke src/gfx/native_index32_smoke_main.cpp)

# The Part 0.6 vertical slice on screen: mesh -> solve -> colour -> draw,
# with a framebuffer check that the result really is a contour plot. Takes
# the FEM sources as extra arguments since they are not part of the gfx set.
mep_add_gfx_native_smoke(mep-gfx-native-fem-smoke src/gfx/native_fem_smoke_main.cpp)
target_sources(mep-gfx-native-fem-smoke PRIVATE src/fem_model.cpp src/fem_solve.cpp src/fem_elem.cpp src/fem_viz.cpp
    src/num_sparse.cpp src/cad_math.cpp)

# Part B.5 on screen: B-rep solids tessellated and drawn. Catches what a
# volume check cannot -- a misplaced seam, a pinched pole, an inverted
# normal -- all of which are obvious in a picture and invisible in a number.
mep_add_gfx_native_smoke(mep-gfx-native-brep-smoke src/gfx/native_brep_smoke_main.cpp)
target_sources(mep-gfx-native-brep-smoke PRIVATE src/cad_topology.cpp src/cad_pcurve.cpp
    src/cad_tessellate.cpp src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp
    src/cad_math.cpp)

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
add_dependencies(tests mep-gfx-native-integration-smoke mep-gfx-native-audio-smoke mep-gfx-native-model-smoke
    mep-gfx-native-index32-smoke mep-gfx-native-fem-smoke mep-gfx-native-brep-smoke
    mep-music-decode-smoke mep-music-playback-smoke mep-audio-capture-test mep-audio-capture-smoke)

add_executable(mep
    src/main.cpp
    src/agent_ui_input.cpp
)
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
target_compile_definitions(mep PRIVATE MEP_SOURCE_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets")
target_compile_options(mep PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep PRIVATE mep_core)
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
target_precompile_headers(mep PRIVATE ${MEP_PCH_HEADERS})
if(EMSCRIPTEN)
    target_sources(mep PRIVATE src/collab_crdt.cpp src/collab_web_session.cpp)
endif()
if(APPLE)
    # agent_ui_input.h's macOS half: NSEvents posted to mep's own queue.
    target_sources(mep PRIVATE src/agent_ui_input_macos.mm)
    set_source_files_properties(src/agent_ui_input_macos.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
endif()
if(NOT EMSCRIPTEN AND NOT WIN32 AND NOT APPLE)
    # agent_ui_input.cpp's synthetic-input backend: XTest for injecting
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
# (`cmake --build build/native --target <tool>`); mep-amalgamate is built
# automatically when the mep-amalgam target needs it. MEP_SOURCE_DIR
# is the default repository root the help tools read help/ and src/ from.
#   mep-check-help              `just help-check` / `just test` (was scripts/check_help.py)
#   mep-gen-reference-pages     `just help` (was scripts/gen_reference_pages.py)
#   mep-amalgamate              the mep-amalgam target (was tools/amalgamate.py)
#   mep-filter-compile-commands `just lint-cppcheck` (was scripts/filter_compile_commands.py)
foreach(_mep_tool check_help gen_reference_pages amalgamate filter_compile_commands)
    string(REPLACE "_" "-" _mep_tool_target "mep-${_mep_tool}")
    add_executable(${_mep_tool_target} EXCLUDE_FROM_ALL tools/${_mep_tool}.cpp)
    target_compile_options(${_mep_tool_target} PRIVATE ${MEP_STRICT_FLAGS})
    target_compile_definitions(${_mep_tool_target} PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
endforeach()

# Part K.4: writes the generated halves of the CAD/FEM reference into
# MEP_AGENT_API.md and help/cad-fem.org. Links the method table and
# nothing else, so `just cad-fem-docs` cannot fail for an unrelated
# reason.
add_executable(mep-cad-fem-docs EXCLUDE_FROM_ALL src/cad_fem_docs_main.cpp src/cad_fem_methods.cpp)
target_include_directories(mep-cad-fem-docs PRIVATE src)
target_compile_options(mep-cad-fem-docs PRIVATE ${MEP_STRICT_FLAGS})

# Dependency-free MCP bridge (see src/mcp_bridge.cpp's own top comment):
# a plain external client of mep's agent socket, same as `socat`, so it
# needs none of mep_core -- just json.h/persist.h/rpc_framing.h and POSIX
# sockets (plus the CAD/FEM method table its tool list is generated
# from). Skipped on Emscripten/Windows for the same reason agent_rpc.h's
# socket support itself is (see that header's own comment). Its live
# end-to-end test is mep-mcp-live-test, further down.
if(NOT EMSCRIPTEN AND NOT WIN32)
    add_executable(mep-mcp src/mcp_bridge.cpp src/cad_fem_methods.cpp)
    target_include_directories(mep-mcp PRIVATE src)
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
# C++ by tools/web2cpp (src/tex/gen/, regenerated by `just tex-gen`) on the
# hand-written runtime it calls. The generated files are built without
# mep's strict warnings, like the vendored decoders below: they are
# Pascal's integer arithmetic transcribed, so -Wconversion and friends
# would flag TeX's every line without pointing at anything to fix.
file(GLOB MEP_TEX_GEN_SOURCES CONFIGURE_DEPENDS src/tex/gen/*.cpp)
add_library(mep_tex_gen STATIC ${MEP_TEX_GEN_SOURCES})
target_include_directories(mep_tex_gen PUBLIC src PRIVATE src/tex/gen)
add_library(mep_tex_engine STATIC src/tex/tex_runtime.cpp src/tex/tex_system.cpp src/tex/tex_resolver.cpp
    src/tex/tex_etex.cpp src/tex/tex_microtype.cpp src/tex/tex_pdf.cpp src/tex/tex_pdf_out.cpp)
target_include_directories(mep_tex_engine PUBLIC src)
target_compile_options(mep_tex_engine PRIVATE ${MEP_STRICT_FLAGS})
target_link_libraries(mep_tex_engine PUBLIC mep_tex_gen)
target_link_libraries(mep_tex_gen PUBLIC mep_tex_engine)

if(NOT EMSCRIPTEN)
    set(MEP_TEX_SOURCES src/pdf_raster.cpp src/pdf_content.cpp src/pdf_document.cpp src/pdf_xref.cpp
        src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/pdf_font.cpp
        src/pdf_encodings.cpp src/gfx/cff.cpp src/gfx/type1.cpp src/gfx/truetype.cpp src/gfx/rasterizer.cpp
        src/deflate.cpp src/jpeg_codec.cpp src/png_codec.cpp)
    add_executable(mep-tex src/tex/tex_main.cpp src/tex/tex_compile.cpp src/tex/tex_bundle.cpp src/tex/tex_backend.cpp ${MEP_TEX_SOURCES})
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
# The TeX switch's command table (tex/tex_backend.cpp) driven directly.
add_executable(mep-tex-backend-test EXCLUDE_FROM_ALL src/tex/tex_backend_test.cpp src/tex/tex_backend.cpp)
target_include_directories(mep-tex-backend-test PRIVATE src)
target_compile_options(mep-tex-backend-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-tex-backend-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-tex-backend-test)

# mep's own org-mode language server (src/org_lsp_server.cpp + the pure
# analysis half in src/org_lsp.cpp). Like mep-mcp above it needs none of
# mep_core -- just json.h/rpc_framing.h plus org_doc.cpp's outline reader
# -- and it is built by default rather than EXCLUDE_FROM_ALL because
# kBuiltinLsp's `org_ls` registry entry spawns it out of mep's own bin
# directory (mep.bundled_tool / l_bundled_tool, lua_env.cpp), so a `mep`
# without it sitting beside it silently has no org diagnostics. Skipped on
# Emscripten, which cannot spawn a subprocess at all (the whole LSP client
# is inert there).
if(NOT EMSCRIPTEN)
    add_executable(mep-org-lsp src/org_lsp_server.cpp src/org_lsp.cpp src/org_doc.cpp)
    target_include_directories(mep-org-lsp PRIVATE src)
    target_compile_options(mep-org-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-org-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-org-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The org language server's analysis half (diagnostics, completion, hover,
# symbols, folding, definition) driven directly -- no process, no JSON-RPC
# client. Same CHECK()-based shape as mep-org-doc-test.
add_executable(mep-org-lsp-test EXCLUDE_FROM_ALL src/org_lsp_test.cpp src/org_lsp.cpp src/org_doc.cpp)
target_include_directories(mep-org-lsp-test PRIVATE src)
target_compile_options(mep-org-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-org-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-org-lsp-test)

# mep's own mepml language server (src/mepml_lsp_server.cpp on the wire,
# the analysis in mepml_lsp.cpp over mepml_doc.cpp's parser -- the same one
# the editor renders from). Same deal as mep-org-lsp above: no mep_core, no
# raylib, built by default because kBuiltinLsp's `mepml_ls` entry spawns it
# out of mep's own bin directory. org_lsp.cpp comes along for its babel
# language and header-argument vocabularies (code block completion).
set(MEP_MEPML_LSP_SOURCES src/mepml_lsp.cpp src/mepml_doc.cpp src/mepml_style.cpp src/org_lsp.cpp src/org_doc.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-mepml-lsp src/mepml_lsp_server.cpp ${MEP_MEPML_LSP_SOURCES})
    target_include_directories(mep-mepml-lsp PRIVATE src "${CMAKE_BINARY_DIR}/generated")
    target_compile_options(mep-mepml-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-mepml-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-mepml-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# Its analysis half driven directly, the same CHECK()-based shape as
# mep-org-lsp-test.
add_executable(mep-mepml-lsp-test EXCLUDE_FROM_ALL src/mepml_lsp_test.cpp ${MEP_MEPML_LSP_SOURCES})
target_include_directories(mep-mepml-lsp-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep-mepml-lsp-test PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml")
target_compile_options(mep-mepml-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-lsp-test)

# mep's own R language server (src/r_lsp_server.cpp on the wire, with the
# analysis in r_lsp.cpp, the hand-written R reader in r_lsp_parse.cpp, the
# curated signature/documentation tables in r_lsp_vocab.cpp and the
# generated base-R name list in r_lsp_base_names.cpp). Same deal as
# mep-org-lsp above: no mep_core, no raylib, built by default because
# kBuiltinLsp's `r_ls` entry spawns it out of mep's own bin directory.
#
# Analysis runs without R installed. The wire server optionally reads installed
# package help through Rscript; generated base names and curated docs still work
# without it, and the build itself needs no R.
set(MEP_R_LSP_SOURCES src/r_lsp.cpp src/r_lsp_parse.cpp src/r_lsp_vocab.cpp src/r_lsp_base_names.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-r-lsp src/r_lsp_server.cpp src/r_lsp_help.cpp ${MEP_R_LSP_SOURCES})
    target_include_directories(mep-r-lsp PRIVATE src)
    target_compile_options(mep-r-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-r-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-r-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The R language server's analysis half (the parser, then diagnostics,
# completion, hover, symbols, folding, definition, references and
# signature help) driven directly -- no process, no JSON-RPC client.
add_executable(mep-r-lsp-test EXCLUDE_FROM_ALL src/r_lsp_test.cpp ${MEP_R_LSP_SOURCES})
target_include_directories(mep-r-lsp-test PRIVATE src)
target_compile_options(mep-r-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-r-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-r-lsp-test)

# mep's own Python language server: the wire half (src/python_lsp_server.cpp)
# over the analysis half (src/python_lsp.cpp), its baked-in standard-library
# vocabulary (src/python_lsp_vocab.cpp) and the tokenizer/parser under both
# (src/python_ast.cpp). Same reasoning as mep-org-lsp above, point for
# point: no mep_core, built by default rather than EXCLUDE_FROM_ALL because
# kBuiltinLsp's `python_ls` entry spawns it out of mep's own bin directory,
# and skipped on Emscripten, which cannot spawn a subprocess at all.
if(NOT EMSCRIPTEN)
    add_executable(mep-python-lsp src/python_lsp_server.cpp src/python_lsp.cpp src/python_lsp_vocab.cpp
                   src/python_ast.cpp)
    target_include_directories(mep-python-lsp PRIVATE src)
    target_compile_options(mep-python-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-python-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-python-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The Python language server's parser and analysis halves driven directly --
# no process, no JSON-RPC client, no Python installation. Same CHECK()-based
# shape as mep-org-lsp-test.
add_executable(mep-python-lsp-test EXCLUDE_FROM_ALL src/python_lsp_test.cpp src/python_lsp.cpp
               src/python_lsp_vocab.cpp src/python_ast.cpp)
target_include_directories(mep-python-lsp-test PRIVATE src)
target_compile_options(mep-python-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-python-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-python-lsp-test)

# The auto-indent policy (src/indent.cpp) driven directly -- pure string->string
# helpers, no mep_core, no editor, no display. Same CHECK()-based shape.
add_executable(mep-indent-test EXCLUDE_FROM_ALL src/indent_test.cpp src/indent.cpp)
target_include_directories(mep-indent-test PRIVATE src)
target_compile_options(mep-indent-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-indent-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-indent-test)

# The ctest parsing behind the Tests sidebar (src/test_runner.cpp): pure
# string functions, checked against verbatim ctest output. No mep_core.
add_executable(mep-test-runner-test EXCLUDE_FROM_ALL src/test_runner_test.cpp src/test_runner.cpp)
target_include_directories(mep-test-runner-test PRIVATE src)
target_compile_options(mep-test-runner-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-test-runner-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-test-runner-test)

# The syntax-highlighting queries (src/treesitter_queries.h) and the span
# pipeline TreesitterHighlight runs them through: which capture each token ends
# up wearing, per language. Links the Treesitter runtime and the compiled-in
# grammars (the same ${TS_GRAMMAR_LIBS} mep itself uses) but nothing else -- no
# mep_core, no editor, no display, since treesitter.cpp depends on none of it.
add_executable(mep-treesitter-test EXCLUDE_FROM_ALL src/treesitter_test.cpp src/treesitter.cpp)
# "${CMAKE_BINARY_DIR}/generated" for mepml_queries.h, the one query header
# treesitter.cpp includes that is generated at configure time (from
# grammars/tree-sitter-mepml/queries) rather than checked in -- mep_core gets it
# as a PUBLIC include directory, and this target compiles treesitter.cpp itself.
target_include_directories(mep-treesitter-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(mep-treesitter-test PRIVATE tree_sitter ${TS_GRAMMAR_LIBS})
target_compile_options(mep-treesitter-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-treesitter-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-treesitter-test)

# --- CAD kernel + FEM foundations (plans/CAD_FEM_PLAN.md Part 0) ------------
# All four are pure CPU with no backend at all -- no gfx, no X11, no GL -- so
# unlike mep-model3d-doc-test they link nothing but their own sources.

# Part 0.1: the double-precision math core.
add_executable(mep-cad-math-test EXCLUDE_FROM_ALL src/cad_math_test.cpp src/cad_math.cpp)
target_include_directories(mep-cad-math-test PRIVATE src)
target_compile_options(mep-cad-math-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-math-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-math-test)

# Part 0.2: exact geometric predicates. Inherits the -ffp-contract=off
# source property set above, and PredicatesSelfTest() fails loudly at
# startup if it is ever lost.
add_executable(mep-cad-predicates-test EXCLUDE_FROM_ALL src/cad_predicates_test.cpp src/cad_predicates.cpp)
target_include_directories(mep-cad-predicates-test PRIVATE src)
target_compile_options(mep-cad-predicates-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-predicates-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-predicates-test)

# Part A.2/A.3: the B-spline and NURBS engine -- knot vectors, basis
# functions, evaluation, the shape-preserving operations and fitting.
add_executable(mep-cad-nurbs-test EXCLUDE_FROM_ALL src/cad_nurbs_test.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-nurbs-test PRIVATE src)
target_compile_options(mep-cad-nurbs-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-nurbs-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-nurbs-test)

# Part A.1/A.5: the curve interface, the analytic families, and point
# inversion.
add_executable(mep-cad-curve-test EXCLUDE_FROM_ALL src/cad_curve_test.cpp src/cad_curve.cpp src/cad_nurbs.cpp
    src/cad_math.cpp)
target_include_directories(mep-cad-curve-test PRIVATE src)
target_compile_options(mep-cad-curve-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-curve-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-curve-test)

# Part A.1/A.3/A.4: the surface interface, the analytic families, the
# derived surfaces and the loft/sweep construction operations.
add_executable(mep-cad-surface-test EXCLUDE_FROM_ALL src/cad_surface_test.cpp src/cad_surface.cpp
    src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-surface-test PRIVATE src)
target_compile_options(mep-cad-surface-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-surface-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-surface-test)

# Part A.6: mass properties by the divergence theorem -- the volume check
# every later operation is verified against.
add_executable(mep-cad-mass-test EXCLUDE_FROM_ALL src/cad_mass_test.cpp src/cad_mass.cpp src/cad_surface.cpp
    src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-mass-test PRIVATE src)
target_compile_options(mep-cad-mass-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-mass-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-mass-test)

# Part B: the boundary representation -- topology, p-curves, the validity
# checker, tessellation and persistent naming. Links cad_predicates.cpp
# because the tessellator's Delaunay runs on the exact predicates.
add_executable(mep-cad-topology-test EXCLUDE_FROM_ALL src/cad_topology_test.cpp src/cad_topology.cpp
    src/cad_pcurve.cpp src/cad_validate.cpp src/cad_tessellate.cpp src/cad_naming.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-topology-test PRIVATE src)
target_compile_options(mep-cad-topology-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-topology-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-topology-test)

# Part C.1/C.2 plus the classification third of C.4: curve-curve and
# curve-surface intersection, the analytic surface-surface table, and
# point-in-solid classification by ray parity.
add_executable(mep-cad-intersect-test EXCLUDE_FROM_ALL src/cad_intersect_test.cpp src/cad_intersect.cpp
    src/cad_classify.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_surface.cpp src/cad_curve.cpp
    src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-intersect-test PRIVATE src)
target_compile_options(mep-cad-intersect-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-intersect-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-intersect-test)

# Part C.4/C.5: boolean operations -- imprint, classify, stitch -- and the
# algebraic identities they have to satisfy.
add_executable(mep-cad-boolean-test EXCLUDE_FROM_ALL src/cad_boolean_test.cpp src/cad_boolean.cpp
    src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp
    src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-boolean-test PRIVATE src)
target_compile_options(mep-cad-boolean-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-boolean-test PRIVATE ${MEP_SANITIZE_FLAGS})
set_source_files_properties(src/cad_predicates.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
add_dependencies(tests mep-cad-boolean-test)

# Part D: the sketcher -- 2D geometry, the constraint solver, its
# diagnosis, and profile extraction.
add_executable(mep-cad-sketch-test EXCLUDE_FROM_ALL src/cad_sketch_test.cpp src/cad_sketch.cpp
    src/cad_constraint.cpp src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_naming.cpp
    src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp
    src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-sketch-test PRIVATE src)
target_compile_options(mep-cad-sketch-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-sketch-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-sketch-test)

# Part E.1/E.2: the feature tree and the sketch-based features -- extrude,
# revolve and loft, each with its boolean variants.
add_executable(mep-cad-feature-test EXCLUDE_FROM_ALL src/cad_feature_test.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp src/cad_surface.cpp
    src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-feature-test PRIVATE src)
target_compile_options(mep-cad-feature-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-feature-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-feature-test)

# Part E.4: offset, draft, shell and thicken.
add_executable(mep-cad-modify-test EXCLUDE_FROM_ALL src/cad_modify_test.cpp src/cad_modify.cpp
    src/cad_feature.cpp src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp
    src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp
    src/cad_validate.cpp src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp
    src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-modify-test PRIVATE src)
target_compile_options(mep-cad-modify-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-modify-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-modify-test)

# Part E.5: patterns and transforms.
add_executable(mep-cad-pattern-test EXCLUDE_FROM_ALL src/cad_pattern_test.cpp src/cad_pattern.cpp
    src/cad_modify.cpp src/cad_feature.cpp src/cad_boolean.cpp src/cad_sketch.cpp
    src/cad_constraint.cpp src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_classify.cpp
    src/cad_tessellate.cpp src/cad_validate.cpp src/cad_naming.cpp src/cad_topology.cpp
    src/cad_pcurve.cpp src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp
    src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-pattern-test PRIVATE src)
target_compile_options(mep-cad-pattern-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-pattern-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-pattern-test)

# Part E.6: datums and assemblies.
add_executable(mep-cad-assembly-test EXCLUDE_FROM_ALL src/cad_assembly_test.cpp src/cad_assembly.cpp
    src/cad_pattern.cpp src/cad_modify.cpp src/cad_feature.cpp src/cad_boolean.cpp src/cad_sketch.cpp
    src/cad_constraint.cpp src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_classify.cpp
    src/cad_tessellate.cpp src/cad_validate.cpp src/cad_naming.cpp src/cad_topology.cpp
    src/cad_pcurve.cpp src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp
    src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-assembly-test PRIVATE src)
target_compile_options(mep-cad-assembly-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-assembly-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-assembly-test)

# Part F.1: the native .mepcad document.
add_executable(mep-cad-doc-test EXCLUDE_FROM_ALL src/cad_doc_test.cpp src/cad_doc.cpp
    src/cad_feature.cpp src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp
    src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp
    src/cad_validate.cpp src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp
    src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-doc-test PRIVATE src)
target_compile_options(mep-cad-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-doc-test)

# Parts F.2 and F.3: STEP read and write.
add_executable(mep-cad-step-test EXCLUDE_FROM_ALL src/cad_step_test.cpp src/cad_step_parse.cpp
    src/cad_step_read.cpp src/cad_step_write.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-step-test PRIVATE src)
target_compile_options(mep-cad-step-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-step-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-step-test)

# Part F.4: STL/OBJ/glTF export, DXF both ways, IGES in, drawing views.
add_executable(mep-cad-exchange-test EXCLUDE_FROM_ALL src/cad_exchange_test.cpp
    src/cad_exchange_mesh.cpp src/cad_exchange_dxf.cpp src/cad_exchange_iges.cpp src/cad_drawing.cpp
    src/cad_step_parse.cpp src/cad_step_read.cpp src/cad_step_write.cpp src/cad_modify.cpp
    src/cad_feature.cpp src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp
    src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp
    src/cad_validate.cpp src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp
    src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-exchange-test PRIVATE src)
target_compile_options(mep-cad-exchange-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-exchange-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cad-exchange-test)

# Part G: the mesher.
add_executable(mep-fem-mesh-test EXCLUDE_FROM_ALL src/fem_mesh_test.cpp src/fem_mesh_size.cpp
    src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/fem_model.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-mesh-test PRIVATE src)
target_compile_options(mep-fem-mesh-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-mesh-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-mesh-test)

# Part H.1: the element library, held to the identities an element obeys.
add_executable(mep-fem-elem-test EXCLUDE_FROM_ALL src/fem_elem_test.cpp src/fem_elem.cpp
    src/fem_solve.cpp src/fem_model.cpp src/num_sparse.cpp src/cad_math.cpp)
target_include_directories(mep-fem-elem-test PRIVATE src)
target_compile_options(mep-fem-elem-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-elem-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-elem-test)

# Part H.2: the analysis model, bound to named CAD faces rather than to
# node numbers. Links the CAD side because that is the whole point.
add_executable(mep-fem-study-test EXCLUDE_FROM_ALL src/fem_study_test.cpp src/fem_study.cpp src/fem_assemble.cpp
    src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp src/num_sparse.cpp
    src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-study-test PRIVATE src)
target_compile_options(mep-fem-study-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-study-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-study-test)

# Part H.3: assembly -- the symbolic pattern, the numeric fill, and the
# three ways a constraint can be applied.
add_executable(mep-fem-assemble-test EXCLUDE_FROM_ALL src/fem_assemble_test.cpp
    src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp
    src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-assemble-test PRIVATE src)
target_compile_options(mep-fem-assemble-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-assemble-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-assemble-test)

# Part H.6: linear static, verified against a manufactured solution.
add_executable(mep-fem-static-test EXCLUDE_FROM_ALL src/fem_static_test.cpp src/fem_static.cpp src/fem_result.cpp
    src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp
    src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-static-test PRIVATE src)
target_compile_options(mep-fem-static-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-static-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-static-test)

add_executable(mep-fem-result-test EXCLUDE_FROM_ALL src/fem_result_test.cpp src/fem_static.cpp src/fem_result.cpp
    src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp
    src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-result-test PRIVATE src)
target_compile_options(mep-fem-result-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-result-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-result-test)

add_executable(mep-fem-adapt-test EXCLUDE_FROM_ALL src/fem_adapt_test.cpp src/fem_adapt.cpp src/fem_static.cpp src/fem_result.cpp
    src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp
    src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-adapt-test PRIVATE src)
target_compile_options(mep-fem-adapt-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-adapt-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-adapt-test)

add_executable(mep-fem-nafems-test EXCLUDE_FROM_ALL src/fem_nafems_test.cpp src/fem_adapt.cpp src/fem_thermal.cpp src/fem_modal.cpp src/fem_animate.cpp src/fem_static.cpp src/fem_result.cpp
    src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp
    src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-nafems-test PRIVATE src)
target_compile_options(mep-fem-nafems-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-nafems-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-nafems-test)


add_executable(mep-cad-fem-api-test EXCLUDE_FROM_ALL src/cad_fem_api_test.cpp src/cad_fem_api.cpp src/cad_fem_methods.cpp src/cad_mass.cpp src/cad_doc.cpp src/fem_movie.cpp src/fem_render.cpp src/fem_viz.cpp src/jpeg_codec.cpp src/mov_container.cpp src/png_codec.cpp src/deflate.cpp src/fem_adapt.cpp src/fem_animate.cpp src/fem_probe.cpp src/fem_map.cpp src/fem_modal.cpp src/cad_step_parse.cpp src/cad_step_read.cpp src/cad_step_write.cpp src/cad_exchange_mesh.cpp src/fem_static.cpp src/fem_result.cpp
    src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp
    src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-cad-fem-api-test PRIVATE src)
target_compile_options(mep-cad-fem-api-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cad-fem-api-test PRIVATE ${MEP_SANITIZE_FLAGS})
# So the documentation check can find MEP_AGENT_API.md and help/ wherever
# the build tree happens to be.
target_compile_definitions(mep-cad-fem-api-test PRIVATE MEP_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
add_dependencies(tests mep-cad-fem-api-test)



add_executable(mep-fem-render-test EXCLUDE_FROM_ALL src/fem_render_test.cpp src/fem_render.cpp src/fem_viz.cpp src/fem_static.cpp src/fem_result.cpp
    src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp
    src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-render-test PRIVATE src)
target_compile_options(mep-fem-render-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-render-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-render-test)

add_executable(mep-nafems-examples EXCLUDE_FROM_ALL src/nafems_examples_main.cpp
    src/cad_doc.cpp src/cad_feature.cpp src/cad_sketch.cpp src/cad_constraint.cpp
    src/cad_boolean.cpp src/cad_modify.cpp src/cad_arrangement.cpp src/cad_intersect.cpp
    src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp src/cad_naming.cpp
    src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp src/cad_surface.cpp
    src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-nafems-examples PRIVATE src)
target_compile_options(mep-nafems-examples PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-nafems-examples PRIVATE ${MEP_SANITIZE_FLAGS})

add_executable(mep-view-scene-test EXCLUDE_FROM_ALL src/view_scene_test.cpp src/view_scene.cpp
    src/fem_movie.cpp src/fem_render.cpp src/fem_viz.cpp src/fem_animate.cpp src/fem_modal.cpp
    src/fem_static.cpp src/fem_result.cpp src/jpeg_codec.cpp src/mov_container.cpp
    src/png_codec.cpp src/deflate.cpp
    src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp
    src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-view-scene-test PRIVATE src)
target_compile_options(mep-view-scene-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-view-scene-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-view-scene-test)

add_executable(mep-fem-movie-test EXCLUDE_FROM_ALL src/fem_movie_test.cpp src/fem_movie.cpp
    src/fem_render.cpp src/fem_viz.cpp src/fem_animate.cpp src/fem_modal.cpp src/fem_static.cpp
    src/fem_result.cpp src/jpeg_codec.cpp src/mov_container.cpp src/png_codec.cpp src/deflate.cpp
    src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp
    src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-movie-test PRIVATE src)
target_compile_options(mep-fem-movie-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-movie-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-movie-test)

add_executable(mep-fem-report-test EXCLUDE_FROM_ALL src/fem_report_test.cpp src/fem_animate.cpp src/fem_probe.cpp src/fem_map.cpp src/fem_modal.cpp src/fem_thermal.cpp src/fem_static.cpp src/fem_result.cpp
    src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp src/fem_model.cpp
    src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp
    src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp
    src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp
    src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp
    src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-report-test PRIVATE src)
target_compile_options(mep-fem-report-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-report-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-report-test)




# Part I.1: steady-state heat conduction.
add_executable(mep-fem-thermal-test EXCLUDE_FROM_ALL src/fem_thermal_test.cpp src/fem_thermal.cpp
    src/fem_static.cpp src/fem_result.cpp src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp
    src/fem_model.cpp src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp
    src/fem_mesh_volume.cpp src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp
    src/cad_feature.cpp src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp
    src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp
    src/cad_validate.cpp src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp
    src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp
    src/cad_math.cpp)
target_include_directories(mep-fem-thermal-test PRIVATE src)
target_compile_options(mep-fem-thermal-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-thermal-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-thermal-test)

# Part I.3: thermal-structural coupling, and the field mapping it needs.
add_executable(mep-fem-couple-test EXCLUDE_FROM_ALL src/fem_couple_test.cpp src/fem_map.cpp
    src/fem_thermal.cpp src/fem_static.cpp src/fem_result.cpp src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp
    src/fem_solve.cpp src/fem_model.cpp src/num_sparse.cpp src/fem_mesh_size.cpp
    src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp src/fem_mesh_curved.cpp
    src/fem_mesh_sweep.cpp src/cad_modify.cpp src/cad_feature.cpp src/cad_boolean.cpp
    src/cad_sketch.cpp src/cad_constraint.cpp src/cad_arrangement.cpp src/cad_intersect.cpp
    src/cad_classify.cpp src/cad_tessellate.cpp src/cad_validate.cpp src/cad_naming.cpp
    src/cad_topology.cpp src/cad_pcurve.cpp src/cad_predicates.cpp src/cad_surface.cpp
    src/cad_curve.cpp src/cad_nurbs.cpp src/cad_math.cpp)
target_include_directories(mep-fem-couple-test PRIVATE src)
target_compile_options(mep-fem-couple-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-couple-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-couple-test)

# Part I.4: modal analysis.
add_executable(mep-fem-modal-test EXCLUDE_FROM_ALL src/fem_modal_test.cpp src/fem_modal.cpp
    src/fem_static.cpp src/fem_result.cpp src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp
    src/fem_model.cpp src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp
    src/fem_mesh_volume.cpp src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp
    src/cad_feature.cpp src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp
    src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp
    src/cad_validate.cpp src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp
    src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp
    src/cad_math.cpp)
target_include_directories(mep-fem-modal-test PRIVATE src)
target_compile_options(mep-fem-modal-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-modal-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-modal-test)

# Parts I.6 to I.8: nonlinearity and contact.
add_executable(mep-fem-nonlinear-test EXCLUDE_FROM_ALL src/fem_nonlinear_test.cpp
    src/fem_nonlinear.cpp src/fem_plastic.cpp src/fem_contact.cpp src/fem_modal.cpp
    src/fem_static.cpp src/fem_result.cpp src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp
    src/fem_model.cpp src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp
    src/fem_mesh_volume.cpp src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp
    src/cad_feature.cpp src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp
    src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp
    src/cad_validate.cpp src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp
    src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp
    src/cad_math.cpp)
target_include_directories(mep-fem-nonlinear-test PRIVATE src)
target_compile_options(mep-fem-nonlinear-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-nonlinear-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-nonlinear-test)

# Part H.6: the cross-check against CalculiX. Needs CalculiX, so it takes
# the path as an argument and is not part of `tests`, same as the mesher's
# Gmsh comparison.
add_executable(mep-fem-static-compare-test EXCLUDE_FROM_ALL src/fem_static_compare_test.cpp
    src/fem_static.cpp src/fem_result.cpp src/fem_assemble.cpp src/fem_study.cpp src/fem_elem.cpp src/fem_solve.cpp
    src/fem_model.cpp src/num_sparse.cpp src/fem_mesh_size.cpp src/fem_mesh_surface.cpp
    src/fem_mesh_volume.cpp src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/cad_modify.cpp
    src/cad_feature.cpp src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp
    src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp
    src/cad_validate.cpp src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp
    src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp
    src/cad_math.cpp)
target_include_directories(mep-fem-static-compare-test PRIVATE src)
target_compile_options(mep-fem-static-compare-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-static-compare-test PRIVATE ${MEP_SANITIZE_FLAGS})

# Part G.7: the same bodies meshed by Gmsh, for a second opinion. Needs
# Gmsh on the machine, so it takes the path to it as an argument and is
# not part of `tests` -- the same arrangement the live tests use.
add_executable(mep-fem-mesh-compare-test EXCLUDE_FROM_ALL src/fem_mesh_compare_test.cpp
    src/fem_mesh_size.cpp src/fem_mesh_surface.cpp src/fem_mesh_volume.cpp
    src/fem_mesh_curved.cpp src/fem_mesh_sweep.cpp src/fem_model.cpp src/cad_modify.cpp
    src/cad_feature.cpp src/cad_boolean.cpp src/cad_sketch.cpp src/cad_constraint.cpp
    src/cad_arrangement.cpp src/cad_intersect.cpp src/cad_classify.cpp src/cad_tessellate.cpp
    src/cad_validate.cpp src/cad_naming.cpp src/cad_topology.cpp src/cad_pcurve.cpp
    src/cad_predicates.cpp src/cad_surface.cpp src/cad_curve.cpp src/cad_nurbs.cpp
    src/cad_math.cpp src/cad_step_parse.cpp src/cad_step_read.cpp src/cad_step_write.cpp)
target_include_directories(mep-fem-mesh-compare-test PRIVATE src)
target_compile_options(mep-fem-mesh-compare-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-mesh-compare-test PRIVATE ${MEP_SANITIZE_FLAGS})

# Part 0.3: sparse linear algebra. Links cad_math.cpp only for the dense
# cross-check the test does against it.
add_executable(mep-num-sparse-test EXCLUDE_FROM_ALL src/num_sparse_test.cpp src/num_sparse.cpp src/cad_math.cpp)
target_include_directories(mep-num-sparse-test PRIVATE src)
target_compile_options(mep-num-sparse-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-num-sparse-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-num-sparse-test)

# Part 0.6: the linear static solver, including the element patch test.
add_executable(mep-fem-test EXCLUDE_FROM_ALL src/fem_test.cpp src/fem_model.cpp src/fem_solve.cpp src/fem_elem.cpp
    src/num_sparse.cpp src/cad_math.cpp)
target_include_directories(mep-fem-test PRIVATE src)
target_compile_options(mep-fem-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fem-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fem-test)

# Part 0.5: the mep-fem solver binary. Built by default (not
# EXCLUDE_FROM_ALL) because the editor spawns it out of its own bin
# directory, exactly as it does the language servers; and skipped on
# Emscripten, which has no subprocesses -- same reasoning as those targets.
if(NOT EMSCRIPTEN)
    add_executable(mep-fem src/fem_server.cpp src/fem_model.cpp src/fem_solve.cpp src/fem_elem.cpp src/num_sparse.cpp
        src/cad_math.cpp)
    target_include_directories(mep-fem PRIVATE src)
    target_compile_options(mep-fem PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-fem PRIVATE ${MEP_SANITIZE_FLAGS})
endif()

# mep's own C++ language server: the wire half (src/cpp_lsp_server.cpp) over
# the analysis half (src/cpp_lsp.cpp's scope model, src/cpp_lsp_diagnostics.cpp
# and src/cpp_lsp_features.cpp), its vocabulary (src/cpp_lsp_vocab.cpp plus the
# generated src/cpp_lsp_std_names.cpp, which scripts/gen_cpp_std_names.sh
# refreshes from the real standard headers) and the front end under all of it
# (src/cpp_ast.cpp's tokenizer and preprocessor, src/cpp_parse.cpp's parser).
# Same reasoning as mep-python-lsp above, point for point: no mep_core, built
# by default rather than EXCLUDE_FROM_ALL because kBuiltinLsp's `cpp_ls` entry
# spawns it out of mep's own bin directory, and skipped on Emscripten, which
# cannot spawn a subprocess at all.
set(MEP_CPP_LSP_SOURCES src/cpp_lsp.cpp src/cpp_lsp_diagnostics.cpp src/cpp_lsp_features.cpp
    src/cpp_lsp_vocab.cpp src/cpp_lsp_std_names.cpp src/cpp_ast.cpp src/cpp_parse.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-cpp-lsp src/cpp_lsp_server.cpp ${MEP_CPP_LSP_SOURCES})
    target_include_directories(mep-cpp-lsp PRIVATE src)
    target_compile_options(mep-cpp-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-cpp-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-cpp-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The C++ language server's front end and analysis halves driven directly --
# no process, no JSON-RPC client, no compiler. Same CHECK()-based shape as
# mep-python-lsp-test.
add_executable(mep-cpp-lsp-test EXCLUDE_FROM_ALL src/cpp_lsp_test.cpp ${MEP_CPP_LSP_SOURCES})
target_include_directories(mep-cpp-lsp-test PRIVATE src)
target_compile_options(mep-cpp-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cpp-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cpp-lsp-test)

# mep's own C language server: the wire half (src/c_lsp_server.cpp) over the
# analysis half (src/c_lsp.cpp), the lexer/preprocessor/parser under both
# (src/c_ast.cpp), the hand-written keyword and prose vocabulary
# (src/c_lsp_vocab.cpp) and the generated standard-library declaration
# tables (src/c_lsp_std_names.cpp, produced by scripts/gen_c_names.py and
# committed, so building mep never needs a compiler's headers to hand).
# Same reasoning as mep-org-lsp above, point for point: no mep_core, built
# by default rather than EXCLUDE_FROM_ALL because kBuiltinLsp's `c_ls` entry
# spawns it out of mep's own bin directory, and skipped on Emscripten, which
# cannot spawn a subprocess at all.
set(MEP_C_LSP_SOURCES src/c_lsp.cpp src/c_lsp_vocab.cpp src/c_lsp_std_names.cpp src/c_ast.cpp
    ${MEP_C_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-c-lsp src/c_lsp_server.cpp ${MEP_C_LSP_SOURCES})
    target_include_directories(mep-c-lsp PRIVATE src)
    target_compile_options(mep-c-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-c-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-c-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The C language server's parser and analysis halves driven directly -- no
# process, no JSON-RPC client, no compiler. Same CHECK()-based shape as
# mep-org-lsp-test.
add_executable(mep-c-lsp-test EXCLUDE_FROM_ALL src/c_lsp_test.cpp ${MEP_C_LSP_SOURCES})
target_include_directories(mep-c-lsp-test PRIVATE src)
target_compile_options(mep-c-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-c-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-c-lsp-test)

# mep's own Maxima language server: the wire half (src/maxima_lsp_server.cpp)
# over the analysis half (src/maxima_lsp.cpp), the hand-written reader under
# both (src/maxima_ast.cpp -- lexer plus a Pratt parser using Maxima's own
# binding powers), the prose vocabulary (src/maxima_lsp_vocab.cpp) and the
# generated name/signature table (src/maxima_lsp_builtin_names.cpp, produced
# by scripts/gen_maxima_names.py from a real Maxima's documentation index and
# committed, so building mep never needs Maxima installed). Same reasoning as
# mep-org-lsp above, point for point: no mep_core, built by default rather
# than EXCLUDE_FROM_ALL because kBuiltinLsp's `maxima_ls` entry spawns it out
# of mep's own bin directory, and skipped on Emscripten, which cannot spawn a
# subprocess at all.
set(MEP_MAXIMA_LSP_SOURCES src/maxima_lsp.cpp src/maxima_lsp_vocab.cpp src/maxima_lsp_builtin_names.cpp
    src/maxima_ast.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-maxima-lsp src/maxima_lsp_server.cpp ${MEP_MAXIMA_LSP_SOURCES})
    target_include_directories(mep-maxima-lsp PRIVATE src)
    target_compile_options(mep-maxima-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-maxima-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-maxima-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The Maxima language server's reader and analysis halves driven directly --
# no process, no JSON-RPC client, no Maxima. Same CHECK()-based shape as
# mep-org-lsp-test.
add_executable(mep-maxima-lsp-test EXCLUDE_FROM_ALL src/maxima_lsp_test.cpp ${MEP_MAXIMA_LSP_SOURCES})
target_include_directories(mep-maxima-lsp-test PRIVATE src)
target_compile_options(mep-maxima-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-maxima-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-maxima-lsp-test)

# mep's own Common Lisp language server and linter: the wire half
# (src/lisp_lsp_server.cpp, which is also `mep-lisp-lsp --lint FILE...`)
# over the analysis half (src/lisp_lsp.cpp), the hand-written standard
# reader under both (src/lisp_reader.cpp), the indenter shared with the
# editor's Enter key (src/lisp_indent.cpp), the prose vocabulary
# (src/lisp_lsp_vocab.cpp) and the generated COMMON-LISP symbol table
# (src/lisp_lsp_cl_names.cpp, produced by scripts/gen_cl_names.py from a
# live SBCL and committed, so building mep never needs a Lisp). Same
# reasoning as mep-maxima-lsp above: no mep_core, built by default because
# kBuiltinLsp's `lisp_ls` entry spawns it out of mep's own bin directory,
# skipped on Emscripten.
set(MEP_LISP_LSP_SOURCES src/lisp_lsp.cpp src/lisp_lsp_library.cpp src/lisp_lsp_vocab.cpp src/lisp_lsp_cl_names.cpp
    src/lisp_reader.cpp src/lisp_indent.cpp src/lisp_format.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-lisp-lsp src/lisp_lsp_server.cpp ${MEP_LISP_LSP_SOURCES})
    target_include_directories(mep-lisp-lsp PRIVATE src)
    target_compile_options(mep-lisp-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-lisp-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-lisp-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The Common Lisp reader, indenter and analysis halves driven directly --
# no process, no JSON-RPC client, no Lisp. Same CHECK()-based shape as
# mep-maxima-lsp-test.
add_executable(mep-lisp-lsp-test EXCLUDE_FROM_ALL src/lisp_lsp_test.cpp ${MEP_LISP_LSP_SOURCES})
target_include_directories(mep-lisp-lsp-test PRIVATE src)
target_compile_options(mep-lisp-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-lisp-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-lisp-lsp-test)

# mep's own Bash language server and linter: the wire half
# (src/bash_lsp_server.cpp, also `mep-bash-lsp --lint FILE...`) over the
# analysis half (src/bash_lsp*.cpp) and a hand-written Bash parser
# (src/bash_parse.cpp) whose syntax errors agree with `bash -n`. Same
# reasoning as mep-lisp-lsp above: no mep_core, built by default because
# kBuiltinLsp's `bash_ls` entry spawns it out of mep's own bin directory,
# skipped on Emscripten.
set(MEP_BASH_LSP_SOURCES src/bash_lsp.cpp src/bash_lsp_diagnostics.cpp src/bash_lsp_completion.cpp
    src/bash_lsp_index.cpp src/bash_lsp_vocab.cpp src/bash_parse.cpp src/bash_format.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-bash-lsp src/bash_lsp_server.cpp ${MEP_BASH_LSP_SOURCES})
    target_include_directories(mep-bash-lsp PRIVATE src)
    target_compile_options(mep-bash-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-bash-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-bash-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The Bash parser and analysis driven directly: no process, no client, no
# bash. Same CHECK()-based shape as mep-lisp-lsp-test.
add_executable(mep-bash-lsp-test EXCLUDE_FROM_ALL src/bash_lsp_test.cpp ${MEP_BASH_LSP_SOURCES})
target_include_directories(mep-bash-lsp-test PRIVATE src)
target_compile_options(mep-bash-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-bash-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-bash-lsp-test)

# mep's own SQL language server and linter (SQLite's dialect): the wire
# half (src/sql_lsp_server.cpp, also `mep-sql-lsp --lint FILE...` and
# `--describe NAME`) over the analysis half (src/sql_lsp*.cpp) and a
# hand-written SQLite parser (src/sql_lex.cpp, src/sql_parse.cpp) whose
# syntax errors are sqlite3_prepare's own (tools/sql_parse_check.py).
# Same reasoning as mep-bash-lsp above: no mep_core, built by default
# because kBuiltinLsp's `sql_ls` entry spawns it, skipped on Emscripten.
set(MEP_SQL_LSP_SOURCES src/sql_lex.cpp src/sql_parse.cpp src/sql_lsp_analysis.cpp src/sql_lsp_features.cpp
    src/sql_lsp_vocab.cpp src/sql_lsp_names.cpp src/sql_format.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-sql-lsp src/sql_lsp_server.cpp ${MEP_SQL_LSP_SOURCES})
    target_include_directories(mep-sql-lsp PRIVATE src)
    target_compile_options(mep-sql-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-sql-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-sql-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The SQL parser and analysis driven directly: no process, no client, no
# SQLite.
add_executable(mep-sql-lsp-test EXCLUDE_FROM_ALL src/sql_lsp_test.cpp ${MEP_SQL_LSP_SOURCES})
target_include_directories(mep-sql-lsp-test PRIVATE src)
target_compile_options(mep-sql-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-sql-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-sql-lsp-test)

# mep's own Lua language server and linter: the wire half
# (src/lua_lsp_server.cpp, also `mep-lua-lsp --lint FILE...`) over the
# analysis half (src/lua_lsp.cpp). Same reasoning as mep-nix-lsp above.
set(MEP_LUA_LSP_SOURCES src/lua_parse.cpp src/lua_lsp.cpp src/lua_lsp_meta.cpp src/lua_lsp_vocab.cpp ${MEP_LUA_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-lua-lsp src/lua_lsp_server.cpp ${MEP_LUA_LSP_SOURCES})
    target_include_directories(mep-lua-lsp PRIVATE src)
    target_compile_options(mep-lua-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-lua-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-lua-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-lua-lsp-test EXCLUDE_FROM_ALL src/lua_lsp_test.cpp ${MEP_LUA_LSP_SOURCES})
target_include_directories(mep-lua-lsp-test PRIVATE src)
target_compile_options(mep-lua-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-lua-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-lua-lsp-test)

# mep's own JavaScript language server and linter: the wire half
# (src/js_lsp_server.cpp, also `mep-js-lsp --lint FILE...`) over the
# analysis half (src/js_lsp.cpp diagnostics, js_lsp_scope.cpp scopes,
# js_lsp_features.cpp hover/completion/navigation, js_lsp_dts.cpp the
# declaration files of the modules a document loads) on js_parse.h. Same
# reasoning as mep-nix-lsp above.
set(MEP_JS_LSP_SOURCES src/js_lsp.cpp src/js_lsp_scope.cpp src/js_lsp_features.cpp src/js_lsp_dts.cpp src/js_lsp_vocab.cpp
    ${MEP_JS_FORMAT_SOURCES} ${MEP_JS_PARSE_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-js-lsp src/js_lsp_server.cpp ${MEP_JS_LSP_SOURCES})
    target_include_directories(mep-js-lsp PRIVATE src)
    target_compile_options(mep-js-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-js-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-js-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-js-lsp-test EXCLUDE_FROM_ALL src/js_lsp_test.cpp ${MEP_JS_LSP_SOURCES})
target_include_directories(mep-js-lsp-test PRIVATE src)
target_compile_options(mep-js-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-js-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-js-lsp-test)

# mep's own Scheme language server and linter: the wire half
# (src/scheme_lsp_server.cpp, also `mep-scheme-lsp --lint FILE...`) over the
# analysis half (src/scheme_lsp.cpp). Same reasoning as mep-nix-lsp above.
set(MEP_SCHEME_LSP_SOURCES src/scheme_lsp.cpp src/scheme_lsp_names.cpp ${MEP_SCHEME_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-scheme-lsp src/scheme_lsp_server.cpp ${MEP_SCHEME_LSP_SOURCES})
    target_include_directories(mep-scheme-lsp PRIVATE src)
    target_compile_options(mep-scheme-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-scheme-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-scheme-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-scheme-lsp-test EXCLUDE_FROM_ALL src/scheme_lsp_test.cpp ${MEP_SCHEME_LSP_SOURCES})
target_include_directories(mep-scheme-lsp-test PRIVATE src)
target_compile_options(mep-scheme-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-scheme-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-scheme-lsp-test)

# mep's own Fish language server and linter: the wire half
# (src/fish_lsp_server.cpp, also `mep-fish-lsp --lint FILE...` and
# `--fish-check FILE...`) over the analysis half (src/fish_lsp.cpp) and
# mep's fish reader (src/fish_parse*.cpp). Same reasoning as mep-nix-lsp.
set(MEP_FISH_LSP_SOURCES src/fish_lsp.cpp src/fish_lsp_vocab.cpp ${MEP_FISH_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-fish-lsp src/fish_lsp_server.cpp ${MEP_FISH_LSP_SOURCES})
    target_include_directories(mep-fish-lsp PRIVATE src)
    target_compile_options(mep-fish-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-fish-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-fish-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-fish-lsp-test EXCLUDE_FROM_ALL src/fish_lsp_test.cpp ${MEP_FISH_LSP_SOURCES})
target_include_directories(mep-fish-lsp-test PRIVATE src)
target_compile_options(mep-fish-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fish-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fish-lsp-test)

# mep's own Fortran language server and linter: the wire half
# (src/fortran_lsp_server.cpp, also `mep-fortran-lsp --lint FILE...` and
# `--gfortran-check FILE...`) over the analysis half (src/fortran_lsp.cpp)
# and mep's Fortran reader (src/fortran_parse*.cpp: free and fixed form,
# the preprocessor model). Same reasoning as mep-nix-lsp.
set(MEP_FORTRAN_LSP_SOURCES src/fortran_lsp.cpp src/fortran_lsp_modules.cpp src/fortran_lsp_vocab.cpp src/fortran_parse.cpp
    src/fortran_parse_stmt.cpp ${MEP_FORTRAN_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-fortran-lsp src/fortran_lsp_server.cpp ${MEP_FORTRAN_LSP_SOURCES})
    target_include_directories(mep-fortran-lsp PRIVATE src)
    target_compile_options(mep-fortran-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-fortran-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-fortran-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-fortran-lsp-test EXCLUDE_FROM_ALL src/fortran_lsp_test.cpp ${MEP_FORTRAN_LSP_SOURCES})
target_include_directories(mep-fortran-lsp-test PRIVATE src)
target_compile_options(mep-fortran-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fortran-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fortran-lsp-test)

# mep's own Tcl language server and linter: the wire half
# (src/tcl_lsp_server.cpp, also `mep-tcl-lsp --lint FILE...`) over the
# analysis half (src/tcl_lsp.cpp). Same reasoning as mep-nix-lsp above.
set(MEP_TCL_LSP_SOURCES src/tcl_lsp.cpp src/tcl_parse.cpp src/tcl_lsp_vocab.cpp ${MEP_TCL_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-tcl-lsp src/tcl_lsp_server.cpp ${MEP_TCL_LSP_SOURCES})
    target_include_directories(mep-tcl-lsp PRIVATE src)
    target_compile_options(mep-tcl-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-tcl-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-tcl-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-tcl-lsp-test EXCLUDE_FROM_ALL src/tcl_lsp_test.cpp ${MEP_TCL_LSP_SOURCES})
target_include_directories(mep-tcl-lsp-test PRIVATE src)
target_compile_options(mep-tcl-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-tcl-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-tcl-lsp-test)

# mep's own Octave language server and linter: the wire half
# (src/octave_lsp_server.cpp, also `mep-octave-lsp --lint FILE...` and
# `--octave-check FILE...`) over the analysis half (src/octave_lsp.cpp), the
# Octave reader (src/octave_parse.cpp) and the generated vocabulary.
set(MEP_OCTAVE_LSP_SOURCES src/octave_lsp.cpp src/octave_lsp_vocab.cpp ${MEP_OCTAVE_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-octave-lsp src/octave_lsp_server.cpp ${MEP_OCTAVE_LSP_SOURCES})
    target_include_directories(mep-octave-lsp PRIVATE src)
    target_compile_options(mep-octave-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-octave-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-octave-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-octave-lsp-test EXCLUDE_FROM_ALL src/octave_lsp_test.cpp ${MEP_OCTAVE_LSP_SOURCES})
target_include_directories(mep-octave-lsp-test PRIVATE src)
target_compile_options(mep-octave-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-octave-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-octave-lsp-test)

# mep's own Julia language server and linter: the wire half
# (src/julia_lsp_server.cpp, also `mep-julia-lsp --lint FILE...` and
# `--julia-check FILE...`) over the analysis half (src/julia_lsp.cpp) and
# mep's JuliaSyntax port. Same reasoning as mep-nix-lsp below.
# (MEP_JULIA_PARSE_SOURCES is set with MEP_JULIA_FORMAT_SOURCES, which carries it.)
set(MEP_JULIA_LSP_SOURCES src/julia_lsp.cpp src/julia_lsp_features.cpp src/julia_lsp_packages.cpp src/julia_lsp_vocab.cpp
    ${MEP_JULIA_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-julia-lsp src/julia_lsp_server.cpp ${MEP_JULIA_LSP_SOURCES})
    target_include_directories(mep-julia-lsp PRIVATE src)
    target_compile_options(mep-julia-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-julia-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-julia-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-julia-lsp-test EXCLUDE_FROM_ALL src/julia_lsp_test.cpp ${MEP_JULIA_LSP_SOURCES})
target_include_directories(mep-julia-lsp-test PRIVATE src)
target_compile_options(mep-julia-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-julia-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-julia-lsp-test)

# The JuliaSyntax port's unit tests; `--tree FILE` / `--diag FILE` dump the
# green tree / diagnostics for tools/julia_parse_check.py.
add_executable(mep-julia-parse-test EXCLUDE_FROM_ALL src/julia_parse_test.cpp ${MEP_JULIA_PARSE_SOURCES})
target_include_directories(mep-julia-parse-test PRIVATE src)
target_compile_options(mep-julia-parse-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-julia-parse-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-julia-parse-test)

# The rustc_parse port's unit tests; `--check FILE...` / `--dump FILE` for
# tools/rust_parse_check.py (`just rust-parse-check`).
add_executable(mep-rust-parse-test EXCLUDE_FROM_ALL src/rust_parse_test.cpp ${MEP_RUST_PARSE_SOURCES})
target_include_directories(mep-rust-parse-test PRIVATE src)
target_compile_options(mep-rust-parse-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-rust-parse-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-rust-parse-test)

# mep's own GAP language server and linter: the wire half
# (src/gap_lsp_server.cpp, also `mep-gap-lsp --lint FILE...` and
# `--gap-check FILE...`) over the analysis half (src/gap_lsp.cpp) and its
# GAP reader (src/gap_parse.cpp). Same reasoning as mep-nix-lsp below.
set(MEP_GAP_LSP_SOURCES src/gap_lsp.cpp src/gap_lsp_vocab.cpp ${MEP_GAP_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-gap-lsp src/gap_lsp_server.cpp ${MEP_GAP_LSP_SOURCES})
    target_include_directories(mep-gap-lsp PRIVATE src)
    target_compile_options(mep-gap-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-gap-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-gap-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-gap-lsp-test EXCLUDE_FROM_ALL src/gap_lsp_test.cpp ${MEP_GAP_LSP_SOURCES})
target_include_directories(mep-gap-lsp-test PRIVATE src)
target_compile_options(mep-gap-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-gap-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-gap-lsp-test)

# mep's own Go language server and linter: the wire half
# (src/go_lsp_server.cpp, also `mep-go-lsp --lint FILE...`) over the
# analysis half (src/go_lsp.cpp). Same reasoning as mep-nix-lsp above.
set(MEP_GO_LSP_SOURCES src/go_lsp.cpp src/go_lsp_features.cpp src/go_lsp_pkgdoc.cpp src/go_lsp_vocab.cpp src/go_lsp_vocab_data.cpp ${MEP_GO_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-go-lsp src/go_lsp_server.cpp ${MEP_GO_LSP_SOURCES})
    target_include_directories(mep-go-lsp PRIVATE src)
    target_compile_options(mep-go-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-go-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-go-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-go-lsp-test EXCLUDE_FROM_ALL src/go_lsp_test.cpp ${MEP_GO_LSP_SOURCES})
target_include_directories(mep-go-lsp-test PRIVATE src)
target_compile_options(mep-go-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-go-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-go-lsp-test)

# mep's own Rust language server and linter: the wire half
# (src/rust_lsp_server.cpp, also `mep-rust-lsp --lint FILE...`) over the
# analysis half (src/rust_lsp.cpp). Same reasoning as mep-nix-lsp above.
set(MEP_RUST_LSP_SOURCES src/rust_lsp.cpp src/rust_lsp_index.cpp src/rust_lsp_vocab.cpp src/rust_lsp_vocab_data.cpp ${MEP_RUST_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-rust-lsp src/rust_lsp_server.cpp ${MEP_RUST_LSP_SOURCES})
    target_include_directories(mep-rust-lsp PRIVATE src)
    target_compile_options(mep-rust-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-rust-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-rust-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-rust-lsp-test EXCLUDE_FROM_ALL src/rust_lsp_test.cpp ${MEP_RUST_LSP_SOURCES})
target_include_directories(mep-rust-lsp-test PRIVATE src)
target_compile_options(mep-rust-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-rust-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-rust-lsp-test)

# The generated std vocabulary (tools/gen_rust_vocab.py) on its own: no
# parser, no server.
add_executable(mep-rust-vocab-test EXCLUDE_FROM_ALL src/rust_lsp_vocab_test.cpp src/rust_lsp_vocab.cpp src/rust_lsp_vocab_data.cpp)
target_include_directories(mep-rust-vocab-test PRIVATE src)
target_compile_options(mep-rust-vocab-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-rust-vocab-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-rust-vocab-test)

# mep's own Zig language server and linter: the wire half
# (src/zig_lsp_server.cpp, also `mep-zig-lsp --lint FILE...`) over the
# analysis half (src/zig_lsp.cpp), the AstGen checks (src/zig_check.cpp) and
# the generated vocabulary (src/zig_lsp_vocab_data.cpp, `just zig-lsp-vocab`).
# Same reasoning as mep-nix-lsp above.
set(MEP_ZIG_LSP_SOURCES src/zig_lsp.cpp src/zig_check.cpp src/zig_lsp_vocab_data.cpp ${MEP_ZIG_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-zig-lsp src/zig_lsp_server.cpp ${MEP_ZIG_LSP_SOURCES})
    target_include_directories(mep-zig-lsp PRIVATE src)
    target_compile_options(mep-zig-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-zig-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-zig-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-zig-lsp-test EXCLUDE_FROM_ALL src/zig_lsp_test.cpp ${MEP_ZIG_LSP_SOURCES})
target_include_directories(mep-zig-lsp-test PRIVATE src)
target_compile_options(mep-zig-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-zig-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-zig-lsp-test)

# mep's own Kotlin language server and linter: the wire half
# (src/kotlin_lsp_server.cpp, also `mep-kotlin-lsp --lint FILE...`) over the
# analysis half (src/kotlin_lsp.cpp). Same reasoning as mep-nix-lsp above.
set(MEP_KOTLIN_LSP_SOURCES src/kotlin_lsp.cpp ${MEP_KOTLIN_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-kotlin-lsp src/kotlin_lsp_server.cpp ${MEP_KOTLIN_LSP_SOURCES})
    target_include_directories(mep-kotlin-lsp PRIVATE src)
    target_compile_options(mep-kotlin-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-kotlin-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-kotlin-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-kotlin-lsp-test EXCLUDE_FROM_ALL src/kotlin_lsp_test.cpp ${MEP_KOTLIN_LSP_SOURCES})
target_include_directories(mep-kotlin-lsp-test PRIVATE src)
target_compile_options(mep-kotlin-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-kotlin-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-kotlin-lsp-test)

# mep's own Java language server and linter: the wire half
# (src/java_lsp_server.cpp, also `mep-java-lsp --lint FILE...`) over the
# analysis half (src/java_lsp.cpp). Same reasoning as mep-nix-lsp above.
set(MEP_JAVA_LSP_SOURCES src/java_lsp.cpp src/java_lsp_javadoc.cpp ${MEP_JAVA_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-java-lsp src/java_lsp_server.cpp ${MEP_JAVA_LSP_SOURCES})
    target_include_directories(mep-java-lsp PRIVATE src)
    target_compile_options(mep-java-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-java-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-java-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-java-lsp-test EXCLUDE_FROM_ALL src/java_lsp_test.cpp ${MEP_JAVA_LSP_SOURCES})
target_include_directories(mep-java-lsp-test PRIVATE src)
target_compile_options(mep-java-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-java-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-java-lsp-test)

# mep's own Nim language server and linter: the wire half
# (src/nim_lsp_server.cpp, also `mep-nim-lsp --lint FILE...`) over the
# analysis half (src/nim_lsp.cpp). Same reasoning as mep-nix-lsp above.
set(MEP_NIM_LSP_SOURCES src/nim_lsp.cpp ${MEP_NIM_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-nim-lsp src/nim_lsp_server.cpp ${MEP_NIM_LSP_SOURCES})
    target_include_directories(mep-nim-lsp PRIVATE src)
    target_compile_options(mep-nim-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-nim-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-nim-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-nim-lsp-test EXCLUDE_FROM_ALL src/nim_lsp_test.cpp ${MEP_NIM_LSP_SOURCES})
target_include_directories(mep-nim-lsp-test PRIVATE src)
target_compile_options(mep-nim-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-nim-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-nim-lsp-test)

# mep's own COBOL language server and linter: the wire half
# (src/cobol_lsp_server.cpp, also `mep-cobol-lsp --lint FILE...` and
# `--hover FILE LINE COL`) over the analysis half (src/cobol_lsp.cpp) and
# the line structure it shares with the formatter (src/cobol_syntax.cpp);
# textDocument/formatting is src/cobol_format.cpp. It reads the copybooks a program COPYs -- with
# rosetta's `*>>` doc comments, hover on a `CALL "dm_x"` literal -- and
# never runs cobc. Same reasoning as mep-nix-lsp above.
set(MEP_COBOL_LSP_SOURCES src/cobol_lsp.cpp src/cobol_syntax.cpp src/cobol_format.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-cobol-lsp src/cobol_lsp_server.cpp ${MEP_COBOL_LSP_SOURCES})
    target_include_directories(mep-cobol-lsp PRIVATE src)
    target_compile_options(mep-cobol-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-cobol-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-cobol-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-cobol-lsp-test EXCLUDE_FROM_ALL src/cobol_lsp_test.cpp ${MEP_COBOL_LSP_SOURCES})
target_include_directories(mep-cobol-lsp-test PRIVATE src)
target_compile_options(mep-cobol-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cobol-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cobol-lsp-test)

add_executable(mep-cobol-format-test EXCLUDE_FROM_ALL src/cobol_format_test.cpp ${MEP_COBOL_FORMAT_SOURCES})
target_include_directories(mep-cobol-format-test PRIVATE src)
target_compile_options(mep-cobol-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cobol-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cobol-format-test)

# mep's own Ruby language server and linter: the wire half
# (src/ruby_lsp_server.cpp, also `mep-ruby-lsp --lint FILE...` and
# `--doc NAME`) over the analysis half (src/ruby_lsp.cpp: features;
# ruby_lsp_index.cpp: definitions, the load path and require resolution;
# ruby_lsp_yard.cpp: YARD doc comments; ruby_lsp_vocab.cpp: Ruby core).
# Ruby is read with the vendored tree-sitter grammar (ts_ruby), the
# formatter's parser too. No mep_core, like mep-nix-lsp above.
set(MEP_RUBY_LSP_SOURCES src/ruby_lsp.cpp src/ruby_lsp_index.cpp src/ruby_lsp_yard.cpp src/ruby_lsp_vocab.cpp
    ${MEP_RUBY_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-ruby-lsp src/ruby_lsp_server.cpp ${MEP_RUBY_LSP_SOURCES})
    target_include_directories(mep-ruby-lsp PRIVATE src)
    target_link_libraries(mep-ruby-lsp PRIVATE tree_sitter ts_ruby)
    target_compile_options(mep-ruby-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-ruby-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-ruby-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-ruby-lsp-test EXCLUDE_FROM_ALL src/ruby_lsp_test.cpp ${MEP_RUBY_LSP_SOURCES})
target_include_directories(mep-ruby-lsp-test PRIVATE src)
target_link_libraries(mep-ruby-lsp-test PRIVATE tree_sitter ts_ruby)
target_compile_definitions(mep-ruby-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-ruby-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ruby-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ruby-lsp-test)

# mep's own Visual Basic (VB.NET) language server: the wire half
# (src/vb_lsp_server.cpp, also `mep-vb-lsp --lint FILE...`, `--doc NAME`,
# `--outline FILE` and `--run-project FILE`) over the analysis half
# (src/vb_lsp.cpp: the tree-sitter-vb tree, XML doc comments, the
# workspace/MEP_VB_PATH index) and the formatter (src/vb_format.cpp).
set(MEP_VB_LSP_SOURCES src/vb_lsp.cpp ${MEP_VB_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-vb-lsp src/vb_lsp_server.cpp ${MEP_VB_LSP_SOURCES})
    target_include_directories(mep-vb-lsp PRIVATE src)
    target_link_libraries(mep-vb-lsp PRIVATE tree_sitter ts_vb)
    target_compile_options(mep-vb-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-vb-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-vb-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-vb-lsp-test EXCLUDE_FROM_ALL src/vb_lsp_test.cpp ${MEP_VB_LSP_SOURCES})
target_include_directories(mep-vb-lsp-test PRIVATE src)
target_link_libraries(mep-vb-lsp-test PRIVATE tree_sitter ts_vb)
target_compile_definitions(mep-vb-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-vb-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-vb-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-vb-lsp-test)

# mep's own PHP language server: the wire half (src/php_lsp_server.cpp, also
# `mep-php-lsp --lint FILE...`, `--doc NAME [FILE]`, `--outline FILE` and
# `--format FILE...`) over the analysis half (src/php_lsp.cpp: a token walk
# over php_format.h's lexer for declarations and PHPDoc, the tree-sitter-php
# tree for syntax errors, the workspace/MEP_PHP_PATH index) and the
# formatter (src/php_format.cpp).
set(MEP_PHP_LSP_SOURCES src/php_lsp.cpp src/php_format.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-php-lsp src/php_lsp_server.cpp ${MEP_PHP_LSP_SOURCES})
    target_include_directories(mep-php-lsp PRIVATE src)
    target_link_libraries(mep-php-lsp PRIVATE tree_sitter ts_php)
    target_compile_options(mep-php-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-php-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-php-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-php-lsp-test EXCLUDE_FROM_ALL src/php_lsp_test.cpp ${MEP_PHP_LSP_SOURCES})
target_include_directories(mep-php-lsp-test PRIVATE src)
target_link_libraries(mep-php-lsp-test PRIVATE tree_sitter ts_php)
target_compile_definitions(mep-php-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-php-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-php-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-php-lsp-test)

# mep's own Perl language server: the wire half (src/perl_lsp_server.cpp, also
# `mep-perl-lsp --lint FILE...`, `--doc NAME [FILE]`, `--outline FILE` and
# `--format FILE...`) over the analysis half (src/perl_lsp.cpp: the
# tree-sitter-perl tree for declarations, POD and syntax errors, the
# workspace/MEP_PERL_PATH index) and the formatter (src/perl_format.cpp).
set(MEP_PERL_LSP_SOURCES src/perl_lsp.cpp ${MEP_PERL_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-perl-lsp src/perl_lsp_server.cpp ${MEP_PERL_LSP_SOURCES})
    target_include_directories(mep-perl-lsp PRIVATE src)
    target_link_libraries(mep-perl-lsp PRIVATE tree_sitter ts_perl)
    target_compile_options(mep-perl-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-perl-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-perl-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-perl-lsp-test EXCLUDE_FROM_ALL src/perl_lsp_test.cpp ${MEP_PERL_LSP_SOURCES})
target_include_directories(mep-perl-lsp-test PRIVATE src)
target_link_libraries(mep-perl-lsp-test PRIVATE tree_sitter ts_perl)
target_compile_definitions(mep-perl-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-perl-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-perl-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-perl-lsp-test)

# mep's own Swift language server: the wire half (src/swift_lsp_server.cpp, also
# `mep-swift-lsp --lint FILE...`, `--doc NAME [FILE]`, `--outline FILE` and
# `--format FILE...`) over the analysis half (src/swift_lsp.cpp: a token walk
# over swift_format.h's lexer for declarations, DocC comments and locals, the
# tree-sitter-swift tree for syntax errors, the workspace/MEP_SWIFT_PATH
# index) and the formatter (src/swift_format.cpp).
set(MEP_SWIFT_LSP_SOURCES src/swift_lsp.cpp ${MEP_SWIFT_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-swift-lsp src/swift_lsp_server.cpp ${MEP_SWIFT_LSP_SOURCES})
    target_include_directories(mep-swift-lsp PRIVATE src)
    target_link_libraries(mep-swift-lsp PRIVATE tree_sitter ts_swift)
    target_compile_options(mep-swift-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-swift-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-swift-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-swift-lsp-test EXCLUDE_FROM_ALL src/swift_lsp_test.cpp ${MEP_SWIFT_LSP_SOURCES})
target_include_directories(mep-swift-lsp-test PRIVATE src)
target_link_libraries(mep-swift-lsp-test PRIVATE tree_sitter ts_swift)
target_compile_definitions(mep-swift-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-swift-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-swift-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-swift-lsp-test)

# mep's own Pascal language server (Free Pascal, Delphi): the wire half
# (src/pascal_lsp_server.cpp, also `mep-pascal-lsp --lint FILE...`, `--doc NAME
# [FILE]`, `--outline FILE`, `--format FILE...` and `--run FILE`) over the
# analysis half (src/pascal_lsp.cpp: a token walk over pascal_format.h's lexer
# for declarations, XML doc comments and locals, the tree-sitter-pascal tree for
# syntax errors and folds, the workspace/MEP_PASCAL_PATH index) and the
# formatter (src/pascal_format.cpp).
set(MEP_PASCAL_LSP_SOURCES src/pascal_lsp.cpp ${MEP_PASCAL_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-pascal-lsp src/pascal_lsp_server.cpp ${MEP_PASCAL_LSP_SOURCES})
    target_include_directories(mep-pascal-lsp PRIVATE src)
    target_link_libraries(mep-pascal-lsp PRIVATE tree_sitter ts_pascal)
    target_compile_options(mep-pascal-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-pascal-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-pascal-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-pascal-lsp-test EXCLUDE_FROM_ALL src/pascal_lsp_test.cpp ${MEP_PASCAL_LSP_SOURCES})
target_include_directories(mep-pascal-lsp-test PRIVATE src)
target_link_libraries(mep-pascal-lsp-test PRIVATE tree_sitter ts_pascal)
target_compile_definitions(mep-pascal-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-pascal-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pascal-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pascal-lsp-test)

# mep's own Haskell language server: the wire half (src/haskell_lsp_server.cpp,
# also `mep-haskell-lsp --lint FILE...`, `--doc NAME`, `--outline FILE`) and the
# analysis half (src/haskell_lsp.cpp: a layout-aware token walk for declarations,
# imports, Haddock comments and locals, the tree-sitter-haskell tree for syntax
# errors and folds, the workspace/MEP_HASKELL_PATH index; src/haskell_lsp_stdlib.cpp:
# the Prelude/base/containers names, generated by tools/gen_haskell_vocab.py).
set(MEP_HASKELL_LSP_SOURCES src/haskell_lsp.cpp src/haskell_lsp_stdlib.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-haskell-lsp src/haskell_lsp_server.cpp ${MEP_HASKELL_LSP_SOURCES})
    target_include_directories(mep-haskell-lsp PRIVATE src)
    target_link_libraries(mep-haskell-lsp PRIVATE tree_sitter ts_haskell)
    target_compile_options(mep-haskell-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-haskell-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-haskell-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-haskell-lsp-test EXCLUDE_FROM_ALL src/haskell_lsp_test.cpp ${MEP_HASKELL_LSP_SOURCES})
target_include_directories(mep-haskell-lsp-test PRIVATE src)
target_link_libraries(mep-haskell-lsp-test PRIVATE tree_sitter ts_haskell)
target_compile_definitions(mep-haskell-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-haskell-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-haskell-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-haskell-lsp-test)

# mep's own Dart language server: the wire half (src/dart_lsp_server.cpp, also
# `mep-dart-lsp --lint FILE...`, `--doc NAME`, `--outline FILE`, `--format FILE`)
# and the analysis half (src/dart_lsp.cpp: a token walk for declarations,
# dartdoc comments, imports and locals, the tree-sitter-dart tree for syntax
# errors, the workspace/MEP_DART_PATH index, package: imports through
# package_config.json, `dart analyze` and `dart format` when dart is on PATH).
set(MEP_DART_LSP_SOURCES src/dart_lsp.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-dart-lsp src/dart_lsp_server.cpp ${MEP_DART_LSP_SOURCES})
    target_include_directories(mep-dart-lsp PRIVATE src)
    target_link_libraries(mep-dart-lsp PRIVATE tree_sitter ts_dart)
    target_compile_options(mep-dart-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-dart-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-dart-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-dart-lsp-test EXCLUDE_FROM_ALL src/dart_lsp_test.cpp ${MEP_DART_LSP_SOURCES})
target_include_directories(mep-dart-lsp-test PRIVATE src)
target_link_libraries(mep-dart-lsp-test PRIVATE tree_sitter ts_dart)
target_compile_definitions(mep-dart-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-dart-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-dart-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-dart-lsp-test)

# mep's own Ada language server: the wire half (src/ada_lsp_server.cpp, also
# `mep-ada-lsp --lint FILE...`, `--doc NAME`, `--outline FILE`) and the analysis
# half (src/ada_lsp.cpp: a token walk for declarations, GNATdoc comments and
# locals, case-insensitive lookups, the tree-sitter-ada tree for syntax errors
# and folds, the workspace/MEP_ADA_PATH index, `gcc -c -gnats` when GNAT is
# found). No formatter.
set(MEP_ADA_LSP_SOURCES src/ada_lsp.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-ada-lsp src/ada_lsp_server.cpp ${MEP_ADA_LSP_SOURCES})
    target_include_directories(mep-ada-lsp PRIVATE src)
    target_link_libraries(mep-ada-lsp PRIVATE tree_sitter ts_ada)
    target_compile_options(mep-ada-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-ada-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-ada-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-ada-lsp-test EXCLUDE_FROM_ALL src/ada_lsp_test.cpp ${MEP_ADA_LSP_SOURCES})
target_include_directories(mep-ada-lsp-test PRIVATE src)
target_link_libraries(mep-ada-lsp-test PRIVATE tree_sitter ts_ada)
target_compile_definitions(mep-ada-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-ada-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ada-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ada-lsp-test)

# mep's own Objective-C language server: the wire half
# (src/objc_lsp_server.cpp, also `mep-objc-lsp --lint FILE...`, `--doc NAME`,
# `--outline FILE`, `--format FILE`, `--run FILE`) and the analysis half
# (src/objc_lsp.cpp: a token walk for declarations, doc comments, #imports
# and locals, receiver typing for message sends, a built-in Foundation
# vocabulary, the tree-sitter-objc tree for syntax errors, the
# workspace/MEP_OBJC_PATH index, `clang -fsyntax-only` with MEP_OBJC_LINT=1,
# clang-format when it is on PATH). src/m_dialect.h tells its .m and .h
# files from Octave's and C's.
set(MEP_OBJC_LSP_SOURCES src/objc_lsp.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-objc-lsp src/objc_lsp_server.cpp ${MEP_OBJC_LSP_SOURCES})
    target_include_directories(mep-objc-lsp PRIVATE src)
    target_link_libraries(mep-objc-lsp PRIVATE tree_sitter ts_objc)
    target_compile_options(mep-objc-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-objc-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-objc-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-objc-lsp-test EXCLUDE_FROM_ALL src/objc_lsp_test.cpp ${MEP_OBJC_LSP_SOURCES})
target_include_directories(mep-objc-lsp-test PRIVATE src)
target_link_libraries(mep-objc-lsp-test PRIVATE tree_sitter ts_objc)
target_compile_definitions(mep-objc-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-objc-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-objc-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-objc-lsp-test)

# mep's own Prolog language server: the wire half (src/prolog_lsp_server.cpp,
# also `mep-prolog-lsp --lint FILE...`, `--doc NAME`, `--outline FILE`) and the
# analysis half (src/prolog_lsp.cpp: the tree-sitter-prolog tree for clauses,
# directives, imports, PlDoc comments, variables and syntax errors, the
# workspace/MEP_PROLOG_PATH index, SWI-Prolog's reader as the syntax check when
# swipl is on PATH; src/prolog_lsp_builtins.cpp: SWI-Prolog's built-in and
# library predicates, generated by tools/gen_prolog_vocab.py). src/pl_dialect.h
# tells its .pl files from Perl's.
set(MEP_PROLOG_LSP_SOURCES src/prolog_lsp.cpp src/prolog_lsp_builtins.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-prolog-lsp src/prolog_lsp_server.cpp ${MEP_PROLOG_LSP_SOURCES})
    target_include_directories(mep-prolog-lsp PRIVATE src)
    target_link_libraries(mep-prolog-lsp PRIVATE tree_sitter ts_prolog)
    target_compile_options(mep-prolog-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-prolog-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-prolog-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-prolog-lsp-test EXCLUDE_FROM_ALL src/prolog_lsp_test.cpp ${MEP_PROLOG_LSP_SOURCES})
target_include_directories(mep-prolog-lsp-test PRIVATE src)
target_link_libraries(mep-prolog-lsp-test PRIVATE tree_sitter ts_prolog)
target_compile_definitions(mep-prolog-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-prolog-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-prolog-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-prolog-lsp-test)

# mep's own APL language server and linter (GNU APL and Dyalog): the wire
# half (src/apl_lsp_server.cpp, also `mep-apl-lsp --lint FILE...` and
# `--doc NAME`, the APL UI mode's Help tab) over the analysis half
# (src/apl_lsp.cpp), the glyph/⎕name vocabulary (src/apl_lsp_vocab.cpp) and
# the workspace/MEP_APL_PATH index (src/apl_lsp_index.cpp); formatting is
# src/apl_format.cpp (help/apl-lsp.org).
set(MEP_APL_LSP_SOURCES src/apl_lsp.cpp src/apl_lsp_vocab.cpp src/apl_lsp_index.cpp ${MEP_APL_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-apl-lsp src/apl_lsp_server.cpp ${MEP_APL_LSP_SOURCES})
    target_include_directories(mep-apl-lsp PRIVATE src)
    target_compile_options(mep-apl-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-apl-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-apl-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-apl-lsp-test EXCLUDE_FROM_ALL src/apl_lsp_test.cpp ${MEP_APL_LSP_SOURCES})
target_include_directories(mep-apl-lsp-test PRIVATE src)
target_compile_options(mep-apl-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-apl-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-apl-lsp-test)

# mep's own OCaml language server and linter: the wire half
# (src/ocaml_lsp_server.cpp, also `mep-ocaml-lsp --lint FILE...` and
# `--doc NAME`) over the analysis half (src/ocaml_lsp.cpp: features;
# ocaml_lsp_index.cpp: modules, the load path, resolution; ocaml_lsp_odoc.cpp:
# odoc comments; ocaml_lsp_vocab.cpp: keywords and the stdlib fallback).
# OCaml is read with the vendored tree-sitter grammars (ts_ocaml for .ml,
# ts_ocaml_interface for .mli). help/ocaml-lsp.org.
set(MEP_OCAML_LSP_SOURCES src/ocaml_lsp.cpp src/ocaml_lsp_index.cpp src/ocaml_lsp_odoc.cpp src/ocaml_lsp_vocab.cpp
    ${MEP_OCAML_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-ocaml-lsp src/ocaml_lsp_server.cpp ${MEP_OCAML_LSP_SOURCES})
    target_include_directories(mep-ocaml-lsp PRIVATE src)
    target_link_libraries(mep-ocaml-lsp PRIVATE tree_sitter ts_ocaml ts_ocaml_interface)
    target_compile_options(mep-ocaml-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-ocaml-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-ocaml-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-ocaml-lsp-test EXCLUDE_FROM_ALL src/ocaml_lsp_test.cpp ${MEP_OCAML_LSP_SOURCES})
target_include_directories(mep-ocaml-lsp-test PRIVATE src)
target_link_libraries(mep-ocaml-lsp-test PRIVATE tree_sitter ts_ocaml ts_ocaml_interface)
target_compile_definitions(mep-ocaml-lsp-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-ocaml-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ocaml-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ocaml-lsp-test)

# mep's own Nix language server and linter: the wire half
# (src/nix_lsp_server.cpp, also `mep-nix-lsp --lint FILE...` and
# `--nix-check FILE...`) over the analysis half (src/nix_lsp.cpp) and a
# parser built from Nix's own lexer rules and LALR tables
# (src/nix_parse.cpp, src/nix_parse_tables.h from tools/nix_lalr.py) whose
# errors are `nix-instantiate --parse`'s (tools/nix_parse_check.py).
# Formatting reuses the nixfmt port. Same reasoning as mep-sql-lsp above.
set(MEP_NIX_LSP_SOURCES src/nix_parse.cpp src/nix_lsp.cpp src/nix_lsp_builtins.cpp ${MEP_NIX_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-nix-lsp src/nix_lsp_server.cpp ${MEP_NIX_LSP_SOURCES})
    target_include_directories(mep-nix-lsp PRIVATE src)
    target_compile_options(mep-nix-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-nix-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-nix-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

add_executable(mep-nix-lsp-test EXCLUDE_FROM_ALL src/nix_lsp_test.cpp ${MEP_NIX_LSP_SOURCES})
target_include_directories(mep-nix-lsp-test PRIVATE src)
target_compile_options(mep-nix-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-nix-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-nix-lsp-test)

# mep's own SQL formatter (sql_format.cpp). `--format FILE...` prints each
# file formatted, for checking it against a corpus.
add_executable(mep-sql-format-test EXCLUDE_FROM_ALL src/sql_format_test.cpp src/sql_format.cpp src/sql_parse.cpp
               src/sql_lex.cpp)
target_include_directories(mep-sql-format-test PRIVATE src)
target_compile_options(mep-sql-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-sql-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-sql-format-test)

# Pure DOM/CSS test: intentionally links only html_doc.cpp, so selector and
# cascade behavior can be verified without opening a window.
add_executable(mep-html-doc-test EXCLUDE_FROM_ALL src/html_doc_test.cpp src/html_doc.cpp src/js_engine.cpp src/regex.cpp src/svg_doc.cpp src/wav_doc.cpp)
target_include_directories(mep-html-doc-test PRIVATE src)
target_compile_options(mep-html-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-html-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-html-doc-test)

# An SVG drawn into pixels (svg_raster.cpp) -- the inline-image path for
# .svg files -- checked pixel by pixel, without a window.
add_executable(mep-svg-raster-test EXCLUDE_FROM_ALL src/svg_raster_test.cpp src/svg_raster.cpp src/svg_doc.cpp
               src/html_doc.cpp src/js_engine.cpp src/regex.cpp src/wav_doc.cpp src/gfx/rasterizer.cpp src/gfx/truetype.cpp)
target_include_directories(mep-svg-raster-test PRIVATE src)
target_compile_options(mep-svg-raster-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-svg-raster-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-svg-raster-test)

# Org outline helpers (org_doc.cpp is dependency-free): the Todo-panel
# <-> TODO.org sync (OrgTodoListItems/OrgTodoListApply), same windowless
# model as mep-html-doc-test above.
# Networking for the browser pane (url_util.h, http_client, http_server) plus
# the examples/web capability ladder run headlessly through html_doc/js_engine.
# The unit checks gate; the ladder is a report (pass --strict to gate on it).
add_executable(mep-web-ladder-test EXCLUDE_FROM_ALL src/web_ladder_test.cpp src/http_client.cpp src/http_server.cpp
               src/html_doc.cpp src/js_engine.cpp src/regex.cpp src/svg_doc.cpp src/wav_doc.cpp)
target_include_directories(mep-web-ladder-test PRIVATE src)
target_compile_definitions(mep-web-ladder-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-web-ladder-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-web-ladder-test PRIVATE ${MEP_SANITIZE_FLAGS})
find_package(Threads REQUIRED)
target_link_libraries(mep-web-ladder-test PRIVATE Threads::Threads)
add_dependencies(tests mep-web-ladder-test)

# mep's LaTeX-math parser (src/math_tex.cpp) -- the pure half of the math
# engine behind org/HTML `$..$` spans, split out of main.cpp precisely so it
# could be tested: the layout half needs font metrics, this half does not.
add_executable(mep-math-tex-test EXCLUDE_FROM_ALL src/math_tex_test.cpp src/math_tex.cpp)
target_include_directories(mep-math-tex-test PRIVATE src)
target_compile_options(mep-math-tex-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-math-tex-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-math-tex-test)

add_executable(mep-org-doc-test EXCLUDE_FROM_ALL src/org_doc_test.cpp src/org_doc.cpp)
target_include_directories(mep-org-doc-test PRIVATE src)
target_compile_options(mep-org-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-org-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-org-doc-test)

# mepml (src/mepml_doc.cpp): parser, editor highlight spans, HTML export and
# code-result splicing, all pure. Same CHECK()-based shape as
# mep-org-doc-test; also parses the repo's own test.mepml reference file.
# gui_embed.h's abstraction (EmbeddedApp) through a fake windowing backend:
# real child processes, no display needed.
if(NOT EMSCRIPTEN AND NOT WIN32)
    add_executable(mep-gui-embed-test EXCLUDE_FROM_ALL src/gui_embed_test.cpp src/gui_embed.cpp src/job.cpp)
    target_include_directories(mep-gui-embed-test PRIVATE src)
    target_compile_options(mep-gui-embed-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-gui-embed-test PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-gui-embed-test PRIVATE Threads::Threads util)
    add_dependencies(tests mep-gui-embed-test)
endif()

# mepml style sheets (src/mepml_style.cpp): the .mepss parser, selector
# matching and the cascade, against docs/mepml-spec/style.md.
add_executable(mep-mepml-style-test EXCLUDE_FROM_ALL src/mepml_style_test.cpp src/mepml_style.cpp src/mepml_doc.cpp)
target_include_directories(mep-mepml-style-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep-mepml-style-test PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml"
    MEPML_SPEC_DIR="${CMAKE_SOURCE_DIR}/docs/mepml-spec")
target_compile_options(mep-mepml-style-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-style-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-style-test)

add_executable(mep-mepml-doc-test EXCLUDE_FROM_ALL src/mepml_doc_test.cpp src/mepml_doc.cpp src/mepml_style.cpp)
target_include_directories(mep-mepml-doc-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep-mepml-doc-test PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml")
target_compile_options(mep-mepml-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-doc-test)

# mep's mepml formatter (src/mepml_format.cpp, gf in a .mepml buffer): unit
# cases, then every .mepml file in the repository at several widths --
# self-checked, idempotent, and the same document after as before.
add_executable(mep-mepml-format-test EXCLUDE_FROM_ALL src/mepml_format_test.cpp src/mepml_format.cpp src/mepml_doc.cpp
    src/mepml_style.cpp)
target_include_directories(mep-mepml-format-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep-mepml-format-test PRIVATE MEPML_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-mepml-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-format-test)

# mepml's tree-sitter grammar against mep's own parser: same blocks, same
# inline constructs on test.mepml, and a mutation run over the external
# scanner (see the file's own comment).
# org_doc.cpp and the org grammar agree on the repository's .org files.
add_executable(mep-org-ts-test EXCLUDE_FROM_ALL src/org_ts_test.cpp src/org_doc.cpp)
target_include_directories(mep-org-ts-test PRIVATE src)
target_link_libraries(mep-org-ts-test PRIVATE tree_sitter ts_org)
target_compile_definitions(mep-org-ts-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-org-ts-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-org-ts-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-org-ts-test)

add_executable(mep-mepml-ts-test EXCLUDE_FROM_ALL src/mepml_ts_test.cpp src/mepml_doc.cpp src/mepml_style.cpp)
target_include_directories(mep-mepml-ts-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(mep-mepml-ts-test PRIVATE tree_sitter ts_mepml)
target_compile_definitions(mep-mepml-ts-test PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml")
target_compile_options(mep-mepml-ts-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-ts-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mepml-ts-test)

# Every grammar's test/corpus (defined with mep-ts-generate above).
add_dependencies(tests mep-ts-corpus-test)

# The presentation editor's model and its .pptx/.odp readers and writers
# (src/pres_doc.h) -- no window.
add_executable(mep-pres-test EXCLUDE_FROM_ALL src/pres_doc_test.cpp src/pres_doc.cpp src/pres_pptx.cpp src/pres_odp.cpp
    src/office_math.cpp src/math_markup.cpp src/math_tex.cpp src/zip_archive.cpp src/deflate.cpp src/xml_doc.cpp)
target_include_directories(mep-pres-test PRIVATE src)
target_compile_options(mep-pres-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pres-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pres-test)

# mepml's converters (src/mepml_export.cpp / mepml_import.cpp) and the
# pieces of mep they build on: the HTML DOM parser, the office document
# loaders, the HTML->LaTeX/ODT exporters and the zip writer -- none of
# which needs a window.
set(MEPML_CONVERT_SOURCES
    src/mepml_doc.cpp src/mepml_style.cpp src/mepml_export.cpp src/mepml_slides.cpp src/mepml_import.cpp
    src/html_doc.cpp src/js_engine.cpp src/regex.cpp src/svg_doc.cpp src/wav_doc.cpp
    src/office_doc.cpp src/office_odt.cpp src/doc_export.cpp src/zip_archive.cpp src/deflate.cpp src/xml_doc.cpp src/image_doc.cpp src/image_codec.cpp
    src/png_codec.cpp src/jpeg_codec.cpp src/gif_codec.cpp src/bmp_codec.cpp src/math_tex.cpp src/math_speech.cpp src/math_markup.cpp src/office_math.cpp)
# Accessibility (src/a11y_doc.h): any document as a screen reader meets it
# -- mepml from its parse, HTML from its DOM, a PDF from its structure tree
# and the marked content of its pages (so the PDF text stack comes along).
set(MEP_A11Y_SOURCES
    src/a11y_doc.cpp src/a11y_pdf.cpp src/a11y_html.cpp src/a11y_file.cpp src/mepml_a11y.cpp src/pdf_struct.cpp
    # a11y_pdf.cpp shares pdf_text.h's ligature/broken-word helpers.
    src/pdf_text.cpp
    src/pdf_content.cpp src/pdf_document.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp
    src/pdf_font.cpp src/pdf_encodings.cpp src/gfx/cff.cpp src/gfx/type1.cpp src/gfx/truetype.cpp src/gfx/rasterizer.cpp)
# `mep-mepml convert IN OUT`: every mepml conversion from the command line
# (built by default and installed beside mep, like mep-org-lsp);
# `mep-mepml a11y FILE` reads a document the way a screen reader would.
add_executable(mep-mepml src/mepml_tool.cpp src/tex/tex_backend.cpp ${MEPML_CONVERT_SOURCES} ${MEP_A11Y_SOURCES})
target_include_directories(mep-mepml PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_options(mep-mepml PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml PRIVATE ${MEP_SANITIZE_FLAGS})
target_sources(mep-mepml PUBLIC FILE_SET CXX_MODULES FILES src/path_util.cppm)
install(TARGETS mep-mepml RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
add_executable(mep-mepml-convert-test EXCLUDE_FROM_ALL src/mepml_convert_test.cpp ${MEPML_CONVERT_SOURCES})
target_include_directories(mep-mepml-convert-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_definitions(mep-mepml-convert-test PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml")
target_compile_options(mep-mepml-convert-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-convert-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_sources(mep-mepml-convert-test PUBLIC FILE_SET CXX_MODULES FILES src/path_util.cppm)
add_dependencies(tests mep-mepml-convert-test)
# Accessibility: the model's reading / outline / checks, mepml and HTML into
# it, the PDF structure-tree reader over synthetic tagged PDFs, and -- when
# tectonic is on PATH -- a mepml document through its tagged PDF export and
# back (src/a11y_test.cpp).
add_executable(mep-a11y-test EXCLUDE_FROM_ALL src/a11y_test.cpp ${MEPML_CONVERT_SOURCES} ${MEP_A11Y_SOURCES})
target_include_directories(mep-a11y-test PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_compile_options(mep-a11y-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-a11y-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_sources(mep-a11y-test PUBLIC FILE_SET CXX_MODULES FILES src/path_util.cppm)
add_dependencies(tests mep-a11y-test)
# `just bench-mepml`: timed runs of every headless mepml path -- parser,
# highlight spans, exporters, importers, language-server analyses and the
# tree-sitter grammar -- over generated corpora (plans/MEPML_PERFORMANCE_PLAN.md).
# Results go to bench_results/history.jsonl like the other bench binaries.
add_executable(mep-mepml-bench EXCLUDE_FROM_ALL src/mepml_bench.cpp ${MEPML_CONVERT_SOURCES}
    src/mepml_lsp.cpp src/org_lsp.cpp src/org_doc.cpp)
target_include_directories(mep-mepml-bench PRIVATE src "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(mep-mepml-bench PRIVATE tree_sitter ts_mepml)
target_compile_definitions(mep-mepml-bench PRIVATE MEPML_REFERENCE_FILE="${CMAKE_SOURCE_DIR}/test.mepml")
target_compile_options(mep-mepml-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mepml-bench PRIVATE ${MEP_SANITIZE_FLAGS})
target_sources(mep-mepml-bench PUBLIC FILE_SET CXX_MODULES FILES src/path_util.cppm)
add_dependencies(tests mep-mepml-bench)

# :terminal's VT emulator (vterm.cpp is dependency-free): Unicode width
# classification (VTermCharWidth), zero-width drops, and wide (CJK/emoji)
# lead+continuation pair integrity across overwrite/wrap/erase/shift/
# resize. Same CHECK()-based shape as mep-org-doc-test.
add_executable(mep-vterm-test EXCLUDE_FROM_ALL src/vterm_test.cpp src/vterm.cpp)
target_include_directories(mep-vterm-test PRIVATE src)
target_compile_options(mep-vterm-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-vterm-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-vterm-test)

# The terminal run timer's state machine (term_run_timer.h, header-only):
# sent -> running -> finished from samples of the PTY's foreground, and the
# elapsed-time formatting.
add_executable(mep-term-run-timer-test EXCLUDE_FROM_ALL src/term_run_timer_test.cpp)
target_include_directories(mep-term-run-timer-test PRIVATE src)
target_compile_options(mep-term-run-timer-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-term-run-timer-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-term-run-timer-test)

# mep's own R formatter (r_format.cpp): lexer, parser and width-driven
# printer for the `gf` binding on R buffers, with no external `air`/
# `styler`/R installation involved. Dependency-free std::string code, so
# this links only r_format.cpp itself -- same windowless shape as
# mep-spell-test below.
add_executable(mep-r-format-test EXCLUDE_FROM_ALL src/r_format_test.cpp src/r_format.cpp)
target_include_directories(mep-r-format-test PRIVATE src)
target_compile_options(mep-r-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-r-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-r-format-test)

# mep's own Maxima formatter (maxima_format.cpp), over the same reader the
# Maxima language server uses (maxima_ast.cpp) -- so this test links both,
# unlike the R one next to it, which carries its own lexer.
add_executable(mep-maxima-format-test EXCLUDE_FROM_ALL src/maxima_format_test.cpp src/maxima_format.cpp
               src/maxima_ast.cpp)
target_include_directories(mep-maxima-format-test PRIVATE src)
target_compile_options(mep-maxima-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-maxima-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-maxima-format-test)

# mep's own Bash formatter (bash_format.cpp), over the Bash language
# server's parser. `--format FILE...` prints each file formatted, for
# checking it against a corpus.
add_executable(mep-bash-format-test EXCLUDE_FROM_ALL src/bash_format_test.cpp src/bash_format.cpp
               src/bash_parse.cpp)
target_include_directories(mep-bash-format-test PRIVATE src)
target_compile_options(mep-bash-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-bash-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-bash-format-test)

# mep's own Clojure language server and linter: the wire half
# (src/clojure_lsp_server.cpp, also `mep-clojure-lsp --lint FILE...`) over
# the analysis (src/clojure_lsp*.cpp), a hand-written reader whose errors
# are the JVM reader's (src/clojure_reader.cpp), the generated vocabulary
# of clojure.core and the namespaces shipped with it
# (src/clojure_lsp_core_names.cpp, from tools/gen_clojure_vocab.clj and a
# real Clojure, committed so building mep never needs a JVM), and the
# cljfmt-shaped formatter (src/clojure_format.cpp). No mep_core; built by
# default because kBuiltinLsp's `clojure_ls` entry spawns it.
set(MEP_CLOJURE_LSP_SOURCES src/clojure_lsp.cpp src/clojure_lsp_analysis.cpp src/clojure_lsp_diagnostics.cpp
    src/clojure_lsp_core_names.cpp src/clojure_reader.cpp src/clojure_format.cpp)
if(NOT EMSCRIPTEN)
    add_executable(mep-clojure-lsp src/clojure_lsp_server.cpp ${MEP_CLOJURE_LSP_SOURCES})
    target_include_directories(mep-clojure-lsp PRIVATE src)
    target_compile_options(mep-clojure-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-clojure-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-clojure-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The reader, analysis and features driven directly; `--read-check` reads
# the files named on stdin and prints each one's first reader error, as
# tools/clojure_reader_check.clj does with the JVM's reader.
add_executable(mep-clojure-lsp-test EXCLUDE_FROM_ALL src/clojure_lsp_test.cpp ${MEP_CLOJURE_LSP_SOURCES})
target_include_directories(mep-clojure-lsp-test PRIVATE src)
target_compile_options(mep-clojure-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-clojure-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-clojure-lsp-test)

# mep's own Crystal language server and linter: the wire half
# (src/crystal_lsp_server.cpp, also `mep-crystal-lsp --lint FILE...`) over
# the analysis (src/crystal_lsp*.cpp), mep's port of the Crystal compiler's
# lexer and parser (MEP_CRYSTAL_SYNTAX_SOURCES: the compiler's syntax
# errors, word for word), the standard library's API table
# (src/crystal_lsp_stdlib.cpp, generated by tools/gen_crystal_vocab.py from
# `crystal docs` and committed, so building mep never needs Crystal), and
# the formatter (MEP_CRYSTAL_FORMAT_SOURCES). No mep_core; built by default
# because kBuiltinLsp's `crystal_ls` entry spawns it.
set(MEP_CRYSTAL_LSP_SOURCES src/crystal_lsp.cpp src/crystal_lsp_analysis.cpp src/crystal_lsp_diagnostics.cpp
    src/crystal_lsp_format.cpp src/crystal_lsp_stdlib.cpp ${MEP_CRYSTAL_SYNTAX_SOURCES} ${MEP_CRYSTAL_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-crystal-lsp src/crystal_lsp_server.cpp ${MEP_CRYSTAL_LSP_SOURCES})
    target_include_directories(mep-crystal-lsp PRIVATE src)
    target_compile_options(mep-crystal-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-crystal-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    install(TARGETS mep-crystal-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The parser, analysis and features driven directly; `--parse FILE...`
# prints each file's tree in tools/crystal_ast_dump.cr's format (the
# compiler-checked oracle for the parser).
add_executable(mep-crystal-lsp-test EXCLUDE_FROM_ALL src/crystal_lsp_test.cpp ${MEP_CRYSTAL_LSP_SOURCES})
target_include_directories(mep-crystal-lsp-test PRIVATE src)
target_compile_options(mep-crystal-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-crystal-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-crystal-lsp-test)

# The Crystal formatter (a port of `crystal tool format`); `--format
# FILE...` prints each file formatted, for comparing with the compiler's
# formatter on a corpus.
add_executable(mep-crystal-format-test EXCLUDE_FROM_ALL src/crystal_format_test.cpp ${MEP_CRYSTAL_SYNTAX_SOURCES}
               ${MEP_CRYSTAL_FORMAT_SOURCES})
target_include_directories(mep-crystal-format-test PRIVATE src)
target_compile_options(mep-crystal-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-crystal-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-crystal-format-test)

# (MEP_CSHARP_SYNTAX_SOURCES, mep's port of Roslyn's C# parser, is defined
# with the formatter sources near the top: mep links it too.)

find_package(Threads REQUIRED)

# mep's own C# language server and linter: the wire half
# (src/csharp_lsp_server.cpp, also `mep-csharp-lsp --lint FILE...`) over the
# analysis (src/csharp_lsp*.cpp), the parser above (Roslyn's syntax errors,
# word for word), and the .NET base class library's API table
# (src/csharp_lsp_bcl.cpp, generated by tools/csharp_vocab from the SDK's
# reference assemblies and XML docs and committed, so building mep never
# needs .NET). No mep_core; built by default because kBuiltinLsp's
# `csharp_ls` entry spawns it.
set(MEP_CSHARP_LSP_SOURCES src/csharp_lsp.cpp src/csharp_lsp_analysis.cpp src/csharp_lsp_types.cpp
    src/csharp_lsp_diagnostics.cpp src/csharp_lsp_bcl.cpp ${MEP_CSHARP_SYNTAX_SOURCES} ${MEP_CSHARP_FORMAT_SOURCES})
if(NOT EMSCRIPTEN)
    add_executable(mep-csharp-lsp src/csharp_lsp_server.cpp ${MEP_CSHARP_LSP_SOURCES})
    target_include_directories(mep-csharp-lsp PRIVATE src)
    target_compile_options(mep-csharp-lsp PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-csharp-lsp PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-csharp-lsp PRIVATE Threads::Threads)
    install(TARGETS mep-csharp-lsp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# The parser, analysis and features driven directly; `--parse FILE...` prints
# each file's tree in tools/csharp_oracle/DUMP.md's format (the oracle for
# the parser is Roslyn itself: `csharp-oracle dump`).
add_executable(mep-csharp-lsp-test EXCLUDE_FROM_ALL src/csharp_lsp_test.cpp ${MEP_CSHARP_LSP_SOURCES})
target_include_directories(mep-csharp-lsp-test PRIVATE src)
target_compile_options(mep-csharp-lsp-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-csharp-lsp-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-csharp-lsp-test PRIVATE Threads::Threads)
add_dependencies(tests mep-csharp-lsp-test)

# The C# formatter (a port of Roslyn's, `dotnet format whitespace`'s layout):
# cases from Roslyn's own formatting tests; `--format FILE...` prints each
# file formatted, for comparing with `csharp-oracle format` on a corpus.
add_executable(mep-csharp-format-test EXCLUDE_FROM_ALL src/csharp_format_test.cpp ${MEP_CSHARP_SYNTAX_SOURCES}
               ${MEP_CSHARP_FORMAT_SOURCES})
target_include_directories(mep-csharp-format-test PRIVATE src)
target_compile_options(mep-csharp-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-csharp-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_link_libraries(mep-csharp-format-test PRIVATE Threads::Threads)
add_dependencies(tests mep-csharp-format-test)

# The Clojure formatter (cljfmt's layout); `--format FILE...` prints each
# file formatted, for comparing with cljfmt on a corpus.
# The Lua formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-lua-format-test EXCLUDE_FROM_ALL src/lua_format_test.cpp ${MEP_LUA_FORMAT_SOURCES})
target_include_directories(mep-lua-format-test PRIVATE src)
target_compile_options(mep-lua-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-lua-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-lua-format-test)

# The JavaScript parser's unit tests; `--json [--module|--script] [--jsx] FILE`
# prints acorn-shaped JSON for tools/js_parse_check.py.
add_executable(mep-js-parse-test EXCLUDE_FROM_ALL src/js_parse_test.cpp ${MEP_JS_PARSE_SOURCES})
target_include_directories(mep-js-parse-test PRIVATE src)
target_compile_options(mep-js-parse-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-js-parse-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-js-parse-test)

# The JavaScript formatter's unit tests; `--format [-w N] [--tabs] [--no-semi]
# [--single-quote] FILE...` prints each file formatted, for format_compare.py.
add_executable(mep-js-format-test EXCLUDE_FROM_ALL src/js_format_test.cpp ${MEP_JS_FORMAT_SOURCES}
               ${MEP_JS_PARSE_SOURCES})
target_include_directories(mep-js-format-test PRIVATE src)
target_compile_options(mep-js-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-js-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-js-format-test)

# The Scheme formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-scheme-format-test EXCLUDE_FROM_ALL src/scheme_format_test.cpp ${MEP_SCHEME_FORMAT_SOURCES})
target_include_directories(mep-scheme-format-test PRIVATE src)
target_compile_options(mep-scheme-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-scheme-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-scheme-format-test)

# The Fish formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py (against fish_indent).
add_executable(mep-fish-format-test EXCLUDE_FROM_ALL src/fish_format_test.cpp ${MEP_FISH_FORMAT_SOURCES})
target_include_directories(mep-fish-format-test PRIVATE src)
target_compile_options(mep-fish-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fish-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fish-format-test)

# The Fortran formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py (against fprettify).
add_executable(mep-fortran-format-test EXCLUDE_FROM_ALL src/fortran_format_test.cpp ${MEP_FORTRAN_FORMAT_SOURCES})
target_include_directories(mep-fortran-format-test PRIVATE src)
target_compile_options(mep-fortran-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fortran-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fortran-format-test)

# The Tcl formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-tcl-format-test EXCLUDE_FROM_ALL src/tcl_format_test.cpp ${MEP_TCL_FORMAT_SOURCES})
target_include_directories(mep-tcl-format-test PRIVATE src)
target_compile_options(mep-tcl-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-tcl-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-tcl-format-test)

# The Octave formatter (MISS_HIT mh_style's layout); `--format FILE...`
# prints each file formatted, for tools/format_compare.py.
add_executable(mep-octave-format-test EXCLUDE_FROM_ALL src/octave_format_test.cpp ${MEP_OCTAVE_FORMAT_SOURCES})
target_include_directories(mep-octave-format-test PRIVATE src)
target_compile_options(mep-octave-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-octave-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-octave-format-test)

# The Julia formatter (Runic's layout); `--format FILE...` prints each file
# formatted, for tools/format_compare.py (against Runic).
add_executable(mep-julia-format-test EXCLUDE_FROM_ALL src/julia_format_test.cpp ${MEP_JULIA_FORMAT_SOURCES})
target_include_directories(mep-julia-format-test PRIVATE src)
target_compile_options(mep-julia-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-julia-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-julia-format-test)

# The GAP formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-gap-format-test EXCLUDE_FROM_ALL src/gap_format_test.cpp ${MEP_GAP_FORMAT_SOURCES})
target_include_directories(mep-gap-format-test PRIVATE src)
target_compile_options(mep-gap-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-gap-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-gap-format-test)

# The Go formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-go-format-test EXCLUDE_FROM_ALL src/go_format_test.cpp ${MEP_GO_FORMAT_SOURCES})
target_include_directories(mep-go-format-test PRIVATE src)
target_compile_options(mep-go-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-go-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-go-format-test)

# The Rust formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
# (MEP_RUST_FORMAT_SOURCES holds the parser's sources too; listing them
# again here is harmless.)
add_executable(mep-rust-format-test EXCLUDE_FROM_ALL src/rust_format_test.cpp ${MEP_RUST_FORMAT_SOURCES}
    ${MEP_RUST_PARSE_SOURCES})
target_include_directories(mep-rust-format-test PRIVATE src)
target_compile_options(mep-rust-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-rust-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-rust-format-test)

# The Zig formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-zig-format-test EXCLUDE_FROM_ALL src/zig_format_test.cpp ${MEP_ZIG_FORMAT_SOURCES})
target_include_directories(mep-zig-format-test PRIVATE src)
target_compile_options(mep-zig-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-zig-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-zig-format-test)

# The Kotlin formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-kotlin-format-test EXCLUDE_FROM_ALL src/kotlin_format_test.cpp ${MEP_KOTLIN_FORMAT_SOURCES})
target_include_directories(mep-kotlin-format-test PRIVATE src)
target_compile_options(mep-kotlin-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-kotlin-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-kotlin-format-test)

# The Java formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-java-format-test EXCLUDE_FROM_ALL src/java_format_test.cpp ${MEP_JAVA_FORMAT_SOURCES})
target_include_directories(mep-java-format-test PRIVATE src)
target_compile_options(mep-java-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-java-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-java-format-test)

# The Nim formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-nim-format-test EXCLUDE_FROM_ALL src/nim_format_test.cpp ${MEP_NIM_FORMAT_SOURCES})
target_include_directories(mep-nim-format-test PRIVATE src)
target_compile_options(mep-nim-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-nim-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-nim-format-test)

# The Ruby formatter (over the tree-sitter grammar); `--format FILE...`
# prints each file formatted, `--check FILE...` verifies a corpus.
add_executable(mep-ruby-format-test EXCLUDE_FROM_ALL src/ruby_format_test.cpp ${MEP_RUBY_FORMAT_SOURCES})
target_include_directories(mep-ruby-format-test PRIVATE src)
target_link_libraries(mep-ruby-format-test PRIVATE tree_sitter ts_ruby)
target_compile_definitions(mep-ruby-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-ruby-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ruby-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ruby-format-test)

# The Visual Basic formatter (lexer-based); `--format FILE...` prints each
# file formatted.
add_executable(mep-vb-format-test EXCLUDE_FROM_ALL src/vb_format_test.cpp ${MEP_VB_FORMAT_SOURCES})
target_include_directories(mep-vb-format-test PRIVATE src)
target_compile_definitions(mep-vb-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-vb-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-vb-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-vb-format-test)

# The PHP formatter (lexer-based); `--format FILE...` prints each file
# formatted, `--check FILE...` reports changed lines and fixed points.
add_executable(mep-php-format-test EXCLUDE_FROM_ALL src/php_format_test.cpp ${MEP_PHP_FORMAT_SOURCES})
target_include_directories(mep-php-format-test PRIVATE src)
target_compile_definitions(mep-php-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-php-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-php-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-php-format-test)

add_executable(mep-swift-format-test EXCLUDE_FROM_ALL src/swift_format_test.cpp ${MEP_SWIFT_FORMAT_SOURCES})
target_include_directories(mep-swift-format-test PRIVATE src)
target_compile_definitions(mep-swift-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-swift-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-swift-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-swift-format-test)

add_executable(mep-pascal-format-test EXCLUDE_FROM_ALL src/pascal_format_test.cpp ${MEP_PASCAL_FORMAT_SOURCES})
target_include_directories(mep-pascal-format-test PRIVATE src)
target_compile_definitions(mep-pascal-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-pascal-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pascal-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pascal-format-test)

# The Perl formatter (over tree-sitter-perl); `--format FILE...` prints each
# file formatted, `--check FILE...` reports changed lines and fixed points.
add_executable(mep-perl-format-test EXCLUDE_FROM_ALL src/perl_format_test.cpp ${MEP_PERL_FORMAT_SOURCES})
target_include_directories(mep-perl-format-test PRIVATE src)
target_link_libraries(mep-perl-format-test PRIVATE tree_sitter ts_perl)
target_compile_definitions(mep-perl-format-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-perl-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-perl-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-perl-format-test)

# The APL formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-apl-format-test EXCLUDE_FROM_ALL src/apl_format_test.cpp ${MEP_APL_FORMAT_SOURCES})
target_include_directories(mep-apl-format-test PRIVATE src)
target_compile_options(mep-apl-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-apl-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-apl-format-test)

# The OCaml formatter; `--format FILE...` prints each file formatted, for
# tools/format_compare.py.
add_executable(mep-ocaml-format-test EXCLUDE_FROM_ALL src/ocaml_format_test.cpp ${MEP_OCAML_FORMAT_SOURCES})
target_include_directories(mep-ocaml-format-test PRIVATE src)
target_compile_options(mep-ocaml-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ocaml-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ocaml-format-test)

# The Nix formatter (nixfmt's layout); `--format FILE...` prints each file
# formatted, for comparing with nixfmt on a corpus.
add_executable(mep-nix-format-test EXCLUDE_FROM_ALL src/nix_format_test.cpp ${MEP_NIX_FORMAT_SOURCES})
target_include_directories(mep-nix-format-test PRIVATE src)
target_compile_options(mep-nix-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-nix-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-nix-format-test)

add_executable(mep-clojure-format-test EXCLUDE_FROM_ALL src/clojure_format_test.cpp src/clojure_format.cpp
               src/clojure_reader.cpp)
target_include_directories(mep-clojure-format-test PRIVATE src)
target_compile_options(mep-clojure-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-clojure-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-clojure-format-test)

# The Common Lisp formatter (Emacs's common-lisp-indent-function layout);
# `--format FILE...` prints each file formatted, for comparing with Emacs
# on a corpus (tools/cl_format_compare.py).
add_executable(mep-lisp-format-test EXCLUDE_FROM_ALL src/lisp_format_test.cpp src/lisp_format.cpp)
target_include_directories(mep-lisp-format-test PRIVATE src)
target_compile_options(mep-lisp-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-lisp-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-lisp-format-test)

# The C formatter (clang-format's LLVM layout); `--format FILE...` prints
# each file formatted, for comparing with clang-format on a corpus.
add_executable(mep-c-format-test EXCLUDE_FROM_ALL src/c_format_test.cpp ${MEP_C_FORMAT_SOURCES})
target_include_directories(mep-c-format-test PRIVATE src)
target_compile_options(mep-c-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-c-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-c-format-test)

# The dependency-free spell checker (spell.cpp): edit-distance/Soundex
# helpers, case-insensitive IsMisspelled with its skip rules and personal
# good/wrong overrides, Suggest ranking + capitalization, and spellfile
# persistence. Same CHECK()-based shape as mep-org-doc-test.
add_executable(mep-spell-test EXCLUDE_FROM_ALL src/spell_test.cpp src/spell.cpp)
target_include_directories(mep-spell-test PRIVATE src)
target_compile_options(mep-spell-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-spell-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-spell-test)

# The in-house Python formatter (python_format.cpp is dependency-free -- it
# includes <string> and <vector> and nothing else, and shells out to nothing):
# the tokenizer and the errors it has to refuse on, the spacing table,
# statement and bracket splitting with their trailing-comma rules, blank-line
# placement, and the token-equivalence check that backs the whole thing. Same
# CHECK()-based shape as mep-org-doc-test.
add_executable(mep-python-format-test EXCLUDE_FROM_ALL src/python_format_test.cpp src/python_format.cpp)
target_include_directories(mep-python-format-test PRIVATE src)
target_compile_options(mep-python-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-python-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-python-format-test)

add_executable(mep-python-doc-format-test EXCLUDE_FROM_ALL src/python_doc_format_test.cpp src/python_doc_format.cpp)
target_include_directories(mep-python-doc-format-test PRIVATE src)
target_compile_options(mep-python-doc-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-python-doc-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-python-doc-format-test)

# The in-house C++ formatter (cpp_format.cpp is dependency-free -- it includes
# <string>, <vector>, <algorithm> and <cctype>, and shells out to nothing, in
# particular not to clang-format): the lexer and the inputs it has to refuse
# on, the spacing table and the pointer/template/brace guesses behind it,
# unwrapped-line splitting and indentation, the bracket/operator/assignment
# splitter, preprocessor handling, and the token-equivalence check that backs
# the whole thing. Same CHECK()-based shape as mep-org-doc-test.
add_executable(mep-cpp-format-test EXCLUDE_FROM_ALL src/cpp_format_test.cpp src/cpp_format.cpp)
target_include_directories(mep-cpp-format-test PRIVATE src)
target_compile_options(mep-cpp-format-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cpp-format-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cpp-format-test)

# Jupyter notebook helpers (notebook_doc.cpp is dependency-free apart from
# the header-only json.h): nbformat parse/serialize round trips, the
# percent-format text view and cell re-matching, output display/slot
# math, and the kernel wire protocol. Same CHECK()-based shape as
# mep-org-doc-test.
# The office editor's RTF loader and saver (src/office_rtf.cpp): a
# Word-shaped RTF into the paragraph/span model and back. office_doc.cpp
# for the model's helpers and image sniffing, image_doc for a picture's
# size; neither needs a window.
add_executable(mep-office-rtf-test EXCLUDE_FROM_ALL src/office_rtf_test.cpp src/office_rtf.cpp src/office_doc.cpp
    src/image_doc.cpp src/image_codec.cpp src/png_codec.cpp src/jpeg_codec.cpp src/gif_codec.cpp src/bmp_codec.cpp
    src/zip_archive.cpp src/deflate.cpp src/xml_doc.cpp)
target_include_directories(mep-office-rtf-test PRIVATE src)
target_compile_options(mep-office-rtf-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-office-rtf-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_sources(mep-office-rtf-test PUBLIC FILE_SET CXX_MODULES FILES src/path_util.cppm)
add_dependencies(tests mep-office-rtf-test)

# The spreadsheet pane's view layer: the display order (filter + sort with
# the frozen header rows held out of both), the geometry that
# Editor::ResizeSheetViewport and main.cpp's grid renderer now BOTH read
# instead of each dividing by a constant of their own, the column stats,
# find-in-grid, and the apply-the-view-order-to-the-data rewrite. Pure
# CPU-side -- no window, no font, no GL context -- the same windowless
# model as mep-notebook-doc-test below. Links regex.cpp for the regex
# filter, and path_util.cppm because sheet_doc.cpp imports that module.
add_executable(mep-sheet-view-test EXCLUDE_FROM_ALL src/sheet_view_test.cpp src/sheet_view.cpp
    src/sheet_doc.cpp src/formula.cpp src/regex.cpp)
target_include_directories(mep-sheet-view-test PRIVATE src)
target_compile_options(mep-sheet-view-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-sheet-view-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_sources(mep-sheet-view-test PUBLIC FILE_SET CXX_MODULES FILES src/path_util.cppm)
add_dependencies(tests mep-sheet-view-test)

add_executable(mep-notebook-doc-test EXCLUDE_FROM_ALL src/notebook_doc_test.cpp src/notebook_doc.cpp)
target_include_directories(mep-notebook-doc-test PRIVATE src)
target_compile_options(mep-notebook-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-notebook-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-notebook-doc-test)

# CHESS_SET_BENCHMARK_PLAN.md Phase 3: procedural texture generation
# (value noise/fBm, gradients, wood, marble, box blur) -- pure
# std::vector<unsigned char> buffer code, no GL context needed, so this
# links only image_procgen.cpp + png_codec.cpp (to dump sample PNGs for
# visual inspection) + deflate.cpp (png_codec's zlib dependency), same
# windowless model as mep-html-doc-test above.
add_executable(mep-image-procgen-test EXCLUDE_FROM_ALL src/image_procgen_test.cpp src/image_procgen.cpp src/png_codec.cpp src/deflate.cpp)
target_include_directories(mep-image-procgen-test PRIVATE src)
target_compile_options(mep-image-procgen-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-image-procgen-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-image-procgen-test)

# ANIMATION_VIDEO_PLAN.md Phase 2: jpeg_codec.h's new Encode(), round-
# tripped through its own pre-existing Decode(). Pure std::string/
# std::vector<unsigned char> buffer code, no GL context needed -- same
# windowless model as mep-image-procgen-test above. Links only
# jpeg_codec.cpp itself (Encode/Decode have no dependency on the rest of
# the image codec stack).
add_executable(mep-jpeg-codec-test EXCLUDE_FROM_ALL src/jpeg_encoder_test.cpp src/jpeg_codec.cpp)
target_include_directories(mep-jpeg-codec-test PRIVATE src)
target_compile_options(mep-jpeg-codec-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-jpeg-codec-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-jpeg-codec-test)

# image_codec.h's header-only dimension sniffer (Dimensions/
# DimensionsFile), checked against a full Decode of the same bytes --
# org inline images size themselves from it (Buffer::org_image_rows ->
# OrgImageLayoutFor), once per figure per rescan, which is what makes
# skipping the decode worth having. Links the whole codec dispatcher
# (image_codec.cpp calls into all four decoders, and deflate.cpp is
# png_codec's zlib), same windowless pure-buffer shape as
# mep-jpeg-codec-test above.
add_executable(mep-image-codec-test EXCLUDE_FROM_ALL src/image_codec_test.cpp src/image_codec.cpp
    src/png_codec.cpp src/jpeg_codec.cpp src/bmp_codec.cpp src/gif_codec.cpp src/deflate.cpp)
target_include_directories(mep-image-codec-test PRIVATE src)
target_compile_options(mep-image-codec-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-image-codec-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-image-codec-test)

# PDFIUM_REMOVAL_PLAN.md Phase 2: pdf_object.h/.cpp's object-model
# parser/tokenizer, standalone -- no xref/document context needed yet.
# Same windowless, pure-buffer-parsing shape as mep-jpeg-codec-test above.
add_executable(mep-pdf-object-test EXCLUDE_FROM_ALL src/pdf_object_test.cpp src/pdf_object.cpp)
target_include_directories(mep-pdf-object-test PRIVATE src)
target_compile_options(mep-pdf-object-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-object-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-object-test)

# PDFIUM_REMOVAL_PLAN.md Phase 3: pdf_xref.h/.cpp's cross-reference
# table/trailer parser + recovery, and pdf_filters.h/.cpp's FlateDecode/
# Predictor (landed early in Phase 3 -- see pdf_filters.h's own doc
# comment). Needs deflate.cpp (FlateDecode's own dependency, and used
# by this test to build synthetic compressed fixtures), pdf_object.cpp,
# and jpeg_codec.cpp (pdf_filters.cpp's DCTDecode, added in Phase 4,
# pulls this in transitively even though this test doesn't exercise it
# directly). Same windowless, pure-buffer-parsing shape as
# mep-pdf-object-test above.
add_executable(mep-pdf-xref-test EXCLUDE_FROM_ALL src/pdf_xref_test.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/deflate.cpp src/jpeg_codec.cpp)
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
add_executable(mep-pdf-crypt-test EXCLUDE_FROM_ALL src/pdf_crypt_test.cpp src/pdf_crypt.cpp src/pdf_object.cpp)
target_include_directories(mep-pdf-crypt-test PRIVATE src)
target_compile_options(mep-pdf-crypt-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-crypt-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-crypt-test)

# text_diff.cppm/.cpp's Myers diff -- the git gutter's hunk engine, and
# the one place in this codebase whose cost is quadratic in its input if
# left unbounded (see that module's own kMaxEditDistance note). The
# randomized round-trip in this test is what guards the trimmed
# backtracking trace that bound made possible.
add_executable(mep-text-diff-test EXCLUDE_FROM_ALL src/text_diff_test.cpp src/text_diff.cpp)
target_include_directories(mep-text-diff-test PRIVATE src)
target_compile_options(mep-text-diff-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-text-diff-test PRIVATE ${MEP_SANITIZE_FLAGS})
target_sources(mep-text-diff-test PUBLIC FILE_SET CXX_MODULES FILES src/text_diff.cppm)
add_dependencies(tests mep-text-diff-test)

# ccitt_codec.h/.cpp's Group 3/Group 4 fax decoder, against strips
# libtiff encoded (see that test's own header). Standalone: the codec
# deliberately depends on nothing but the standard library.
add_executable(mep-ccitt-codec-test EXCLUDE_FROM_ALL src/ccitt_codec_test.cpp src/ccitt_codec.cpp)
target_include_directories(mep-ccitt-codec-test PRIVATE src)
target_compile_options(mep-ccitt-codec-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-ccitt-codec-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-ccitt-codec-test)

# PDFIUM_REMOVAL_PLAN.md Phase 4: pdf_filters.h/.cpp's remaining stream
# filters (ASCIIHex/ASCII85/RunLength/LZW/DCT/CCITTFax) and the /Filter-array
# chain dispatcher -- FlateDecode+Predictor already covered by
# mep-pdf-xref-test in Phase 3. Needs jpeg_codec.cpp (DCTDecode's own
# dependency, and jpeg::Encode to build this test's synthetic JPEG) and
# deflate.cpp (FlateDecode, exercised via DecodeStream's chain test).
add_executable(mep-pdf-filters-test EXCLUDE_FROM_ALL src/pdf_filters_test.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/deflate.cpp src/jpeg_codec.cpp)
target_include_directories(mep-pdf-filters-test PRIVATE src)
target_compile_options(mep-pdf-filters-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-filters-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-filters-test)

# PDFIUM_REMOVAL_PLAN.md Phase 5: pdf_document.h/.cpp's page-tree
# flattening (inheritance of /Resources/MediaBox/Rotate, cycle
# protection). Needs pdf_xref.cpp/pdf_filters.cpp/pdf_object.cpp/
# deflate.cpp/jpeg_codec.cpp transitively (pdf_document.cpp resolves
# objects through pdf_xref.h, same as mep-pdf-xref-test above).
add_executable(mep-pdf-document-test EXCLUDE_FROM_ALL src/pdf_document_test.cpp src/pdf_document.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/deflate.cpp src/jpeg_codec.cpp)
target_include_directories(mep-pdf-document-test PRIVATE src)
target_compile_options(mep-pdf-document-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-document-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-document-test)

# pdf_outline.h/.cpp's PDF /Outlines (bookmarks) tree reader -- the
# Structure sidebar's PDF-buffer support, an independent successor to
# PDFIUM_REMOVAL_PLAN.md's own 14 phases. Same dependency set as
# mep-pdf-document-test above (pdf_outline.cpp only needs pdf_document.h
# for the page-index lookup, no rendering/font/text-extraction stack).
add_executable(mep-pdf-outline-test EXCLUDE_FROM_ALL src/pdf_outline_test.cpp src/pdf_outline.cpp src/pdf_document.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/deflate.cpp src/jpeg_codec.cpp)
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
add_executable(mep-pdf-links-test EXCLUDE_FROM_ALL src/pdf_links_test.cpp src/pdf_links.cpp src/pdf_outline.cpp src/pdf_document.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/deflate.cpp src/jpeg_codec.cpp)
target_include_directories(mep-pdf-links-test PRIVATE src)
target_compile_options(mep-pdf-links-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-links-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-links-test)

# Markup-annotation reader (pdf_annots.cpp): /Highlight + /Text into a
# point-space model, a fork of pdf_links.cpp -- same minimal dependency set.
add_executable(mep-pdf-annots-test EXCLUDE_FROM_ALL src/pdf_annots_test.cpp src/pdf_annots.cpp src/pdf_document.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/deflate.cpp src/jpeg_codec.cpp)
target_include_directories(mep-pdf-annots-test PRIVATE src)
target_compile_options(mep-pdf-annots-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-annots-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-annots-test)

# PDF writer (pdf_writer.cpp): object serializer + incremental-update
# builder. Needs pdf_annots.cpp for the annotation model plus the parse/
# xref/filter stack it round-trips against.
add_executable(mep-pdf-writer-test EXCLUDE_FROM_ALL src/pdf_writer_test.cpp src/pdf_writer.cpp src/pdf_annots.cpp src/pdf_document.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/deflate.cpp src/jpeg_codec.cpp)
target_include_directories(mep-pdf-writer-test PRIVATE src)
target_compile_options(mep-pdf-writer-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-writer-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-writer-test)

# PDFIUM_REMOVAL_PLAN.md Phase 6: gfx/rasterizer.h/.cpp's even-odd fill
# rule and cubic Bezier flattening -- the two additions on top of the
# pure extraction from truetype.cpp (verified separately via live
# glyph-rendering screenshots, since glyph rendering itself only
# exercises the nonzero rule + quadratic flattening). Pure computational
# module, no other dependencies.
add_executable(mep-rasterizer-test EXCLUDE_FROM_ALL src/gfx/rasterizer_test.cpp src/gfx/rasterizer.cpp)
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
# place). Needs the full pdf_* + gfx/cff.cpp + gfx/truetype.cpp +
# gfx/rasterizer.cpp + deflate.cpp/jpeg_codec.cpp stack.
add_executable(mep-pdf-content-test EXCLUDE_FROM_ALL src/pdf_content_test.cpp src/pdf_content.cpp src/pdf_document.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/pdf_font.cpp src/pdf_encodings.cpp src/gfx/cff.cpp src/gfx/type1.cpp src/gfx/truetype.cpp src/gfx/rasterizer.cpp src/deflate.cpp src/jpeg_codec.cpp)
target_include_directories(mep-pdf-content-test PRIVATE src)
target_compile_options(mep-pdf-content-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-content-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-content-test)

# PDFIUM_REMOVAL_PLAN.md Phase 11: pdf_text.h/.cpp's document-wide
# Search/MatchRectsForPage, built on pdf_content.cpp's
# ExtractContentStreamText -- same "standalone test target only" pattern,
# not yet wired into mep_core/the live app (Phase 13's job).
add_executable(mep-pdf-text-test EXCLUDE_FROM_ALL src/pdf_text_test.cpp src/pdf_text.cpp src/pdf_content.cpp src/pdf_document.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/pdf_font.cpp src/pdf_encodings.cpp src/gfx/cff.cpp src/gfx/type1.cpp src/gfx/truetype.cpp src/gfx/rasterizer.cpp src/deflate.cpp src/jpeg_codec.cpp)
target_include_directories(mep-pdf-text-test PRIVATE src)
target_compile_options(mep-pdf-text-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-text-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-text-test)

# mep-pdf-probe: a headless CLI over the PDF stack, so extraction/render
# behaviour is measurable from a script (tools/pdf_accuracy.py) over a
# corpus of real files. Same link set as mep-pdf-text-test plus the PNG
# encoder for `render`. Not a test -- it asserts nothing; it reports.
add_executable(mep-pdf-probe EXCLUDE_FROM_ALL src/pdf_probe_main.cpp src/pdf_text.cpp src/pdf_content.cpp src/pdf_document.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/pdf_font.cpp src/pdf_encodings.cpp src/gfx/cff.cpp src/gfx/type1.cpp src/gfx/truetype.cpp src/gfx/rasterizer.cpp src/deflate.cpp src/jpeg_codec.cpp src/png_codec.cpp)
target_include_directories(mep-pdf-probe PRIVATE src)
target_compile_options(mep-pdf-probe PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-probe PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-probe)

# mep-pdf-bench: timings for the PDF paths a reader waits on -- page
# rasterization and per-page text extraction. Nothing timed the PDF
# stack before; MEP_PDF_PROF=1 only reports frames already over 100ms.
# Appends to bench_results/history.jsonl like every other bench here.
add_executable(mep-pdf-bench EXCLUDE_FROM_ALL src/pdf_bench_main.cpp src/pdf_doc.cpp src/pdf_annots.cpp src/pdf_writer.cpp src/pdf_outline.cpp src/pdf_links.cpp src/pdf_struct.cpp src/a11y_pdf.cpp src/a11y_doc.cpp src/pdf_text.cpp src/pdf_content.cpp src/pdf_document.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/pdf_font.cpp src/pdf_encodings.cpp src/gfx/cff.cpp src/gfx/type1.cpp src/gfx/truetype.cpp src/gfx/rasterizer.cpp src/deflate.cpp src/jpeg_codec.cpp)
target_include_directories(mep-pdf-bench PRIVATE src)
target_compile_options(mep-pdf-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-bench PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-bench)

# mep-theme-recolor-test: the night-mode recolour's numeric invariants
# (a light theme is a no-op; a dark theme preserves perceived ink).
# Header-only, so it links nothing.
add_executable(mep-theme-recolor-test EXCLUDE_FROM_ALL src/theme_recolor_test.cpp)
target_include_directories(mep-theme-recolor-test PRIVATE src)
target_compile_options(mep-theme-recolor-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-theme-recolor-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-theme-recolor-test)

# mep-text-quality-test: the threshold that decides whether asking a
# model about a PDF page quotes its text or sends the page as an image.
# Header-only, so it links nothing.
add_executable(mep-text-quality-test EXCLUDE_FROM_ALL src/text_quality_test.cpp)
target_include_directories(mep-text-quality-test PRIVATE src)
target_compile_options(mep-text-quality-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-text-quality-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-text-quality-test)

# PDFIUM_REMOVAL_PLAN.md Phase 9: gfx/cff.h/.cpp's CFF/Type2-charstring
# outline engine -- not yet wired into mep_core/the live app (that's
# Phase 13's swap-in job), same "standalone test target only" pattern
# every other pdf_*.cpp module has followed throughout this plan. Needs
# rasterizer.cpp for the shared scanline fill.
add_executable(mep-cff-test EXCLUDE_FROM_ALL src/gfx/cff_test.cpp src/gfx/cff.cpp src/gfx/rasterizer.cpp)
target_include_directories(mep-cff-test PRIVATE src)
target_compile_options(mep-cff-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-cff-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-cff-test)

# gfx/type1.h/.cpp's Type 1 font program parser + charstring
# interpreter (the /FontFile sibling of gfx/cff.cpp -- what pdflatex
# embeds for every Computer Modern font). Builds its own synthetic,
# eexec-encrypted fonts in the test, so it needs only the shared
# rasterizer.
add_executable(mep-type1-test EXCLUDE_FROM_ALL src/gfx/type1_test.cpp src/gfx/type1.cpp src/gfx/rasterizer.cpp)
target_include_directories(mep-type1-test PRIVATE src)
target_compile_options(mep-type1-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-type1-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-type1-test)

# PDFIUM_REMOVAL_PLAN.md Phase 10: pdf_encodings.h/.cpp's Standard/
# WinAnsi/MacRoman encoding tables, AGL-subset name->Unicode resolver,
# and CFF standard-strings table. Pure static-data module, no other
# dependencies.
add_executable(mep-pdf-encodings-test EXCLUDE_FROM_ALL src/pdf_encodings_test.cpp src/pdf_encodings.cpp)
target_include_directories(mep-pdf-encodings-test PRIVATE src)
target_compile_options(mep-pdf-encodings-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-encodings-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-encodings-test)

# PDFIUM_REMOVAL_PLAN.md Phase 10: pdf_font.h/.cpp's font-dict wiring
# (simple + composite, standard-14 substitution). Needs the full pdf_*
# + gfx/cff.cpp + gfx/truetype.cpp + gfx/rasterizer.cpp + deflate.cpp/
# jpeg_codec.cpp stack (font-dict resolution walks Resources/Font,
# decodes embedded FontFile2/3 streams, and falls back to mep's own
# vendored Liberation fonts via office_font_data*.h).
add_executable(mep-pdf-font-test EXCLUDE_FROM_ALL src/pdf_font_test.cpp src/pdf_font.cpp src/pdf_encodings.cpp src/pdf_xref.cpp src/pdf_crypt.cpp src/pdf_filters.cpp src/ccitt_codec.cpp src/pdf_object.cpp src/gfx/cff.cpp src/gfx/type1.cpp src/gfx/truetype.cpp src/gfx/rasterizer.cpp src/deflate.cpp src/jpeg_codec.cpp)
target_include_directories(mep-pdf-font-test PRIVATE src)
target_compile_options(mep-pdf-font-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-pdf-font-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-pdf-font-test)

# ANIMATION_VIDEO_PLAN.md Phase 3: mov_container.h's WriteMovFile/
# OpenMovFile/ReadMovFrameJpeg, round-tripped against jpeg_codec.h-
# encoded synthetic frames. Same windowless, pure-file-I/O shape as
# mep-jpeg-codec-test above.
add_executable(mep-mov-container-test EXCLUDE_FROM_ALL src/mov_container_test.cpp src/mov_container.cpp src/jpeg_codec.cpp)
target_include_directories(mep-mov-container-test PRIVATE src)
target_compile_options(mep-mov-container-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mov-container-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mov-container-test)

# In-pane YouTube player (Mode::Youtube): youtube_player.h's pure helpers
# -- InnerTube request bodies, player/search response parsing, format
# choice, the curl command lines -- with no network or display, same shape
# as mep-mov-container-test above.
add_executable(mep-youtube-player-test EXCLUDE_FROM_ALL src/youtube_player_test.cpp src/youtube_player.cpp)
target_include_directories(mep-youtube-player-test PRIVATE src)
target_compile_options(mep-youtube-player-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-youtube-player-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-youtube-player-test)

# The email client's pure half (mail.h): encodings, MIME, addresses,
# dates, drafts, the outgoing message, IMAP responses and curl traces,
# accounts, and the vault's crypto against its RFC test vectors -- no
# network, no display.
add_executable(mep-mail-test EXCLUDE_FROM_ALL src/mail_test.cpp src/mail.cpp src/mail_crypto.cpp)
target_include_directories(mep-mail-test PRIVATE src)
target_compile_options(mep-mail-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-mail-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-mail-test)

# The YouTube player's in-house media stack (mp4_player.h): the MP4
# demuxer (progressive and fragmented, built box by box in the test), the
# AAC-LC decoder and the H.264 decoder (Baseline/Main/High, CAVLC and
# CABAC). Each test is self-contained -- synthetic or embedded streams --
# and optionally takes real files as arguments.
add_executable(mep-mp4-demux-test EXCLUDE_FROM_ALL src/mp4_demux_test.cpp src/mp4_demux.cpp)
add_executable(mep-aac-decoder-test EXCLUDE_FROM_ALL src/aac_decoder_test.cpp src/aac_decoder.cpp)
add_executable(mep-h264-decoder-test EXCLUDE_FROM_ALL src/h264_decoder_test.cpp src/h264_decoder.cpp src/h264_slice.cpp src/h264_cabac.cpp src/h264_cabac_mb.cpp src/h264_mb.cpp src/h264_deblock.cpp src/h264_tables.cpp)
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
add_executable(mep-fold-test EXCLUDE_FROM_ALL src/fold_test.cpp)
target_include_directories(mep-fold-test PRIVATE src)
target_compile_options(mep-fold-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-fold-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-fold-test)

# Folding regression test: drives a real Editor (windowless -- the
# constructor only bootstraps a project and a theme, and nothing on the
# fold path touches the renderer) through `:normal` keystrokes and the
# public fold API, covering the drift/duplication/restore bugs folding has
# been reported for. Links mep_core, so it sees Editor itself rather than a
# re-extracted copy of the logic.
if(NOT EMSCRIPTEN)
    add_executable(mep-editor-fold-test EXCLUDE_FROM_ALL src/editor_fold_test.cpp
        src/collab_crdt.cpp src/collab_session.cpp ${MEP_COLLAB_WEBSOCKET_SOURCE})
    target_link_libraries(mep-editor-fold-test PRIVATE mep_core)
    target_include_directories(mep-editor-fold-test PRIVATE src)
    target_compile_options(mep-editor-fold-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-editor-fold-test PRIVATE ${MEP_SANITIZE_FLAGS})
    # Same PCH as `mep` itself: collab_session.cpp imports the mep.diff
    # module, and compiling it without the precompiled header mixes a
    # textual <algorithm> with the module's own BMI copy of it.
    target_precompile_headers(mep-editor-fold-test PRIVATE ${MEP_PCH_HEADERS})
    if(OpenSSL_FOUND)
        target_link_libraries(mep-editor-fold-test PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()
    if(NOT WIN32)
        target_link_libraries(mep-editor-fold-test PRIVATE Threads::Threads)
    else()
        target_link_libraries(mep-editor-fold-test PRIVATE ws2_32)
    endif()
    add_dependencies(tests mep-editor-fold-test)
endif()

# Paragraph/text-object regression tests use the real input dispatcher with
# a queued keyboard backend; no display is needed.
if(NOT EMSCRIPTEN)
    add_executable(mep-editor-text-object-test EXCLUDE_FROM_ALL src/editor_text_object_test.cpp
        src/collab_crdt.cpp src/collab_session.cpp ${MEP_COLLAB_WEBSOCKET_SOURCE})
    target_link_libraries(mep-editor-text-object-test PRIVATE mep_core)
    target_include_directories(mep-editor-text-object-test PRIVATE src)
    target_compile_options(mep-editor-text-object-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-editor-text-object-test PRIVATE ${MEP_SANITIZE_FLAGS})
    target_precompile_headers(mep-editor-text-object-test PRIVATE ${MEP_PCH_HEADERS})
    if(OpenSSL_FOUND)
        target_link_libraries(mep-editor-text-object-test PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()
    if(NOT WIN32)
        target_link_libraries(mep-editor-text-object-test PRIVATE Threads::Threads)
    else()
        target_link_libraries(mep-editor-text-object-test PRIVATE ws2_32)
    endif()
    add_dependencies(tests mep-editor-text-object-test)
endif()

if(NOT EMSCRIPTEN)
    add_executable(mep-editor-block-settings-test EXCLUDE_FROM_ALL src/editor_block_settings_test.cpp
        src/collab_crdt.cpp src/collab_session.cpp ${MEP_COLLAB_WEBSOCKET_SOURCE})
    target_link_libraries(mep-editor-block-settings-test PRIVATE mep_core)
    target_include_directories(mep-editor-block-settings-test PRIVATE src)
    target_compile_options(mep-editor-block-settings-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-editor-block-settings-test PRIVATE ${MEP_SANITIZE_FLAGS})
    target_precompile_headers(mep-editor-block-settings-test PRIVATE ${MEP_PCH_HEADERS})
    if(OpenSSL_FOUND)
        target_link_libraries(mep-editor-block-settings-test PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()
    if(NOT WIN32)
        target_link_libraries(mep-editor-block-settings-test PRIVATE Threads::Threads)
    else()
        target_link_libraries(mep-editor-block-settings-test PRIVATE ws2_32)
    endif()
    add_dependencies(tests mep-editor-block-settings-test)
endif()

# mep-bench (plans/PERFORMANCE_PLAN.md): the headless benchmark suite for
# mep's own libraries -- editor core, syntax, codecs, regex, search, git,
# documents. Each src/bench/*.cpp registers its benchmarks with MEP_BENCH;
# links mep_core like mep-editor-fold-test, since the editor benchmarks
# drive a real windowless Editor. Run through tools/bench.py / `just bench`.
if(NOT EMSCRIPTEN AND NOT WIN32)
    add_executable(mep-bench EXCLUDE_FROM_ALL src/bench/mep_bench_main.cpp src/bench/bench_core.cpp
        src/bench/bench_syntax.cpp src/bench/bench_editor.cpp src/bench/bench_project.cpp src/bench/bench_docs.cpp
        src/collab_crdt.cpp src/collab_session.cpp ${MEP_COLLAB_WEBSOCKET_SOURCE})
    target_link_libraries(mep-bench PRIVATE mep_core Threads::Threads)
    target_include_directories(mep-bench PRIVATE src)
    target_compile_definitions(mep-bench PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_compile_options(mep-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-bench PRIVATE ${MEP_SANITIZE_FLAGS})
    target_precompile_headers(mep-bench PRIVATE ${MEP_PCH_HEADERS})
    if(OpenSSL_FOUND)
        target_link_libraries(mep-bench PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()
    add_dependencies(tests mep-bench)
endif()

# "I pulled and my changes vanished": the regression test for a save
# overwriting a file that a `git pull` (or a rebase, a checkout, another
# editor) had rewritten under an open buffer, and for the buffer never
# being re-read afterwards. Drives a real Editor against real files and
# rewrites those files behind its back the way git does, so it links
# mep_core for the same reason mep-editor-fold-test above does -- the bug
# lived in the interaction between Buffer, SaveBuffer and the git panel,
# not in anything that could be re-extracted and tested in isolation.
if(NOT EMSCRIPTEN)
    add_executable(mep-editor-reload-test EXCLUDE_FROM_ALL src/editor_reload_test.cpp
        src/collab_crdt.cpp src/collab_session.cpp ${MEP_COLLAB_WEBSOCKET_SOURCE})
    target_link_libraries(mep-editor-reload-test PRIVATE mep_core)
    target_include_directories(mep-editor-reload-test PRIVATE src)
    target_compile_options(mep-editor-reload-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-editor-reload-test PRIVATE ${MEP_SANITIZE_FLAGS})
    # Same PCH as `mep` itself, same reason as mep-editor-fold-test.
    target_precompile_headers(mep-editor-reload-test PRIVATE ${MEP_PCH_HEADERS})
    if(OpenSSL_FOUND)
        target_link_libraries(mep-editor-reload-test PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()
    if(NOT WIN32)
        target_link_libraries(mep-editor-reload-test PRIVATE Threads::Threads)
    else()
        target_link_libraries(mep-editor-reload-test PRIVATE ws2_32)
    endif()
    add_dependencies(tests mep-editor-reload-test)
endif()

# WORKSPACES_PLAN.md Phase 12: pure-helper test (worktree dir derivation,
# porcelain parsing, name validation, session JSON round trip). Links only
# workspace_git.cpp, same windowless model as mep-html-doc-test above.
if(NOT EMSCRIPTEN)
    # Job teardown: every shape of child that used to leave a Job's
    # destructor blocked (see src/job_test.cpp's header). Windowless, so it
    # runs with the rest of `just test` rather than in test-gui.
    if(WIN32)
        add_executable(mep-job-test EXCLUDE_FROM_ALL src/job_win_test.cpp src/job.cpp src/vterm.cpp)
        target_compile_definitions(mep-job-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
        add_dependencies(mep-job-test mep-c-lsp)
    else()
        add_executable(mep-job-test EXCLUDE_FROM_ALL src/job_test.cpp src/job.cpp)
    endif()
    target_include_directories(mep-job-test PRIVATE src)
    target_compile_options(mep-job-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-job-test PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-job-test PRIVATE Threads::Threads)
    add_dependencies(tests mep-job-test)

    # The builtin ripgrep (project_search.h) and the in-process Job it runs as.
    add_executable(mep-project-search-test EXCLUDE_FROM_ALL src/project_search_test.cpp src/project_search.cpp
                   src/regex.cpp src/job.cpp)
    target_include_directories(mep-project-search-test PRIVATE src)
    target_compile_options(mep-project-search-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-project-search-test PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-project-search-test PRIVATE Threads::Threads)
    add_dependencies(tests mep-project-search-test)

    add_executable(mep-workspace-test EXCLUDE_FROM_ALL src/workspace_test.cpp src/workspace_git.cpp)
    target_include_directories(mep-workspace-test PRIVATE src)
    target_compile_options(mep-workspace-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-workspace-test PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-workspace-test)

    # The in-house git (src/git/, DEPENDENCY_REMOVAL_PLAN.md Phase 4),
    # cross-checked against the real git CLI -- a *test* dependency only:
    # it builds the scratch repositories and is the oracle. Also runs
    # status/log against this source tree (MEP_SOURCE_DIR) as a perf check.
    add_executable(mep-git-test EXCLUDE_FROM_ALL src/git/git_test.cpp ${MEP_GIT_SOURCES} src/deflate.cpp)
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
    add_executable(mep-model3d-doc-test EXCLUDE_FROM_ALL src/model3d_doc_test.cpp src/model3d_doc.cpp src/wav_doc.cpp src/deflate.cpp
        src/model3d_blend_import.cpp src/blend_file.cpp src/blend_scene.cpp src/zstd_decode.cpp
        src/png_codec.cpp src/jpeg_codec.cpp src/bmp_codec.cpp src/gif_codec.cpp src/image_codec.cpp
        ${MEP_GFX_NATIVE_SOURCES})
    # Own copy of mep.gfx.model_read_util's FILE_SET -- same reasoning as
    # mep_add_gfx_native_smoke's targets above.
    target_sources(mep-model3d-doc-test PUBLIC FILE_SET CXX_MODULES FILES src/gfx/model_read_util.cppm)
    target_include_directories(mep-model3d-doc-test PRIVATE src)
    target_compile_definitions(mep-model3d-doc-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    if(APPLE)
        target_link_libraries(mep-model3d-doc-test PRIVATE OpenGL::GL "-framework Cocoa" "-framework AudioToolbox" Threads::Threads)
    elseif(WIN32)
        target_link_libraries(mep-model3d-doc-test PRIVATE OpenGL::GL user32 gdi32 winmm)
    else()
        target_link_libraries(mep-model3d-doc-test PRIVATE X11::X11 ${CMAKE_DL_LIBS})
    endif()
    if(NOT WIN32 AND NOT APPLE)
        target_link_libraries(mep-model3d-doc-test PRIVATE Threads::Threads m ALSA::ALSA)
    endif()
    target_compile_options(mep-model3d-doc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-model3d-doc-test PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-model3d-doc-test)
endif()

# The in-house .blend reader (blend_file.cpp: header/blocks/SDNA,
# blend_scene.cpp: meshes/materials/transforms) and the zstd decoder
# compressed .blend files need. Pure CPU, links nothing but its own
# sources; reads the committed fixtures under test/fixtures/.
add_executable(mep-blend-import-test EXCLUDE_FROM_ALL src/blend_import_test.cpp src/blend_file.cpp src/blend_scene.cpp
    src/zstd_decode.cpp src/deflate.cpp)
target_include_directories(mep-blend-import-test PRIVATE src)
target_compile_definitions(mep-blend-import-test PRIVATE MEP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(mep-blend-import-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
target_link_options(mep-blend-import-test PRIVATE ${MEP_SANITIZE_FLAGS})
add_dependencies(tests mep-blend-import-test)

# Collaboration's WebSocket handshake needs SHA-1.  OpenSSL is the one
# deliberate native-only dependency permitted for secure transport support;
# the framing, session protocol, and relay remain mep's own C++ code.
if(NOT EMSCRIPTEN)
    # OpenSSL itself is detected much earlier (see the MEP_COLLAB_WEBSOCKET_SOURCE
    # block above mep_core): several test targets below `mep` need to know
    # which of the two transport sources they are linking before this point
    # in the file is reached.
    target_sources(mep PRIVATE src/collab_crdt.cpp src/collab_session.cpp ${MEP_COLLAB_WEBSOCKET_SOURCE})
    if(OpenSSL_FOUND)
        target_link_libraries(mep PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()
    if(WIN32)
        # collab_websocket.cpp's own winsock half (and the stub's absence
        # of one) still leaves CollabSession needing the socket library
        # on this platform.
        target_link_libraries(mep PRIVATE ws2_32)
    endif()
endif()

# The collaboration relay and its tests, which exist only when there is a
# real transport to build them against -- unlike `mep` above, none of them
# has a useful meaning linked against the stub.
if(NOT EMSCRIPTEN AND OpenSSL_FOUND)
    add_executable(mep-collabd src/collab_relay.cpp src/collab_websocket.cpp)
    target_include_directories(mep-collabd PRIVATE src)
    target_compile_options(mep-collabd PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-collabd PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-collabd PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    if(NOT WIN32)
        target_link_libraries(mep-collabd PRIVATE Threads::Threads)
    else()
        target_link_libraries(mep-collabd PRIVATE ws2_32)
    endif()
    add_executable(mep-collab-crdt-test EXCLUDE_FROM_ALL src/collab_crdt_test.cpp src/collab_crdt.cpp)
    target_include_directories(mep-collab-crdt-test PRIVATE src)
    target_compile_options(mep-collab-crdt-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-collab-crdt-test PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-collab-crdt-test)
    # CRDT_PERFORMANCE_PLAN.md Phase 1: persistent benchmarks (`just
    # bench`), not part of `just test` -- these write timed results to
    # bench_results/history.jsonl rather than asserting pass/fail.
    add_executable(mep-crdt-bench EXCLUDE_FROM_ALL src/text_crdt_bench.cpp src/collab_crdt.cpp)
    target_include_directories(mep-crdt-bench PRIVATE src)
    target_compile_options(mep-crdt-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-crdt-bench PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-crdt-bench)
    # How fast a :terminal pane swallows child output (src/vterm_bench.cpp
    # -- the scrolling path is what a chatty child spends mep's main
    # thread on).
    add_executable(mep-vterm-bench EXCLUDE_FROM_ALL src/vterm_bench.cpp src/vterm.cpp)
    target_include_directories(mep-vterm-bench PRIVATE src)
    target_compile_options(mep-vterm-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-vterm-bench PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-vterm-bench)

    add_executable(mep-buffer-bench EXCLUDE_FROM_ALL src/text_buffer_bench.cpp)
    target_include_directories(mep-buffer-bench PRIVATE src)
    target_compile_options(mep-buffer-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-buffer-bench PRIVATE ${MEP_SANITIZE_FLAGS})
    add_dependencies(tests mep-buffer-bench)
    # Links only against `lua` (not mep_core/editor.cpp) -- see the bench
    # file's own top comment for why a bare lua_State is enough to measure
    # the mep.on_frame dispatch cost this guards (FIX_PERFORMANCE_ISSUES).
    add_executable(mep-lua-frame-hook-bench EXCLUDE_FROM_ALL src/lua_frame_hook_bench.cpp)
    target_include_directories(mep-lua-frame-hook-bench PRIVATE src)
    target_compile_options(mep-lua-frame-hook-bench PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-lua-frame-hook-bench PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-lua-frame-hook-bench PRIVATE lua)
    add_dependencies(tests mep-lua-frame-hook-bench)
    add_executable(mep-collab-session-test EXCLUDE_FROM_ALL src/collab_session_test.cpp src/collab_session.cpp src/collab_crdt.cpp src/collab_websocket.cpp src/text_diff.cpp)
    # This target deliberately doesn't link mep_core (see collab_session.cpp's
    # own decoupling comment), so it needs its own copy of mep.diff's
    # interface FILE_SET rather than inheriting mep_core's.
    target_sources(mep-collab-session-test PUBLIC FILE_SET CXX_MODULES FILES src/text_diff.cppm)
    target_include_directories(mep-collab-session-test PRIVATE src)
    target_compile_options(mep-collab-session-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
    target_link_options(mep-collab-session-test PRIVATE ${MEP_SANITIZE_FLAGS})
    target_link_libraries(mep-collab-session-test PRIVATE OpenSSL::SSL OpenSSL::Crypto)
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
        add_executable(mep-agent-rpc-test EXCLUDE_FROM_ALL src/agent_rpc_test.cpp)
        target_include_directories(mep-agent-rpc-test PRIVATE src)
        target_compile_options(mep-agent-rpc-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-agent-rpc-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-agent-rpc-test PRIVATE Threads::Threads)
        add_dependencies(tests mep-agent-rpc-test)

        # WORKSPACES_PLAN.md Phase 10's other half: session *restore*, which
        # only exists in a second process reading the first one's session
        # file, so it needs two real mep instances rather than one. Same
        # spawn-and-drive shape and harness as mep-agent-rpc-test above; run
        # by hand the same way: `./mep-session-restore-test ./mep`. Links
        # workspace_git.cpp for WorkspaceStatePath, so the test looks for the
        # session file where mep actually writes it instead of rebuilding
        # that slug-and-hash convention by hand.
        add_executable(mep-session-restore-test EXCLUDE_FROM_ALL src/session_restore_test.cpp src/workspace_git.cpp)
        target_include_directories(mep-session-restore-test PRIVATE src)
        target_compile_options(mep-session-restore-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-session-restore-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-session-restore-test PRIVATE Threads::Threads)
        add_dependencies(tests mep-session-restore-test)

        # Part D.5: the same "spawn a real mep and drive its socket" shape,
        # for the sketcher's whole stack -- RPC dispatch, the Editor
        # methods the keyboard also calls, the solver, and back out as
        # JSON. Run by hand the same way:
        # `./mep-cad-sketch-live-test ./mep`.
        add_executable(mep-cad-sketch-live-test EXCLUDE_FROM_ALL src/cad_sketch_live_test.cpp)
        target_include_directories(mep-cad-sketch-live-test PRIVATE src)
        target_compile_options(mep-cad-sketch-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-cad-sketch-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-cad-sketch-live-test PRIVATE Threads::Threads)
        add_dependencies(tests mep-cad-sketch-live-test)

        # Part F.5: the CAD part pane, driven through a live mep's agent
        # socket. Same shape and same requirement as the sketcher's live
        # test above: `./mep-cad-live-test ./mep`.
        add_executable(mep-viewer-live-test EXCLUDE_FROM_ALL src/viewer_live_test.cpp)
        target_include_directories(mep-viewer-live-test PRIVATE src)
        target_compile_options(mep-viewer-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-viewer-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-viewer-live-test PRIVATE Threads::Threads)
        add_dependencies(tests mep-viewer-live-test)

        # :qa! really ends the process -- the shutdown-hang regression
        # test (see the file's own header). Same shape and requirement as
        # the live tests above: `./mep-quit-live-test ./mep`.
        add_executable(mep-quit-live-test EXCLUDE_FROM_ALL src/quit_live_test.cpp)
        target_include_directories(mep-quit-live-test PRIVATE src)
        target_compile_options(mep-quit-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-quit-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-quit-live-test PRIVATE Threads::Threads)
        add_dependencies(tests mep-quit-live-test)

        # The MCP bridge end to end: spawns a real mep and a real mep-mcp
        # wrapping it, and drives the bridge over its stdio transport the
        # way an MCP client does. `./mep-mcp-live-test ./mep` (finds
        # ./mep-mcp beside it, so build that target too).
        add_executable(mep-mcp-live-test EXCLUDE_FROM_ALL src/mcp_live_test.cpp)
        target_include_directories(mep-mcp-live-test PRIVATE src)
        target_compile_options(mep-mcp-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-mcp-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-mcp-live-test PRIVATE Threads::Threads)
        add_dependencies(mep-mcp-live-test mep-mcp)
        add_dependencies(tests mep-mcp-live-test)

add_executable(mep-cad-live-test EXCLUDE_FROM_ALL src/cad_live_test.cpp)
        target_include_directories(mep-cad-live-test PRIVATE src)
        target_compile_options(mep-cad-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-cad-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-cad-live-test PRIVATE Threads::Threads)
        add_dependencies(tests mep-cad-live-test)

add_executable(mep-cad-fem-api-live-test EXCLUDE_FROM_ALL src/cad_fem_api_live_test.cpp src/cad_fem_methods.cpp)
        target_include_directories(mep-cad-fem-api-live-test PRIVATE src)
        target_compile_options(mep-cad-fem-api-live-test PRIVATE ${MEP_STRICT_FLAGS} ${MEP_SANITIZE_FLAGS})
        target_link_options(mep-cad-fem-api-live-test PRIVATE ${MEP_SANITIZE_FLAGS})
        target_link_libraries(mep-cad-fem-api-live-test PRIVATE Threads::Threads)
        add_dependencies(tests mep-cad-fem-api-live-test)

    endif()
endif()

# `mep-amalgam`: the exact same application as `mep`, but built from one
# generated translation unit (tools/amalgamate.cpp, built as the
# mep-amalgamate host tool, concatenates every
# module + the collaboration subsystem + the embedded font/query data,
# in dependency order, with a handful of same-named-but-unrelated symbols
# disambiguated -- see that tool's own comment) instead of mep_core +
# main.cpp as separate translation units. Not part of the default `all`
# target -- opt in with `cmake --build . --target mep-amalgam` when the
# single-file build is actually wanted; every other target already gets
# mep_core's fast incremental-compile benefit. Not defined on Windows:
# the generated file embeds the X11 backend (backend_native.cpp), which
# has no Windows counterpart in the amalgamation.
if(NOT EMSCRIPTEN AND NOT WIN32)
    set(MEP_AMALGAM_SRC "${CMAKE_BINARY_DIR}/generated/mep_amalgam.cpp")
    file(GLOB MEP_AMALGAM_DEPS "${CMAKE_SOURCE_DIR}/src/*.h" "${CMAKE_SOURCE_DIR}/src/*.cpp")
    add_custom_command(
        OUTPUT "${MEP_AMALGAM_SRC}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/generated"
        COMMAND mep-amalgamate "${CMAKE_SOURCE_DIR}/src" "${MEP_AMALGAM_SRC}"
        DEPENDS mep-amalgamate ${MEP_AMALGAM_DEPS}
        COMMENT "Generating single-file amalgamated build (tools/amalgamate.cpp)"
        VERBATIM
    )
    # A plain source file (not mep_core, which would duplicate-define every
    # symbol the generated file already embeds): the same external
    # libraries mep_core links against, plus OpenSSL for the collaboration
    # subsystem's SHA-1, since that's folded into the generated file too.
    add_executable(mep-amalgam EXCLUDE_FROM_ALL "${MEP_AMALGAM_SRC}")
    target_include_directories(mep-amalgam PRIVATE src)
    if(APPLE)
        # Note: the amalgamated source embeds the X11 backend_native.cpp
        # (tools/amalgamate.cpp folds in src/*.cpp, not the .mm), so this
        # target isn't actually buildable on macOS -- linked against the
        # mac frameworks anyway so configuring doesn't trip over the
        # Linux-only X11::X11 target. It's EXCLUDE_FROM_ALL either way.
        target_link_libraries(mep-amalgam PRIVATE OpenGL::GL "-framework Cocoa" "-framework AudioToolbox" lua tree_sitter ${TS_GRAMMAR_LIBS} OpenSSL::SSL OpenSSL::Crypto)
    else()
        target_link_libraries(mep-amalgam PRIVATE X11::X11 lua tree_sitter ${TS_GRAMMAR_LIBS} OpenSSL::SSL OpenSSL::Crypto)
    endif()
    target_link_libraries(mep-amalgam PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    if(NOT APPLE)
        target_link_libraries(mep-amalgam PRIVATE ALSA::ALSA)
    endif()
endif()

if(EMSCRIPTEN)
    set(CMAKE_EXECUTABLE_SUFFIX ".html")
    target_link_options(mep PRIVATE
        # WebGL 2 (GLES 3): gl_shader.cpp's shaders are "#version 300 es"
        # and backend_native_emscripten.cpp asks for a version-2 context,
        # which Emscripten's GL library only supports when linked for it.
        # (Before these flags the GLFW-era build got a WebGL 1 context,
        # every shader failed to compile and the page stayed blank.)
        "-sMAX_WEBGL_VERSION=2"
        "-sMIN_WEBGL_VERSION=2"
        "-sFULL_ES3=1"
        # No -sASYNCIFY: src/editor.cpp's file-bridge calls use synchronous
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
        mep-test-runner-test
        mep-job-test mep-project-search-test mep-cad-math-test mep-cad-predicates-test mep-cad-nurbs-test
        mep-cad-curve-test mep-cad-surface-test mep-cad-mass-test mep-cad-topology-test mep-cad-intersect-test
        mep-cad-boolean-test mep-cad-sketch-test mep-cad-feature-test mep-cad-modify-test mep-cad-pattern-test
        mep-cad-assembly-test mep-cad-doc-test mep-cad-step-test mep-cad-exchange-test mep-fem-mesh-test
        mep-fem-movie-test mep-num-sparse-test mep-fem-test mep-html-doc-test mep-svg-raster-test
        mep-web-ladder-test mep-math-tex-test mep-org-doc-test mep-mepml-doc-test mep-mepml-format-test mep-mepml-style-test
        mep-mepml-ts-test mep-mepml-convert-test mep-org-lsp-test mep-mepml-lsp-test mep-python-lsp-test
        mep-cpp-lsp-test mep-r-lsp-test mep-c-lsp-test mep-maxima-lsp-test mep-lisp-lsp-test mep-bash-lsp-test mep-sql-lsp-test mep-sql-format-test mep-nix-format-test mep-nix-lsp-test mep-ocaml-lsp-test mep-ocaml-format-test mep-apl-lsp-test mep-apl-format-test mep-ruby-lsp-test mep-ruby-format-test mep-vb-lsp-test mep-vb-format-test mep-php-lsp-test mep-php-format-test mep-perl-lsp-test mep-perl-format-test mep-swift-lsp-test mep-swift-format-test mep-pascal-lsp-test mep-pascal-format-test mep-haskell-lsp-test mep-dart-lsp-test mep-ada-lsp-test mep-objc-lsp-test mep-prolog-lsp-test mep-cobol-lsp-test mep-cobol-format-test mep-nim-lsp-test mep-nim-format-test mep-java-lsp-test mep-java-format-test mep-kotlin-lsp-test mep-kotlin-format-test mep-zig-lsp-test mep-zig-format-test mep-rust-lsp-test mep-rust-vocab-test mep-rust-format-test mep-rust-parse-test mep-go-lsp-test mep-go-format-test mep-gap-lsp-test mep-gap-format-test mep-julia-parse-test mep-julia-lsp-test mep-julia-format-test mep-tcl-lsp-test mep-tcl-format-test mep-octave-lsp-test mep-octave-format-test mep-fish-lsp-test mep-fish-format-test mep-fortran-lsp-test mep-fortran-format-test mep-scheme-lsp-test mep-scheme-format-test mep-lua-lsp-test mep-lua-format-test mep-js-parse-test mep-js-format-test mep-js-lsp-test mep-vterm-test mep-term-run-timer-test mep-spell-test
        mep-indent-test mep-treesitter-test mep-python-format-test mep-python-doc-format-test mep-r-format-test mep-cpp-format-test
        mep-maxima-format-test mep-notebook-doc-test mep-sheet-view-test mep-office-rtf-test mep-workspace-test mep-git-test mep-fold-test
        mep-editor-fold-test mep-editor-reload-test mep-editor-text-object-test mep-editor-block-settings-test mep-model3d-doc-test mep-blend-import-test mep-image-procgen-test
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
    foreach(t IN LISTS MEP_CTEST_TARGETS)
        # if(TARGET): a few of these are platform-gated above.
        if(TARGET ${t})
            mep_test_area(${t} area)
            add_test(NAME ${t} COMMAND ${t})
            set_tests_properties(${t} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "unit;${area}")
        endif()
    endforeach()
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
