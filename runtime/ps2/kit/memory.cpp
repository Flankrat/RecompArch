// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
// What the compiler itself calls in a library without a C library: copying, filling and comparing memory, and on Windows the check of a big stack
// frame. Part of every PlayStation 2 program's own library (tools/library_cores/core_ps2.py).
#include <stddef.h>
#include <stdint.h>

#include "cpu/game_dll_stack_probe.h"

extern "C" void* memcpy(void* to, const void* from, size_t size)
{
    uint8_t* t = static_cast<uint8_t*>(to);
    const uint8_t* f = static_cast<const uint8_t*>(from);
    for (; size >= 16; size -= 16, t += 16, f += 16)
        __builtin_memcpy_inline(t, f, 16);
    while (size--)
        *t++ = *f++;
    return to;
}
extern "C" void* memset(void* to, int value, size_t size)
{
    uint8_t* t = static_cast<uint8_t*>(to);
    for (; size >= 16; size -= 16, t += 16)
        __builtin_memset_inline(t, value, 16);
    while (size--)
        *t++ = (uint8_t)value;
    return to;
}
extern "C" int memcmp(const void* a, const void* b, size_t size)
{
    const uint8_t *x = static_cast<const uint8_t*>(a), *y = static_cast<const uint8_t*>(b);
    for (; size >= 8; size -= 8, x += 8, y += 8) // (equal stretches fast; the first difference is found below)
    {
        uint64_t p, q;
        __builtin_memcpy_inline(&p, x, 8);
        __builtin_memcpy_inline(&q, y, 8);
        if (p != q)
            break;
    }
    for (; size; size--, x++, y++)
        if (*x != *y)
            return *x < *y ? -1 : 1;
    return 0;
}
#ifdef _WIN32
extern "C" const int _fltused = 0x9875; // (the linker asks for it where there is floating point)
#endif
