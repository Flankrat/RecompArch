/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* recomparch_xbox_texture_check: draws with textures no game should set, whose address, size or palette
 * reaches outside the console's memory (toolkit patch 0031), through xboxrecomp's software rasteriser.
 * Only the console's memory (and pieces of its first mirror and of the tiled aperture) can be touched here, so one
 * unchecked read ends this program. Each must read white, a texture that ends with the last byte of memory must still be drawn, and so must a good one
 * after all the others. No game data: the commands are made here. Exits 0 when all is well. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include "nv2a_vsh_interp.h"

/* ---- what the rasteriser expects of the runtime ---- */
#define MEMORY 0x4000000u                /* 64 MB, seen at 0 and at 0x80000000 */
#define VIEW 0x80000000u
#define MIRRORS 28u
#define TILED 0xF0000000u
static uint8_t *s_mem;
uint32_t g_xbox_image_lo, g_xbox_image_hi, g_xbox_stack_base, g_xbox_stack_size;
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
uint32_t xbox_ContiguousAllocatedBytes(void) { return MEMORY; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
int nv2a_pb_dma_walk(void) { return 0; }
void xbox_Nv2aFrameCounterFlip(void) {}
int nv2a_pb_scan_in_call(void) { return 0; }
uint32_t xbox_VblankCount(void) { return 0; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }
uint64_t xbox_HostNowNs(void) { return 0; }
void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);

/* ---- the scene: a 64x64 surface, one square of 40x40 over its middle ---- */
enum { SURFACE = 0x100000, DEPTH = 0x200000, GOOD = 0x800000, VERTICES = 0x900000 };
static int s_failed;
static void set(uint32_t method, uint32_t param) { nv2a_pb_exec_method(0, method, param); }

static void write_float(uint32_t at, float f) { memcpy(s_mem + VIEW + at, &f, 4); }

