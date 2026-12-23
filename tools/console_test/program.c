/* SPDX-License-Identifier: GPL-3.0-or-later */
/* RecompArch's own GameCube test program: it runs on the bare console, without Nintendo's SDK or any
 * other library, and holds nothing from a game. Built by make_test_disc.py, it takes the way a
 * player's game takes: installed, analysed, recompiled, built into a library and played.
 *
 * It reports over the console's serial line, which the program logs as "[UART] ...":
 *   TEST BEGIN
 *   <name> <hex answer>     one per kernel (kernels.h), and "paired" for paired singles
 *   TEST PICTURE            a triangle drawn through the graphics FIFO, copied and shown
 *   TEST END
 * Hardware addresses and command formats: Dolphin's source and the public GameCube documentation
 * (YAGCD). */
#include "kernels.h"

#define REG32(a) (*(volatile u32*)(a))
#define REG16(a) (*(volatile u16*)(a))

/* ---- the serial line: the boot ROM chip's UART, over EXI channel 0, device 1 */
static void ExiWrite(u32 data, u32 bytes)
{
    REG32(0xCC006810) = data;                                    /* the data, first byte highest */
    REG32(0xCC00680C) = 1 | (1 << 2) | ((bytes - 1) << 4);       /* start, write, length */
    while (REG32(0xCC00680C) & 1) {}
}
static void Print(const char* s)
{
    for (; *s; s++)
    {
        REG32(0xCC006800) = (1 << 8) | (3 << 4);                 /* select device 1, 8 MHz */
        ExiWrite(0xA0010000, 4);                                 /* write to 0x20010000 */
        ExiWrite((u32)(u8)*s << 24, 1);
        REG32(0xCC006800) = 0;
    }
}
static void PrintAnswer(const char* name, u32 v)
{
    char hex[11];
    hex[0] = ' ';
    for (int i = 0; i < 8; i++) hex[1 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
    hex[9] = '\n';
    hex[10] = 0;
    Print(name);
    Print(hex);
}

/* ---- paired singles: two floats per register, the GameCube processor's own instructions */
static u32 Paired(void)
{
    static float in[4] = { 1.5f, -2.25f, 0.125f, 3.0f }, out[2];
    /* (written as numbers: clang's assembler doesn't know these instructions) */
    register const float* from __asm__("r3") = in;
    register float* to __asm__("r4") = out;
    __asm__ volatile(
        ".long 0xE0230000\n\t"             /* psq_l f1, 0(r3), 0, qr0      1.5, -2.25 */
        ".long 0xE0430008\n\t"             /* psq_l f2, 8(r3), 0, qr0      0.125, 3.0 */
        ".long 0x106100B2\n\t"             /* ps_mul f3, f1, f2            0.1875, -6.75 */
        ".long 0x106118BA\n\t"             /* ps_madd f3, f1, f2, f3       0.375, -13.5 */
        ".long 0x10631CA0\n\t"             /* ps_merge10 f3, f3, f3        swapped */
        ".long 0xF0640000\n\t"             /* psq_st f3, 0(r4), 0, qr0 */
        : : "r"(from), "r"(to) : "fr1", "fr2", "fr3", "memory");
    union { float f; u32 u; } a = { out[0] }, b = { out[1] };
    return a.u ^ (b.u >> 1);
}

/* ---- graphics: commands written to the FIFO */
#define FIFO8 (*(volatile u8*)0xCC008000)
#define FIFO16 (*(volatile u16*)0xCC008000)
#define FIFO32 (*(volatile u32*)0xCC008000)
#define FIFOF (*(volatile float*)0xCC008000)

static u8 g_fifo[0x10000] __attribute__((aligned(32)));
static u8 g_xfb[640 * 480 * 2] __attribute__((aligned(32)));

static void Bp(u32 reg, u32 v) { FIFO8 = 0x61; FIFO32 = (reg << 24) | (v & 0xFFFFFF); }
static void Cp(u32 reg, u32 v) { FIFO8 = 0x08; FIFO8 = (u8)reg; FIFO32 = v; }
static void Xf(u32 reg, u32 v) { FIFO8 = 0x10; FIFO16 = 0; FIFO16 = (u16)reg; FIFO32 = v; }
static void XfF(u32 reg, const float* v, u32 n)
{
    FIFO8 = 0x10;
    FIFO16 = (u16)(n - 1);
    FIFO16 = (u16)reg;
    while (n--) FIFOF = *v++;
}
static u32 Phys(const void* p) { return (u32)p & 0x3FFFFFFF; }

static void StartGraphics(void)
{
    const u32 base = Phys(g_fifo), end = base + sizeof(g_fifo) - 32;
    REG16(0xCC000002) = 0;
    REG16(0xCC000020) = (u16)base;  REG16(0xCC000022) = (u16)(base >> 16);
    REG16(0xCC000024) = (u16)end;   REG16(0xCC000026) = (u16)(end >> 16);
    REG16(0xCC000028) = 0xC000;     REG16(0xCC00002A) = 0;      /* high and low watermarks */
    REG16(0xCC00002C) = 0x4000;     REG16(0xCC00002E) = 0;
    REG16(0xCC000030) = 0;          REG16(0xCC000032) = 0;
    REG16(0xCC000034) = (u16)base;  REG16(0xCC000036) = (u16)(base >> 16);
    REG16(0xCC000038) = (u16)base;  REG16(0xCC00003A) = (u16)(base >> 16);
    REG32(0xCC00300C) = base;                                   /* the processor's side of it */
    REG32(0xCC003010) = end;
    REG32(0xCC003014) = base;
    __asm__ volatile("mtspr 921, %0" : : "r"(0x0C008000));      /* where the write gatherer is */
    REG16(0xCC000002) = 0x11;                                   /* read it, linked to the processor */

    static const float identity[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
    static const float viewport[6] = { 320, -240, 16777215, 320 + 342, 240 + 342, 16777215 };
    static const float projection[6] = { 1, 0, 1, 0, 1, 0 };
    Cp(0x50, (1 << 9) | (1 << 13));                             /* each vertex: position, colour */
    Cp(0x60, 0);
    Cp(0x70, 1 | (4 << 1) | (1 << 13) | (5 << 14) | (1u << 30)); /* x y z floats, RGBA bytes */
    Cp(0x30, 0);
    XfF(0x0000, identity, 12);
    Xf(0x1018, 0);
    Xf(0x1008, 1);
    Xf(0x1009, 1);
    Xf(0x100E, 1);                                              /* colour and alpha from the vertex */
    Xf(0x1010, 1);
    Xf(0x103F, 0);
    XfF(0x101A, viewport, 6);
    XfF(0x1020, projection, 6);
    Xf(0x1026, 1);                                              /* orthographic */
    Bp(0x00, 1 << 4);                                           /* one colour, one stage, no culling */
    Bp(0x20, (342 << 12) | 342);
    Bp(0x21, ((639 + 342) << 12) | (479 + 342));
    Bp(0x59, (171 << 10) | 171);
    Bp(0x28, 0);
    Bp(0xC0, 0x08FFFA);                                         /* the vertex colour as it is */
    Bp(0xC1, 0x08FFD0);
    Bp(0xF6, 0x4);
    Bp(0xF7, 0xE);
    Bp(0xF3, 0x3F0000);
    Bp(0x40, 0);
    Bp(0x41, 0x18);
    Bp(0x42, 0);
    Bp(0x43, 0);
    Bp(0xF1, 0);
    Bp(0x49, 0);                                                /* copies: the whole picture */
    Bp(0x4A, (479 << 10) | 639);
    Bp(0x4B, Phys(g_xfb) >> 5);
    Bp(0x4D, 640 * 2 / 32);
    Bp(0x4E, 256);
    Bp(0x4F, 0xFF00);                                           /* cleared to dark blue */
    Bp(0x50, 0x0060);
    Bp(0x51, 0xFFFFFF);
    Bp(0x53, (21 << 12) | (22 << 18));
    Bp(0x54, 21);
}

static void Vertex(float x, float y, u32 rgba) { FIFOF = x; FIFOF = y; FIFOF = -0.5f; FIFO32 = rgba; }

static void DrawPicture(void)
{
    FIFO8 = 0x90;                                               /* triangles, vertex format 0 */
    FIFO16 = 3;
    Vertex(0.0f, 0.75f, 0xFF0000FF);
    Vertex(0.75f, -0.75f, 0x00FF00FF);
    Vertex(-0.75f, -0.75f, 0xFFFF00FF);
    Bp(0x45, 2);
    Bp(0x52, 0x4000 | 0x800 | 3);                               /* copy to the shown picture, clear */
    for (int i = 0; i < 32; i++) FIFO8 = 0;                     /* pushes the last commands out */
}

static void ShowPicture(void)
{
    const u32 xfb = Phys(g_xfb), next = xfb + 640 * 2;
    REG16(0xCC002048) = (40 << 8) | 80;                         /* 640 pixels, every second line */
    REG32(0xCC00201C) = 0x10000000 | (xfb >> 5);
    REG32(0xCC002024) = 0x10000000 | (next >> 5);
}

static u32 TimeBase(void)
{
    u32 t;
    __asm__ volatile("mftb %0" : "=r"(t));
    return t;
}

void Main(void)
{
    u32 answers[ANSWERS];
    Print("TEST BEGIN\n");
    RunKernels(answers);
    for (int i = 0; i < ANSWERS; i++) PrintAnswer(kAnswerNames[i], answers[i]);
    PrintAnswer("paired", Paired());
    StartGraphics();
    DrawPicture();                                              /* the first copy also clears */
    ShowPicture();
    for (u32 frame = 0;; frame++)
    {
        DrawPicture();
        if (frame == 2) Print("TEST PICTURE\n");
        if (frame == 60) Print("TEST END\n");
        for (const u32 t = TimeBase(); TimeBase() - t < 40500000 / 60;) {}
    }
}

/* the entry point: a stack, floating point and paired singles on, then Main */
static u8 g_stack[0x8000] __attribute__((aligned(32), used));
__asm__(
    ".section .text.start,\"ax\",@progbits\n"
    ".globl _start\n"
    "_start:\n"
    "  lis 1, (g_stack + 0x7FE0)@ha\n"
    "  addi 1, 1, (g_stack + 0x7FE0)@l\n"
    "  li 0, 0\n"
    "  stwu 0, -16(1)\n"
    "  mfmsr 3\n"
    "  ori 3, 3, 0x2000\n"                                      /* MSR[FP] */
    "  mtmsr 3\n"
    "  isync\n"
    "  mfspr 3, 920\n"                                          /* HID2: paired singles, write gathering */
    "  oris 3, 3, 0xE000\n"
    "  mtspr 920, 3\n"
    "  isync\n"
    "  li 3, 0\n"
    "  mtspr 912, 3\n"                                          /* GQR0: plain floats */
    "  bl Main\n"
    "1: b 1b\n"
    ".previous\n");

/* clang may call these for copies and clears */
void* memset(void* d, int v, unsigned long n)
{
    volatile u8* p = d;
    while (n--) *p++ = (u8)v;
    return d;
}
void* memcpy(void* d, const void* s, unsigned long n)
{
    volatile u8* p = d;
    const u8* q = s;
    while (n--) *p++ = *q++;
    return d;
}
