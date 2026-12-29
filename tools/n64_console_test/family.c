/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Nintendo 64 program of recomparch_n64_family_test: shows coloured bars, makes a sound, reads the pad and saves all the
 * time. Written for RecompArch from the public register descriptions on n64brew.dev; no library, no console maker's code.
 *
 * The cartridge's 32 KB of save memory: at 0 how often the program was started, at 4 the pad's answer (buttons, stick), at 8 how
 * many rounds it has saved; from 1024 on every byte is the number of the round, written 1 KB at a time. After each round it rests.
 * With flash memory (it names itself when asked) only the first 1 KB is kept. At 12 which memory it found: "SRAM" or "FLSH".
 * While Z is held the pad shakes. A and B together: it goes round and round without another look at anything. */
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32;
#define REG(a) (*(volatile u32*)(0xA0000000u | (a)))
enum { VI = 0x04400000, AI = 0x04500000, PI = 0x04600000, SI = 0x04800000, SAVE = 0x08000000 };
#define UNCACHED(p) ((void*)((u32)(p) | 0x20000000u))
__asm__(".globl _start\n.section .start,\"ax\"\n.set noreorder\n_start: lui $29,0x801f\n jal cmain\n nop\n1: b 1b\n nop\n.previous");
u32 result[4] __attribute__((aligned(16)));
static u16 screen[320 * 240] __attribute__((aligned(64)));
static u8 block[1024] __attribute__((aligned(16)));
/* (never up to a multiple of 8 KB: the sound chip then plays the next buffer from the wrong place, n64brew.dev "Audio Interface") */
static u8 wave[2048] __attribute__((aligned(4096)));
static u32 pif[16] __attribute__((aligned(16)));

static u32 count(void) { u32 c; __asm__ volatile("mfc0 %0,$9\n nop" : "=r"(c)); return c; }
static void write_back(void* p, u32 n) { for (u32 a = (u32)p & ~15u; a < (u32)p + n; a += 16) __asm__ volatile(".set push\n.set mips3\ncache 0x19,0(%0)\n.set pop" : : "r"(a)); }
static void forget(void* p, u32 n) { for (u32 a = (u32)p & ~15u; a < (u32)p + n; a += 16) __asm__ volatile(".set push\n.set mips3\ncache 0x15,0(%0)\n.set pop" : : "r"(a)); }
static void pi_wait(void) { while (REG(PI + 0x10) & 3) ; REG(PI + 0x10) = 2; }
static void si_wait(void) { while (REG(SI + 0x18) & 3) ; }
static void keep(u32 at) { write_back(block, 1024); REG(PI) = (u32)block & 0x1FFFFFFF; REG(PI + 4) = SAVE + at; REG(PI + 8) = 1023; pi_wait(); }
/* Flash memory: commands go to 08010000. E1 asks who it is, F0 reads, 4B and 78 erase 16 KB, B4 and A5 write a page of 128 bytes */
static void order(u32 command) { REG(SAVE + 0x10000) = command; pi_wait(); }
static void get(u32 at, u32 size) { REG(PI) = (u32)block & 0x1FFFFFFF; REG(PI + 4) = at; REG(PI + 12) = size - 1; pi_wait(); forget(block, size); }
/* (in SRAM that address is another name of its first word, so the question goes over that: it is put back) */
static int is_flash(void)
{
    get(SAVE, 8);
    const u32 first = *(u32*)block;
    order(0xE1000000); get(SAVE, 8); order(0xF0000000);
    if (*(u32*)block == 0x11118001) return 1;
    REG(SAVE) = first; pi_wait();
    return 0;
}
static void rest(u32 milliseconds) { const u32 from = count(); while (count() - from < 46875 * milliseconds) ; }
static void keep_flash(void)
{
    write_back(block, 1024);
    order(0x4B000000); order(0x78000000); rest(100);
    for (u32 page = 0; page < 8; page++)
    {
        order(0xB4000000);
        REG(PI) = (u32)block + page * 128 & 0x1FFFFFFF; REG(PI + 4) = SAVE; REG(PI + 8) = 127; pi_wait();
        order(0xA5000000 | page); rest(5);
    }
    order(0xF0000000);
}

