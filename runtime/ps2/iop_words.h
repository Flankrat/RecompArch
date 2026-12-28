// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch. What a call to the I/O side brings along and takes back (iop.cpp, iop_disc.cpp): words and texts in one buffer.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace iop
{
inline uint32_t U(const std::vector<uint8_t>& a, uint32_t word)
{
    uint32_t v = 0;
    if (word * 4 + 4 <= a.size())
        std::memcpy(&v, &a[word * 4], 4);
    return v;
}
inline void Set(std::vector<uint8_t>& a, uint32_t word, uint32_t v)
{
    if (word * 4 + 4 <= a.size())
        std::memcpy(&a[word * 4], &v, 4);
}
inline std::string Text(const std::vector<uint8_t>& a, uint32_t at, uint32_t most)
{
    const size_t end = std::min<size_t>(a.size(), (size_t)at + most);
    const auto from = a.begin() + (ptrdiff_t)std::min<size_t>(at, a.size()), to = a.begin() + (ptrdiff_t)std::max<size_t>(end, std::min<size_t>(at, a.size()));
    return std::string(from, std::find(from, to, 0));
}
} // namespace iop
