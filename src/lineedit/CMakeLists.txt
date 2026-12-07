add_library(bashwin_lineedit STATIC bw_lineedit.c bw_complete.c)
target_link_libraries(bashwin_lineedit PUBLIC bashwin_base bashwin_pal bashwin_warnings)

if(RAWBASH_BUILD_TESTS)
    add_executable(test_lineedit "${PROJECT_SOURCE_DIR}/tests/unit/test_lineedit.c")
    target_link_libraries(test_lineedit PRIVATE bashwin_lineedit)
    add_test(NAME test_lineedit COMMAND test_lineedit)
    set_tests_properties(test_lineedit PROPERTIES TIMEOUT 20)
endif()
