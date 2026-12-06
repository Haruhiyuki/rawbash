if(NOT WIN32)
    find_program(GNU_BASH_EXE NAMES bash HINTS /opt/homebrew/bin /usr/local/bin)
    if(GNU_BASH_EXE)
        execute_process(COMMAND "${GNU_BASH_EXE}" --version
            RESULT_VARIABLE bash_version_result
            OUTPUT_VARIABLE bash_version_output
            ERROR_QUIET)
        if(bash_version_result EQUAL 0 AND
           bash_version_output MATCHES "GNU bash, version ([0-9]+)\\.")
            if(CMAKE_MATCH_1 GREATER_EQUAL 5)
                add_test(NAME difftest_gnu_bash
                    COMMAND "${GNU_BASH_EXE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/run_difftest.sh"
                        "$<TARGET_FILE:bash>" "${GNU_BASH_EXE}" "$<TARGET_FILE:test_probe>")
                set_tests_properties(difftest_gnu_bash PROPERTIES TIMEOUT 600)
            endif()
        endif()
    endif()
endif()