static u32 pad(void)
{
    volatile u32* p = UNCACHED(pif);
    for (int i = 0; i < 16; i++) p[i] = 0;
    p[0] = 0xFF010401; p[1] = 0xFFFFFFFF; p[2] = 0xFE000000; p[15] = 1;
    REG(SI) = (u32)pif & 0x1FFFFFFF; REG(SI + 0x10) = 0x1FC007C0; si_wait();
    REG(SI) = (u32)pif & 0x1FFFFFFF; REG(SI + 4) = 0x1FC007C0; si_wait();
    return p[1];
}

/* The Rumble Pak: 32 bytes of 80 (hexadecimal) to 8000 switch it on, of 1 to C000 the motor; the address carries its own check bits */
static void shake(int on)
{
    volatile u32* p = UNCACHED(pif);
    for (int i = 0; i < 16; i++) p[i] = 0;                   /* first what is plugged in: a pad says "something new" until it is asked */
    p[0] = 0xFF010300; p[1] = 0xFFFFFFFE; p[15] = 1;
    REG(SI) = (u32)pif & 0x1FFFFFFF; REG(SI + 0x10) = 0x1FC007C0; si_wait();
    REG(SI) = (u32)pif & 0x1FFFFFFF; REG(SI + 4) = 0x1FC007C0; si_wait();
    for (int step = 0; step < 2; step++)
    {
        const u32 address = step ? 0xC01B : 0x8001, value = step ? on * 0x01010101u : 0x80808080u;
        for (int i = 0; i < 16; i++) p[i] = 0;
        p[0] = 0x23010300 | address >> 8;                    /* 35 bytes there, one back, command 3 */
        p[1] = (address & 0xFF) << 24 | (value & 0xFFFFFF);
        for (int i = 2; i < 9; i++) p[i] = value;
        p[9] = (value & 0xFF) << 24 | 0x00FFFE00;            /* the last byte, room for the answer, the end */
        p[15] = 1;
        REG(SI) = (u32)pif & 0x1FFFFFFF; REG(SI + 0x10) = 0x1FC007C0; si_wait();
        REG(SI) = (u32)pif & 0x1FFFFFFF; REG(SI + 4) = 0x1FC007C0; si_wait();
    }
}

void cmain(void)
{
    REG(PI + 0x24) = 5; REG(PI + 0x28) = 12; REG(PI + 0x2C) = 13; REG(PI + 0x30) = 2;
    const int flash = is_flash();
    get(SAVE, 1024);
    u32 starts = *(u32*)block, rounds = *(u32*)(block + 8);
    starts = starts == 0xFFFFFFFF ? 1 : starts + 1;

    for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++)
        screen[y * 320 + x] = (u16)((x / 40 & 1 ? 0xF800 : 0) | (x / 40 & 2 ? 0x07C0 : 0) | (x / 40 & 4 ? 0x003E : 0) | 1);
    write_back(screen, sizeof screen);
    static const u32 vi[14] = { 0x3202, 0, 320, 2, 0, 0x03E52239, 0x20D, 0xC15, 0x0C150C15, 0x006C02EC, 0x002501FF, 0x000E0204, 0x200, 0x400 };
    for (int i = 0; i < 14; i++) REG(VI + 4 * i) = i == 1 ? (u32)screen & 0x1FFFFFFF : vi[i];
    for (int i = 0; i < 512; i++) ((u32*)wave)[i] = i / 32 & 1 ? 0x20002000 : 0xE000E000;
    write_back(wave, sizeof wave);
    REG(AI + 0x10) = 48681818 / 32000 - 1; REG(AI + 0x14) = 15; REG(AI + 8) = 1;

    for (;;)
    {
        const u32 held = pad();
        shake(held >> 29 & 1);
        rounds++;
        for (u32 i = 0; i < 1024; i++) block[i] = 0;
        *(u32*)block = starts; *(u32*)(block + 4) = held; *(u32*)(block + 8) = rounds;
        *(u32*)(block + 12) = flash ? 0x464C5348 : 0x5352414D;
        if (flash) keep_flash();
        else keep(0);
        for (u32 at = 1024; !flash && at < 32768; at += 1024)
        {
            for (u32 i = 0; i < 1024; i++) block[i] = (u8)rounds;
            keep(at);
        }
        const u32 from = count();
        while (count() - from < 46875000 / 4 * 3)    /* three quarters of a second, with sound */
            if (!(REG(AI + 0x0C) >> 31)) { REG(AI) = (u32)wave & 0x1FFFFFFF; REG(AI + 4) = 2048; }
        if ((held >> 30) == 3) for (;;) ;
    }
}
