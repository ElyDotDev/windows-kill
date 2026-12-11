vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO ElyDotDev/windows-kill
    REF "v${VERSION}"
    SHA512 @SOURCE_SHA512@
    HEAD_REF develop
)

# The helpers (wk-helper-*.exe) go with the tool; windows_kill_copy_helpers() copies them next to a program.
vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DWK_BUILD_TESTS=OFF
        -DWK_INSTALL_HELPERDIR=tools/${PORT}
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
