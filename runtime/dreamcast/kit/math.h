// SPDX-License-Identifier: GPL-3.0-or-later
// math.h for a game's own library, which is built without a C library (tools/build_rom_code.py). sh_fpu.h wants one
// function of it, fmaf, and dc_bus.h takes that from the program; so nothing is left. Only on that build's include path.
#pragma once
