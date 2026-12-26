/*
 * A helper that says it sent the close event but couldn't end the process, for the command line's answer to that
 * (cli_single_test). It sends nothing. With a close_end_ms of 2 the process is gone by then, as one that exits by
 * itself after all: ended here, before the helper answers, so that no check depends on timing.
 */
#include <windows.h>

#include <cstdlib>
#include <cstring>

#include "../../src/common/helper_codes.hpp"

/* <protocol> kernel32 <target_pid> <ctrl_event> <caller_pid> <close_end_ms>, as the library starts a helper. */
int main(int argc, char* argv[]) {
    using namespace wk::common;
    if (argc != 7 || std::strtoul(argv[4], nullptr, 10) != kHelperEventCloseAndEnd) {
        return static_cast<int>(helper_error_code(ERROR_INVALID_PARAMETER));
    }
    if (std::strcmp(argv[6], "2") == 0) {
        const HANDLE target = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, std::strtoul(argv[3], nullptr, 10));
        if (target == nullptr || !TerminateProcess(target, 0) ||
            WaitForSingleObject(target, INFINITE) != WAIT_OBJECT_0) {
            return static_cast<int>(helper_error_code(GetLastError()));
        }
        CloseHandle(target);
    }
    return static_cast<int>(helper_end_failure_code(ERROR_ACCESS_DENIED));
}
