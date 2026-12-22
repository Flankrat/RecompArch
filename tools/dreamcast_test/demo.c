// SPDX-License-Identifier: GPL-3.0-or-later
// demo.c: a small Dreamcast program of our own that uses the machine the way games do, without any
// system calls: timers, interrupts, transfers, the store queues, a controller, a memory unit and the
// graphics chip. It checks what it can itself and says so on the serial port; the picture is checked by
// tools/tests/test_dreamcast.py. Needs nothing from a console or an SDK.
//
// Building it again (Linux; the finished demo.bin is in the repository so tests need no SH-4 compiler):
//   sh4-linux-gnu-gcc -O2 -m4 -ml -ffreestanding -fno-pic -fno-builtin -nostdlib -static
//       -fno-tree-loop-distribute-patterns -Wl,--build-id=none -T demo.ld demo.c -o demo.elf -lgcc
//   sh4-linux-gnu-objcopy -O binary demo.elf demo.bin
// demo.bin was made with GCC 14.2.0 and binutils 2.44 (Debian 13's gcc-sh4-linux-gnu, 14.2.0-19): 7,060
// bytes. Other versions give other bytes (GCC 13.3: 7,032) but the same text and picture.
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
#define R32(a) (*(volatile u32*)(a))
#define R16(a) (*(volatile u16*)(a))
#define R8(a) (*(volatile u8*)(a))
#define SB(a) R32(0xA05F6000 + (a))
#define PVR(a) R32(0xA05F8000 + (a))
#define VIDEO32 0xA5000000u         // video memory, one chip after the other
#define UNCACHED(p) (((u32)(p) & 0x1FFFFFFF) | 0xA0000000)
#define PHYSICAL(p) ((u32)(p) & 0x1FFFFFFF)

// Start: a stack, empty variables, then main. The exception table follows; SR.RB is set while a
// handler starts, so R0 there is the spare one.
__asm__(".section .start,\"ax\"\n .global _start\n"
        "_start: mov.l 1f,r15\n mov.l 2f,r0\n mov.l 3f,r1\n mov #0,r2\n"
        "0: cmp/hs r1,r0\n bt 4f\n mov.l r2,@r0\n bra 0b\n add #4,r0\n"
        "4: mov.l 5f,r0\n jmp @r0\n nop\n .align 2\n"
        "1: .long 0x8C00F000\n2: .long bss_start\n3: .long bss_end\n5: .long main\n"
        ".align 8\nvectors: .org vectors + 0x100\n mov.l 6f,r0\n jmp @r0\n nop\n .align 2\n6: .long on_trap\n"
        ".org vectors + 0x600\n mov.l 7f,r0\n jmp @r0\n nop\n .align 2\n7: .long on_interrupt\n.text\n");
extern u8 vectors[];

void* memset(void* p, int v, unsigned n) { u8* d = p; while (n--) *d++ = (u8)v; return p; }     // (the compiler asks for it)
static void put(char c) { while (!(R16(0xFFE80010) & 0x20)) { } R8(0xFFE8000C) = c; }
static void say(const char* s) { while (*s) put(*s++); }
static void hex(u32 v) { for (int i = 28; i >= 0; i -= 4) put("0123456789ABCDEF"[v >> i & 15]); }
static void check(const char* what, int ok) { say(ok ? "ok   " : "BAD  "); say(what); put('\n'); }

static volatile u32 blanks, ticks, renders, lists, maples, transfers, traps, strange;

__attribute__((interrupt_handler)) void on_trap(void)
{
    if (R32(0xFF000024) == 0x160 && R32(0xFF000020) == 0x42 << 2) traps++;
    else strange = R32(0xFF000024);
}
__attribute__((interrupt_handler)) void on_interrupt(void)
{
    const u32 code = R32(0xFF000028);
    if (code == 0x420)                                      // timer 1
    {
        R16(0xFFD8001C) &= ~0x100;
        ticks++;
    }
    else if (code == 0x320 || code == 0x360 || code == 0x3A0)
    {
        const u32 now = SB(0x900) & 0x3FFFFFFF;
        SB(0x900) = now;
        if (now & 1 << 3) blanks++;
        if (now & 1 << 2) renders++;
        if (now & 1 << 12) maples++;
        if (now & 1 << 19) transfers++;
        lists |= now & (1 << 7 | 1 << 9 | 1 << 21);
    }
    else strange = code;
}
static void set_sr(u32 v) { __asm__ volatile("ldc %0,sr" : : "r"(v) : "memory", "t"); }
static void sleep(void) { __asm__ volatile("sleep" : : : "memory"); }
// (looking and sleeping in one go would need interrupts held off; the screen's own beat wakes us anyway)
#define WAIT(what) while (!(what)) sleep()

