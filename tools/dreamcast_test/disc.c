// SPDX-License-Identifier: GPL-3.0-or-later
// disc.c: a small Dreamcast program of our own for the tests of discs (tools/tests/test_dreamcast_family.py; make_disc.py puts it on
// one). Through the console's system calls it says what is in the drive, reads DATA.BIN by the processor and by DMA, plays
// music from the disc, shows a colour for each step, and ends. Needs nothing from a console or an SDK.
//
// Building it again: as family.c, which says how (disc.c and disc.elf; no .bin of it is needed).
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
#define R32(a) (*(volatile u32*)(a))
#define R16(a) (*(volatile u16*)(a))
#define R8(a) (*(volatile u8*)(a))
#define PVR(a) R32(0xA05F8000 + (a))
#define CHIP(a) R32(0xA0700000 + (a))
#define UNCACHED(p) (((u32)(p) & 0x1FFFFFFF) | 0xA0000000)

__asm__(".section .start,\"ax\"\n .global _start\n_start:\n"
        " sts.l pr,@-r15\n mov.l 1f,r0\n jsr @r0\n nop\n lds.l @r15+,pr\n rts\n nop\n .align 2\n1: .long _main\n.text\n");

static void put(char c) { while (!(R16(0xFFE80010) & 0x20)) { } R8(0xFFE8000C) = c; }
static void say(const char* s) { while (*s) put(*s++); }
static void hex(u32 v) { for (int i = 28; i >= 0; i -= 4) put("0123456789ABCDEF"[v >> i & 15]); }
static void line(const char* what, u32 a, u32 b) { say(what), put(' '), hex(a), put(' '), hex(b), put('\n'); }

// The disc's calls: the entry at 8C0000BC, the group in r6 (0), the call in r7
typedef int (*Call)(u32, u32, u32, u32);
static int call(u32 number, u32 a, u32 b) { return ((Call)R32(0x8C0000BC))(a, b, 0, number); }

// A request to the drive, carried through to its end. 1: done
static int ask(u32 request, u32 a, u32 b, u32 c, u32 d)
{
    static u32 p[4], state[4];
    p[0] = a, p[1] = b, p[2] = c, p[3] = d;
    int id;
    while (!(id = call(0, request, (u32)p))) call(2, 0, 0);
    if (id < 0) return 0;
    for (;;)
    {
        call(2, 0, 0);
        const int s = call(1, id, (u32)state);
        if (s != 1) return s == 2;
    }
}

