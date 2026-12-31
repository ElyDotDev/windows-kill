# Runs the CLI and checks its exit code and its output, which PASS_REGULAR_EXPRESSION alone doesn't (it
# ignores the exit code). -DEXE=<cli> -DARGS="<args>" -DCODE=<exit code> -DEXPECT0=<regex> [-DEXPECT1=...];
# -DSILENT=TRUE: it must print nothing.
separate_arguments(argv UNIX_COMMAND "${ARGS}")
execute_process(COMMAND "${EXE}" ${argv} RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT code STREQUAL CODE)
    message(FATAL_ERROR "exit code ${code}, expected ${CODE}\nstdout: ${out}\nstderr: ${err}")
endif()
if(SILENT AND NOT "${out}${err}" STREQUAL "")
    message(FATAL_ERROR "printed something\nstdout: ${out}\nstderr: ${err}")
endif()
foreach(i RANGE 0 9)
    if(DEFINED EXPECT${i} AND NOT "${out}${err}" MATCHES "${EXPECT${i}}")
        message(FATAL_ERROR "output doesn't match ${EXPECT${i}}\nstdout: ${out}\nstderr: ${err}")
    endif()
endforeach()
