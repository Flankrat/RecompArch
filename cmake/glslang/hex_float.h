// SPDX-License-Identifier: GPL-3.0-or-later
// A replacement for glslang's SPIRV/hex_float.h (CMakeLists.txt copies it over that file when
// glslang is fetched). glslang's own copy comes from SPIRV-Tools under the Apache License 2.0,
// which is not compatible with version 2 of the GPL (RecompArch is GPL-2.0-or-later and stays
// usable under version 2); the rest of glslang is BSD/MIT. Apache-2.0 code stays out of the
// main program (see CONTRIBUTING.md).
// glslang uses the header only in SpvBuilder.cpp, to turn a float constant into the bits of a
// 16-bit or 8-bit float:
//   HexFloat<FloatProxy<float>> f(x); HexFloat<FloatProxy<T>> t(0);
//   f.castTo(t, kRoundToZero); t.value().getAsFloat().get_value();
// This is exactly that much, written for RecompArch from the IEEE 754 / OCP FP8 layouts:
//   half: 1-5-10 bits, bias 15; E5M2: 1-5-2, bias 15; E4M3: 1-4-3, bias 7, no infinities,
//   all-ones exponent + mantissa is the NaN, 448 the largest.
#pragma once
// the standard headers the original pulls in (SpvBuilder.cpp may lean on them)
#include <cassert>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>

namespace spvutils
{
enum round_direction { kRoundToZero, kRoundToNearestEven, kRoundToPositiveInfinity, kRoundToNegativeInfinity };

// a small float format: its bits, and how they're laid out
template <typename Bits, int ExpBits, int MantBits, int Bias, bool HasInf>
struct SmallFloat
{
    Bits bits = 0;
    SmallFloat() = default;
    explicit SmallFloat(Bits b) : bits(b) {}
    Bits get_value() const { return bits; }
    static constexpr int kExpBits = ExpBits, kMantBits = MantBits, kBias = Bias;
    static constexpr bool kHasInf = HasInf;
};
using Float16 = SmallFloat<uint16_t, 5, 10, 15, true>;
using FloatE5M2 = SmallFloat<uint8_t, 5, 2, 15, true>;
using FloatE4M3 = SmallFloat<uint8_t, 4, 3, 7, false>;

// holds a value of type T (float, or one of the small formats above)
template <typename T>
struct FloatProxy
{
    T data{};
    FloatProxy() = default;
    explicit FloatProxy(T v) : data(v) {}
    T getAsFloat() const { return data; }
};

// float to a small format, rounded towards zero (the only rounding glslang asks for)
template <typename S>
inline S FloatToSmall(float f)
{
    using B = decltype(S{}.bits);
    uint32_t u;
    std::memcpy(&u, &f, 4);
    const uint32_t sign = u >> 31;
    const int exp = (int)((u >> 23) & 0xFF);
    const uint32_t mant = u & 0x7FFFFF;
    const int mbits = S::kMantBits;
    const uint32_t emax = (1u << S::kExpBits) - 1;
    const uint32_t signBit = sign << (S::kExpBits + mbits);
    auto make = [&](uint32_t e, uint32_t m) { return S((B)(signBit | (e << mbits) | m)); };
    if (exp == 0xFF)
    {
        if (mant != 0 || !S::kHasInf) return make(emax, (1u << mbits) - 1);   // NaN
        return make(emax, 0);                                                 // infinity
    }
    if (exp == 0) return make(0, 0);   // zero, and float denormals (far too small)
    const int e = exp - 127 + S::kBias;   // the exponent in the small format
    // too large: infinity, or for E4M3 (which has none) its NaN, as glslang's original gives. E4M3's
    // all-ones exponent is still a finite range, so a value there whose truncated mantissa comes
    // out all ones (480 and up) also lands on the NaN pattern, again matching the original.
    const uint32_t maxE = S::kHasInf ? emax - 1 : emax;
    if (e > (int)maxE) return S::kHasInf ? make(emax, 0) : make(emax, (1u << mbits) - 1);
    if (e <= 0)
    {
        // a denormal: the significand (with its leading 1) shifted down, the lost bits dropped
        const int shift = 24 - mbits - e;
        if (shift >= 24) return make(0, 0);
        return make(0, (mant | 0x800000) >> shift);
    }
    return make((uint32_t)e, mant >> (23 - mbits));
}

template <typename P>
class HexFloat;

// the source side: a 32-bit float
template <>
class HexFloat<FloatProxy<float>>
{
public:
    explicit HexFloat(float f) : v_(f) {}
    FloatProxy<float> value() const { return v_; }
    template <typename S>
    void castTo(HexFloat<FloatProxy<S>>& other, round_direction) const
    {
        other.set(FloatProxy<S>(FloatToSmall<S>(v_.data)));
    }

private:
    FloatProxy<float> v_;
};

// the destination side: a small format, made from its raw bits
template <typename S>
class HexFloat<FloatProxy<S>>
{
public:
    explicit HexFloat(int bits) : v_(S((decltype(S{}.bits))bits)) {}
    FloatProxy<S> value() const { return v_; }
    void set(FloatProxy<S> v) { v_ = v; }

private:
    FloatProxy<S> v_;
};
}   // namespace spvutils