static void test_timers(void)
{
    R8(0xFFD80004) = 0;
    R32(0xFFD80008) = R32(0xFFD8000C) = ~0u, R16(0xFFD80010) = 0;       // timer 0: runs down from the top, 12.5 MHz
    R32(0xFFD80014) = R32(0xFFD80018) = 12500 - 1, R16(0xFFD8001C) = 0x20;     // timer 1: an interrupt a millisecond
    R16(0xFFD00004) = 0x0F00;                               // at the highest level
    R8(0xFFD80004) = 3;
    const u32 from = R32(0xFFD8000C);
    WAIT(ticks >= 20);
    const u32 took = from - R32(0xFFD8000C);
    check("timer 1 interrupts, against timer 0", took >= 20 * 12500 - 100 && took < 20 * 12500 + 1000);
    R16(0xFFD8001C) = 0;
}

static u32 source[1024] __attribute__((aligned(32))), target[1024] __attribute__((aligned(32)));
static int same(void)
{
    for (int i = 0; i < 1024; i++) if (R32(UNCACHED(&target[i])) != R32(UNCACHED(&source[i]))) return 0;
    return 1;
}
// 32 bytes at a time through the processor's store queues
static void queue_copy(u32 physical, const u32* from, int count)
{
    R32(0xFF000038) = R32(0xFF00003C) = physical >> 24 & 0x1C;
    volatile u32* q = (volatile u32*)(0xE0000000 | (physical & 0x03FFFFE0));
    for (; count > 0; count--, q += 8, from += 8)
    {
        for (int i = 0; i < 8; i++) q[i] = from[i];
        __asm__ volatile("pref @%0" : : "r"(q) : "memory");
    }
}
static void test_transfers(void)
{
    for (u32 i = 0; i < 1024; i++) R32(UNCACHED(&source[i])) = i * 0x9E3779B9u + 1;
    R32(0xFFA00040) = 1;
    R32(0xFFA00010) = PHYSICAL(source), R32(0xFFA00014) = PHYSICAL(target), R32(0xFFA00018) = 4096 / 32;
    R32(0xFFA0001C) = 0x5441;                               // both addresses count up, by itself, 32 bytes, go
    while (!(R32(0xFFA0001C) & 2)) { }
    check("transfer channel 1", same() && R32(0xFFA00018) == 0);
    for (int i = 0; i < 1024; i++) R32(UNCACHED(&target[i])) = 0;
    queue_copy(PHYSICAL(target), (u32*)UNCACHED(source), 128);
    check("store queues", same());
    __asm__ volatile("trapa #0x42");
    check("trapa", traps == 1);
}

// ---- controllers
static u32 request[256] __attribute__((aligned(32))), answer[256] __attribute__((aligned(32)));
static volatile u32* maple(int command, int address, int words, const u32* data)
{
    volatile u32 *q = (volatile u32*)UNCACHED(request), *a = (volatile u32*)UNCACHED(answer);
    a[0] = 0x12345678;
    q[0] = 0x80000000u | words;                             // the last request; port 0
    q[1] = PHYSICAL(answer);
    q[2] = command | address << 8 | words << 24;
    for (int i = 0; i < words; i++) q[3 + i] = data[i];
    const u32 before = maples;
    SB(0xC04) = PHYSICAL(request);
    SB(0xC18) = 1;
    WAIT(maples != before);
    return a;
}
static void test_controllers(void)
{
    SB(0xC80) = 0xC3500000;                                 // 2 million bits a second
    SB(0xC8C) = 0x6155404F;                                 // which memory transfers may touch: all of it
    SB(0xC10) = 0, SB(0xC14) = 1;
    volatile u32* a = maple(1, 0x20, 0, 0);
    check("a controller answers", (a[0] & 0xFF) == 5 && a[1] == 0x01000000 && (a[0] >> 16 & 0xFF) == 0x21);
    u32 q[3 + 128] = {0x01000000};
    a = maple(9, 0x20, 1, q);
    say("buttons "), hex(a[2]), put(' '), hex(a[3]), put('\n');
    a = maple(1, 0x01, 0, 0);
    check("a memory unit answers", (a[0] & 0xFF) == 5 && (a[1] & 0x02000000));
    int good = 1;
    for (int part = 0; part < 4; part++)
    {
        q[0] = 0x02000000, q[1] = 77 << 24 | part << 8;     // (block numbers: upper byte first)
        for (int i = 0; i < 32; i++) q[2 + i] = 0x01010101u * i + part * 1000;
        good &= (maple(12, 0x01, 34, q)[0] & 0xFF) == 7;
    }
    q[0] = 0x02000000, q[1] = 77 << 24;
    a = maple(11, 0x01, 2, q);
    good &= (a[0] & 0xFF) == 8 && a[0] >> 24 == 130;
    for (int i = 0; i < 128; i++) good &= a[3 + i] == 0x01010101u * (i & 31) + (i >> 5) * 1000;
    check("a block written and read back", good);
    check("an empty port", maple(1, 0x60, 0, 0)[0] == 0xFFFFFFFF);
}

