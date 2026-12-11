"""Builds packaging/consumer-test against the package and runs it (on Windows: a Ctrl+C through the helper)."""

import os

from conan import ConanFile
from conan.tools.build import can_run
from conan.tools.cmake import CMake, cmake_layout


class TestPackageConan(ConanFile):
    settings = "os", "arch", "compiler", "build_type"
    generators = "CMakeDeps", "CMakeToolchain", "VirtualRunEnv"

    def requirements(self):
        self.requires(self.tested_reference_str)

    def layout(self):
        cmake_layout(self)

    def build(self):
        cmake = CMake(self)
        cmake.configure(build_script_folder=os.path.join(self.source_folder, "..", "..", "consumer-test"))
        cmake.build()

    def test(self):
        if can_run(self):
            # Not in the conanrun environment (which has the package's bin on PATH): the DLL and helpers
            # must have been copied beside the program by windows_kill_copy_helpers().
            self.run(os.path.join(self.cpp.build.bindir, "consumer"))
            if self.settings.os == "Windows" and self.settings.arch == "x86_64" and self.settings.compiler == "msvc":
                assert os.path.isfile(os.path.join(self.cpp.build.bindir, "wk-helper-x86.exe")), "no 32-bit helper"
