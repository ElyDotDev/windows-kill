vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO ElyDotDev/windows-kill
    REF "v${VERSION}"
    SHA512 @SOURCE_SHA512@
    HEAD_REF develop
)

# A 64-bit program signals 32-bit processes through wk-helper-x86.exe, built here for x86 by MSBuild
# (-A Win32), which picks its own toolset whatever environment vcpkg set up for x64.
set(helper_x86 "")
if(VCPKG_TARGET_IS_WINDOWS AND NOT VCPKG_TARGET_IS_MINGW AND VCPKG_TARGET_ARCHITECTURE STREQUAL "x64")
    set(build_x86 "${CURRENT_BUILDTREES_DIR}/helper-x86")
    file(REMOVE_RECURSE "${build_x86}")
    vcpkg_execute_required_process(
        # -A needs a Visual Studio generator, CMake's default unless CMAKE_GENERATOR names another (Ninja).
        COMMAND "${CMAKE_COMMAND}" -E env --unset=CMAKE_GENERATOR
                "${CMAKE_COMMAND}" -S "${SOURCE_PATH}" -B "${build_x86}" -A Win32 -DWK_BUILD_TESTS=OFF
        WORKING_DIRECTORY "${CURRENT_BUILDTREES_DIR}"
        LOGNAME helper-x86-configure)
    vcpkg_execute_required_process(
        COMMAND "${CMAKE_COMMAND}" --build "${build_x86}" --config Release --target wk-helper
        WORKING_DIRECTORY "${CURRENT_BUILDTREES_DIR}"
        LOGNAME helper-x86-build)
    set(helper_x86 "-DWK_HELPER_X86=${build_x86}/Release/wk-helper-x86.exe")
endif()

# The helpers (wk-helper-*.exe) go with the tool; windows_kill_copy_helpers() copies them next to a program.
vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DWK_BUILD_TESTS=OFF
        -DWK_INSTALL_HELPERDIR=tools/${PORT}
        ${helper_x86}
)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME windows_kill CONFIG_PATH lib/cmake/windows_kill)
vcpkg_copy_tools(TOOL_NAMES windows-kill AUTO_CLEAN)

file(REMOVE_RECURSE
    "${CURRENT_PACKAGES_DIR}/debug/include"
    "${CURRENT_PACKAGES_DIR}/debug/share"
    "${CURRENT_PACKAGES_DIR}/debug/tools")

file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
