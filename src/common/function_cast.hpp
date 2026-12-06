#ifndef WK_COMMON_FUNCTION_CAST_HPP
#define WK_COMMON_FUNCTION_CAST_HPP

#include <bit>

namespace wk::common {

/*
 * Converts between function pointers (a GetProcAddress FARPROC, a typed function pointer) and
 * addresses (std::uintptr_t). C++ has no direct cast between unrelated function pointer types or
 * to integers that is defined everywhere; std::bit_cast is, and it refuses types of different
 * sizes at compile time.
 */
template <typename To, typename From>
constexpr To function_cast(From from) noexcept {
    static_assert(sizeof(To) == sizeof(From), "function_cast between types of different sizes");
    return std::bit_cast<To>(from);
}

} // namespace wk::common

#endif