// ---- the picture
#define FRAME0 0x000000u            // where things lie in video memory (as the 32-bit side counts it)
#define FRAME1 0x200000u
#define LISTS 0x100000u             // what the graphics chip builds from our polygons
#define BINS 0x0A0000u
#define TILES 0x0F0000u
#define TEXTURES 0x600000u          // (as the 64-bit side counts it)

static void video(void)
{
    PVR(0x08) = 7, PVR(0x08) = 0;
    PVR(0xA0) = 0x20, PVR(0xA8) = 0x15D1C951;
    PVR(0x30) = 0x101, PVR(0x7C) = 0x0027DF77, PVR(0x80) = 7, PVR(0x118) = 0x8040, PVR(0x74) = 0;
    PVR(0xBC) = ~0u, PVR(0xC0) = 0, PVR(0x110) = 0x93F39, PVR(0xF4) = 0x400;
    PVR(0xD0) = 0x100, PVR(0xD8) = 524 << 16 | 857, PVR(0xCC) = 0x15 << 16 | 0x208, PVR(0xD4) = 0x007E0345, PVR(0xDC) = 0x00280208;
    PVR(0xEC) = 0xA8, PVR(0xF0) = 0x280028, PVR(0xE8) = 0x00160000;
    PVR(0x50) = FRAME0;
    PVR(0x5C) = 1 << 20 | 479 << 10 | 319;
    PVR(0x44) = 0x00800005;                                 // 640x480, 565, twice the dot clock
    PVR(0x48) = 1, PVR(0x4C) = 640 * 2 / 8, PVR(0x68) = 639 << 16, PVR(0x6C) = 479 << 16;
    PVR(0x108) = 1;                                         // palette entries are 565
    R32(0xA0702C00) = 0;                                    // sound chip's output register: which cable
}

static void test_blank(void)
{
    SB(0x900) = ~0u;                                        // what is left from before doesn't count
    SB(0x930) = 1 << 2 | 1 << 3 | 1 << 7 | 1 << 9 | 1 << 12 | 1 << 19 | 1 << 21;
    u32 from = blanks;
    WAIT(blanks != from);
    const u32 start = R32(0xFFD8000C);
    from = blanks;
    WAIT(blanks == from + 4);
    const u32 took = (start - R32(0xFFD8000C)) / 4;         // 525 lines of 858 dots at 27 MHz: 16.68 ms
    check("a picture takes 1/60 s", took > 208000 && took < 209000);
}

static u32 f2u(float f) { union { float f; u32 u; } x = {f}; return x.u; }
static void header(u32 list, u32 control, u32 isp, u32 tsp, u32 tcw, u32 e, u32 f)
{
    const u32 h[8] __attribute__((aligned(8))) = {control | list << 24, isp, tsp, tcw, e, f, 0, 0};
    queue_copy(0x10000000, h, 1);
}
static void vertex(float x, float y, float z, float u, float v, u32 colour, int last)
{
    const u32 d[8] __attribute__((aligned(8))) = {last ? 0xF0000000 : 0xE0000000, f2u(x), f2u(y), f2u(z), f2u(u), f2u(v), colour, 0};
    queue_copy(0x10000000, d, 1);
}
static void square(float x, float y, float size, float z, u32 colour)
{
    vertex(x, y + size, z, 0, 1, colour, 0), vertex(x, y, z, 0, 0, colour, 0);
    vertex(x + size, y + size, z, 1, 1, colour, 0), vertex(x + size, y, z, 1, 0, colour, 1);
}
static void end_list(void) { static const u32 zero[8] = {0}; queue_copy(0x10000000, zero, 1); }

