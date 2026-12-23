// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Windows' own functions, for the few files that call them: after all their other #includes, because of its macros.
#ifdef _WIN32
#undef GetTickCount
#include <windows.h>
#define GetTickCount PcMilliseconds
#endif