static void scene(void)
{
    static const float corner[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    /* a vertex program that passes position, colour and first coordinates on */
    static const uint32_t out[3][2] = { { 0, 0 }, { 3, 3 }, { 9, 9 } };
    uint32_t i;
    for (i = 0; i < 4; i++) {
        const uint32_t at = VERTICES + 28 * i, white = 0xFFFFFFFFu;
        write_float(at, 12 + 40 * corner[i][0]); write_float(at + 4, 12 + 40 * corner[i][1]);
        write_float(at + 8, 1000); write_float(at + 12, 1);
        memcpy(s_mem + VIEW + at + 16, &white, 4);
        write_float(at + 20, corner[i][0]); write_float(at + 24, corner[i][1]);
    }
    for (i = 0; i < 3; i++) {
        const uint32_t n[4] = { 0, 1u << 21 | out[i][1] << 9 | 0x1B, 2u << 26, 15u << 12 | 1u << 11 | out[i][0] << 3 | (i == 2) };
        nv2a_vsh_set_instruction(i, n);
    }
    set(0x1E94, 2); set(0x1EA0, 0);                                        /* vertex programs, from the first instruction */
    set(0x200, 64u << 16); set(0x204, 64u << 16); set(0x20C, 256); set(0x210, SURFACE); set(0x214, DEPTH); set(0x208, 0x128);
    set(0x358, 0x01010101); set(0x30C, 0); set(0x35C, 0); set(0x300, 0); set(0x304, 0); set(0x32C, 0); set(0x308, 0);
    set(0x1720, VERTICES); set(0x1760, 2 | 4 << 4 | 28 << 8);              /* position, colour, coordinates */
    set(0x172C, VERTICES + 16); set(0x176C, 4 << 4 | 28 << 8);
    set(0x1744, VERTICES + 20); set(0x1784, 2 | 2 << 4 | 28 << 8);
    set(0xAC0, 8u << 24 | 4u << 16); set(0x260, 0x18u << 24 | 0x14u << 16); /* one combiner stage: texture times colour */
    set(0x1E40, 0xC << 4); set(0xAA0, 0xC << 4); set(0x1E60, 1); set(0x288, 0xC); set(0x28C, 0x1C00);
    set(0x1E70, 1);
}

/* Draws the square with stage 0 as it is set; the colour in its middle (red, green, blue) */
static uint32_t drawn(void)
{
    uint32_t v;
    set(0x1D90, 0xFF000000u); set(0x1D94, 0xF0);
    set(0x17FC, 8); set(0x1810, 3u << 24); set(0x17FC, 0);
    memcpy(&v, s_mem + VIEW + SURFACE + 32 * 256 + 32 * 4, 4);
    return v & 0xFFFFFF;
}

typedef struct { const char *what; uint32_t offset, format, pitch, rect, palette, colour; int size_last; } Case;
#define FORMAT(colour, log2w, log2h, more) ((colour) << 8 | 1u << 16 | (uint32_t)(log2w) << 20 | (uint32_t)(log2h) << 24 | (more))
#define WHITE 0xFFFFFFu
#define GREEN 0x20C040u

static void try_one(const Case *c)
{
    uint32_t got;
    set(0x1B00, c->offset); set(0x1B08, 3 | 3 << 8); set(0x1B20, c->palette);
    set(0x1B1C, c->rect); set(0x1B10, c->pitch << 16); set(0x1B14, 2u << 24 | 2u << 16);
    set(0x1B04, c->format);   /* (last: a swizzled format brings its own size) */
    if (c->size_last) set(0x1B1C, c->rect);
    got = drawn();
    printf("%s  %s: %06X\n", got == c->colour ? "ok    " : "FAILED", c->what, (unsigned)got);
    if (got != c->colour) s_failed = 1;
}

int main(void)
{
    static const Case cases[] = {
        { "a good texture", GOOD, FORMAT(0x12, 0, 0, 0), 256, 64 << 16 | 64, 0, GREEN, 0 },
        { "one that ends with the last byte of memory", MEMORY - 0x4000, FORMAT(0x12, 0, 0, 0), 256, 64 << 16 | 64, 0, GREEN, 0 },
        { "a good one named by the first mirror of memory", MEMORY + 0x100000, FORMAT(0x12, 0, 0, 0), 256, 64 << 16 | 64, 0, GREEN, 0 },
        { "one that ends 4 KB after it", VIEW + MEMORY - 0x3000, FORMAT(0x12, 0, 0, 0), 256, 64 << 16 | 64, 0, WHITE, 0 },
        { "an address between the console's memory areas", 0xC5323000u, FORMAT(0x12, 0, 0, 0), 256, 64 << 16 | 64, 0, WHITE, 0 },
        { "the last address there is", 0xFFFFFF80u, FORMAT(0x12, 0, 0, 0), 256, 64 << 16 | 64, 0, WHITE, 0 },
        { "a pitch far too large", VIEW + GOOD, FORMAT(0x12, 0, 0, 0), 0xFFFF, 4095 << 16 | 4095, 0, WHITE, 0 },
        { "a swizzled one of 16384x16384", VIEW + GOOD, FORMAT(0x06, 14, 14, 0), 0, 0, 0, WHITE, 0 },
        { "a compressed one past the end", VIEW + MEMORY - 0x100, FORMAT(0x0C, 6, 6, 0), 0, 0, 0, WHITE, 0 },
        { "a cube whose last faces lie past the end", VIEW + MEMORY - 0x4000, FORMAT(0x06, 5, 5, 4), 0, 0, 0, WHITE, 0 },
        { "a palette outside memory", GOOD, FORMAT(0x0B, 6, 6, 0), 0, 0, 0xC5323000u, WHITE, 0 },
        { "a good one named by the tiled aperture", TILED + GOOD, FORMAT(0x12, 0, 0, 0), 256, 64 << 16 | 64, 0, GREEN, 0 },
        { "one that ends 4 KB after the last mirror", MEMORY * (1 + MIRRORS) - 0x3000, FORMAT(0x12, 0, 0, 0), 256, 64 << 16 | 64, 0, WHITE, 0 },
        { "a swizzled one of 32768x32768 (0 bytes in 32 bits)", VIEW + GOOD, FORMAT(0x06, 15, 15, 0), 0, 0, 0, WHITE, 0 },
        { "one whose last row alone reaches past the end", VIEW + MEMORY - 0x3F80, FORMAT(0x12, 0, 0, 0), 256, 64 << 16 | 64, 0, WHITE, 0 },
        { "a swizzled one that is made 100x100 afterwards", VIEW + MEMORY - 0x9C80, FORMAT(0x06, 6, 6, 0), 0, 100 << 16 | 100, 0, WHITE, 1 },
        { "a good texture after all that", GOOD, FORMAT(0x12, 0, 0, 0), 256, 64 << 16 | 64, 0, GREEN, 0 },
    };
    const uint32_t texel = 0xFF000000u | GREEN;
    uint32_t i;
#ifdef _WIN32
    s_mem = (uint8_t *)VirtualAlloc(NULL, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    if (s_mem && (!VirtualAlloc(s_mem, MEMORY, MEM_COMMIT, PAGE_READWRITE) || !VirtualAlloc(s_mem + VIEW, MEMORY, MEM_COMMIT, PAGE_READWRITE)
                  || !VirtualAlloc(s_mem + MEMORY + 0x100000, 0x4000, MEM_COMMIT, PAGE_READWRITE)
                  || !VirtualAlloc(s_mem + TILED + GOOD, 0x4000, MEM_COMMIT, PAGE_READWRITE))) s_mem = NULL;
#else
    s_mem = (uint8_t *)mmap(NULL, 0x100000000ull, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (s_mem == MAP_FAILED || mprotect(s_mem, MEMORY, PROT_READ | PROT_WRITE) || mprotect(s_mem + VIEW, MEMORY, PROT_READ | PROT_WRITE)
        || mprotect(s_mem + MEMORY + 0x100000, 0x4000, PROT_READ | PROT_WRITE)
        || mprotect(s_mem + TILED + GOOD, 0x4000, PROT_READ | PROT_WRITE)) s_mem = NULL;
#endif
    if (!s_mem) { printf("no address space\n"); return 2; }
    setvbuf(stdout, NULL, _IONBF, 0);     /* (the last line before a crash names the case) */
    for (i = 0; i < 0x1000; i++) {
        memcpy(s_mem + VIEW + GOOD + 4 * i, &texel, 4);
        memcpy(s_mem + VIEW + MEMORY - 0x4000 + 4 * i, &texel, 4);
        memcpy(s_mem + MEMORY + 0x100000 + 4 * i, &texel, 4);
        memcpy(s_mem + TILED + GOOD + 4 * i, &texel, 4);
    }
    scene();
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) try_one(&cases[i]);
    printf("faulty textures: %s\n", s_failed ? "FAILED" : "all well");
    return s_failed;
}
