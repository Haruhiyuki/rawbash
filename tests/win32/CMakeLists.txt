if(WIN32)
    add_executable(test_win32_e2e test_win32_e2e.c)
    target_link_libraries(test_win32_e2e PRIVATE bashwin_warnings kernel32)
    target_compile_definitions(test_win32_e2e PRIVATE
        BASH_EXE_PATH="$<TARGET_FILE:bash>"
        PROBE_EXE_PATH="$<TARGET_FILE:test_probe>")
    add_dependencies(test_win32_e2e bash test_probe)
    add_test(NAME test_win32_e2e COMMAND test_win32_e2e)
    set_tests_properties(test_win32_e2e PROPERTIES TIMEOUT 90)
endif()
