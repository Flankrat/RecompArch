// SPDX-License-Identifier: GPL-3.0-or-later
// What the test programs stand on instead of a C library: they run the same under QEMU (as a Linux program)
// and in tools/ps3_test/ppu_programs.cpp, with two system calls: write and exit.
#pragma once
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long u64;
typedef int s32;
typedef long s64;

static long system_call(long number, long a, long b, long c)
{
    register long r0 __asm__("0") = number;
    register long r3 __asm__("3") = a;
    register long r4 __asm__("4") = b;
    register long r5 __asm__("5") = c;
    __asm__ volatile("sc" : "+r"(r0), "+r"(r3), "+r"(r4), "+r"(r5) : : "6", "7", "8", "9", "10", "11", "12", "cr0", "ctr", "memory");
    return r3;
}
__attribute__((unused)) static void say(const char* text)
{
    long n = 0;
    while (text[n]) n++;
    system_call(4, 1, (long)text, n);
}
__attribute__((unused)) static void say_number(const char* name, u64 v)
{
    char line[17];
    for (int k = 15; k >= 0; k--, v >>= 4) line[k] = "0123456789ABCDEF"[v & 15];
    line[16] = 0;
    say(name);
    say(" ");
    say(line);
    say("\n");
}
// compilers call these by themselves
void* memcpy(void* to, const void* from, unsigned long n)
{
    u8* t = to;
    const u8* f = from;
    while (n--) *t++ = *f++;
    return to;
}
void* memset(void* to, int v, unsigned long n)
{
    u8* t = to;
    while (n--) *t++ = (u8)v;
    return to;
}
static int test(void);
void begin(void)
{
    system_call(1, test(), 0, 0);
    for (;;) {}
}
__asm__(".section .opd,\"aw\"\n.globl _start\n_start: .quad ._start,.TOC.@tocbase,0\n.text\n._start: li 0,0\n stdu 0,-256(1)\n bl begin\n nop\n");
