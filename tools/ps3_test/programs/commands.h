// SPDX-License-Identifier: GPL-3.0-or-later
// Writing commands for the graphics processor by hand, as PSL1GHT's librsx (MIT) writes them. For picture.c and triangles.c.
#include "ps3.h"

typedef struct { u32 begin, end, current, callback; } Context;
static Context* c;
static u32 context;
static void room(u32 n) // for a whole command: it can't go on in the next part
{
    if (c->current + 4 * n > c->end) // the part is full: whoever gave us the list knows what to do
    {
        const u32* const d = (const u32*)(u64)c->callback;
        register u64 r3 __asm__("3") = context;
        register u64 r4 __asm__("4") = n;
        register u64 code __asm__("5") = d[0];
        __asm__ volatile("mr 31,2\n stdu 1,-128(1)\n mtctr 5\n bctrl\n addi 1,1,128\n mr 2,31" : "+r"(r3), "+r"(r4), "+r"(code) : : "0", "6", "7", "8", "9", "10", "11", "12", "31", "ctr", "lr", "cr0", "cr1", "cr5", "cr6", "cr7", "xer", "memory");
    }
}
static void put(u32 v)
{
    *(volatile u32*)(u64)c->current = v;
    c->current += 4;
}
UNUSED static void one(u32 unit, u32 method, u32 v) { room(2); put(1 << 18 | unit << 13 | method); put(v); }
UNUSED static void many(u32 unit, u32 method, u32 n, const u32* v)
{
    room(n + 1);
    put(n << 18 | unit << 13 | method);
    while (n--) put(*v++);
}
#define MANY(unit, method, ...) do { const u32 v_[] = { __VA_ARGS__ }; many(unit, method, sizeof v_ / 4, v_); } while (0)
UNUSED static void flush(void)
{
    u32 offset;
    gcm_offset(c->current, &offset);
    __asm__ volatile("sync");
    gcm_control()[0] = offset;
}
static u32 mark = 100;
UNUSED static void finish(void) // waits until everything has been done
{
    one(0, 0x1D6C, 16 * 255); // the mark goes through the end of the pipe, where red and blue change places
    one(0, 0x1D70, (mark & 0xFF00FF00) | (mark >> 16 & 255) | (mark & 255) << 16);
    flush();
    while (*gcm_label(255) != mark) call(141, 30);
    mark++;
}
