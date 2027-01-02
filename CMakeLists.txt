cmake_minimum_required(VERSION 3.21)

# The version is defined once, in the public header (WK_VERSION_MAJOR/MINOR/PATCH).
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/include/windows_kill.h" WK_VERSION_LINES
     REGEX "^#define WK_VERSION_(MAJOR|MINOR|PATCH) +[0-9]+$")
foreach(part MAJOR MINOR PATCH)
    string(REGEX MATCH "WK_VERSION_${part} +([0-9]+)" _ "${WK_VERSION_LINES}")
    set(WK_VERSION_${part} "${CMAKE_MATCH_1}")
    if(NOT WK_VERSION_${part} MATCHES "^[0-9]+$")
        message(FATAL_ERROR "WK_VERSION_${part} not found in include/windows_kill.h")
    endif()
endforeach()

# The pre-release label ("beta.1", or "" for a release) is appended as -label where the version is shown.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/include/windows_kill.h" WK_PRERELEASE_LINE
     REGEX "^#define WK_VERSION_PRERELEASE +\"[0-9A-Za-z.]*\"$")
if(NOT WK_PRERELEASE_LINE MATCHES "\"([0-9A-Za-z.]*)\"")
    message(FATAL_ERROR "WK_VERSION_PRERELEASE not found in include/windows_kill.h")
endif()
set(WK_VERSION_PRERELEASE "${CMAKE_MATCH_1}")

project(windows_kill
    VERSION ${WK_VERSION_MAJOR}.${WK_VERSION_MINOR}.${WK_VERSION_PATCH}
    DESCRIPTION "Send POSIX-style signals to processes on Windows"
    LANGUAGES C CXX)

if(WIN32)
    enable_language(RC)
endif()

# The full version, as shown: 4.0.0, or 4.0.0-beta.1 with a pre-release label.
set(WK_VERSION_STRING "${PROJECT_VERSION}")
set(WK_RC_FILEFLAGS "0")
if(NOT WK_VERSION_PRERELEASE STREQUAL "")
    string(APPEND WK_VERSION_STRING "-${WK_VERSION_PRERELEASE}")
    set(WK_RC_FILEFLAGS "VS_FF_PRERELEASE")
endif()
message(STATUS "windows-kill ${WK_VERSION_STRING}")

# The copyright line, as in LICENSE: shown by windows-kill --version and -h, and in the version resources.
set(WK_COPYRIGHT "Copyright (c) 2017-2026 Alireza (Ely) Dabirinejad (ElyDotDev)")

# A VERSIONINFO resource for a Windows binary (shown in its Properties > Details).
function(wk_add_version_resource target description filename filetype)
    if(NOT WIN32)
        return()
    endif()
    set(WK_RC_DESCRIPTION "${description}")
    set(WK_RC_FILENAME "${filename}")
    set(WK_RC_FILETYPE "${filetype}")
    # The exes get the app icon (the lowest-numbered icon is the one Explorer shows); the DLL doesn't.
    set(WK_RC_ICON "")
    set(icon "${PROJECT_SOURCE_DIR}/resources/app-icon.ico")
    if(filetype STREQUAL "VFT_APP")
        set(WK_RC_ICON "1 ICON \"${icon}\"")
    endif()
    set(rc "${CMAKE_CURRENT_BINARY_DIR}/version-${target}.rc")
    configure_file("${PROJECT_SOURCE_DIR}/src/version.rc.in" "${rc}" @ONLY)
    target_sources(${target} PRIVATE "${rc}")
    if(filetype STREQUAL "VFT_APP")
        set_source_files_properties("${rc}" PROPERTIES OBJECT_DEPENDS "${icon}")
    endif()
endfunction()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MINGW)
    # Link the C++ runtime statically so the DLL and tools run without MinGW runtime DLLs next to them.
    # The public C API exposes no C++ types, so this is safe for callers.
    add_link_options(-static-libgcc -static-libstdc++)
