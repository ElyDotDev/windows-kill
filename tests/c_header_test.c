/*
 * The public header used from C11, as a C caller or an FFI binding generator sees it. Also checks
 * that wk_succeeded() evaluates its argument once, so wk_succeeded(wk_send(...)) sends once.
 */
#include "windows_kill.h"

#include <stdio.h>
#include <string.h>

static int g_calls = 0;

static wk_status counted(wk_status status) {
    ++g_calls;
    return status;
}

int main(void) {
    int failures = 0;
    if (!wk_succeeded(counted(WK_REQUESTED)) || g_calls != 1) {
        fprintf(stderr, "FAILED: wk_succeeded evaluated its argument %d times\n", g_calls);
        ++failures;
    }
    if (wk_succeeded(WK_ERR_SYSTEM) || !wk_succeeded(WK_OK)) {
        fprintf(stderr, "FAILED: wk_succeeded values\n");
        ++failures;
    }

    /* Zeroed structs, as C callers write them. An empty method list is refused, not the default set. */
    wk_options opts = {0};
    opts.struct_size = sizeof opts;
    wk_result r = {0};
    if (wk_send(0xFFFFFFF0u, WK_SIGINT, &opts, &r) != WK_ERR_INVALID_ARGUMENT) {
        fprintf(stderr, "FAILED: methods 0 was accepted\n");
        ++failures;
    }
    if (wk_version() != WK_VERSION) {
        fprintf(stderr, "FAILED: version\n");
        ++failures;
    }
    {
        char expected[64];
        snprintf(expected, sizeof expected, "%d.%d.%d%s%s", WK_VERSION_MAJOR, WK_VERSION_MINOR, WK_VERSION_PATCH,
                 WK_VERSION_PRERELEASE[0] != '\0' ? "-" : "", WK_VERSION_PRERELEASE);
        if (strcmp(wk_version_string(), expected) != 0) {
            fprintf(stderr, "FAILED: version string %s, expected %s\n", wk_version_string(), expected);
            ++failures;
        }
    }
    if (failures == 0) {
        printf("C header tests passed\n");
    }
    return failures == 0 ? 0 : 1;
}
