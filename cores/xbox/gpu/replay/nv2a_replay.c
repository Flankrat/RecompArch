/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* Plays a captured original-Xbox frame (toolkit patch 0020, RECOMP_NV2A_CAPTURE) without the
 * game: through xboxrecomp's software rasteriser (the reference) or through the graphics-card
 * renderer (../nv2a_vk.c), and says how long each took and how far the pictures differ.
 *
 *   nv2a_replay <file.nvcap> [--gpu | --fixes] [--loops 20] [--out picture.bmp] [--stats] [--surface VA:W:H] [--window] [--word VA]
 *     --fixes:   the software rasteriser as it is after a graphics card failed (nv2a_console_fixes); without
 *                it, as with the setting on software
 *     --surface: also writes the renderer's surface at that guest address (hex) as <out>.surface.bmp
 *     --window:  finished pictures go through guest memory to the window path, as in a game, and that
 *                picture is compared
 *     --word:    prints the 32-bit word at that guest address (hex) at the end: a visibility test's count
 *
 * A capture holds a game's own graphics data: never publish one or put it in the repository. */
#ifndef _WIN32
#define _GNU_SOURCE 1 /* memfd_create */
#endif
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#endif
#include "nv2a_backend.h"
#include "nv2a_vsh_interp.h"
#ifdef NV2A_REPLAY_GPU
#include "../nv2a_vk.h"
#endif

/* ---- what the executor expects the runtime to provide ------------------------------- */
#define GUEST_SPAN 0x100000000ull
#define RAM 0x4000000u               /* 64 MB */
#define MIRRORS 28u                  /* xbox_memory_layout.h: XBOX_NUM_MIRRORS */
#define WINDOW 0x80000000u           /* contiguous memory */
#define TILED 0xF0000000u            /* the same, by the tiled aperture's name */
static uint8_t *s_mem;
static uint8_t *s_code;              /* the title's image as the capture holds it */
static uint32_t s_contig_bytes;
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
uint32_t g_xbox_image_lo, g_xbox_image_hi;
uint32_t g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return s_contig_bytes; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
static volatile int s_presented;
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; s_presented++; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
int nv2a_pb_dma_walk(void) { return 0; }
void xbox_Nv2aFrameCounterFlip(void) {}
int nv2a_pb_scan_in_call(void) { return 0; }
uint32_t xbox_VblankCount(void) { return 0; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }
uint64_t xbox_HostNowNs(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)(t.QuadPart / f.QuadPart) * 1000000000ull
         + (uint64_t)(t.QuadPart % f.QuadPart) * 1000000000ull / (uint64_t)f.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
#endif
}

void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
int nv2a_pb_exec_constant_word(uint32_t method, uint32_t param);
void nv2a_pb_exec_report(void);
extern uint64_t nv2a_time_ns[3];
extern int nv2a_times_on;

/* The console's memory as a game's runtime maps it: 64 MB at 0 and again at each of its mirrors, the contiguous
 * window and the tiled aperture, which shows the window again. Nothing else is there: whoever reads or writes
 * elsewhere ends the program, as in a game. */
static int mapped(uint32_t va)
{
    return va < RAM * (1 + MIRRORS) || (va >= WINDOW && va - WINDOW < RAM) || (va >= TILED && va - TILED < RAM);
}

static int map_memory(void)
{
    uint32_t k;
#ifdef _WIN32
    HANDLE ram = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, RAM, NULL);
    HANDLE window = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, RAM, NULL);
    int tries;
    if (!ram || !window) return 0;
    /* a view can't go into a reservation: a free range is looked for, given back and filled. Another thread may take
     * a piece of it in between; then again elsewhere */
    for (tries = 0; tries < 8; tries++) {
        int ok = 1;
        s_mem = (uint8_t *)VirtualAlloc(NULL, GUEST_SPAN, MEM_RESERVE, PAGE_NOACCESS);
        if (!s_mem) return 0;
        VirtualFree(s_mem, 0, MEM_RELEASE);
        for (k = 0; k <= MIRRORS; k++)
            ok &= MapViewOfFileEx(ram, FILE_MAP_ALL_ACCESS, 0, 0, RAM, s_mem + (size_t)k * RAM) != NULL;
        ok &= MapViewOfFileEx(window, FILE_MAP_ALL_ACCESS, 0, 0, RAM, s_mem + WINDOW) != NULL;
        ok &= MapViewOfFileEx(window, FILE_MAP_ALL_ACCESS, 0, 0, RAM, s_mem + TILED) != NULL;
        /* (nothing of the program's own may land in the gaps) */
        ok &= VirtualAlloc(s_mem + (size_t)(1 + MIRRORS) * RAM, WINDOW - (1 + MIRRORS) * RAM, MEM_RESERVE, PAGE_NOACCESS) != NULL;
        ok &= VirtualAlloc(s_mem + WINDOW + RAM, TILED - WINDOW - RAM, MEM_RESERVE, PAGE_NOACCESS) != NULL;
        ok &= VirtualAlloc(s_mem + TILED + RAM, (size_t)(GUEST_SPAN - TILED - RAM), MEM_RESERVE, PAGE_NOACCESS) != NULL;
        if (ok) return 1;
    }
    return 0;
