add_library(bashwin_base STATIC
    bw_arena.c
    bw_strbuf.c
    bw_map.c
    bw_utf8.c
)
target_include_directories(bashwin_base PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(bashwin_base PUBLIC bashwin_warnings)
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(bashwin_base PRIVATE /experimental:c11atomics)
endif()

if(BASHWIN_BUILD_TESTS)
    add_executable(test_base "${PROJECT_SOURCE_DIR}/tests/unit/test_base.c")
    target_link_libraries(test_base PRIVATE bashwin_base)
    add_test(NAME test_base COMMAND test_base)
endif()
