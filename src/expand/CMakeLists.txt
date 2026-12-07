add_library(bashwin_pattern STATIC bw_glob.c bw_regex.c)
target_include_directories(bashwin_pattern PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(bashwin_pattern PUBLIC bashwin_base bashwin_pal bashwin_warnings)

add_library(bashwin_expand STATIC bw_arith.c bw_expand.c)
target_include_directories(bashwin_expand PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(bashwin_expand PUBLIC bashwin_pattern bashwin_frontend bashwin_warnings)
if(RAWBASH_BUILD_TESTS)
    add_executable(test_expand "${PROJECT_SOURCE_DIR}/tests/unit/test_expand.c")
    target_link_libraries(test_expand PRIVATE bashwin_expand)
    add_test(NAME test_expand COMMAND test_expand)
    set_tests_properties(test_expand PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")

endif()
