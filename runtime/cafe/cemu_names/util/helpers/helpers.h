// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
inline uint32 GetPhysicalCoreCount() { return std::max(1u, std::thread::hardware_concurrency() / 2); }
template <class T> T ConvertString(std::string_view text, int base = 10) { T v{}; std::from_chars(text.data(), text.data() + text.size(), v, base); return v; }
