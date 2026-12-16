# TinyCC compiles a few sources from a preprocessed copy (cmake/tinycc.cmake,
# mep_tcc_source): wrap add_library/add_executable/target_sources so every
# target picks those copies up without each call site knowing.

function(_mep_tcc_sources out)
    set(rest "")
    foreach(arg IN LISTS ARGN)
        if(CMAKE_C_COMPILER_ID STREQUAL "TinyCC" AND arg MATCHES "^src/(fish_.*|csharp_.*|julia_tokenize)[.]c$"
           AND NOT arg STREQUAL "src/csharp_lsp_bcl.c") # generated UTF-8 vocabulary
            mep_tcc_source(arg "${arg}")
        endif()
        list(APPEND rest "${arg}")
    endforeach()
    set(${out} "${rest}" PARENT_SCOPE)
endfunction()

function(add_library name)
    if(ARGC GREATER 1 AND ARGV1 MATCHES "^(IMPORTED|ALIAS|INTERFACE)$")
        _add_library(${ARGV})
        return()
    endif()
    _mep_tcc_sources(rest ${ARGN})
    _add_library(${name} ${rest})
endfunction()

function(add_executable name)
    if(ARGC GREATER 1 AND ARGV1 MATCHES "^(IMPORTED|ALIAS)$")
        _add_executable(${ARGV})
        return()
    endif()
    _mep_tcc_sources(rest ${ARGN})
    _add_executable(${name} ${rest})
endfunction()

function(target_sources name)
    _mep_tcc_sources(rest ${ARGN})
    _target_sources(${name} ${rest})
endfunction()
