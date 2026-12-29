/* SPDX-License-Identifier: GPL-3.0-or-later */
/* For a game's own library, which is compiled without any C library (tools/build_rom_code.py): what vr4300_ops.h and vr4300_run.h
 * need of <string.h>. Every size there is a constant, so the compiler writes the copying itself. */
#ifndef RECOMPARCH_N64_LIBRARY_STRING_H
#define RECOMPARCH_N64_LIBRARY_STRING_H
#define memcpy __builtin_memcpy
#define memset __builtin_memset
#endif