#else
    int ram = memfd_create("ram", 0), window = memfd_create("window", 0);
    if (ram < 0 || window < 0 || ftruncate(ram, RAM) || ftruncate(window, RAM)) return 0;
    s_mem = (uint8_t *)mmap(NULL, GUEST_SPAN, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (s_mem == MAP_FAILED) return 0;
#define VIEW(at, file) (mmap(s_mem + (at), RAM, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, file, 0) != MAP_FAILED)
    for (k = 0; k <= MIRRORS; k++)
        if (!VIEW((size_t)k * RAM, ram)) return 0;
    return VIEW(WINDOW, window) && VIEW(TILED, window);
#undef VIEW
#endif
}

static uint32_t *s_d;                /* the file, as dwords */
static size_t s_n;
static uint32_t s_f_va, s_f_pitch, s_f_w, s_f_h, s_f_bpp;
static const uint8_t *s_f_pix;
static uint64_t s_exec_ns;
static uint32_t s_methods, s_pages, s_begin;

static uint32_t to_argb(const uint8_t *row, uint32_t x, uint32_t bpp)
{
    uint32_t t;
    if (bpp == 4) return ((const uint32_t *)row)[x];
    t = ((const uint16_t *)row)[x];
    return 0xFF000000u | (t & 0xF800u) << 8 | (t & 0x07E0u) << 5 | (t & 0x1Fu) << 3;
}

static void write_bmp(const char *path, const uint32_t *px, uint32_t w, uint32_t h)
{
    uint8_t hd[54] = {'B', 'M'};
    uint32_t v, y;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    v = 54 + w * h * 4; memcpy(hd + 2, &v, 4);
    v = 54; memcpy(hd + 10, &v, 4);
    v = 40; memcpy(hd + 14, &v, 4);
    memcpy(hd + 18, &w, 4); memcpy(hd + 22, &h, 4);
    hd[26] = 1; hd[28] = 32;
    fwrite(hd, 1, 54, f);
    for (y = h; y-- > 0;) fwrite(px + (size_t)y * w, 4, w, f);
    fclose(f);
}

