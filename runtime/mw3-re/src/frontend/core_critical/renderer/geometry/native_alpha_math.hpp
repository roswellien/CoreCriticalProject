#pragma once

#include <cstdint>
#include <cstring>
#include <stdexcept>

// CPU emulation of the integer shader operations, for native-oracle checks.
namespace cc::geometry::alpha {
template <class To, class From> To bits(From value) {
    static_assert(sizeof(To) == sizeof(From));
    To result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}
inline float divide(float a, float b) {
    const auto x = bits<std::uint32_t>(a), y = bits<std::uint32_t>(b);
    const auto sign = (x ^ y) & 0x80000000u;
    auto xm = x & 0x7fffffu, ym = y & 0x7fffffu;
    int xe = int((x >> 23) & 255), ye = int((y >> 23) & 255);
    if (xe == 255 || ye == 255 || (!ym && !ye))
        throw std::domain_error(
            "Native alpha division requires finite operands and nonzero divisor");
    if (!xm && !xe)
        return bits<float>(sign);
    if (xe)
        xm |= 0x800000u;
    else
        xe = 1;
    if (ye)
        ym |= 0x800000u;
    else
        ye = 1;
    while (xm < 0x800000u) {
        xm <<= 1;
        --xe;
    }
    while (ym < 0x800000u) {
        ym <<= 1;
        --ye;
    }
    const int shift = xm < ym ? 24 : 23;
    int e = xe - ye + 127 - (shift - 23);
    const auto n = std::uint64_t(xm) << shift;
    auto q = n / ym;
    const auto r = n % ym;
    if (e <= 0) {
        const int s = 1 - e;
        if (s > 24)
            return bits<float>(sign);
        const auto mask = (std::uint64_t(1) << s) - 1;
        const auto lost = q & mask, halfway = std::uint64_t(1) << (s - 1);
        q >>= s;
        if (lost > halfway || (lost == halfway && (r || (q & 1))))
            ++q;
        return bits<float>(sign | std::uint32_t(q));
    }
    if (2 * r > ym || (2 * r == ym && (q & 1)))
        ++q;
    if (q == 0x1000000) {
        q >>= 1;
        ++e;
    }
    if (e >= 255)
        throw std::overflow_error("Native alpha quotient overflow");
    return bits<float>(sign | (std::uint32_t(e) << 23) | (std::uint32_t(q) & 0x7fffffu));
}
inline double sqrt64(double value) {
    const auto raw = bits<std::uint64_t>(value);
    if (!(raw & 0x7fffffffffffffffULL))
        return value;
    int e = int((raw >> 52) & 2047);
    if (e == 2047 || (raw >> 63))
        throw std::domain_error("Native alpha sqrt domain");
    auto m = raw & 0xfffffffffffffULL;
    if (e)
        m |= 0x10000000000000ULL;
    else
        e = 1;
    while (m < 0x10000000000000ULL) {
        m <<= 1;
        --e;
    }
    e -= 1023;
    if (e & 1) {
        m <<= 1;
        --e;
    }
    const auto lo = m << 52, hi = m >> 12;
    std::uint64_t q = 0, r = 0;
    for (int i = 52; i >= 0; --i) {
        const int bit = i * 2;
        const auto pair = bit >= 64 ? (hi >> (bit - 64)) & 3 : (lo >> bit) & 3;
        r = (r << 2) | pair;
        const auto trial = (q << 2) | 1;
        q <<= 1;
        if (r >= trial) {
            r -= trial;
            ++q;
        }
    }
    if (r > q)
        ++q;
    int exponent = e / 2 + 1023;
    if (q == 0x20000000000000ULL) {
        q >>= 1;
        ++exponent;
    }
    return bits<double>((std::uint64_t(exponent) << 52) | (q & 0xfffffffffffffULL));
}
inline float sqrt32(float value) {
    const auto raw = bits<std::uint32_t>(value);
    if (!(raw & 0x7fffffffu))
        return value;
    int e = int((raw >> 23) & 255);
    if (e == 255 || (raw >> 31))
        throw std::domain_error("Native alpha sqrt domain");
    auto m = raw & 0x7fffffu;
    if (e)
        m |= 0x800000u;
    else
        e = 1;
    while (m < 0x800000u) {
        m <<= 1;
        --e;
    }
    e -= 127;
    if (e & 1) {
        m <<= 1;
        --e;
    }
    const auto n = std::uint64_t(m) << 23;
    std::uint64_t q = 0, r = 0;
    for (int i = 23; i >= 0; --i) {
        r = (r << 2) | ((n >> (i * 2)) & 3);
        const auto trial = (q << 2) | 1;
        q <<= 1;
        if (r >= trial) {
            r -= trial;
            ++q;
        }
    }
    if (r > q)
        ++q;
    int exponent = e / 2 + 127;
    if (q == 0x1000000) {
        q >>= 1;
        ++exponent;
    }
    return bits<float>((std::uint32_t(exponent) << 23) | (std::uint32_t(q) & 0x7fffffu));
}
} // namespace cc::geometry::alpha
