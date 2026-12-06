/*
 * An owned Win32 handle, closed when it goes out of scope, on every path, an exception's included.
 * Shared by the library and the helper. Windows only.
 */
#ifndef WK_COMMON_UNIQUE_HANDLE_HPP
#define WK_COMMON_UNIQUE_HANDLE_HPP

#if defined(_WIN32)

#include <windows.h>

#include <memory>
#include <type_traits>

namespace wk::common {

struct HandleCloser {
    void operator()(HANDLE handle) const noexcept {
        CloseHandle(handle);
    }
};

/* Holds a handle that is either valid or nullptr (OpenProcess, CreateRemoteThread and the like). */
using UniqueHandle = std::unique_ptr<std::remove_pointer_t<HANDLE>, HandleCloser>;

} // namespace wk::common

#endif

#endif
