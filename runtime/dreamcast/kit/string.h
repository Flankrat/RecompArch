// SPDX-License-Identifier: GPL-3.0-or-later
// string.h for a game's own library, which is built without a C library (tools/build_rom_code.py): sh_state.h and
// sh_fpu.h copy a few bytes of a known size, which the compiler does by itself. Only on that build's include path.
#pragma once
#define memcpy(to, from, size) __builtin_memcpy(to, from, size)
