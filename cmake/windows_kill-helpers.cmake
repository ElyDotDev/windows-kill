# windows_kill_copy_helpers(<target>): after each build of <target>, copies windows-kill's helper programs
# (wk-helper-*.exe) next to it, and windows_kill.dll in a shared build. The library runs the helpers from
# the folder of the module that holds it: the program itself when linked statically, else the DLL's,
# which this puts next to the program. (Or call wk_set_helper_dir with the folder they are in.)
#
# windows_kill_HELPER_DIR is set by windows_killConfig.cmake; Conan loads this file on its own, from
# <package>/lib/cmake/windows_kill, with the helpers in <package>/bin.
if(NOT DEFINED windows_kill_HELPER_DIR)
    get_filename_component(windows_kill_HELPER_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../bin" ABSOLUTE)
endif()

function(windows_kill_copy_helpers target)
    if(NOT WIN32)
        return()
    endif()
    file(GLOB helpers "${windows_kill_HELPER_DIR}/wk-helper-*.exe")
    if(NOT helpers)
        message(FATAL_ERROR "windows_kill_copy_helpers: no wk-helper-*.exe in ${windows_kill_HELPER_DIR}")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${helpers} "$<TARGET_FILE_DIR:${target}>"
        VERBATIM)
    get_target_property(type windows_kill::windows_kill TYPE)
    if(type STREQUAL "SHARED_LIBRARY")
        set(dll "$<TARGET_FILE:windows_kill::windows_kill>")
    else()
        # Conan's target is an INTERFACE one, whatever the build: its shared package has the DLL beside the helpers.
        file(GLOB dll "${windows_kill_HELPER_DIR}/windows_kill.dll")
    endif()
    if(dll)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll}" "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
    endif()
endfunction()
