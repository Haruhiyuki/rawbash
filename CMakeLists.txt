cmake_minimum_required(VERSION 3.20)
project(bash_win VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(BASHWIN_ENABLE_ASAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer (host builds)" OFF)
option(BASHWIN_BUILD_TESTS "Build unit and probe test targets" ON)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(bashwin_warnings INTERFACE)
if(MSVC)
    target_compile_options(bashwin_warnings INTERFACE /W4 /WX /utf-8 /D_CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(bashwin_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror)
    if(BASHWIN_ENABLE_ASAN AND NOT WIN32)
        target_compile_options(bashwin_warnings INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(bashwin_warnings INTERFACE -fsanitize=address,undefined)
    endif()
endif()

if(WIN32)
    target_compile_definitions(bashwin_warnings INTERFACE UNICODE _UNICODE WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
endif()

if(BASHWIN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests/probe)
endif()

add_subdirectory(src/base)
add_subdirectory(src/pal)
add_subdirectory(src/frontend)
add_subdirectory(src/expand)
add_subdirectory(src/lineedit)