static u32 twiddle(u32 u, u32 v)
{
    u32 out = 0;
    for (int i = 0; i < 6; i++) out |= (v >> i & 1) << 2 * i | (u >> i & 1) << (2 * i + 1);
    return out;
}
static u16 texels[64 * 64] __attribute__((aligned(32)));
static u8 indices[32 * 32 / 2] __attribute__((aligned(32)));
static void textures(void)
{
    volatile u16* t = (volatile u16*)UNCACHED(texels);
    for (u32 v = 0; v < 64; v++)                            // four fields, each its own colour, with a hole (4444)
        for (u32 u = 0; u < 64; u++)
            t[twiddle(u, v)] = (u >= 28 && u < 36 && v >= 28 && v < 36) ? 0x0000 : u < 32 ? (v < 32 ? 0xFF00 : 0xF0F0) : (v < 32 ? 0xF00F : 0xFFF0);
    R32(0xFFA0002C) = 0;                                    // channel 2: to the graphics chip, started by it
    R32(0xFFA00020) = PHYSICAL(texels), R32(0xFFA00028) = sizeof texels / 32, R32(0xFFA0002C) = 0x12C1;
    R32(0xFFA00040) = 0x8201;
    const u32 before = transfers;
    SB(0x800) = 0x11000000 | TEXTURES, SB(0x804) = sizeof texels, SB(0x808) = 1;
    WAIT(transfers != before);
    check("transfer to the graphics chip", R32(0xA4000000 + TEXTURES) == R32(UNCACHED(texels)) && SB(0x808) == 0 && (R32(0xFFA0002C) & 2));

    volatile u8* p = (volatile u8*)UNCACHED(indices);       // 32 stripes, 16 palette colours
    for (u32 i = 0; i < sizeof indices; i++) p[i] = 0;
    for (u32 v = 0; v < 32; v++)
        for (u32 u = 0; u < 32; u++) { const u32 i = twiddle(u, v); p[i / 2] |= (u & 15) << (i & 1 ? 4 : 0); }
    queue_copy(0x11000000 | (TEXTURES + 0x4000), (const u32*)p, sizeof indices / 32);
    for (u32 i = 0; i < 16; i++) PVR(0x1000 + (32 + i) * 4) = i << 11 | (15 - i) << 1;     // bank 2: red up, blue down
}

// The graphics chip divides the screen into tiles of 32x32 dots; memory says which lists each has
static void tiles(void)
{
    volatile u32* t = (volatile u32*)(VIDEO32 + TILES);
    *t++ = 0x10000000;                                      // (a first entry with nothing in it, as the chip wants)
    for (int i = 0; i < 5; i++) *t++ = 0x80000000;
    for (u32 y = 0; y < 15; y++)
        for (u32 x = 0; x < 20; x++)
        {
            const u32 bin = BINS + (y * 20 + x) * 64;
            *t++ = (x == 19 && y == 14 ? 0x80000000u : 0) | y << 8 | x << 2;
            *t++ = bin, *t++ = 0x80000000, *t++ = bin + 300 * 64, *t++ = 0x80000000, *t++ = bin + 600 * 64;
        }
}

#define PLAIN 0x80000002u           // a strip, colours in one word, one colour mixed over it
#define DEPTH (6u << 29)            // drawn where it is nearer or as near
#define NO_FOG (2u << 22)
#define SOLID (1u << 29 | NO_FOG)
#define SEE_THROUGH (4u << 29 | 5u << 26 | NO_FOG | 1u << 20)

