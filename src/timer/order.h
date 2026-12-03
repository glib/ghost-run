#pragma once

#include <cstdint>
#include <cstring>

namespace ghostrun::timer {

/// Rust's `f64::total_cmp` as -1/0/1: a total order on doubles (NaNs last
/// for positive, negative zero before zero), which the Rust code sorted by.
inline int totalCmp(double a, double b)
{
    auto key = [](double x) {
        std::int64_t bits = 0;
        std::memcpy(&bits, &x, sizeof x);
        return bits ^ std::int64_t(std::uint64_t(bits >> 63) >> 1);
    };
    const auto ka = key(a);
    const auto kb = key(b);
    return ka < kb ? -1 : (ka > kb ? 1 : 0);
}

template<class T> int cmp3(const T &a, const T &b)
{
    return a < b ? -1 : (b < a ? 1 : 0);
}

} // namespace ghostrun::timer
