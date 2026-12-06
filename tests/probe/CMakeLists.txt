add_executable(test_probe test_probe.c)
target_link_libraries(test_probe PRIVATE bashwin_warnings)

if(WIN32)
    target_link_libraries(test_probe PRIVATE kernel32)
    if(MINGW)
        # MinGW 需显式选择宽字符 CRT 入口。
        target_link_options(test_probe PRIVATE -municode)
    endif()
endif()

# M0 即在每个平台实际运行探针，而不只是验证编译。
add_test(NAME probe_args COMMAND test_probe --dump-args "" "a b" "中文")
set_tests_properties(probe_args PROPERTIES PASS_REGULAR_EXPRESSION "ARG\\[2\\]=e4b8ade69687")

add_test(NAME probe_env COMMAND test_probe --dump-env BASHWIN_PROBE_SMOKE)
set_tests_properties(probe_env PROPERTIES
    ENVIRONMENT "BASHWIN_PROBE_SMOKE=probe"
    PASS_REGULAR_EXPRESSION "ENV:BASHWIN_PROBE_SMOKE=probe")

add_test(NAME probe_cwd COMMAND test_probe --dump-cwd)
set_tests_properties(probe_cwd PROPERTIES PASS_REGULAR_EXPRESSION "CWD=.+")
add_test(NAME probe_early_close COMMAND test_probe --early-close)
add_test(NAME probe_sleep COMMAND test_probe --sleep-ms 1)
add_test(NAME probe_write_bytes COMMAND test_probe --write-bytes 8 65)
set_tests_properties(probe_write_bytes PROPERTIES PASS_REGULAR_EXPRESSION "AAAAAAAA")
add_test(NAME probe_grandchild COMMAND test_probe --spawn-grandchild 1
    "${CMAKE_CURRENT_BINARY_DIR}/test_probe-grandchild.pid")
set_tests_properties(probe_grandchild PROPERTIES
    PASS_REGULAR_EXPRESSION "GRANDCHILD=[0-9]+")

set_tests_properties(probe_args probe_env probe_cwd probe_early_close
    probe_sleep probe_write_bytes probe_grandchild PROPERTIES TIMEOUT 10)