static void draw(u32 to)
{
    tiles();
    PVR(0x124) = BINS, PVR(0x12C) = BINS + 900 * 64, PVR(0x164) = BINS + 900 * 64;
    PVR(0x128) = LISTS, PVR(0x130) = LISTS + 0x80000;
    PVR(0x13C) = 14 << 16 | 19, PVR(0x140) = 2 << 16 | 2 << 8 | 2;
    PVR(0x144) = 0x80000000;
    (void)PVR(0x144);
    lists = 0;

    header(0, PLAIN, DEPTH | 1 << 23, SOLID, 0, 0, 0);      // a triangle, a colour in each corner
    vertex(40, 200, 1, 0, 0, 0xFFFF0000, 0), vertex(140, 20, 1, 0, 0, 0xFF00FF00, 0), vertex(240, 200, 1, 0, 0, 0xFF0000FF, 1);
    header(0, PLAIN | 8, DEPTH | 1 << 23 | 1 << 25, SOLID | 3 << 3 | 3, 2 << 27 | TEXTURES >> 3, 0, 0);     // a picture on a wall that leads away
    vertex(280, 200, 1.0f, 0, 1, ~0u, 0), vertex(280, 40, 1.0f, 0, 0, ~0u, 0);
    vertex(440, 160, 0.25f, 1, 1, ~0u, 0), vertex(440, 80, 0.25f, 1, 0, ~0u, 1);
    header(0, PLAIN, DEPTH | 1 << 23, SOLID, 0, 0, 0);      // two that cross in depth, the nearer sent first
    square(480, 40, 80, 2.0f, 0xFFFFFFFF), square(520, 80, 80, 1.0f, 0xFF808080);
    header(0, PLAIN | 8, DEPTH | 1 << 23 | 1 << 25, SOLID | 2 << 3 | 2, 5u << 27 | 2 << 21 | (TEXTURES + 0x4000) >> 3, 0, 0);
    square(40, 260, 160, 1.0f, ~0u);                        // stripes through a palette
    end_list();

    header(2, PLAIN, DEPTH | 1 << 23, SEE_THROUGH, 0, 0, 0);        // see-through ones, the nearest sent first
    square(260, 260, 100, 3.0f, 0x80FF0000), square(300, 300, 100, 2.0f, 0x8000FF00), square(340, 340, 100, 1.0f, 0x800000FF);
    header(2, 0xA0000000, DEPTH | 1 << 23, SEE_THROUGH, 0, 0x80FFFFFF, 0);      // a sprite: four corners in 64 bytes
    const u32 s[16] __attribute__((aligned(8))) = {0xF0000000, f2u(500), f2u(420), f2u(1), f2u(500), f2u(380), f2u(1), f2u(600),
                                                   f2u(380), f2u(1), f2u(600), f2u(420), 0, 0, 0, 0};
    queue_copy(0x10000000, s, 2);
    end_list();

    PVR(0x11C) = 0x80;                                      // dots with holes: the texture's middle isn't drawn
    header(4, PLAIN | 8, DEPTH | 1 << 23 | 1 << 25, SOLID | 1 << 20 | 3 << 6 | 3 << 3 | 3, 2 << 27 | TEXTURES >> 3, 0, 0);
    square(480, 220, 128, 1.0f, ~0u);
    end_list();
    WAIT(lists == (1 << 7 | 1 << 9 | 1 << 21));

    const u32 back = LISTS + 0x90000;                       // the background: three corners, one colour
    volatile u32* b = (volatile u32*)(VIDEO32 + back);
    const u32 plane[15] = {DEPTH, SOLID, 0, 0, f2u(480), f2u(0.2f), 0xFF102040, 0, 0, f2u(0.2f), 0xFF102040, f2u(640), f2u(480), f2u(0.2f), 0xFF102040};
    for (int i = 0; i < 15; i++) b[i] = plane[i];
    PVR(0x88) = f2u(0.0001f), PVR(0x8C) = 1 << 24 | (back - LISTS) >> 2 << 3;
    PVR(0x20) = LISTS, PVR(0x2C) = TILES, PVR(0x60) = to;
    const u32 before = renders;
    PVR(0x14) = ~0u;
    WAIT(renders != before);
    PVR(0x50) = to;
}

int main(void)
{
    set_sr(0x500000F0);                                     // exceptions may come, interrupts not yet
    __asm__ volatile("ldc %0,vbr" : : "r"(vectors));
    __asm__ volatile("lds %0,fpscr" : : "r"(0xC0001));
    R32(0xFF00001C) = 0x0808, (void)R32(0xFF00001C);        // caches off and empty
    R16(0xFFE80008) = 0x30;                                 // serial port: send and receive
    say("RecompArch Dreamcast test program\n");
    set_sr(0x40000000);
    test_timers();
    test_transfers();
    video();
    test_blank();
    test_controllers();
    textures();
    draw(FRAME1);
    draw(FRAME0);
    check("nothing unexpected", !strange);
    say("done\n");
    for (;;) sleep();
}
