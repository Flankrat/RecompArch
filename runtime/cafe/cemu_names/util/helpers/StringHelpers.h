// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdlib>
namespace StringHelpers
{
inline int ToInt(const std::string& text) { return std::atoi(text.c_str()); }
}
