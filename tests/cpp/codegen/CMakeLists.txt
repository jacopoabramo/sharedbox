cmake_minimum_required(VERSION 3.30.3)
project(sharedbox_codegen LANGUAGES C CXX)

# GENERATED_DIR holds codegen_types.h, which tests/test_codegen_c.py writes.
find_package(sharedbox CONFIG REQUIRED)

add_library(header_c OBJECT header.c)
target_include_directories(header_c PRIVATE ${GENERATED_DIR})
target_link_libraries(header_c PRIVATE sharedbox::headers)
set_target_properties(header_c PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)

add_library(header_cpp OBJECT header.cpp)
target_include_directories(header_cpp PRIVATE ${GENERATED_DIR})
target_link_libraries(header_cpp PRIVATE sharedbox::headers)
set_target_properties(header_cpp PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

add_executable(validate validate.c)
target_include_directories(validate PRIVATE ${GENERATED_DIR})
target_link_libraries(validate PRIVATE sharedbox::headers)
set_target_properties(validate PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)

add_executable(utf8_check utf8_check.c)
target_link_libraries(utf8_check PRIVATE sharedbox::headers)
set_target_properties(utf8_check PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)

add_executable(roundtrip roundtrip.cpp)
target_include_directories(roundtrip PRIVATE ${GENERATED_DIR})
target_link_libraries(roundtrip PRIVATE sharedbox::headers)
set_target_properties(roundtrip PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

add_library(wrong_type OBJECT EXCLUDE_FROM_ALL wrong_type.cpp)
target_include_directories(wrong_type PRIVATE ${GENERATED_DIR})
target_link_libraries(wrong_type PRIVATE sharedbox::headers)
set_target_properties(wrong_type PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

add_library(wrong_bool OBJECT EXCLUDE_FROM_ALL wrong_bool.cpp)
target_include_directories(wrong_bool PRIVATE ${GENERATED_DIR})
target_link_libraries(wrong_bool PRIVATE sharedbox::headers)
set_target_properties(wrong_bool PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

add_library(wrong_enum OBJECT EXCLUDE_FROM_ALL wrong_enum.cpp)
target_include_directories(wrong_enum PRIVATE ${GENERATED_DIR})
target_link_libraries(wrong_enum PRIVATE sharedbox::headers)
set_target_properties(wrong_enum PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

# Two headers that each define struct motor, linked into one program in both orders.
foreach(target odr_main odr_main_reversed)
  add_executable(${target} EXCLUDE_FROM_ALL odr_main.cpp)
  target_include_directories(${target} PRIVATE ${GENERATED_DIR})
  target_link_libraries(${target} PRIVATE sharedbox::headers)
  set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
endforeach()
target_sources(odr_main PRIVATE odr_a.cpp odr_b.cpp)
target_sources(odr_main_reversed PRIVATE odr_b.cpp odr_a.cpp)

add_library(brace OBJECT EXCLUDE_FROM_ALL brace.cpp)
target_include_directories(brace PRIVATE ${GENERATED_DIR})
target_link_libraries(brace PRIVATE sharedbox::headers)
set_target_properties(brace PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
