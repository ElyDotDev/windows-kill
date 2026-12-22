# A program that uses windows-kill as an installed package (vcpkg, Conan, or cmake --install):
# find_package, the imported target, and windows_kill_copy_helpers.
cmake_minimum_required(VERSION 3.21)
# CXX too: the static library is C++ inside, and CMake links it with the C++ runtime.
project(windows_kill_consumer LANGUAGES C CXX)

find_package(windows_kill CONFIG REQUIRED)
add_executable(consumer main.c)
target_link_libraries(consumer PRIVATE windows_kill::windows_kill)
windows_kill_copy_helpers(consumer)
