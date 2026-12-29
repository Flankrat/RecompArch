// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch. What iop_modules.cpp and iop_library.cpp share: the second processor's registers, where our own few pieces of code lie in
// its memory, and how a system call says which function is meant.
#pragma once
#include <cstdint>

#include "mips/mips_state.h"

namespace iop
{
class Modules;
struct Processor
{
    static constexpr uint32_t RAM = 2u << 20;
    MipsState s{};
    Modules* modules = nullptr;
    uint8_t* ram = nullptr;
    uint8_t scratch[1024]{};
};

// Our part of its memory, below 0x10000 (0x1000 to 0x9000: iop.cpp's packets, call buffer and services).
constexpr uint32_t STUB_THREAD_END = 0x9000, STUB_CALL_END = 0x9010, STUB_IDLE = 0x9020, STUB_NEXT = 0x9030, STUB_SLEEP = 0x9040, STUB_DONE = 0x9050, STUB_SERVE = 0x9100, STUB_LOOP = 0x9200,
                   LISTEN_PACKETS = 0xA000, LETTERS = 0xB000, CALL_STACK_TOP = 0xF000;
constexpr int FIRST_MODULE = 1024; // the number of the first one that runs (iop.cpp numbers the ones it answers for from 32 on)

// The libraries of the console's own, in the order of NAMES (iop_library.cpp).
enum : uint32_t
{
    OURS, L_SYSMEM, L_LOADCORE, L_MODLOAD, L_THBASE, L_THSEMAP, L_THEVENT, L_THMSGBX, L_THFPOOL, L_THVPOOL, L_INTRMAN, L_TIMRMAN, L_VBLANK, L_DMACMAN, L_SYSCLIB, L_STDIO, L_IOMAN, L_SIFMAN,
    L_SIFCMD, L_CDVDMAN, L_HEAPLIB, L_REFUSED
};
enum : uint32_t { OUR_THREAD_END, OUR_CALL_END, OUR_REQUEST_DONE };
constexpr uint32_t CodeOf(uint32_t library, uint32_t function) { return (library << 10 | (function & 0x3FF)) << 6 | 0x40000 << 6 | 0x0C; } // syscall with a number (never 0)
} // namespace iop
