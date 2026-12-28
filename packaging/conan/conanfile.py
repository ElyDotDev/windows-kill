"""Conan recipe for the windows-kill C library, built from this repository.

conan create packaging/conan --build=missing   (from the repository root; the version comes from the header)

The package has the library, its headers, the helpers and the CLI in bin, and the CMake helper
windows_kill_copy_helpers() (cmake/windows_kill-helpers.cmake), loaded by CMakeDeps.
"""

import os
import re

from conan import ConanFile
from conan.tools.build import stdcpp_library
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import copy, load

ROOT = os.path.join("..", "..")


class WindowsKillConan(ConanFile):
    name = "windows-kill"
    description = (
        "Send Ctrl+C, Ctrl+Break, the console close or shutdown event, or a window close to a Windows "
        "process or process tree, wait for it to exit, and end it if it hasn't."
    )
    license = "MIT"
    url = "https://github.com/ElyDotDev/windows-kill"
    homepage = "https://github.com/ElyDotDev/windows-kill"
    topics = ("windows", "signal", "ctrl-c", "ctrl-break", "sigint", "sigterm", "kill", "process", "process-tree")
    package_type = "library"
    settings = "os", "arch", "compiler", "build_type"
    options = {"shared": [True, False], "fPIC": [True, False]}
    default_options = {"shared": False, "fPIC": True}

    def set_version(self):
        # CRLF in a Windows checkout: "$" would not match before "\r".
        header = load(self, os.path.join(self.recipe_folder, ROOT, "include", "windows_kill.h")).replace("\r\n", "\n")
        parts = [re.search(rf"^#define WK_VERSION_{p} +([0-9]+)$", header, re.M).group(1)
                 for p in ("MAJOR", "MINOR", "PATCH")]
        label = re.search(r'^#define WK_VERSION_PRERELEASE +"([0-9A-Za-z.]*)"$', header, re.M).group(1)
        self.version = ".".join(parts) + (f"-{label}" if label else "")

    def export_sources(self):
        root = os.path.join(self.recipe_folder, ROOT)
        for pattern in ("CMakeLists.txt", "LICENSE", "include/*", "src/*", "cli/*", "cmake/*", "resources/*"):
            copy(self, pattern, root, self.export_sources_folder)

    def config_options(self):
        if self.settings.os == "Windows":
            del self.options.fPIC

    def configure(self):
        if self.options.shared:
            self.options.rm_safe("fPIC")

    def layout(self):
        cmake_layout(self)

    def generate(self):
        toolchain = CMakeToolchain(self)
        toolchain.cache_variables["WK_BUILD_TESTS"] = False
        toolchain.cache_variables["WK_INSTALL"] = True
        if self._helper_x86:
            toolchain.cache_variables["WK_HELPER_X86"] = self._helper_x86.replace("\\", "/")
        toolchain.generate()

    @property
    def _helper_x86(self):
        """wk-helper-x86.exe for a 64-bit MSVC build, through which a 64-bit program signals 32-bit processes."""
        if self.settings.os == "Windows" and self.settings.arch == "x86_64" and self.settings.compiler == "msvc":
            return os.path.join(self.build_folder, "helper-x86", "Release", "wk-helper-x86.exe")
        return None

    def build(self):
        if self._helper_x86:
            # MSBuild (-A Win32) picks its own x86 toolset whatever environment Conan set up for x64. -A needs
            # a Visual Studio generator, CMake's default here unless CMAKE_GENERATOR names another (Ninja).
            build_x86 = os.path.join(self.build_folder, "helper-x86")
            self.run(f'cmake -E env --unset=CMAKE_GENERATOR cmake -S "{self.source_folder}" -B "{build_x86}" -A Win32 -DWK_BUILD_TESTS=OFF')
            self.run(f'cmake --build "{build_x86}" --config Release --target wk-helper')
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        copy(self, "LICENSE", self.source_folder, os.path.join(self.package_folder, "licenses"))
        CMake(self).install()
        # CMakeDeps makes the targets; only windows_kill_copy_helpers() is kept from the CMake package.
        cmake_dir = os.path.join(self.package_folder, "lib", "cmake", "windows_kill")
        for name in os.listdir(cmake_dir):
            if name != "windows_kill-helpers.cmake":
                os.remove(os.path.join(cmake_dir, name))

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "windows_kill")
        self.cpp_info.set_property("cmake_target_name", "windows_kill::windows_kill")
        self.cpp_info.set_property("cmake_build_modules", [os.path.join("lib", "cmake", "windows_kill", "windows_kill-helpers.cmake")])
        self.cpp_info.libs = ["windows_kill"]
        if self.options.shared:
            self.cpp_info.defines = ["WK_SHARED"]
        elif stdcpp_library(self):
            # The static library is C++ inside: a C program links the C++ runtime for it.
            self.cpp_info.system_libs.append(stdcpp_library(self))
        if self.settings.os == "Windows" and not self.options.shared:
            self.cpp_info.system_libs.extend(["user32", "advapi32"])  # WK_CORE_SYSTEM_LIBS in CMakeLists.txt
