# find_package(sharedbox) from an installed sharedbox wheel: add the folder above this package's
# include folder, Path(sharedbox.get_include()).parent, to CMAKE_PREFIX_PATH.
get_filename_component(_sharedbox_include "${CMAKE_CURRENT_LIST_DIR}/../../../include" ABSOLUTE)
if(NOT TARGET sharedbox::headers)
    add_library(sharedbox::headers INTERFACE IMPORTED)
    set_target_properties(sharedbox::headers PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${_sharedbox_include}"
        INTERFACE_COMPILE_FEATURES cxx_std_20)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        include(CMakeFindDependencyMacro)
        find_dependency(Threads)
        set_property(TARGET sharedbox::headers APPEND PROPERTY INTERFACE_LINK_LIBRARIES rt Threads::Threads)
    elseif(WIN32)
        set_property(TARGET sharedbox::headers APPEND PROPERTY INTERFACE_LINK_LIBRARIES bcrypt)
    endif()
    # sharedbox_c.cpp is compiled into whatever links this, which needs CXX enabled; the included file checks.
    add_library(sharedbox::c INTERFACE IMPORTED)
    set_target_properties(sharedbox::c PROPERTIES
        INTERFACE_SOURCES "${_sharedbox_include}/sharedbox/sharedbox_c.cpp"
        INTERFACE_LINK_LIBRARIES sharedbox::headers)
endif()
unset(_sharedbox_include)
include("${CMAKE_CURRENT_LIST_DIR}/sharedbox-require-cxx.cmake")

# sharedbox_generate_header(<target> HEADER <name> TYPES <module:attr>... [PYTHONPATH <dir>...])
# Runs python -m sharedbox.codegen at build time into ${CMAKE_CURRENT_BINARY_DIR}/sharedbox_generated/,
# adds that folder to <target>'s include path and builds the header before <target>. The depfile
# names the types' modules, so editing one generates the header again.
function(sharedbox_generate_header target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "HEADER" "TYPES;PYTHONPATH")
    if(NOT Python_EXECUTABLE)
        message(FATAL_ERROR "sharedbox_generate_header needs Python_EXECUTABLE: call "
            "find_package(Python COMPONENTS Interpreter) first")
    endif()
    if(NOT arg_HEADER OR NOT arg_TYPES)
        message(FATAL_ERROR "sharedbox_generate_header needs HEADER and TYPES")
    endif()
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/sharedbox_generated")
    set(header "${dir}/${arg_HEADER}")
    set(env "")
    if(arg_PYTHONPATH)
        cmake_path(CONVERT "${arg_PYTHONPATH}" TO_NATIVE_PATH_LIST pythonpath)
        string(REPLACE ";" "$<SEMICOLON>" pythonpath "${pythonpath}")
        set(env "${CMAKE_COMMAND}" -E env "PYTHONPATH=${pythonpath}")
    endif()
    add_custom_command(
        OUTPUT "${header}"
        COMMAND ${env} "${Python_EXECUTABLE}" -m sharedbox.codegen ${arg_TYPES}
            -o "${header}" --depfile "${header}.d"
        DEPFILE "${header}.d"
        COMMENT "Generating ${arg_HEADER}"
        VERBATIM)
    string(MAKE_C_IDENTIFIER "${target}_${arg_HEADER}" generate)
    add_custom_target(${generate} DEPENDS "${header}")
    add_dependencies(${target} ${generate})
    # The header includes sharedbox/codegen.h, which a C target that does not link sharedbox::headers lacks.
    target_include_directories(${target} PRIVATE "${dir}"
        $<TARGET_PROPERTY:sharedbox::headers,INTERFACE_INCLUDE_DIRECTORIES>)
endfunction()