endif()
# The same for MSVC: link the C/C++ runtime statically (/MT), so the DLL and CLI run on a machine
# without the VC++ Redistributable. Safe for the same reason: no memory or CRT object crosses the C
# API. A build that wants the DLL runtime sets CMAKE_MSVC_RUNTIME_LIBRARY itself.
if(NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
# Identical files from the same sources: /Brepro puts a hash of the content where cl and link would write the
# build time. Only in the configurations without /INCREMENTAL, which needs the time; the release builds Release.
if(MSVC)
    add_compile_options($<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:Release,MinSizeRel>>:/Brepro>)
    add_link_options($<$<CONFIG:Release,MinSizeRel>:/Brepro>)
endif()

option(WK_BUILD_TESTS "Build unit tests" ON)
option(WK_WERROR "Treat compiler warnings as errors" OFF)

# BUILD_SHARED_LIBS selects DLL (ON) or static library (OFF).
set(WK_CORE_SOURCES
    src/core/api.cpp
    src/core/descendants.cpp
    src/core/matching.cpp
    src/core/dispatch.cpp
    src/core/process_util.cpp
    src/core/helper_attach.cpp
    src/core/helper_outcome.cpp
    src/core/kernel32_lookup.cpp
    src/core/window_close.cpp
    src/core/terminate.cpp
    src/core/wait.cpp)
# The core, compiled once: the library, the command line and the unit tests all link these objects. In a shared
# build they export the API (WK_BUILDING), which an executable linking them simply ignores.
add_library(wk_core OBJECT ${WK_CORE_SOURCES})
target_include_directories(wk_core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(BUILD_SHARED_LIBS)
    set_target_properties(wk_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_compile_definitions(wk_core PRIVATE WK_SHARED WK_BUILDING)
endif()
add_library(windows_kill $<TARGET_OBJECTS:wk_core>)
add_library(windows_kill::windows_kill ALIAS windows_kill)
# The system library the core calls: advapi32 (services, tokens). Named, not left to the toolchain's defaults; a static
# library passes it on to whatever links it. user32 is not linked: window_close.cpp loads it at runtime, so a process with
# Win32k turned off can start.
if(WIN32)
    set(WK_CORE_SYSTEM_LIBS advapi32)
    target_link_libraries(windows_kill PRIVATE ${WK_CORE_SYSTEM_LIBS})
endif()

# Path to a 32-bit wk-helper-x86.exe, copied next to the 64-bit library. Needed so a 64-bit caller
# can use the 32-bit helper for 32-bit (WOW64) targets. Build it with the i686 toolchain.
set(WK_HELPER_X86 "" CACHE FILEPATH "Path to a built 32-bit wk-helper-x86.exe to ship with the x64 library")
# Path to a built 32-bit wk_tree_node.exe: the x64 process tree test then signals a 32-bit tree too.
set(WK_TEST_TREE_NODE_X86 "" CACHE FILEPATH "Path to a built 32-bit wk_tree_node.exe for the x64 cli_tree test")

if(WIN32)
    # Helper process, one per bitness. At runtime it must sit in the directory of the module that
    # contains the library code: next to the DLL, or next to the executable for a static build.
    add_executable(wk-helper src/helper/wk_helper_main.cpp src/helper/wk_helper.cpp src/helper/ctrl_routine_finder.cpp)
    target_compile_definitions(wk-helper PRIVATE UNICODE _UNICODE)
    if(MINGW)
        # Use wmain as the console entry point (MinGW defaults to main).
        target_link_options(wk-helper PRIVATE -municode)
    endif()
    # MSVC reports the target architecture; MinGW toolchains report it as the system processor.
    if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^ARM64$" OR CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|aarch64)$")
        set(WK_HELPER_NAME wk-helper-arm64)
    elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(WK_HELPER_NAME wk-helper-x64)
    else()
        set(WK_HELPER_NAME wk-helper-x86)
    endif()
    # The helper runs as its own process from the library's folder, which may not hold the VC++
    # runtime (a Python package, say, whose interpreter brought its own into its process). A missing
    # runtime DLL would stop it before wmain, so it carries the C++ runtime inside (MinGW: -static-*),
    # even when CMAKE_MSVC_RUNTIME_LIBRARY picks the DLL runtime for the rest.
    set_property(TARGET wk-helper PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set_target_properties(wk-helper PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
        OUTPUT_NAME "${WK_HELPER_NAME}")
    wk_add_version_resource(wk-helper "windows-kill helper" "${WK_HELPER_NAME}.exe" "VFT_APP")
    add_dependencies(windows_kill wk-helper)

    # Only x64 builds use the 32-bit helper (for 32-bit targets).
    if(WK_HELPER_X86 AND WK_HELPER_NAME STREQUAL "wk-helper-x64")
        # A target of its own, for the library and the command line both: two builds at once don't write the same file.
        add_custom_target(wk-copy-helper-x86
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:windows_kill>" "$<TARGET_FILE_DIR:wk-cli>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${WK_HELPER_X86}"
                    "$<TARGET_FILE_DIR:windows_kill>/wk-helper-x86.exe"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${WK_HELPER_X86}"
                    "$<TARGET_FILE_DIR:wk-cli>/wk-helper-x86.exe")
        add_dependencies(windows_kill wk-copy-helper-x86)
    endif()
endif()

if(WIN32)
    # Windows 10 is the 4.0 floor; this enables the matching SDK declarations (e.g. IsWow64Process2).
    target_compile_definitions(wk_core PRIVATE _WIN32_WINNT=0x0A00)
    target_compile_definitions(wk-helper PRIVATE _WIN32_WINNT=0x0A00)
endif()

include(GNUInstallDirs) # CMAKE_INSTALL_INCLUDEDIR, where an installed package's header is
target_include_directories(windows_kill
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

if(BUILD_SHARED_LIBS)
    target_compile_definitions(windows_kill PUBLIC WK_SHARED PRIVATE WK_BUILDING)
    # One DLL name on every compiler: windows_kill.dll. Other languages load it by name, so it can't
    # change after release. (MinGW would otherwise name it libwindows_kill.dll.) Elsewhere the usual
    # libwindows_kill.so, which linkers and package managers look for.
    if(WIN32)
        set_target_properties(windows_kill PROPERTIES PREFIX "")
    endif()
    wk_add_version_resource(windows_kill "windows-kill library" "windows_kill.dll" "VFT_DLL")
endif()

# The library's warning settings, for every target that compiles its sources.
function(wk_library_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 $<$<BOOL:${WK_WERROR}>:/WX>)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic $<$<BOOL:${WK_WERROR}>:-Werror>)
    endif()
endfunction()
wk_library_warnings(wk_core)

# MSVC exploit mitigations for what ships (the library, the helpers, the command line): Control Flow Guard, CET shadow
# stacks (x86 and x64 only), and imports loaded from System32 alone (DEPENDENTLOADFLAG 0x800 =
# LOAD_LIBRARY_SEARCH_SYSTEM32: they are all system DLLs, so a planted one next to the binary is never picked up).
# Not with the DLL runtime, which an app may ship next to the binary, where System32 alone wouldn't find it.
function(wk_harden target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /guard:cf)
        target_link_options(${target} PRIVATE /guard:cf)
        get_target_property(runtime ${target} MSVC_RUNTIME_LIBRARY)
        if(NOT runtime MATCHES "DLL")
            target_link_options(${target} PRIVATE /DEPENDENTLOADFLAG:0x800)
        endif()
        if(NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^ARM")
            target_link_options(${target} PRIVATE /CETCOMPAT)
        endif()
    endif()
endfunction()
wk_harden(wk_core)
wk_harden(windows_kill)
if(TARGET wk-helper)
    wk_harden(wk-helper)
endif()

# Command-line tool. Its output file is windows-kill(.exe). It compiles the library in rather than
# loading windows_kill.dll, and on Windows the helper too (WK_SELF_HELPER): it runs itself as the
# native helper, so windows-kill.exe needs no other file, except wk-helper-x86.exe in a 64-bit
# build for 32-bit targets.
# In a shared build the core's objects export the API, which windows-kill.exe shouldn't: it compiles its own then.
if(BUILD_SHARED_LIBS)
    set(WK_CLI_CORE ${WK_CORE_SOURCES})
else()
    set(WK_CLI_CORE $<TARGET_OBJECTS:wk_core>)
endif()
add_executable(wk-cli cli/windows_kill_cli.cpp ${WK_CLI_CORE})
target_link_libraries(wk-cli PRIVATE ${WK_CORE_SYSTEM_LIBS})
target_include_directories(wk-cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(WIN32)
    target_sources(wk-cli PRIVATE src/helper/wk_helper.cpp src/helper/ctrl_routine_finder.cpp)
    target_compile_definitions(wk-cli PRIVATE WK_SELF_HELPER _WIN32_WINNT=0x0A00)
    if(TARGET wk-copy-helper-x86)
        add_dependencies(wk-cli wk-copy-helper-x86)
    endif()
    if(MINGW)
        target_link_options(wk-cli PRIVATE -municode) # wmain: the arguments as typed
    endif()
endif()
wk_library_warnings(wk-cli)
wk_harden(wk-cli)
target_compile_definitions(wk-cli PRIVATE "WK_COPYRIGHT=\"${WK_COPYRIGHT}\"")
set_target_properties(wk-cli PROPERTIES OUTPUT_NAME windows-kill)
wk_add_version_resource(wk-cli "windows-kill command-line tool" "windows-kill.exe" "VFT_APP")

if(WK_BUILD_TESTS)
    enable_testing()
    # The unit tests compile the core sources directly, so they can reach internal functions
    # (the dispatch loop with a fake strategy table) that the DLL does not export.
    add_executable(wk_unit_tests tests/unit_tests.cpp $<TARGET_OBJECTS:wk_core>)
    target_link_libraries(wk_unit_tests PRIVATE ${WK_CORE_SYSTEM_LIBS})
    target_include_directories(wk_unit_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(wk_unit_tests PRIVATE "WK_VECTORS_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/vectors\"")
    if(WIN32)
        target_compile_definitions(wk_unit_tests PRIVATE _WIN32_WINNT=0x0A00 _CRT_SECURE_NO_WARNINGS) # std::getenv
    endif()
    add_test(NAME unit_tests COMMAND wk_unit_tests)

    # What the command line says for a result that no test can bring about.
    add_executable(wk_cli_text_test tests/cli_text_test.cpp $<TARGET_OBJECTS:wk_core>)
    target_link_libraries(wk_cli_text_test PRIVATE ${WK_CORE_SYSTEM_LIBS})
    target_include_directories(wk_cli_text_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_definitions(wk_cli_text_test PRIVATE "WK_COPYRIGHT=\"${WK_COPYRIGHT}\"")
    add_test(NAME cli_text_not_looked COMMAND wk_cli_text_test)
    set_tests_properties(cli_text_not_looked PROPERTIES PASS_REGULAR_EXPRESSION
        "^Error: can't look for children started later, so some may still be running \\(win32 error 8\\)\\.[\r\n]+Error: the target runs in another session, and a window in another session can't be reached from this one \\(nor can --allow-thread-quit reach it\\)\\. Run windows-kill in that session to close it with -SIGTERM\\. From here, -SIGKILL --allow-terminate ends it, and a console program takes -SIGINT, -SIGBREAK or -SIGCLOSE\\.[\r\n]+Error: process 1240 is a critical system process, whose end crashes Windows\\. Nothing was sent to it: --allow-critical signals it all the same\\.[\r\n]+Error: process 1244 is a process that may be critical to Windows \\(that can't be read\\)\\. Nothing was sent to it: --allow-critical signals it all the same\\.[\r\n]+$")
    add_test(NAME cli_text_service_forced COMMAND wk_cli_text_test service)
    set_tests_properties(cli_text_service_forced PROPERTIES PASS_REGULAR_EXPRESSION
        "^Error: could not stop service x: system error \\(win32 error 8\\)\\.[\r\n]+Service x had not stopped after 100 ms: its process was ended\\.[\r\n]+$")
    add_test(NAME cli_text_match_exited COMMAND wk_cli_text_test match x)
    set_tests_properties(cli_text_match_exited PROPERTIES PASS_REGULAR_EXPRESSION
        "^Process 1236 has already exited\\.[\r\n]+code 0[\r\n]+$")
    add_test(NAME cli_text_times COMMAND wk_cli_text_test read the times)
    add_test(NAME cli_text_escalated COMMAND wk_cli_text_test escalate x y z)
    add_test(NAME cli_text_escalated_json COMMAND wk_cli_text_test escalate x y z json)
    # Two parts of the text without a line from stderr, which CTest may put elsewhere.
    set(wk_sent "Signal sent successfully\\. type: ")
    string(CONCAT wk_escalated
        "${wk_sent}SIGINT \\| pid: 12 \\| method: kernel32[\r\n]+Process 12 is still running after 2000 ms\\.[\r\n]+"
        "${wk_sent}SIGBREAK \\| pid: 12 \\| method: kernel32[\r\n]+Process 12 has exited\\.[\r\n]+code 0[\r\n]+.*"
        "Skipped process 24 \\(cmd\\.exe with child processes\\) [^\r\n]*[\r\n]+"
        "${wk_sent}SIGKILL \\| pid: 24 \\| method: terminate[\r\n]+Process 24 has exited\\.[\r\n]+code 0[\r\n]+"
        "Process 28 was started during the call by one that was ended: ending it\\.[\r\n]+Process 28 has exited\\.[\r\n]+code 0[\r\n]+"
        "Process 32 has already exited\\.[\r\n]+code 0")
    set_tests_properties(cli_text_escalated PROPERTIES PASS_REGULAR_EXPRESSION "${wk_escalated}")
    string(CONCAT wk_escalated_json
        "\"pid\":12,\"signal\":\"SIGBREAK\",[^[]*\"exited\":true,\"forced\":false,\"skipped\":false,\"ended_by\":\"SIGBREAK\",\"steps\":\\["
        "{\"ok\":true,\"requested\":false,\"pid\":12,\"signal\":\"SIGINT\",[^{]*\"exited\":false,\"forced\":false,\"skipped\":false},"
        "{\"ok\":true,\"requested\":false,\"pid\":12,\"signal\":\"SIGBREAK\",[^{]*\"exited\":true,\"forced\":false,\"skipped\":false}\\]}[\r\n]+code 0[\r\n]+.*"
        "\"pid\":16,[^[]*\"ended_by\":null,[^\r\n]*[\r\n]+code 8[\r\n]+.*\"pid\":20,[^[]*\"ended_by\":null,[^\r\n]*[\r\n]+code 4")
    set_tests_properties(cli_text_escalated_json PROPERTIES PASS_REGULAR_EXPRESSION "${wk_escalated_json}")
    if(WIN32)
        add_test(NAME cli_text_escalate_failed COMMAND wk_cli_text_test escalate x y z json failed)
        set_tests_properties(cli_text_escalate_failed PROPERTIES PASS_REGULAR_EXPRESSION
            "\"pid\":4320,[^{]*\"status\":\"invalid-argument\",[^{]*{[^{]*\"pid\":4294967292,[^{]*\"status\":\"no-such-process\",[^{]*{[^{]*\"pid\":4324,[^{]*\"status\":\"invalid-argument\",[^{]*\"ok\":false}[\r\n]+code 2")
        add_test(NAME cli_trees_critical COMMAND wk_cli_text_test trees)
        set_tests_properties(cli_trees_critical PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION
            "\"list_status\":\"protected-match\",\"signal\":\"SIGKILL\",\"unopened\":0,\"win32_error\":5,.*\"list_status\":\"protected-match\",\"pid\":[0-9]+,\"signal\":\"SIGKILL\",\"unopened\":0,\"win32_error\":5,.*trees ended")
    endif()
    # The C++ wrapper, built as C++17 (its language floor). It links the library like a user would.
    add_executable(wk_cpp_wrapper_test tests/cpp_wrapper_test.cpp)
    target_link_libraries(wk_cpp_wrapper_test PRIVATE windows_kill)
    set_target_properties(wk_cpp_wrapper_test PROPERTIES CXX_STANDARD 17)
    add_test(NAME cpp_wrapper COMMAND wk_cpp_wrapper_test)

    # The public header compiled as C11, with the same warnings as the library.
    add_executable(wk_c_header_test tests/c_header_test.c)
    target_link_libraries(wk_c_header_test PRIVATE windows_kill)
    set_target_properties(wk_c_header_test PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(wk_c_header_test PRIVATE /W4 $<$<BOOL:${WK_WERROR}>:/WX>)
    else()
        target_compile_options(wk_c_header_test PRIVATE -Wall -Wextra -Wpedantic $<$<BOOL:${WK_WERROR}>:-Werror>)
    endif()
    add_test(NAME c_header COMMAND wk_c_header_test)

    # The frozen 4.x ABI: struct layouts and constants at compile time, export names at run time.
    add_executable(wk_abi_test tests/abi_test.c)
    target_link_libraries(wk_abi_test PRIVATE windows_kill)
    set_target_properties(wk_abi_test PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    add_test(NAME abi COMMAND wk_abi_test)

    # CLI tests that never send a signal, so they're safe on any platform.
    add_test(NAME cli_help COMMAND wk-cli -h)
    add_test(NAME cli_list COMMAND wk-cli -l)
    # --version shows the full version, pre-release label included.
    string(REPLACE "." "\\." WK_VERSION_REGEX "Windows Kill ${WK_VERSION_STRING}[\r\n]")
    add_test(NAME cli_version COMMAND wk-cli --version)
    set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "${WK_VERSION_REGEX}")
    # --version and -h show the copyright line, which the MIT License asks to ship with the program.
    string(REGEX REPLACE "([.()])" "\\\\\\1" WK_COPYRIGHT_REGEX "${WK_COPYRIGHT}. MIT License")
    add_test(NAME cli_version_copyright COMMAND wk-cli --version)
    set_tests_properties(cli_version_copyright PROPERTIES PASS_REGULAR_EXPRESSION "${WK_COPYRIGHT_REGEX}")
    set_tests_properties(cli_help PROPERTIES PASS_REGULAR_EXPRESSION "${WK_COPYRIGHT_REGEX}")
    # Each usage error must print its own message and exit 1. Matching the text (not just a non-zero exit)
    # means a parser that accepts the bad input fails these tests.
    function(wk_cli_test name code)
        cmake_parse_arguments(T "SILENT" "" "ARGS;EXPECT" ${ARGN})
        list(JOIN T_ARGS " " args)
        set(defs "-DEXE=$<TARGET_FILE:wk-cli>" "-DARGS=${args}" "-DCODE=${code}" "-DSILENT=${T_SILENT}")
        set(i 0)
        foreach(pattern IN LISTS T_EXPECT)
            list(APPEND defs "-DEXPECT${i}=${pattern}")
            math(EXPR i "${i} + 1")
        endforeach()
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_expect.cmake")
    endfunction()
    wk_cli_test(cli_no_arguments 1 EXPECT "Not enough argument")
    wk_cli_test(cli_bad_signal 1 ARGS -SIGFOO 1236 EXPECT "Signal type -SIGFOO not supported")
    wk_cli_test(cli_bad_method 1 ARGS --method=bogus -SIGINT 1236 EXPECT "Unknown method in --method=bogus")
    wk_cli_test(cli_method_trailing_comma 1 ARGS --method=helper, -SIGINT 1236 EXPECT "Unknown method in --method=helper,")
    wk_cli_test(cli_zero_pid 1 ARGS -SIGINT 0 EXPECT "Invalid pid: 0")
    wk_cli_test(cli_unaligned_pid 1 ARGS -SIGINT 1233 EXPECT "Invalid pid: 1233 \\(a Windows process ID never has its two low bits set\\)")
    wk_cli_test(cli_system_pid 1 ARGS -SIGINT 004 EXPECT "Invalid pid: 004 \\(the System process, which can't be signaled; http.sys")
    # -l: the numbers that mean the same signal elsewhere; SIGCLOSE and SIGSHUTDOWN, which have none, by name only.
    wk_cli_test(cli_list_numbers 0 ARGS -l EXPECT "\\(21\\) \\(SIGBREAK\\)" "\\(15\\) \\(SIGTERM\\)" "[^ ]\\(SIGCLOSE\\) :" "[^ ]\\(SIGSHUTDOWN\\) :")
    wk_cli_test(cli_signal_21 1 ARGS -21 EXPECT "Not enough argument")
    # Numbers that mean another signal on Linux and macOS (and were ours before 4.0.0-beta.22) are refused. A ; would
    # split the pattern, so . stands for it.
    wk_cli_test(cli_old_number_1 1 ARGS -1 1236 EXPECT "Signal type -1 not supported: -1 is SIGHUP on Linux and macOS. for Ctrl\\+Break use -SIGBREAK or -21\\.")
    wk_cli_test(cli_old_number_3 1 ARGS -3 1236 EXPECT "-3 is SIGQUIT on Linux and macOS. the nearest here is Ctrl\\+Break, -SIGBREAK\\. The console close event is -SIGCLOSE")
    wk_cli_test(cli_list_alone 1 ARGS -l --json EXPECT "-l goes alone, with no other argument")
    wk_cli_test(cli_list_with_signal 1 ARGS -SIGINT -l 1236 EXPECT "-l goes alone, with no other argument")
    wk_cli_test(cli_old_number_6 1 ARGS -6 1236 EXPECT "-6 is SIGABRT on Linux and macOS. for the shutdown event use -SIGSHUTDOWN")
    # A name in any case, with or without SIG, and -s NAME, as POSIX kill takes them. --explain sends nothing, and
    # --json shows which signal was read. No process has PID 4294967292: Windows says so (3), the Linux build has no
    # method (6).
    if(WIN32)
        set(wk_explain_code 3)
    else()
        set(wk_explain_code 6)
    endif()
    set(i 0)
    foreach(spelling IN ITEMS "-int:SIGINT" "-Int:SIGINT" "-INT:SIGINT" "-sigint:SIGINT" "-SiGbReAk:SIGBREAK"
                              "-break:SIGBREAK" "-term:SIGTERM" "-Kill:SIGKILL" "-close:SIGCLOSE" "-SigShutdown:SIGSHUTDOWN"
                              "-s INT:SIGINT" "-s sigint:SIGINT" "-s Break:SIGBREAK" "-s SIGCLOSE:SIGCLOSE")
        string(REPLACE ":" ";" pair "${spelling}")
        list(GET pair 0 given)
        list(GET pair 1 expected)
        wk_cli_test(cli_signal_spelling_${i} ${wk_explain_code} ARGS ${given} --explain --json 4294967292
                    EXPECT "\"signal\":\"${expected}\"")
        math(EXPR i "${i} + 1")
    endforeach()
    wk_cli_test(cli_s_zero ${wk_explain_code} ARGS -s 0 --json 4294967292 EXPECT "\"signal\":\"0\"")
    wk_cli_test(cli_s_number 1 ARGS -s 21 1236 EXPECT "Signal type -s 21 not supported: -s takes a name, as POSIX kill does \\(-s BREAK\\), or 0\\. A number goes alone: -21\\.")
    wk_cli_test(cli_s_number_2 1 ARGS -s 2 1236 EXPECT "\\(-s INT\\), or 0\\. A number goes alone: -2\\.")
    wk_cli_test(cli_s_missing 1 ARGS -s EXPECT "-s needs a signal name, as in -s INT\\.")
    wk_cli_test(cli_s_unknown 1 ARGS -s FOO 1236 EXPECT "Signal type -s FOO not supported\\.")
    wk_cli_test(cli_s_two_signals 1 ARGS -s INT -TERM 1236 EXPECT "Only one signal type can be given")
    wk_cli_test(cli_s_old_number_1 1 ARGS -s 1 1236 EXPECT "Signal type -s 1 not supported: 1 is SIGHUP on Linux and macOS. for Ctrl\\+Break use -SIGBREAK or -21\\.")
    wk_cli_test(cli_s_old_number_3 1 ARGS -s 3 1236 EXPECT "Signal type -s 3 not supported: 3 is SIGQUIT on Linux and macOS")
    wk_cli_test(cli_s_old_number_6 1 ARGS -s 6 1236 EXPECT "Signal type -s 6 not supported: 6 is SIGABRT on Linux and macOS")
    wk_cli_test(cli_bare_sig 1 ARGS -SIG 1236 EXPECT "Signal type -SIG not supported\\.")
    wk_cli_test(cli_sig_twice 1 ARGS -SIGSIGINT 1236 EXPECT "Signal type -SIGSIGINT not supported\\.")
    wk_cli_test(cli_capital_s 1 ARGS -S INT 1236 EXPECT "Signal type -S not supported\\.")
    wk_cli_test(cli_hup_name 1 ARGS -HUP 1236 EXPECT "Signal type -HUP not supported\\.")
    wk_cli_test(cli_end_prompt_alone 1 ARGS -SIGINT --end-batch-prompt 1236 EXPECT "--end-batch-prompt is for --tree and --descendants-only")
    wk_cli_test(cli_signal_without_pid 1 ARGS -SIGINT EXPECT "Not enough argument")
    wk_cli_test(cli_negative_wait 1 ARGS -SIGTERM 1236 --wait=-1 EXPECT "Invalid --wait=-1")
    wk_cli_test(cli_zero_close_end 1 ARGS -SIGCLOSE 1236 --close-ends-process=0 EXPECT "Invalid --close-ends-process=0")
    wk_cli_test(cli_close_end_needs_sigclose 1 ARGS -SIGINT 1236 --close-ends-process EXPECT "applies to -SIGCLOSE only")
    wk_cli_test(cli_tree_and_descendants_only 1 ARGS -SIGINT --tree --descendants-only 1236 EXPECT "--tree and --descendants-only can't be used together")
    wk_cli_test(cli_tree_console_wide 1 ARGS -SIGINT --tree --allow-console-wide 1236 EXPECT "not with --allow-console-wide")
    wk_cli_test(cli_descendants_only_console_wide 1 ARGS -SIGINT --descendants-only --allow-console-wide 1236 EXPECT "not with --allow-console-wide")
    wk_cli_test(cli_tree_close_end 1 ARGS -SIGCLOSE --tree --close-ends-process 1236 EXPECT "--close-ends-process can't be used with --tree or --descendants-only")
    wk_cli_test(cli_two_signals 1 ARGS -SIGINT -SIGBREAK 1236 EXPECT "Only one signal type can be given")
    wk_cli_test(cli_two_pids 1 ARGS -SIGINT 1236 1240 EXPECT "Only one pid can be given")
    wk_cli_test(cli_pid_not_a_number 1 ARGS -SIGINT 12x4 EXPECT "Invalid pid: 12x4")
    wk_cli_test(cli_pid_too_large 1 ARGS -SIGINT 4294967296 EXPECT "Invalid pid: 4294967296")
    wk_cli_test(cli_pid_with_sign 1 ARGS -SIGINT +1236 EXPECT "Invalid pid: \\+1236")
    wk_cli_test(cli_wait_too_long 1 ARGS -SIGINT 1236 --wait=3600001 EXPECT "Invalid --wait=3600001")
    # A unit counts (3 s is more than 2000 ms), and only for a time.
    wk_cli_test(cli_time_units 1 ARGS -SIGINT 1236 --wait=2000ms --force-after=3s EXPECT "--wait can't be less than --force-after")
    wk_cli_test(cli_time_unknown_unit 1 ARGS -SIGINT 1236 --wait=1h EXPECT "Invalid --wait=1h \\(use 0 to 3600000 milliseconds, or a unit: 500ms, 30s, 5m\\)")
    wk_cli_test(cli_time_too_long 1 ARGS -SIGINT 1236 --helper-timeout=61m EXPECT "Invalid --helper-timeout=61m")
    wk_cli_test(cli_time_zero_close_end 1 ARGS -SIGCLOSE 1236 --close-ends-process=0s EXPECT "Invalid --close-ends-process=0s")
    wk_cli_test(cli_port_with_unit 1 ARGS -SIGINT --port=3s EXPECT "Invalid --port=3s")
    wk_cli_test(cli_service_with_signal 1 ARGS --service=wk-x -SIGINT EXPECT "--service takes no signal or pid")
    wk_cli_test(cli_service_with_tree 1 ARGS --service=wk-x --tree EXPECT "--service takes no signal or pid")
    wk_cli_test(cli_service_empty 1 ARGS --service= EXPECT "--service needs a service name")
    if(WIN32)
        wk_cli_test(cli_service_missing 3 ARGS --service=wk-no-such-service-here EXPECT "could not stop service wk-no-such-service-here: no such process \\(win32 error 1060\\)")
        wk_cli_test(cli_service_missing_json 3 ARGS --service=wk-no-such-service-here --json
                    EXPECT "\"pid\":0,\"method\":null,\"status\":\"no-such-process\",\"win32_error\":1060,")
        # Caller text in --json is escaped: a backslash (an invalid name, win32 error 123) prints as \u005c.
        wk_cli_test(cli_service_json_escaped 2 ARGS --service=wk\\\\no --json EXPECT "\"service\":\"wk\\\\u005cno\"")
    endif()
    wk_cli_test(cli_bad_force_after 1 ARGS -SIGINT 1236 --force-after=soon EXPECT "Invalid --force-after=soon")
    wk_cli_test(cli_close_end_too_long 1 ARGS -SIGCLOSE 1236 --close-ends-process=3600001 EXPECT "Invalid --close-ends-process=3600001")
    wk_cli_test(cli_zero_helper_timeout 1 ARGS -SIGINT 1236 --helper-timeout=0 EXPECT "Invalid --helper-timeout=0")
    wk_cli_test(cli_helper_timeout_too_long 1 ARGS -SIGINT 1236 --helper-timeout=3600001 EXPECT "Invalid --helper-timeout=3600001")
    wk_cli_test(cli_helper_timeout_with_check 1 ARGS -0 1236 --helper-timeout=500 EXPECT "-0 only checks that the process exists")
    wk_cli_test(cli_service_with_helper_timeout 1 ARGS --service=wk-x --helper-timeout=500 EXPECT "--service takes no signal or pid")
    wk_cli_test(cli_force_after_sigkill 1 ARGS -SIGKILL --allow-terminate --force-after=100 1236 EXPECT "--force-after doesn't apply to -SIGKILL")
    wk_cli_test(cli_wait_below_force_after 1 ARGS -SIGINT --force-after=200 --wait=100 1236 EXPECT "--wait can't be less than --force-after")
    # -0 --wait waits and sends nothing: no option of a send's goes with it, and --pids and a tree each have their rule.
    wk_cli_test(cli_exists_wait_force_after 1 ARGS -0 --wait=200 --force-after=100 1236 EXPECT "-0 only checks that the process exists, or with --wait waits for it to exit")
    wk_cli_test(cli_exists_wait_trace 1 ARGS -0 --wait=100 --trace 1236 EXPECT "-0 only checks that the process exists")
    wk_cli_test(cli_exists_wait_end_prompt 1 ARGS -0 --wait=100 --tree --end-batch-prompt 1236 EXPECT "-0 only checks that the process exists")
    wk_cli_test(cli_exists_wait_both_trees 1 ARGS -0 --wait=100 --tree --descendants-only 1236 EXPECT "--tree and --descendants-only can't be used together")
    wk_cli_test(cli_exists_wait_pids 1 ARGS -0 --wait=100 --pids --name=wk-x.exe EXPECT "--pids lists what a search finds: only with -0 and a search, and not with .*, or --wait")
    wk_cli_test(cli_exists_wait_unit 1 ARGS -0 --wait=1h 1236 EXPECT "Invalid --wait=1h")
    if(WIN32)
        wk_cli_test(cli_exists_wait_missing 3 ARGS -0 --wait=30s 4294967292 EXPECT "Error: Pid doesn't exist")
        wk_cli_test(cli_exists_wait_missing_json 3 ARGS -0 --wait=30s --json 4294967292
                    EXPECT "^\\{\"ok\":false,.*\"signal\":\"0\",.*\"status\":\"no-such-process\",.*\"exited\":null,\"forced\":false\\}")
        wk_cli_test(cli_exists_wait_missing_tree 3 ARGS -0 --wait=30s --tree 4294967292 EXPECT "can't wait for the tree of 4294967292: no such process")
        wk_cli_test(cli_exists_wait_missing_descendants 3 ARGS -0 --wait=30s --descendants-only 4294967292 EXPECT "has no child processes, or doesn't exist")
        wk_cli_test(cli_exists_wait_missing_tree_json 3 ARGS -0 --wait=30s --tree --json 4294967292
                    EXPECT "^\\{\"ok\":false,\"list_status\":\"no-such-process\",\"pid\":4294967292,\"signal\":\"0\",.*\"processes\":\\[\\]\\}")
        wk_cli_test(cli_exists_wait_missing_quiet 3 ARGS -0 --wait=30s --quiet 4294967292 SILENT)
        wk_cli_test(cli_exists_wait_search_none 3 ARGS -0 --wait=30s --allow-unknown-ancestors --name=wk-no-such-program-here.exe EXPECT "Error: no process matches\\.")
    else()
        wk_cli_test(cli_exists_wait_off_windows 1 ARGS -0 --wait=100 1236 EXPECT "--wait is supported on Windows only")
    endif()
    wk_cli_test(cli_exists_with_trace 1 ARGS -0 --trace 1236 EXPECT "-0 only checks that the process exists")
    wk_cli_test(cli_explain_with_exists 1 ARGS --explain -0 1236 EXPECT "--explain is about one send")
    # --wait and --force-after: checked as for the send (wk_check_options), then not used.
    wk_cli_test(cli_explain_with_short_wait 1 ARGS --explain -SIGINT --wait=50 --force-after=100 1236 EXPECT "--wait can't be less than --force-after")
    wk_cli_test(cli_explain_with_kill_force_after 1 ARGS --explain -SIGKILL --force-after=100 1236 EXPECT "--force-after doesn't apply to -SIGKILL")
    wk_cli_test(cli_explain_with_wait ${wk_explain_code} ARGS --explain -SIGINT --wait=200 --force-after=100 --json 4294967292
                EXPECT "^\\{\"sent\":false,\"pid\":4294967292")
    # The longest --force-after: its default wait, capped at 3600000 as --wait is, is not below it.
    wk_cli_test(cli_explain_with_longest_force_after ${wk_explain_code} ARGS --explain -SIGINT --force-after=3600000 --json 4294967292
                EXPECT "^\\{\"sent\":false,\"pid\":4294967292")
    # --helper-timeout: checked, then not used (explain starts no helper).
    wk_cli_test(cli_explain_with_helper_timeout ${wk_explain_code} ARGS --explain -SIGINT --helper-timeout=1000 --json 4294967292
                EXPECT "^\\{\"sent\":false,\"pid\":4294967292")
    wk_cli_test(cli_explain_with_bad_helper_timeout 1 ARGS --explain -SIGINT --helper-timeout=0 1236 EXPECT "Invalid --helper-timeout=0")
    wk_cli_test(cli_explain_with_tree 1 ARGS --explain -SIGINT --tree 1236 EXPECT "--explain is about one send")
    wk_cli_test(cli_explain_with_descendants 1 ARGS --explain -SIGINT --descendants-only 1236 EXPECT "--explain is about one send")
    wk_cli_test(cli_explain_with_trace 1 ARGS --explain -SIGINT --trace 1236 EXPECT "--explain is about one send")
    wk_cli_test(cli_explain_with_service 1 ARGS --explain --service=wk-x EXPECT "--explain is about one send")
    wk_cli_test(cli_old_break_flag 1 ARGS -SIGINT --break-if-ignored 1236 EXPECT "Unknown option --break-if-ignored")
    wk_cli_test(cli_old_children_flag 1 ARGS -SIGINT --children 1236 EXPECT "Unknown option --children")
    wk_cli_test(cli_value_without_equals 1 ARGS -SIGINT --wait 100 1236 EXPECT "Unknown option --wait. A value goes after =")
    # Arguments are taken as typed: a fullwidth digit or equals sign (U+FF11, U+FF1D) is never read as its ASCII one.
    wk_cli_test(cli_fullwidth_pid 1 ARGS -SIGINT １236 EXPECT "Invalid pid")
    wk_cli_test(cli_fullwidth_equals 1 ARGS -SIGINT --wait＝100 1236 EXPECT "Unknown option")
    wk_cli_test(cli_service_wait_below_force_after 1 ARGS --service=wk-x --force-after=200 --wait=100 EXPECT "--wait can't be less than --force-after")
    wk_cli_test(cli_service_with_method 1 ARGS --service=wk-x --method=kernel32 EXPECT "--service takes no signal or pid")
    wk_cli_test(cli_service_with_critical 1 ARGS --service=wk-x --allow-critical EXPECT "--service takes no signal or pid")
    wk_cli_test(cli_exists_with_critical 1 ARGS -0 --allow-critical 1236 EXPECT "--allow-critical with a search or -")
    wk_cli_test(cli_service_with_terminate 1 ARGS --service=wk-x --allow-terminate EXPECT "--service takes no signal or pid")
    wk_cli_test(cli_exists_with_tree 1 ARGS -0 --tree 1236 EXPECT "-0 only checks that the process exists")
    wk_cli_test(cli_exists_with_method 1 ARGS -0 --method=helper 1236 EXPECT "-0 only checks that the process exists")
    wk_cli_test(cli_wait_ten_digits 1 ARGS -SIGINT 1236 --wait=0000000001 EXPECT "Invalid --wait=0000000001")
    # Searches (--name, --port, --path, --directory, --command-line) and PIDs from stdin (-): the usage errors.
    wk_cli_test(cli_search_with_pid 1 ARGS -SIGINT --name=wk-x.exe 1236 EXPECT "A search \\(--name, --port, --path, --directory, --command-line, --env\\) takes the place of the pid")
    wk_cli_test(cli_env_twice 1 ARGS -SIGINT --env=WK_A=1 --env=WK_A=2 EXPECT "--env can be given once")
    wk_cli_test(cli_search_with_stdin 1 ARGS -SIGINT --port=80 - EXPECT "takes the place of the pid")
    wk_cli_test(cli_stdin_and_pid 1 ARGS -SIGINT - 1236 EXPECT "Only one pid can be given")
    wk_cli_test(cli_pid_and_stdin 1 ARGS -SIGINT 1236 - EXPECT "Only one pid can be given")
    wk_cli_test(cli_search_without_signal 1 ARGS --name=wk-x.exe EXPECT "Not enough argument")
    wk_cli_test(cli_all_without_search 1 ARGS -SIGINT --all 1236 EXPECT "--all is for a search")
    wk_cli_test(cli_allow_unknown_alone 1 ARGS -SIGINT --allow-unknown-ancestors 1236 EXPECT "--allow-unknown-ancestors is for a search or pids from stdin")
    wk_cli_test(cli_port_too_large 1 ARGS -SIGINT --port=65536 EXPECT "Invalid --port=65536 \\(use 1 to 65535\\)")
    wk_cli_test(cli_port_zero 1 ARGS -SIGINT --port=0 EXPECT "Invalid --port=0")
    wk_cli_test(cli_name_empty 1 ARGS -SIGINT --name= EXPECT "--name= needs a value")
    wk_cli_test(cli_directory_empty 1 ARGS -SIGINT --directory= EXPECT "--directory= needs a value")
    wk_cli_test(cli_explain_with_search 1 ARGS --explain -SIGINT --name=wk-x.exe EXPECT "--explain explains one send to one pid")
    wk_cli_test(cli_explain_with_stdin 1 ARGS --explain -SIGINT - EXPECT "--explain explains one send to one pid")
    wk_cli_test(cli_service_with_search 1 ARGS --service=wk-x --name=wk-x.exe EXPECT "--service takes no signal or pid")
    wk_cli_test(cli_exists_search_tree 1 ARGS -0 --name=wk-x.exe --tree EXPECT "-0 only checks that the process exists")
    wk_cli_test(cli_pids_with_pid 1 ARGS -0 --pids 1236 EXPECT "--pids lists what a search finds: only with -0 and a search")
    wk_cli_test(cli_pids_with_stdin 1 ARGS -0 --pids - EXPECT "--pids lists what a search finds")
    wk_cli_test(cli_pids_with_signal 1 ARGS -SIGINT --pids --name=wk-x.exe EXPECT "--pids lists what a search finds")
    wk_cli_test(cli_pids_with_json 1 ARGS -0 --pids --json --name=wk-x.exe EXPECT "--pids lists what a search finds")
    wk_cli_test(cli_pids_with_service 1 ARGS --service=wk-x --pids EXPECT "--pids lists what a search finds")
    # --ok-if-missing: not where the exit code is the answer (-0), nor for a service, whose name may be wrong.
    wk_cli_test(cli_ok_if_missing_exists 1 ARGS -0 --ok-if-missing 1236 EXPECT "-0 only checks that the process exists")
    wk_cli_test(cli_ok_if_missing_exists_search 1 ARGS -0 --ok-if-missing --name=wk-x.exe EXPECT "-0 only checks that the process exists")
    wk_cli_test(cli_ok_if_missing_exists_wait 1 ARGS -0 --wait=100 --ok-if-missing 1236 EXPECT "-0 only checks that the process exists, or with --wait")
    wk_cli_test(cli_ok_if_missing_service 1 ARGS --service=wk-x --ok-if-missing EXPECT "--service takes no signal or pid")
    wk_cli_test(cli_ok_if_missing_usage_error 1 ARGS -SIGINT --ok-if-missing 12x4 EXPECT "Invalid pid: 12x4")
    wk_cli_test(cli_quiet_with_json 1 ARGS -0 --quiet --json 1236 EXPECT "--quiet prints no result: not with --json or --pids")
    wk_cli_test(cli_quiet_with_pids 1 ARGS -0 --quiet --pids --name=wk-x.exe EXPECT "--quiet prints no result: not with --json or --pids")
    wk_cli_test(cli_quiet_usage_error 1 ARGS -SIGINT --quiet 12x4 EXPECT "Invalid pid: 12x4") # still said
    # --escalate: its steps, and what it can't be used with.
    set(wk_bad_step "\\(each step is a signal's name and a time of 0 to 3600000 milliseconds")
    wk_cli_test(cli_escalate_empty 1 ARGS --escalate= 1236 EXPECT "Invalid --escalate= ${wk_bad_step}")
    wk_cli_test(cli_escalate_no_time 1 ARGS --escalate=INT,KILL --allow-terminate 1236 EXPECT "Invalid --escalate=INT,KILL ${wk_bad_step}")
    wk_cli_test(cli_escalate_empty_step 1 ARGS --escalate=INT:2s, 1236 EXPECT "Invalid --escalate=INT:2s, ${wk_bad_step}")
    wk_cli_test(cli_escalate_empty_time 1 ARGS --escalate=INT: 1236 EXPECT "Invalid --escalate=INT: ${wk_bad_step}")
    wk_cli_test(cli_escalate_number 1 ARGS --escalate=2:2s 1236 EXPECT "Invalid --escalate=2:2s ${wk_bad_step}")
    wk_cli_test(cli_escalate_unknown 1 ARGS --escalate=BOGUS:2s 1236 EXPECT "Invalid --escalate=BOGUS:2s ${wk_bad_step}")
    wk_cli_test(cli_escalate_long_time 1 ARGS --escalate=INT:61m 1236 EXPECT "Invalid --escalate=INT:61m ${wk_bad_step}")
    wk_cli_test(cli_escalate_many 1 ARGS --escalate=INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1,INT:1 1236
                EXPECT "--escalate takes at most 16 steps")
    wk_cli_test(cli_escalate_kill_first 1 ARGS --escalate=KILL,INT:2s --allow-terminate 1236 EXPECT "KILL ends the process, so it can only be the last step")
    wk_cli_test(cli_escalate_kill_refused 1 ARGS --escalate=INT:2s,KILL 1236 EXPECT "a KILL step needs --allow-terminate")
    wk_cli_test(cli_escalate_kill_method 1 ARGS --escalate=INT:2s,KILL --allow-terminate --method=kernel32 1236 EXPECT "a KILL step needs --allow-terminate, and terminate in --method")
    foreach(other -SIGINT -0 --wait=5s --force-after=5s --close-ends-process --explain --service=wk-x)
        string(REGEX REPLACE "[^A-Za-z0-9]" "_" name "${other}")
        wk_cli_test(cli_escalate_with${name} 1 ARGS --escalate=INT:2s ${other} 1236 EXPECT "--escalate names its own signals and waits")
    endforeach()
    wk_cli_test(cli_escalate_tree_console_wide 1 ARGS --escalate=INT:2s --tree --allow-console-wide 1236 EXPECT "--tree and --descendants-only signal each")
    wk_cli_test(cli_escalate_no_pid 1 ARGS --escalate=INT:2s EXPECT "Not enough argument")
    if(NOT WIN32)
        wk_cli_test(cli_escalate_off_windows 1 ARGS --escalate=INT:2s,sigbreak:500ms,KILL --allow-terminate 1236 EXPECT "--escalate is supported on Windows only")
    endif()
    # A result, for a PID no process has, with not a word: from -0, a send and --explain.
    wk_cli_test(cli_quiet_exists ${wk_explain_code} ARGS -0 --quiet 4294967292 SILENT)
    wk_cli_test(cli_quiet_send ${wk_explain_code} ARGS -SIGINT --quiet 4294967292 SILENT)
    wk_cli_test(cli_quiet_explain ${wk_explain_code} ARGS -SIGINT --explain --quiet 4294967292 SILENT)
    if(WIN32)
        wk_cli_test(cli_quiet_search_none 3 ARGS -0 --quiet --allow-unknown-ancestors --name=wk-no-such-program-here.exe SILENT)
        wk_cli_test(cli_quiet_service_missing 3 ARGS --service=wk-no-such-service-here --quiet SILENT)
        # A name no process has: exit 3. --allow-unknown-ancestors, as ctest may run under Git Bash or MSYS2.
        wk_cli_test(cli_search_none 3 ARGS -SIGINT --allow-unknown-ancestors --name=wk-no-such-program-here.exe EXPECT "Error: no process matches\\.")
        wk_cli_test(cli_search_none_json 3 ARGS -SIGINT --allow-unknown-ancestors --name=wk-no-such-program-here.exe --json
                    EXPECT "\"list_status\":\"no-such-process\",\"signal\":\"SIGINT\",\"unopened\":0,\"win32_error\":0,\"matches\":\\[\\],\"results\":\\[\\],\"ok\":false")
        # windows-kill itself is never a match: -0 sends nothing, and the search is refused (exit 9).
        wk_cli_test(cli_search_none_critical 3 ARGS -0 --allow-critical --allow-unknown-ancestors --name=wk-no-such-program-here.exe EXPECT "Error: no process matches\\.")
        wk_cli_test(cli_critical_missing 3 ARGS -SIGINT --allow-critical 4294967292 EXPECT "Error: Pid doesn't exist")
        wk_cli_test(cli_search_self 9 ARGS -0 --allow-unknown-ancestors --path=$<TARGET_FILE:wk-cli> EXPECT "windows-kill itself, a program that started it")
        wk_cli_test(cli_escalate_missing 3 ARGS --escalate=INT:2s 4294967292 EXPECT "Error: Pid doesn't exist")
        wk_cli_test(cli_escalate_missing_json 0 ARGS --escalate=INT:2s --ok-if-missing --json 4294967292
                    EXPECT "^\\{\"ok\":false,.*\"skipped\":false,\"ended_by\":null,\"steps\":\\[\\]\\}")
        wk_cli_test(cli_escalate_missing_tree 3 ARGS --escalate=INT:2s --tree 4294967292 EXPECT "can't signal the tree of 4294967292: no such process")
        # --ok-if-missing: exit 0 instead of 3, with the same output.
        wk_cli_test(cli_ok_if_missing_pid 0 ARGS -SIGINT --ok-if-missing 4294967292 EXPECT "Error: Pid doesn't exist")
        wk_cli_test(cli_ok_if_missing_json 0 ARGS -SIGINT --ok-if-missing --json 4294967292 EXPECT "^\\{\"ok\":false,.*\"status\":\"no-such-process\"")
        wk_cli_test(cli_ok_if_missing_quiet 0 ARGS -SIGINT --ok-if-missing --quiet 4294967292 SILENT)
        wk_cli_test(cli_ok_if_missing_explain 0 ARGS -SIGINT --ok-if-missing --explain 4294967292 EXPECT "Would fail: no such process")
        wk_cli_test(cli_ok_if_missing_tree 0 ARGS -SIGINT --ok-if-missing --tree 4294967292 EXPECT "can't signal the tree of 4294967292: no such process")
        wk_cli_test(cli_ok_if_missing_descendants 0 ARGS -SIGINT --ok-if-missing --descendants-only 4294967292 EXPECT "has no child processes, or doesn't exist")
        wk_cli_test(cli_ok_if_missing_search 0 ARGS -SIGINT --ok-if-missing --allow-unknown-ancestors --name=wk-no-such-program-here.exe EXPECT "Error: no process matches\\.")
        wk_cli_test(cli_ok_if_missing_search_json 0 ARGS -SIGINT --ok-if-missing --allow-unknown-ancestors --name=wk-no-such-program-here.exe --json
                    EXPECT "\"list_status\":\"no-such-process\",.*\"ok\":false")
    else()
        # Another failure keeps its code: the Linux build has no method (6).
        wk_cli_test(cli_ok_if_missing_other_failure 6 ARGS -SIGINT --ok-if-missing 4294967292 EXPECT "Error: ")
        wk_cli_test(cli_search_off_windows 1 ARGS -SIGINT --name=wk-x.exe EXPECT "supported on Windows only")
    endif()

    if(WIN32)
        # A PID no process has (the largest one with its low bits clear): reported, and --wait isn't applied.
        wk_cli_test(cli_no_such_process 3 ARGS -SIGINT --wait=100 4294967292
                    EXPECT "Error: Pid doesn't exist" "--wait not applied: the signal was not sent")
        wk_cli_test(cli_exists_missing 3 ARGS -0 4294967292 EXPECT "Error: Pid doesn't exist")
        # Options that parse and go on to the send, which finds no process: each by its number or full name.
        wk_cli_test(cli_signal_by_number 3 ARGS -2 4294967292 EXPECT "Error: Pid doesn't exist")
        wk_cli_test(cli_sigterm_flags 3 ARGS -SIGTERM --allow-end-session --allow-thread-quit 4294967292 EXPECT "Error: Pid doesn't exist")
        wk_cli_test(cli_close_end_value 3 ARGS -SIGCLOSE --close-ends-process=1000 4294967292 EXPECT "Error: Pid doesn't exist")
        wk_cli_test(cli_method_list 3 ARGS --method=kernel32,helper,window -SIGINT 4294967292 EXPECT "Error: Pid doesn't exist")
        wk_cli_test(cli_explain_missing 3 ARGS --explain -SIGINT 4294967292
                    EXPECT "Would fail: no such process.*Nothing was sent")
        wk_cli_test(cli_explain_missing_json 3 ARGS --explain -SIGINT --json 4294967292
                    EXPECT "^\\{\"sent\":false,\"pid\":4294967292,\"signal\":\"SIGINT\",\"would_send\":null,\"status\":\"no-such-process\"")
        wk_cli_test(cli_service_force_after_missing 3 ARGS --service=wk-no-such-service-here --force-after=100
                    EXPECT "could not stop service wk-no-such-service-here: no such process")
        wk_cli_test(cli_exists_missing_json 3 ARGS -0 --json 4294967292
                    EXPECT "^\\{\"ok\":false,\"requested\":false,\"pid\":4294967292,\"signal\":\"0\",\"method\":null,\"status\":\"no-such-process\"")
        wk_cli_test(cli_no_such_process_tree 3 ARGS -SIGINT --tree 4294967292
                    EXPECT "can't signal the tree of 4294967292: no such process")
        wk_cli_test(cli_no_such_process_descendants 3 ARGS -SIGINT --descendants-only 4294967292
                    EXPECT "process 4294967292 has no child processes, or doesn't exist")
        wk_cli_test(cli_no_such_process_tree_json 3 ARGS -SIGINT --tree --json 4294967292
                    EXPECT "^\\{\"ok\":false,\"list_status\":\"no-such-process\",\"pid\":4294967292,.*\"processes\":\\[\\]\\}")
        # Integration tests send real console signals, so they only run on Windows.
        # A test program: wmain (UNICODE, -municode on MinGW); LIBRARY links windows_kill; DEPENDS builds the programs
        # it runs first.
        function(wk_test_program name)
            cmake_parse_arguments(T "LIBRARY;GUI" "" "SOURCES;DEFINES;DEPENDS" ${ARGN})
            if(T_GUI)
                add_executable(${name} WIN32 ${T_SOURCES})
            else()
                add_executable(${name} ${T_SOURCES})
            endif()
            target_compile_definitions(${name} PRIVATE UNICODE _UNICODE ${T_DEFINES})
            if(T_LIBRARY)
                target_link_libraries(${name} PRIVATE windows_kill)
            endif()
            if(MINGW)
                target_link_options(${name} PRIVATE -municode)
            elseif(T_GUI)
                target_link_options(${name} PRIVATE /ENTRY:wmainCRTStartup) # wmain in a GUI program
            endif()
            if(T_DEPENDS)
                add_dependencies(${name} ${T_DEPENDS})
            endif()
        endfunction()

        wk_test_program(wk_ctrl_child SOURCES tests/integration/ctrl_child.cpp)
        # For the standard-user VM pass (e2e 1.14): sends with a handle an elevated broker gave it.
        wk_test_program(wk_handle_caller LIBRARY SOURCES tests/integration/handle_caller.cpp
                        DEFINES _CRT_SECURE_NO_WARNINGS) # _wfopen: _wfopen_s shares nothing, and the broker writes the file
        wk_test_program(wk_helper_attach_test LIBRARY SOURCES tests/integration/helper_attach_test.cpp
                        DEPENDS wk_ctrl_child wk_stuck_helper wk_old_helper)
        add_executable(wk_stuck_helper tests/integration/stuck_helper.cpp)
        add_executable(wk_old_helper tests/integration/old_helper.cpp)
        add_executable(wk_end_failed_helper tests/integration/end_failed_helper.cpp)
        # Copied to a folder of its own and run as the helper there: no runtime DLL, like the real one.
        set_property(TARGET wk_stuck_helper wk_old_helper wk_end_failed_helper
                     PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

        # The helper's CtrlRoutine finder must find the same address as the export, where there is one.
        wk_test_program(wk_ctrl_routine_probe DEFINES _WIN32_WINNT=0x0A00
                        SOURCES tests/integration/ctrl_routine_probe.cpp src/helper/ctrl_routine_finder.cpp)
        add_test(NAME ctrl_routine_probe COMMAND wk_ctrl_routine_probe)

        wk_test_program(wk_launch_test LIBRARY SOURCES tests/integration/launch_styles_test.cpp DEPENDS wk_ctrl_child)
        # A GUI-subsystem program, as a real window app is (no console: SIGTERM can't fall back to a close event).
        wk_test_program(wk_gui_child GUI SOURCES tests/integration/gui_child.cpp)
        target_link_libraries(wk_gui_child PRIVATE user32)
        wk_test_program(wk_gui_test LIBRARY SOURCES tests/integration/gui_test.cpp DEPENDS wk_gui_child wk_ctrl_child)
        wk_test_program(wk_cli_wait_test LIBRARY SOURCES tests/integration/cli_wait_test.cpp DEPENDS wk-cli wk_gui_child)
        wk_test_program(wk_sibling_host SOURCES tests/integration/sibling_host.cpp DEPENDS wk_ctrl_child)
        wk_test_program(wk_sibling_test LIBRARY SOURCES tests/integration/sibling_test.cpp
                        DEPENDS wk_ctrl_child wk-cli wk_sibling_host)
        wk_test_program(wk_cli_break_test SOURCES tests/integration/cli_break_test.cpp
                        DEPENDS wk-cli wk_ctrl_child wk_sibling_host)
        wk_test_program(wk_sibling_break_test SOURCES tests/integration/sibling_break_test.cpp
                        DEPENDS wk_ctrl_child wk_sibling_host)
        wk_test_program(wk_cli_single_test SOURCES tests/integration/cli_single_test.cpp
                        DEPENDS wk-cli wk_ctrl_child wk_end_failed_helper)
        # windows-kill.exe started with Win32k turned off, as in an mxc sandbox: it can't load user32.
        wk_test_program(wk_win32k_off_test DEFINES _WIN32_WINNT=0x0A00 SOURCES tests/integration/win32k_off_test.cpp
                        DEPENDS wk-cli wk_ctrl_child wk_gui_child)
        wk_test_program(wk_tree_node SOURCES tests/integration/tree_node.cpp)
        wk_test_program(wk_scenario_target SOURCES tests/integration/scenario_target.cpp)
        # The target of tests/sync_experiment.ps1, which is run by hand (CONTRIBUTING.md), and of one send_wait case.
        wk_test_program(wk_sync_target SOURCES tests/integration/sync_target.cpp)
        wk_test_program(wk_explain_test LIBRARY SOURCES tests/integration/explain_test.cpp
                        DEPENDS wk-cli wk_ctrl_child wk_gui_child)
        # Leaks (handles, threads, memory over thousands of calls) and many threads at once.
        wk_test_program(wk_stress_test LIBRARY SOURCES tests/integration/stress_test.cpp DEPENDS wk_ctrl_child)
        target_link_libraries(wk_stress_test PRIVATE psapi)
        wk_test_program(wk_send_wait_test LIBRARY SOURCES tests/integration/send_wait_test.cpp
                        DEPENDS wk_gui_child wk_tree_node wk_sync_target)
        wk_test_program(wk_cli_tree_test LIBRARY SOURCES tests/integration/cli_tree_test.cpp DEPENDS wk-cli wk_tree_node)
        wk_test_program(wk_match_test SOURCES tests/integration/match_test.cpp DEPENDS wk-cli wk_gui_child)
        target_link_libraries(wk_match_test PRIVATE ws2_32) # a target that listens on a TCP port
        wk_test_program(wk_test_service SOURCES tests/integration/test_service.cpp)
        wk_test_program(wk_service_test LIBRARY SOURCES tests/integration/service_test.cpp DEPENDS wk_test_service wk-cli)

        # Register the integration tests with CTest. They send real console signals, so they run one
        # at a time, and each gets its own scratch directory.
        set(WK_TEST_SCRATCH "${CMAKE_BINARY_DIR}/test-scratch")
        file(MAKE_DIRECTORY "${WK_TEST_SCRATCH}")
        set(WK_CHILD $<TARGET_FILE:wk_ctrl_child>)
        set(WK_HOST $<TARGET_FILE:wk_sibling_host>)
        set(WK_CLI $<TARGET_FILE:wk-cli>)
        set(WK_GUI_CHILD $<TARGET_FILE:wk_gui_child>)
        add_test(NAME helper_attach COMMAND wk_helper_attach_test ${WK_CHILD} ${WK_TEST_SCRATCH})
        add_test(NAME launch_styles COMMAND wk_launch_test ${WK_CHILD} ${WK_TEST_SCRATCH})
        add_test(NAME gui_refusal COMMAND wk_gui_test ${WK_GUI_CHILD} ${WK_CHILD} ${WK_TEST_SCRATCH})
        add_test(NAME cli_wait COMMAND wk_cli_wait_test ${WK_CLI} ${WK_GUI_CHILD} ${WK_TEST_SCRATCH})
        add_test(NAME sibling COMMAND wk_sibling_test ${WK_HOST} ${WK_CHILD} ${WK_CLI} ${WK_TEST_SCRATCH})
        add_test(NAME sibling_break_all COMMAND wk_sibling_break_test ${WK_HOST} ${WK_CHILD} ${WK_TEST_SCRATCH} all)
        add_test(NAME sibling_break_group COMMAND wk_sibling_break_test ${WK_HOST} ${WK_CHILD} ${WK_TEST_SCRATCH} group)
        add_test(NAME cli_break_group COMMAND wk_cli_break_test ${WK_HOST} ${WK_CHILD} ${WK_CLI} ${WK_TEST_SCRATCH} group)
        add_test(NAME cli_break_none COMMAND wk_cli_break_test ${WK_HOST} ${WK_CHILD} ${WK_CLI} ${WK_TEST_SCRATCH} none)
        add_test(NAME cli_break_refused COMMAND wk_cli_break_test ${WK_HOST} ${WK_CHILD} ${WK_CLI} ${WK_TEST_SCRATCH} refused)
        add_test(NAME cli_single COMMAND wk_cli_single_test ${WK_CLI} ${WK_CHILD} ${WK_TEST_SCRATCH})
        add_test(NAME win32k_off COMMAND wk_win32k_off_test ${WK_CLI} ${WK_CHILD} ${WK_GUI_CHILD} ${WK_TEST_SCRATCH})
        set(WK_TREE_NODE_X86_ARG "")
        if(WK_TEST_TREE_NODE_X86 AND WK_HELPER_X86 AND WK_HELPER_NAME STREQUAL "wk-helper-x64")
            set(WK_TREE_NODE_X86_ARG "${WK_TEST_TREE_NODE_X86}")
        endif()
        add_test(NAME cli_tree COMMAND wk_cli_tree_test ${WK_CLI} $<TARGET_FILE:wk_tree_node> ${WK_TEST_SCRATCH} ${WK_TREE_NODE_X86_ARG})
        add_test(NAME stress COMMAND wk_stress_test ${WK_CHILD} ${WK_TEST_SCRATCH})
        add_test(NAME send_wait COMMAND wk_send_wait_test ${WK_GUI_CHILD} $<TARGET_FILE:wk_tree_node> ${WK_TEST_SCRATCH}
                 $<TARGET_FILE:wk_sync_target>)
        add_test(NAME explain COMMAND wk_explain_test ${WK_CHILD} ${WK_GUI_CHILD} ${WK_CLI} ${WK_TEST_SCRATCH})
        add_test(NAME service COMMAND wk_service_test $<TARGET_FILE:wk_test_service> ${WK_CLI} ${WK_TEST_SCRATCH})
        # Searches and PIDs from stdin, on copies of the test program; Git Bash's ancestor walk where Git is installed;
        # --env, also on a 32-bit program from the x64 build.
        add_test(NAME match COMMAND wk_match_test ${WK_CLI} ${WK_TEST_SCRATCH} ${WK_GUI_CHILD} ${WK_TREE_NODE_X86_ARG})
        # Services that don't answer their stop: 6 minutes on GitHub's runners, 1.5 with Windows' own limit. So once,
        # in the 64-bit build, and it skips itself on a pull request: a push, the scheduled runs and one by hand run it.
        if(CMAKE_SIZEOF_VOID_P EQUAL 8)
            add_test(NAME service_unanswered COMMAND wk_service_test $<TARGET_FILE:wk_test_service> unanswered)
            set_tests_properties(service_unanswered PROPERTIES RUN_SERIAL TRUE TIMEOUT 900 SKIP_RETURN_CODE 77
                                 LABELS integration)
        endif()
        # The shared scenarios (tests/vectors/scenarios.json) through the CLI; every package runs them too.
        # Not where there's no PowerShell to run it: a cross-build on Linux, which runs no integration test.
        find_program(WK_POWERSHELL NAMES powershell pwsh HINTS "$ENV{SystemRoot}/System32/WindowsPowerShell/v1.0")
        if(WK_POWERSHELL)
            add_test(NAME scenarios COMMAND ${WK_POWERSHELL} -NoProfile -ExecutionPolicy Bypass -File
                     ${CMAKE_CURRENT_SOURCE_DIR}/tests/scenarios.ps1 ${WK_CLI} $<TARGET_FILE:wk_scenario_target>)
            set_tests_properties(scenarios PROPERTIES RUN_SERIAL TRUE TIMEOUT 600 LABELS integration)
            # What --tree reaches under Git Bash, as the docs say; skipped where Git isn't installed.
            add_test(NAME git_bash_tree COMMAND ${WK_POWERSHELL} -NoProfile -ExecutionPolicy Bypass -File
                     ${CMAKE_CURRENT_SOURCE_DIR}/tests/git_bash_tree.ps1 ${WK_CLI} $<TARGET_FILE:wk_tree_node>)
            set_tests_properties(git_bash_tree PROPERTIES RUN_SERIAL TRUE TIMEOUT 120 SKIP_RETURN_CODE 77 LABELS integration)
        endif()
        set_tests_properties(helper_attach launch_styles gui_refusal cli_wait sibling
                             sibling_break_all sibling_break_group cli_break_group cli_break_none cli_break_refused cli_single cli_tree stress send_wait explain service match win32k_off
                             PROPERTIES RUN_SERIAL TRUE TIMEOUT 600)
        # Label the tests that start real console and GUI processes, so CI can run them apart from
        # the rest (ctest -L integration / -LE integration).
        set_tests_properties(ctrl_routine_probe helper_attach launch_styles gui_refusal cli_wait sibling
                             sibling_break_all sibling_break_group cli_break_group cli_break_none cli_break_refused cli_single cli_tree stress send_wait explain service match win32k_off
                             PROPERTIES LABELS integration)
    endif()
endif()

# The Node.js addon (bindings/node): windows_kill.node, built against node-api-headers with MSVC.
# It goes to <build>/node-prebuild with its helpers, ready to be copied to
# bindings/node/prebuilds/win32-<arch>/.
option(WK_BUILD_NODE "Build the Node.js addon (bindings/node); MSVC only" OFF)
set(WK_NODE_API_HEADERS "${CMAKE_CURRENT_SOURCE_DIR}/bindings/node/node_modules/node-api-headers"
    CACHE PATH "The node-api-headers package folder (npm install in bindings/node fetches it)")
if(WK_BUILD_NODE)
    if(NOT MSVC)
        message(FATAL_ERROR "WK_BUILD_NODE needs MSVC.")
    endif()
    set(def "${WK_NODE_API_HEADERS}/def/node_api.def")
    if(NOT EXISTS "${WK_NODE_API_HEADERS}/include/node_api.h" OR NOT EXISTS "${def}")
        message(FATAL_ERROR "node-api-headers not found at ${WK_NODE_API_HEADERS}: run npm ci in bindings/node, "
                            "or set WK_NODE_API_HEADERS.")
    endif()
    if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^ARM64$")
        set(machine ARM64)
    elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(machine X64)
    else()
        set(machine X86)
    endif()
    # The import library for the Node-API functions, which the host executable exports. The addon
    # loads them late (/DELAYLOAD), and delay_load_hook.cpp points "node.exe" at whatever executable
    # the process runs, so Electron and other hosts work too.
    set(node_lib "${CMAKE_CURRENT_BINARY_DIR}/node-api/node.lib")
    add_custom_command(OUTPUT "${node_lib}"
        COMMAND "${CMAKE_AR}" /nologo "/def:${def}" "/out:${node_lib}" "/machine:${machine}"
        DEPENDS "${def}"
        COMMENT "Node-API import library (${machine})")
    add_custom_target(wk-node-implib DEPENDS "${node_lib}")

    # cli.cpp: the command line, for the package's windows-kill command; it uses the helpers next to the addon.
    add_library(wk-node MODULE bindings/node/addon/addon.cpp bindings/node/addon/cli.cpp
                bindings/node/addon/delay_load_hook.cpp ${WK_CORE_SOURCES})
    target_include_directories(wk-node PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src
                               "${WK_NODE_API_HEADERS}/include")
    # Node-API version 8: everything the addon needs, and the widest support. Raise it on purpose only.
    target_compile_definitions(wk-node PRIVATE NAPI_VERSION=8 _WIN32_WINNT=0x0A00 "WK_COPYRIGHT=\"${WK_COPYRIGHT}\"")
    wk_library_warnings(wk-node)
    target_link_libraries(wk-node PRIVATE "${node_lib}" delayimp ${WK_CORE_SYSTEM_LIBS})
    target_link_options(wk-node PRIVATE /DELAYLOAD:node.exe)
    wk_harden(wk-node) # node.exe is never searched for: delay_load_hook.cpp hands back the host module
    add_dependencies(wk-node wk-node-implib wk-helper)
    # The addon exports its Node-API entry point, so the linker also writes an import library,
    # windows_kill.lib: kept out of the output folder, where it would replace the DLL's own.
    set_target_properties(wk-node PROPERTIES
        PREFIX "" SUFFIX ".node" OUTPUT_NAME windows_kill
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/node-prebuild$<$<CONFIG:Debug>:-debug>"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/node-implib$<$<CONFIG:Debug>:-debug>")
    wk_add_version_resource(wk-node "windows-kill Node.js addon" "windows_kill.node" "VFT_DLL")
    # The library looks for its helpers next to the module it is in: this .node file.
    add_custom_command(TARGET wk-node POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:wk-helper>" "$<TARGET_FILE_DIR:wk-node>/")
    if(WK_HELPER_X86 AND WK_HELPER_NAME STREQUAL "wk-helper-x64")
        add_custom_command(TARGET wk-node POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${WK_HELPER_X86}" "$<TARGET_FILE_DIR:wk-node>/wk-helper-x86.exe")
    endif()
endif()

# Warnings for the command-line tool and the test programs, the same as the library.
function(wk_apply_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        if(WK_WERROR)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        if(WK_WERROR)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

# libFuzzer targets for the command line's arguments and the helper-folder check (clang, off Windows).
option(WK_FUZZ "Build the fuzz targets (needs clang)" OFF)
if(WK_FUZZ)
    set(WK_FUZZ_FLAGS -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all)
    add_executable(cli_args_fuzz fuzz/cli_args_fuzz.cpp ${WK_CORE_SOURCES})
    target_compile_definitions(cli_args_fuzz PRIVATE "WK_COPYRIGHT=\"${WK_COPYRIGHT}\"")
    add_executable(helper_dir_fuzz fuzz/helper_dir_fuzz.cpp src/core/process_util.cpp)
    add_executable(api_args_fuzz fuzz/api_args_fuzz.cpp ${WK_CORE_SOURCES})
    foreach(t cli_args_fuzz helper_dir_fuzz api_args_fuzz)
        target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_compile_options(${t} PRIVATE ${WK_FUZZ_FLAGS})
        target_link_options(${t} PRIVATE ${WK_FUZZ_FLAGS})
    endforeach()
endif()

foreach(t wk-cli wk-helper wk_unit_tests wk_cli_text_test wk_cpp_wrapper_test wk_ctrl_child wk_helper_attach_test wk_launch_test wk_gui_child wk_gui_test wk_sibling_host wk_sibling_test wk_sibling_break_test wk_cli_wait_test wk_cli_break_test wk_ctrl_routine_probe wk_cli_single_test wk_tree_node wk_cli_tree_test
        wk_handle_caller wk_stuck_helper wk_old_helper wk_end_failed_helper wk_stress_test wk_send_wait_test wk_test_service wk_service_test
        wk_scenario_target wk_sync_target wk_explain_test wk_win32k_off_test)
    if(TARGET ${t})
        wk_apply_warnings(${t})
    endif()
endforeach()

# Installing (cmake --install): the library and its headers, the helpers, the CLI, and a CMake package for
# find_package(windows_kill CONFIG) with the target windows_kill::windows_kill and windows_kill_copy_helpers().
# vcpkg and Conan package the library through these rules (packaging/vcpkg, packaging/conan).
option(WK_INSTALL "Generate the install rules" ${PROJECT_IS_TOP_LEVEL})
if(WK_INSTALL)
    include(CMakePackageConfigHelpers)
    set(WK_INSTALL_HELPERDIR "${CMAKE_INSTALL_BINDIR}" CACHE STRING "Where the helpers go, relative to the prefix")
    set(WK_INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/windows_kill" CACHE STRING "Where the CMake package goes")
    install(TARGETS windows_kill EXPORT windows_kill_targets
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    install(FILES include/windows_kill.h include/windows_kill.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
    install(TARGETS wk-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    if(WIN32)
        install(TARGETS wk-helper RUNTIME DESTINATION ${WK_INSTALL_HELPERDIR})
        if(WK_HELPER_X86 AND WK_HELPER_NAME STREQUAL "wk-helper-x64")
            install(PROGRAMS "${WK_HELPER_X86}" DESTINATION ${WK_INSTALL_HELPERDIR})
        endif()
    endif()
    install(EXPORT windows_kill_targets NAMESPACE windows_kill:: FILE windows_killTargets.cmake
        DESTINATION ${WK_INSTALL_CMAKEDIR})
    configure_package_config_file(cmake/windows_killConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/windows_killConfig.cmake"
        INSTALL_DESTINATION ${WK_INSTALL_CMAKEDIR}
        PATH_VARS WK_INSTALL_HELPERDIR)
    write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/windows_killConfigVersion.cmake"
        COMPATIBILITY SameMajorVersion)
    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/windows_killConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/windows_killConfigVersion.cmake"
        cmake/windows_kill-helpers.cmake
        DESTINATION ${WK_INSTALL_CMAKEDIR})
endif()
