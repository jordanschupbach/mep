# C-only targets stay usable with no C++ compiler. Optional mixed tools
# and tests retain a target for subsequent target_* configuration calls.
# TinyCC also compiles their C translation units in mep-c-objects.
set(MEP_PURE_C_STUB "${CMAKE_SOURCE_DIR}/src/pure_c/cxx_target_stub.c")

# Splits ARGN into C++ sources (out_cxx) and everything else (out_rest).
function(_mep_pure_c_split out_rest out_cxx)
    set(rest "")
    set(cxx "")
    foreach(arg IN LISTS ARGN)
        if(arg MATCHES "\\.(cpp|cc|cxx|mm|cppm)$")
            list(APPEND cxx "${arg}")
        else()
            if(CMAKE_C_COMPILER_ID STREQUAL "TinyCC" AND arg MATCHES "^src/(fish_.*|csharp_.*|julia_tokenize)[.]c$"
               AND NOT arg STREQUAL "src/csharp_lsp_bcl.c") # generated UTF-8 vocabulary
                mep_tcc_source(arg "${arg}")
            endif()
            list(APPEND rest "${arg}")
        endif()
    endforeach()
    set(${out_rest} "${rest}" PARENT_SCOPE)
    set(${out_cxx} "${cxx}" PARENT_SCOPE)
endfunction()

function(_mep_pure_c_log target)
    foreach(src IN LISTS ARGN)
        file(APPEND "${MEP_PURE_C_METER}" "${target}\t${src}\n")
    endforeach()
endfunction()

function(add_library name)
    if(ARGC GREATER 1 AND ARGV1 MATCHES "^(IMPORTED|ALIAS|INTERFACE)$")
        _add_library(${ARGV})
        return()
    endif()
    _mep_pure_c_split(rest cxx ${ARGN})
    if(cxx)
        _mep_pure_c_log(${name} ${cxx})
    endif()
    # A library left with nothing to compile still needs a source.
    set(has_source FALSE)
    foreach(arg IN LISTS rest)
        if(arg MATCHES "\\.(c|m|h)$" OR arg MATCHES "^\\$<")
            set(has_source TRUE)
        endif()
    endforeach()
    if(NOT has_source)
        list(APPEND rest "${MEP_PURE_C_STUB}")
    endif()
    _add_library(${name} ${rest})
endfunction()

function(add_executable name)
    if(ARGC GREATER 1 AND ARGV1 MATCHES "^(IMPORTED|ALIAS)$")
        _add_executable(${ARGV})
        return()
    endif()
    _mep_pure_c_split(rest cxx ${ARGN})
    if(name STREQUAL "mep")
        if(cxx)
            _mep_pure_c_log(mep ${cxx})
        endif()
        _add_executable(mep ${rest})
    elseif(cxx)
        # A C++ tool, server or test: not part of the pure-C build.
        # Compile the C half of mixed targets in TinyCC's compile-only
        # check. Keep the original include paths and definitions, and never
        # try to link or register these incomplete programs as tests.
        if(CMAKE_C_COMPILER_ID STREQUAL "TinyCC" AND "${rest}" MATCHES "[.]c(;|$)")
            list(REMOVE_ITEM rest EXCLUDE_FROM_ALL WIN32 MACOSX_BUNDLE)
            _add_library(${name} OBJECT EXCLUDE_FROM_ALL ${rest})
        else()
            _add_executable(${name} EXCLUDE_FROM_ALL "${MEP_PURE_C_STUB}")
        endif()
        set_property(GLOBAL APPEND PROPERTY MEP_PURE_C_SKIPPED_TARGETS ${name})
    else()
        _add_executable(${name} ${rest})
    endif()
endfunction()

# target_sources() can add C++ to a target after the fact; filter it the
# same way (only for targets that really build: mep and the libraries).
function(target_sources name)
    get_property(skipped GLOBAL PROPERTY MEP_PURE_C_SKIPPED_TARGETS)
    if(name IN_LIST skipped)
        return()
    endif()
    _mep_pure_c_split(rest cxx ${ARGN})
    if(cxx)
        _mep_pure_c_log(${name} ${cxx})
    endif()
    _target_sources(${name} ${rest})
endfunction()

# Configure checks written for C++: answer them in C or as "no".
include(CheckCCompilerFlag)
macro(check_cxx_compiler_flag flag var)
    check_c_compiler_flag("${flag}" ${var})
endmacro()
macro(check_cxx_source_compiles src var)
    set(${var} FALSE)
endmacro()