static u32 table[102];
static u8 sector[2048], data[102400] __attribute__((aligned(32)));
static u32 word(const u8* p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static u32 sum(const volatile u8* p, u32 n) { u32 h = 2166136261u; while (n--) h = (h ^ *p++) * 16777619u; return h; }
static int same(const u8* a, const char* b) { while (*b) if (*a++ != (u8)*b++) return 0; return 1; }

static void wait_for_picture(void)
{
    while (PVR(0x10C) & 0x2000) { }
    while (!(PVR(0x10C) & 0x2000)) { }
}
static void colour(u32 c)
{
    volatile u32* screen = (volatile u32*)0xA5000000;
    for (int i = 0; i < 320 * 240 / 2; i++) screen[i] = c | c << 16;
    wait_for_picture();
}

static int run(void)
{
    static u32 drive[2];
    call(3, 0, 0);
    if (!ask(24, 0, 0, 0, 0)) return say("BAD: no disc\n"), 1;
    call(4, (u32)drive, 0);
    line("drive", drive[0], drive[1]);
    // the tracks; the game's own area is the high density one of a GD-ROM (type 80), else the last data track's
    const u32 gd = drive[1] == 0x80;
    u32 first = 0, music = 0;
    for (u32 area = 0; area <= gd; area++)
    {
        if (!ask(19, area, (u32)table, 0, 0)) return say("BAD: no table\n"), 1;
        for (int i = 0; i < 99; i++)
        {
            if (!table[i]) continue;
            line(area ? "high track" : "track", i + 1, table[i]);
            if (!(table[i] >> 28 & 4)) music = i + 1;
            else if (!gd || (area && !first)) first = table[i] & 0xFFFFFF;
        }
        line("end", area, table[101]);
    }
    // the file system: sector 16's root directory, and DATA.BIN in it
    if (!ask(16, first, 1, (u32)sector, 0) || !same(sector, "SEGA SEGAKATANA")) return say("BAD: no header\n"), 1;
    say(same((u8*)0x8C008000, "SEGA SEGAKATANA RECOMPARCH") ? "header in memory\n" : "BAD: no header in memory\n");
    if (!ask(16, first + 16, 1, (u32)sector, 0) || !same(sector + 1, "CD001")) return say("BAD: no volume\n"), 1;
    if (!ask(16, word(sector + 158) + 150, 1, (u32)sector, 0)) return say("BAD: no list\n"), 1;
    u32 at = 0, size = 0;
    for (const u8* r = sector; r[0]; r += r[0])
        if (same(r + 33, "DATA.BIN;1")) at = word(r + 2) + 150, size = word(r + 10);
    const u32 sectors = (size + 2047) / 2048;
    if (!at || size > sizeof data) return say("BAD: no file\n"), 1;
    line("file", at, size);
    colour(0x001F);
    if (!ask(16, at, sectors, (u32)data, 0)) return say("BAD: not read\n"), 1;
    line("by processor", sum(data, size), size);
    for (u32 i = 0; i < size; i++) R8(UNCACHED(data) + i) = 0;
    if (!ask(17, at, sectors, (u32)data & 0x1FFFFFFF, 0)) return say("BAD: not read by DMA\n"), 1;
    line("by DMA", sum((volatile u8*)UNCACHED(data), size), size);
    say(ask(16, 0xFFFFF0, 1, (u32)sector, 0) ? "BAD: read behind the end\n" : "nothing behind the end\n");
    colour(0x07E0);

    // music: the chip's inputs from the drive, left to the left; the highest music track, once more after the first time
    if (!music) return say("no music\n"), 0;
    CHIP(0x2800) = 15, CHIP(0x2040) = 0xF1F, CHIP(0x2044) = 0xF0F;
    if (!ask(20, music, music, 1, 0)) return say("BAD: no music\n"), 1;
    for (int i = 0; i < 30; i++) wait_for_picture();
    call(4, (u32)drive, 0);
    line("playing", drive[0], music);
    ask(22, 0, 0, 0, 0);                                    // half a second of silence
    colour(0xF800);
    for (int i = 0; i < 30; i++) wait_for_picture();
    call(4, (u32)drive, 0);
    line("paused", drive[0], music);
    ask(23, 0, 0, 0, 0);
    colour(0xFFE0);
    u32 pictures = 0;
    do wait_for_picture(), call(4, (u32)drive, 0); while (drive[0] == 3 && ++pictures < 2000);
    line("over", drive[0], pictures);
    return 0;
}

int main(void)
{
    R16(0xFFE80008) = 0x30;                                 // serial port: send and receive
    say("RecompArch Dreamcast disc test\n");
    PVR(0x08) = 7, PVR(0x08) = 0;
    PVR(0xD0) = 0x100, PVR(0xD8) = 524 << 16 | 857, PVR(0xCC) = 0x15 << 16 | 0x208, PVR(0xD4) = 0x007E0345, PVR(0xDC) = 0x00280208;
    PVR(0xEC) = 0xA8, PVR(0xF0) = 0x280028, PVR(0xE8) = 0x00160000;
    PVR(0x50) = 0;
    PVR(0x5C) = 1 << 20 | 239 << 10 | 159;                  // 320x240, 565
    PVR(0x44) = 0x00800005;
    const int bad = run();
    say(bad ? "FAILED\n" : "bye\n");
    colour(bad ? 0xF81F : 0xFFFF);
    wait_for_picture();
    return bad;
}
