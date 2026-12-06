add_library(bashwin_runtime STATIC
    bw_vars.c bw_shell.c bw_expand_bridge.c bw_redir.c bw_cond.c bw_pipeline.c bw_exec.c
)
target_link_libraries(bashwin_runtime PUBLIC bashwin_base bashwin_pal bashwin_frontend bashwin_expand bashwin_lineedit bashwin_warnings)
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(bashwin_runtime PRIVATE /experimental:c11atomics)
endif()
if(BASHWIN_BUILD_TESTS)
    add_executable(test_runtime "${PROJECT_SOURCE_DIR}/tests/unit/test_runtime.c")
    target_link_libraries(test_runtime PRIVATE bashwin_runtime)
    add_dependencies(test_runtime test_probe)
    add_test(NAME test_runtime COMMAND test_runtime $<TARGET_FILE:test_probe>)
    set_tests_properties(test_runtime PROPERTIES TIMEOUT 30)
endif()
