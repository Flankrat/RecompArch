// SPDX-License-Identifier: GPL-3.0-or-later
// A program for testing the ARM recompiler (test_arm_functions.py): Thumb functions longer than a branch reaches
// (2 KB), where compilers use BL as a jump, and the switches GCC and clang write in them. arm_far.txt holds
// it compiled, with the results an outside reference got. arm_far.s has what a compiler expects from its library.
typedef unsigned int u32; typedef int s32; typedef unsigned char u8;
#define NOINLINE __attribute__((noinline))
extern u32 divide(u32 a, u32 b, u32* rest);
u32 __aeabi_uidiv(u32 a, u32 b) { u32 rest; return divide(a, b, &rest); }
static volatile u32 board[32] = {3, 1, 4, 1, 5, 9, 2, 6};

// some work of about 40 bytes that no compiler can shorten
#define WORK(k) a += board[(k) & 31] ^ a << 5; if (a >> ((k) & 15) & 1) b += a * ((k) + 3); else b ^= board[(k) * 7 & 31] + (k);
#define WORK4(k) WORK(k) WORK((k) + 1) WORK((k) + 2) WORK((k) + 3)
#define WORK8(k) WORK4(k) WORK4((k) + 9)
#define WORK16(k) WORK8(k) WORK8((k) + 4)

// a switch on a rest, without anything special
NOINLINE static u32 days(u32 x)
{
    switch (x % 7) { case 0: return 31; case 1: return x + 28; case 2: board[1]++; return 5; case 3: return x ^ 30; case 4: return board[2]; case 5: return x * 9; }
    return 77;
}
// two switches in a loop, in a function too long for a branch; the second one counts from 3
NOINLINE static u32 steps(u32 op, u32 a)
{
    u32 b = op;
    for (u32 i = 0; i < 9; i++)
    {
        switch ((op + i) % 8)
        {
        case 0: WORK8(1) break;     case 1: WORK8(6) break;     case 2: b += 5; WORK8(11) break;    case 3: a ^= b; break;
        case 4: WORK8(17) break;    case 5: WORK8(22)           case 6: WORK8(27) break;            default: a--;
        }
        switch (b % 13)
        {
        case 3: WORK8(2) break;     case 4: a += 70; break;     case 5: WORK8(12) break;    case 6: WORK8(18) break;
        case 7: if (a & 8) return a - b; WORK8(23) break;       case 8: WORK8(28) break;    case 9: b++; continue;
        default: WORK8(31)
        }
    }
    return a + b;
}
// a loop whose end lies too far from its beginning for a branch back
NOINLINE static u32 rounds(u32 n, u32 a)
{
    u32 b = 1;
    do
    {
        a = a * 5 + n;
        if ((a & 0xFFF) == 9) { WORK16(1) WORK16(8) WORK16(15) WORK16(21) WORK16(26) }
        b += a >> 3;
    } while (--n);
    return a + b;
}
// a small machine that jumps by a table of labels, and has an ordinary switch beside it
NOINLINE static u32 machine(u32 x, u32 a)
{
    static const void* const labels[] = {&&stop, &&add, &&turn, &&pick, &&add, &&turn};
    static const u8 program[] = {1, 3, 2, 4, 3, 5, 3, 1, 0};
    const u8* at = program + (x & 0xFF) / 40; u32 b = x;
    goto *labels[*at++];
add: a += b + 7; goto *labels[*at++];
turn: a = a << 9 | a >> 23; goto *labels[*at++];
pick:
    switch (a & 7) { case 0: b += 3; break; case 1: b ^= a; break; case 2: b *= 5; break; case 3: a++; break; case 5: b--; break; case 6: WORK(5) break; }
    goto *labels[*at++];
stop: return a ^ b;
}
// functions only a table names, one of them a long one, and one that ends in another
typedef u32 Rule(u32, u32);
static u32 twice(u32 x, u32 y) { return x * 2 + y; }
static u32 onward(u32 x, u32 y) { return y & 1 ? days(x) : steps(x, y); }
static Rule* const rules[] = {twice, onward, machine, steps};
NOINLINE static u32 chain(u32 x)
{
    u32 r = x;
    for (u32 i = 0; i < 12; i++) r = rules[(r ^ i) & 3](r & 0xFF, i);
    return r;
}

u32 run(u32 which, u32 x)
{
    switch (which)
    {
    case 0: return days(x);
    case 1: return steps(x, x * 77 + 1);
    case 2: return rounds(x * 4000 + 1, x);
    case 3: return machine(x, x * x);
    case 4: return chain(x);
    case 5: return steps(x & 3, 0x10000 + x) + days(x + 1);
    default: return board[x & 31];
    }
}
