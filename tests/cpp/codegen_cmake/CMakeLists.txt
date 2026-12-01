cmake_minimum_required(VERSION 3.30.3)
project(sharedbox_codegen_cmake LANGUAGES C CXX)

# TYPES_DIR holds app_types.py, which tests/test_codegen_cli.py writes and edits.
find_package(Python COMPONENTS Interpreter REQUIRED)
find_package(sharedbox CONFIG REQUIRED)

add_executable(app app.c)
set_target_properties(app PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
sharedbox_generate_header(app
    HEADER app_types.h
    TYPES app_types:Settings
    PYTHONPATH ${TYPES_DIR})
