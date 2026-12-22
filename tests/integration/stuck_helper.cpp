/* A helper that never finishes, for the library's helper timeout (helper_attach_test). */
#include <windows.h>

int main() {
    Sleep(INFINITE);
    return 0;
}
