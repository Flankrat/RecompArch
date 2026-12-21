// SPDX-License-Identifier: GPL-3.0-or-later
// __chkstk for the game's library (game_dll_support.cpp) and for the pieces compiled while a
// game plays (hot_dll_support.cpp): Windows x64 only, where these libraries have no C library
// to take it from. Included by exactly one file of each library.
//
// Why it is needed. A thread's stack on Windows is reserved in full (256 MiB here: the program's
// /STACK and kernel/threads.cpp GUEST_THREAD_STACK_SIZE) but only a little of it is committed
// (64 KiB for a fiber: platform/win32/fiber.cpp). Below the committed part sits one guard page;
// touching it makes Windows commit it and move the guard one page down. That only works when
// the stack is touched page by page. A function whose frame is bigger than a page can jump
// straight past the guard page, and its first write then lands on reserved memory that was
// never committed: an access violation. The crash handler can't even run then (it would need
// that same stack), so the program just ends. Compilers prevent this by calling __chkstk from
// such a function's prologue, with the frame's size in RAX, before moving the stack pointer:
// it touches every page of the new frame from the top down, so the guard page is met in order.
// The game's libraries were built without these calls (-mno-stack-arg-probe), on the belief that
// the program's stacks were committed; most frames are small, but a function the recompiler
// compiles unoptimized (tools/recomp.py HUGE_FUNCTION, more than 16,384 instructions) keeps
// every temporary on the stack. Metroid Prime 1 in Metroid Prime Trilogy has one with a 111 KiB
// frame (more than the 64 KiB committed), called right after the trilogy's menu boots it: the
// game ended there, with no crash report.
//
// The contract (Microsoft's x64 software conventions): RAX holds the number of bytes the caller
// is about to subtract from RSP; __chkstk touches that much stack below the caller's RSP and
// changes no register but R10, R11 and the flags (RSP is moved by the caller afterwards).
#pragma once

#if defined(_WIN32) && defined(__x86_64__)
__asm__(
    "\t.text\n"
    "\t.globl __chkstk\n"
    "__chkstk:\n"
    "\tleaq 8(%rsp), %r10\n"      // the caller's RSP (above the return address)
    "\tmovq %rax, %r11\n"         // bytes still to touch
    "1:\n"
    "\tcmpq $0x1000, %r11\n"
    "\tjb 2f\n"
    "\tsubq $0x1000, %r10\n"      // one page further down ...
    "\ttestb $0, (%r10)\n"        // ... read (the guard page, if it is that one, moves down)
    "\tsubq $0x1000, %r11\n"
    "\tjmp 1b\n"
    "2:\n"
    "\tsubq %r11, %r10\n"         // the rest, less than a page: the frame's lowest byte
    "\ttestb $0, (%r10)\n"
    "\tretq\n");
#endif
