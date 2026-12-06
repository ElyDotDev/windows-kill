/*
 * wk-helper-*.exe's entry point. The helper itself is in wk_helper.cpp.
 */
#include "wk_helper.hpp"

int wmain(int argc, wchar_t* argv[]) {
    return wk::helper::helper_main(argc, argv);
}
