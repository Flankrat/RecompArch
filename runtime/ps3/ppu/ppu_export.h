// SPDX-License-Identifier: GPL-3.0-or-later
// What a program's code library (ppu_library.h) shows to the outside
#pragma once
#ifdef _WIN32
#define PPU_EXPORT extern "C" __declspec(dllexport)
#else
#define PPU_EXPORT extern "C" __attribute__((visibility("default")))
#endif
