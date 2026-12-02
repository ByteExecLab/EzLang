cmake_minimum_required(VERSION 3.31)
project(ezlang)

set(CMAKE_CXX_STANDARD 20)

option(EZLANG_STATIC "Link ezlang fully statically (requires compatible system libraries)" OFF)
option(EZLANG_BUILD_EXAMPLES "Build host embedding examples" ON)
option(EZLANG_BUILD_SMOKE_TESTS "Build embedding smoke tests" ON)

set(EZLANG_CORE_SOURCES
        Tokenizer.cpp
        Tokenizer.h
        Interpreter.cpp
        Interpreter.h
        Stack.cpp
        Stack.h
        Common.h
        Loader.cpp
        Loader.h
        bytecode.h
        vm.h
        vm.cpp
        compiler.cpp
        compiler.h
        Utils.cpp
        Utils.h
        std/StdIo.cpp
        std/StdIo.h
        std/platform_io.h
        std/platfrom_io.cpp
        EzEngine.cpp
        EzEngine.h
        EzRuntime.cpp
        EzRuntime.h
        EzError.h)

add_library(ezlang_core STATIC ${EZLANG_CORE_SOURCES})
target_include_directories(ezlang_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(ezlang main.cpp)
target_link_libraries(ezlang PRIVATE ezlang_core)

set(EZLANG_EMBED_EXAMPLES
        embed_basic
        embed_modules
        embed_sandbox
        embed_values)

if (EZLANG_BUILD_EXAMPLES)
    foreach (example_name IN LISTS EZLANG_EMBED_EXAMPLES)
        add_executable(ezlang_${example_name} examples/${example_name}.cpp)
        target_link_libraries(ezlang_${example_name} PRIVATE ezlang_core)
    endforeach ()
endif ()

if (EZLANG_BUILD_SMOKE_TESTS)
    enable_testing()

    add_executable(ezlang_embed_smoke tests/embed_smoke.cpp)
    target_link_libraries(ezlang_embed_smoke PRIVATE ezlang_core)

    add_test(NAME ezlang_embed_smoke COMMAND ezlang_embed_smoke)

    # Focused tests for EzRuntime: pcallWord/pcallInitialize and runtime limits.
    add_executable(ezlang_runtime_tests tests/runtime_tests.cpp)
    target_link_libraries(ezlang_runtime_tests PRIVATE ezlang_core)

    add_test(NAME ezlang_runtime_tests COMMAND ezlang_runtime_tests)
endif ()

function(ezlang_apply_platform_linking target_name)
    if (WIN32)
        if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            # Keep the C++ runtime self-contained, but avoid a fully static link
            # by default: some MinGW distributions ship a UCRT-built
            # libwinpthread.a that cannot be linked against their msvcrt CRT.
            # Link libwinpthread dynamically and copy its DLL next to the
            # executable so it still runs without the toolchain on PATH.
            target_link_options(${target_name} PRIVATE -static-libstdc++ -static-libgcc)

            if (EZLANG_STATIC)
                target_link_options(${target_name} PRIVATE -static)
            else ()
                get_filename_component(_ezlang_compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
                set(_ezlang_winpthread_dll "${_ezlang_compiler_dir}/libwinpthread-1.dll")
                if (EXISTS "${_ezlang_winpthread_dll}")
                    add_custom_command(TARGET ${target_name} POST_BUILD
                            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            "${_ezlang_winpthread_dll}"
                            "$<TARGET_FILE_DIR:${target_name}>")
                endif ()
            endif ()
        endif ()
    elseif (UNIX)
        if (EZLANG_STATIC)
            target_link_options(${target_name} PRIVATE -static)
        endif ()
    endif ()
endfunction()

ezlang_apply_platform_linking(ezlang)

if (EZLANG_BUILD_EXAMPLES)
    foreach (example_name IN LISTS EZLANG_EMBED_EXAMPLES)
        ezlang_apply_platform_linking(ezlang_${example_name})
        if (EZLANG_BUILD_SMOKE_TESTS)
            add_test(NAME ezlang_${example_name} COMMAND ezlang_${example_name})
        endif ()
    endforeach ()
endif ()

if (TARGET ezlang_embed_smoke)
    ezlang_apply_platform_linking(ezlang_embed_smoke)
endif ()

if (TARGET ezlang_runtime_tests)
    ezlang_apply_platform_linking(ezlang_runtime_tests)
endif ()
