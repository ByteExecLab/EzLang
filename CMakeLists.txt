cmake_minimum_required(VERSION 3.31)
project(ezlang VERSION 1.0.0)

set(CMAKE_CXX_STANDARD 20)

option(EZLANG_STATIC "Link ezlang fully statically (requires compatible system libraries)" OFF)
option(EZLANG_BUILD_EXAMPLES "Build host embedding examples" ON)
option(EZLANG_BUILD_SMOKE_TESTS "Build embedding smoke tests" ON)

# Sources are listed in the order a reader meets them: values and errors,
# then the tokenizer, the interpreter, the bytecode backend, then the two
# libraries the rest of the project is built on.
set(EZLANG_CORE_SOURCES
        # Values, errors, I/O contract
        src/Common.h
        src/EzError.h
        src/EzHostIo.h
        src/Stack.cpp
        src/Stack.h
        src/EzMemory.h
        src/Json.cpp
        src/Json.h
        src/Utils.cpp
        src/Utils.h
        # Front end
        src/Tokenizer.cpp
        src/Tokenizer.h
        src/Loader.cpp
        src/Loader.h
        # Interpreter
        src/Interpreter.cpp
        src/Interpreter.h
        # Bytecode backend
        src/bytecode.h
        src/compiler.cpp
        src/compiler.h
        src/vm.cpp
        src/vm.h
        # Engine boundary
        src/EzRuntimeLimits.h
        src/EzEngine.cpp
        src/EzEngine.h
        src/EzRuntime.cpp
        src/EzRuntime.h
        src/EzBlock.h
        src/EzStringStd.cpp
        src/EzStringStd.h
)

# The reusable engine. It never touches std::cout/std::cin, never reads the
# filesystem, and never parses argv: a host supplies source text, an import
# resolver and an EzHostIo sink. This is the only library an embedder links.
add_library(ezlang_core STATIC ${EZLANG_CORE_SOURCES})
# Public: a host includes "EzEngine.h" and "EzRuntime.h", never a path.
# Private: the engine's own files include each other by bare name.
target_include_directories(ezlang_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)

# Command-line front end: argument parsing, filesystem imports, stdio wiring
# and error rendering. Kept out of ezlang_core so embedders do not inherit it.
add_library(ezlang_cli STATIC
        src/EzCli.cpp
        src/EzCli.h
        std/StdIo.cpp
        std/StdIo.h
        std/StdIoHost.cpp
        std/StdIoHost.h
        std/platform_io.h
        std/platform_io.cpp
)
target_link_libraries(ezlang_cli PUBLIC ezlang_core)
target_compile_definitions(ezlang_cli PRIVATE EZLANG_VERSION="${PROJECT_VERSION}")
# "std/StdIo.h" is how the CLI and the tests include the std words, so the
# repository root has to be reachable as well as src/.
target_include_directories(ezlang_cli PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(ezlang src/main.cpp)
target_link_libraries(ezlang PRIVATE ezlang_cli)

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

    # The host boundary: engine silence by default, the EzHostIo sink, and the
    # CLI's argv/error policy (which links ezlang_cli on purpose).
    add_executable(ezlang_host_io_tests tests/host_io_tests.cpp)
    target_link_libraries(ezlang_host_io_tests PRIVATE ezlang_cli)

    add_test(NAME ezlang_host_io_tests COMMAND ezlang_host_io_tests)

    # The error contract: every phase fails as a structured EzError, through
    # both the throwing and the protected entry points.
    add_executable(ezlang_error_tests tests/error_tests.cpp)
    target_link_libraries(ezlang_error_tests PRIVATE ezlang_core)

    add_test(NAME ezlang_error_tests COMMAND ezlang_error_tests)

    # The CLI's error output: editor integrations parse it, so its shape is a
    # contract of its own (links ezlang_cli, like host_io_tests).
    add_executable(ezlang_cli_format_tests tests/cli_format_tests.cpp)
    target_link_libraries(ezlang_cli_format_tests PRIVATE ezlang_cli)

    add_test(NAME ezlang_cli_format_tests COMMAND ezlang_cli_format_tests)

    # Interpreter/VM parity: every script under tests/ runs on both engines and
    # must produce the same result. Gaps are counted, not skipped, so this test
    # can fail - which is what makes "VM parity" a number instead of a hope.
    # Links ezlang_cli for std/StdIo.cpp: the scripts use sys-write and print,
    # so both engines need the same native words registered.
    add_executable(ezlang_parity_tests tests/parity_tests.cpp)
    target_link_libraries(ezlang_parity_tests PRIVATE ezlang_cli)
    # The scripts it runs live in the source tree, which may be nowhere near
    # the build directory: tell the test where they are instead of hoping it
    # can walk up to them.
    target_compile_definitions(ezlang_parity_tests PRIVATE
            EZLANG_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

    add_test(NAME ezlang_parity_tests COMMAND ezlang_parity_tests)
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

if (TARGET ezlang_host_io_tests)
    ezlang_apply_platform_linking(ezlang_host_io_tests)
endif ()

if (TARGET ezlang_cli_format_tests)
    ezlang_apply_platform_linking(ezlang_cli_format_tests)
endif ()

if (TARGET ezlang_error_tests)
    ezlang_apply_platform_linking(ezlang_error_tests)
endif ()

if (TARGET ezlang_parity_tests)
    ezlang_apply_platform_linking(ezlang_parity_tests)
endif ()
