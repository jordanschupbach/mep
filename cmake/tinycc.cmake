# TinyCC does not select C11 or emit Ninja dependencies by default.
set(CMAKE_DEPFILE_FLAGS_C "-MD -MF <DEP_FILE>")
add_compile_options(-std=c11)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# Write the archive index in the same pass instead of running ranlib,
# which otherwise rewrites the entire archive after each edit.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(CMAKE_C_ARCHIVE_CREATE "<CMAKE_AR> qcs <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_C_ARCHIVE_FINISH "")
endif()

# Use target include paths for headers. Passing the whole Nix shell's
# -isystem list to every invocation makes tcc probe dozens of unrelated
# directories before its own standard headers. Keep runtime library paths.
if(DEFINED ENV{NIX_LDFLAGS})
    separate_arguments(flags NATIVE_COMMAND "$ENV{NIX_LDFLAGS}")
    foreach(flag IN LISTS flags)
        if(flag MATCHES "^-L(.+)")
            add_link_options("${flag}" "-Wl,-rpath,${CMAKE_MATCH_1}")
        endif()
    endforeach()
endif()

# The same source may appear in several targets. Collect the inputs first
# so one Python process can lower all the literals. Ninja's restat and the
# script's content comparison keep unrelated objects up to date on edits.
function(mep_tcc_source out src)
    get_filename_component(name "${src}" NAME)
    set_property(GLOBAL APPEND PROPERTY MEP_TCC_INPUTS "${PROJECT_SOURCE_DIR}/${src}")
    set(${out} "${CMAKE_CURRENT_BINARY_DIR}/generated/tcc/${name}" PARENT_SCOPE)
endfunction()

function(mep_tcc_generate)
    get_property(inputs GLOBAL PROPERTY MEP_TCC_INPUTS)
    if(NOT inputs)
        return()
    endif()
    list(REMOVE_DUPLICATES inputs)
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/generated/tcc")
    set(outputs "")
    foreach(src IN LISTS inputs)
        get_filename_component(name "${src}" NAME)
        list(APPEND outputs "${dir}/${name}")
    endforeach()
    set(script "${PROJECT_SOURCE_DIR}/scripts/tcc_literals.py")
    add_custom_command(OUTPUT ${outputs}
        COMMAND Python3::Interpreter -S "${script}" --output-dir "${dir}" ${inputs}
        DEPENDS "${script}" ${inputs}
        COMMENT "Lowering Unicode literals for TinyCC" VERBATIM)
endfunction()
cmake_language(DEFER CALL mep_tcc_generate)