/* One pass over the file. Memory is put in place outside the timed part. */
static int play(void)
{
    size_t i = 8;
    uint32_t k;
    s_exec_ns = 0;
    s_methods = s_pages = s_begin = 0;
    while (i < s_n) {
        uint32_t tag = s_d[i++];
        if (tag == 'E') return 1;
        if (tag == 'M') {
            uint32_t va = s_d[i++];
            if ((va & 4095) || !mapped(va)) { printf("a page at %08X\n", va); return 0; }
            memcpy(s_mem + va, &s_d[i], 4096);
            if (va < RAM * (1 + MIRRORS)) va %= RAM;
            if (s_code && va < g_xbox_image_hi && va + 4096 > g_xbox_image_lo) memcpy(s_code + va, &s_d[i], 4096);
            i += 1024; s_pages++;
        } else if (tag == 'W') {
            uint32_t n = s_d[i++];
            uint64_t t = xbox_HostNowNs();
            for (k = 0; k < n; k++, i += 2) {
                uint32_t sm = s_d[i], m = sm & 0xFFFF, p = s_d[i + 1];
                if (sm >= 0x0B80u && sm < 0x0C00u && nv2a_pb_exec_constant_word(m, p))
                    continue;
                if (m == 0x17FC && p) s_begin++;
                nv2a_pb_exec_method(sm >> 16, m, p);
            }
            s_methods += n;
            s_exec_ns += xbox_HostNowNs() - t;
        } else if (tag == 'V') {
            for (k = 0; k < NV2A_VSH_CONSTANTS; k++, i += 4)
                nv2a_vsh_set_constant(k, (const float *)&s_d[i]);
            for (k = 0; k < NV2A_VSH_SLOTS; k++, i += 4)
                nv2a_vsh_set_instruction(k, &s_d[i]);
        } else if (tag == 'F') {
            s_f_va = s_d[i]; s_f_pitch = s_d[i + 1]; s_f_w = s_d[i + 2];
            s_f_h = s_d[i + 3]; s_f_bpp = s_d[i + 4];
            s_f_pix = (const uint8_t *)&s_d[i + 5];
            i += 5 + ((size_t)s_f_pitch * s_f_h + 3) / 4;
        } else {
            printf("bad record %08X\n", tag);
            return 0;
        }
    }
    return 1;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static void compare(int gpu, const char *out)
{
    uint64_t exact = 0, near8 = 0, near32 = 0, x, n = (uint64_t)s_f_w * s_f_h;
    uint32_t *a = (uint32_t *)malloc(n * 4), *b = (uint32_t *)malloc(n * 4), px, y;
    double se = 0;
    char p[1024];
    int c;
    for (y = 0; y < s_f_h; y++)
        for (px = 0; px < s_f_w; px++) {
            a[y * s_f_w + px] = to_argb(s_f_pix + (size_t)y * s_f_pitch, px, s_f_bpp) | 0xFF000000u;
            b[y * s_f_w + px] = to_argb(s_mem + s_f_va + (size_t)y * s_f_pitch, px, s_f_bpp) | 0xFF000000u;
        }
#ifdef NV2A_REPLAY_GPU
    if (gpu == 1 && !nv2a_vk_read_surface(s_f_va, b, s_f_w, s_f_h)) printf("  the renderer has no surface %08X\n", s_f_va);
#else
    (void)gpu;
#endif
    for (x = 0; x < n; x++) {
        int m = 0;
        for (c = 0; c < 24; c += 8) {
            int e = abs((int)((a[x] >> c) & 0xFF) - (int)((b[x] >> c) & 0xFF));
            se += (double)e * e;
            if (e > m) m = e;
        }
        exact += m == 0; near8 += m <= 8; near32 += m <= 32;
    }
    printf("  picture %ux%u at %08X against the game's own: %.3f %% equal, %.3f %% within 8, %.3f %% within 32, PSNR %.2f dB\n",
           s_f_w, s_f_h, s_f_va, 100.0 * exact / n, 100.0 * near8 / n, 100.0 * near32 / n,
           se > 0 ? 10 * log10(255.0 * 255.0 * 3 * n / se) : 99.0);
    if (!out) return;
    write_bmp(out, b, s_f_w, s_f_h);
    snprintf(p, sizeof p, "%s.ref.bmp", out);
    write_bmp(p, a, s_f_w, s_f_h);
    for (x = 0; x < n; x++) {
        uint32_t v = 0xFF000000u;
        for (c = 0; c < 24; c += 8) {
            int e = 4 * abs((int)((a[x] >> c) & 0xFF) - (int)((b[x] >> c) & 0xFF));
            v |= (uint32_t)(e > 255 ? 255 : e) << c;
        }
        a[x] = v;
    }
    snprintf(p, sizeof p, "%s.diff4.bmp", out);
    write_bmp(p, a, s_f_w, s_f_h);
}

int main(int argc, char **argv)
{
    const char *file = NULL, *out = NULL;
    int gpu = 0, loops = 20, stats = 0, i;
    unsigned sva = 0, sw = 0, sh = 0, word = 0;
    int window = 0;
    FILE *f;
    size_t size;
    double d;
    uint64_t first;
    static uint64_t t_all[4096], t_ph[3];

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--gpu")) gpu = 1;
#ifdef NV2A_REPLAY_GPU
        else if (!strcmp(argv[i], "--fixes")) nv2a_console_fixes = 1;
#endif
        else if (!strcmp(argv[i], "--stats")) stats = 1;
        else if (!strcmp(argv[i], "--loops") && i + 1 < argc) loops = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "--surface") && i + 1 < argc) sscanf(argv[++i], "%x:%u:%u", &sva, &sw, &sh);
        else if (!strcmp(argv[i], "--window")) window = 1;
        else if (!strcmp(argv[i], "--word") && i + 1 < argc) sscanf(argv[++i], "%x", &word);
        else file = argv[i];
    }
    if (!file || file[0] == '-' || loops < 1 || loops > 4096) {
        printf("usage: nv2a_replay <file.nvcap> [--gpu | --fixes] [--loops 20] [--out picture.bmp] [--stats] [--surface VA:W:H] [--window] [--word VA]\n");
        return 2;
    }
    f = fopen(file, "rb");
    if (!f) { printf("no %s\n", file); return 2; }
    fseek(f, 0, SEEK_END); size = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    s_n = size / 4;
    s_d = (uint32_t *)malloc(size + 16);
    if (!s_d || fread(s_d, 4, s_n, f) != s_n || s_n < 16 || s_d[0] != 0x50414356u) { printf("not a capture\n"); return 2; }
    fclose(f);
    if (!map_memory()) { printf("no address space\n"); return 2; }
    s_contig_bytes = s_d[2]; g_xbox_image_lo = s_d[3]; g_xbox_image_hi = s_d[4];
    g_xbox_stack_base = s_d[5];
    if (g_xbox_image_lo < g_xbox_image_hi && g_xbox_image_hi <= RAM) s_code = (uint8_t *)calloc(1, (size_t)RAM + 4096);
#ifdef NV2A_REPLAY_GPU
    if (gpu && !nv2a_vk_start(s_mem)) { printf("not on the graphics card: %s\n", nv2a_vk_why()); return 3; }
    if (gpu) nv2a_vk_write_back(window);
#else
    if (gpu) { printf("built without the GPU renderer\n"); return 3; }
#endif
    nv2a_times_on = 1;
    for (i = 0; i < loops; i++) {
        nv2a_time_ns[0] = nv2a_time_ns[1] = nv2a_time_ns[2] = 0;
        if (!play()) return 1;
        t_all[i] = s_exec_ns;
        if (i || loops == 1) { t_ph[0] += nv2a_time_ns[0]; t_ph[1] += nv2a_time_ns[1]; t_ph[2] += nv2a_time_ns[2]; }
    }
    d = 1e6 * (loops > 1 ? loops - 1 : 1);
    first = t_all[0];
    qsort(t_all, (size_t)loops, sizeof t_all[0], cmp_u64);
    printf("%s: %u methods, %u batches, %u pages; first %.2f ms, median %.2f, best %.2f ms\n",
           gpu ? "gpu" : "software", s_methods, s_begin, s_pages, first / 1e6, t_all[loops / 2] / 1e6, t_all[0] / 1e6);
    if (!gpu) printf("  of it: vertices %.2f, set-up %.2f, fill %.2f ms (mean)\n", t_ph[0] / d, t_ph[1] / d, t_ph[2] / d);
    if (window) { /* the last picture arrives a moment later */
        uint64_t t = xbox_HostNowNs();
        while (xbox_HostNowNs() - t < 300000000ull) {}
        printf("  %d pictures shown\n", s_presented);
    }
    if (word && mapped(word)) printf("  word at %08X: %u\n", word, *(uint32_t *)(s_mem + word));
    if (s_code) {
        uint32_t at, n = 0;
        for (at = g_xbox_image_lo; at < g_xbox_image_hi; at++) n += s_mem[at] != s_code[at];
        printf("  the title's image: %u bytes overwritten\n", n);
    }
    if (s_f_pix) compare(gpu && window ? 2 : gpu, out);
#ifdef NV2A_REPLAY_GPU
    if (gpu && out && sw && sh) {
        uint32_t *px = (uint32_t *)malloc((size_t)sw * sh * 4);
        char p[1024];
        snprintf(p, sizeof p, "%s.surface.bmp", out);
        if (nv2a_vk_read_surface(sva, px, sw, sh)) write_bmp(p, px, sw, sh);
        else printf("  the renderer has no surface %08X\n", sva);
    }
#endif
    if (stats) nv2a_pb_exec_report();
#ifdef NV2A_REPLAY_GPU
    if (gpu) nv2a_vk_report();
#endif
    return 0;
}
