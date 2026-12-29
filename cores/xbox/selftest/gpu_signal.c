/* SPDX-License-Identifier: MIT (cores/xbox/LICENSE) */
/* recomparch_xbox_signal_check: no order of events may lose the graphics chip's "done" (toolkit patch 0032).
 *
 * A game waits for its work on the graphics chip by looking at one word of memory, which the chip writes as
 * it finishes (NV2A method 0x1D70). This program is such a game, with a command list of its own: it sets the
 * runtime's memory up as a game's start does, writes the commands into a ring, moves the chip's DMA_PUT, and
 * the runtime's own pushbuffer thread runs them. The place of the word becomes known before the commands,
 * after them, at the same moment, or moves in between. No game data. Exits 0 when all is well. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "input/xinput_xbox.h"
#include "kernel/kernel.h"
#include "kernel/nv2a_backend.h"
#include "kernel/xbox_memory_layout.h"

#ifndef _WIN32
/* The pads, which the program brings there (toolkit patch 0012): none here */
DWORD XInputGetState(DWORD i, XINPUT_STATE *s) { (void)i; (void)s; return ERROR_DEVICE_NOT_CONNECTED; }
DWORD XInputSetState(DWORD i, XINPUT_VIBRATION *v) { (void)i; (void)v; return ERROR_DEVICE_NOT_CONNECTED; }
#endif

/* What a game's recompiled code provides (xboxrecomp.h): none here, so nothing is found */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return 0; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return 0; }

/* The game's own places, guest addresses */
#define DEVICE_PTR 0x00200000u           /* its global device pointer */
#define DEVICE_A   0x00201000u           /* two devices, as before and after a reset */
#define DEVICE_B   0x00202000u
#define WORD_AT    0x30u                 /* where a device keeps its word's address */
#define WORD_A     0x80100000u           /* the words the chip writes, in contiguous memory */
#define WORD_B     0x80100040u
#define WORD_HAND  0x80100080u
#define RING       0x80200000u           /* the command list */
#define RING_BYTES 0x00200000u
#define DMA_PUT    0x800040u
#define DMA_GET    0x800044u
#define RELEASE    (1u << 18 | 0x1D70u)  /* one word for method 0x1D70 on the 3D engine */

static ptrdiff_t s_mem;
static uint32_t s_at = RING;
static int s_failed;

static volatile uint32_t *word(uint32_t va) { return (volatile uint32_t *)(uintptr_t)((ptrdiff_t)va + s_mem); }

static void check(int ok, const char *what)
{
    if (ok) return;
    printf("FAILED: %s\n", what);
    s_failed = 1;
}

static int becomes(volatile uint32_t *p, uint32_t value)
{
    int i;
    for (i = 0; i < 5000 && *p != value; i++) Sleep(1);
    return *p == value;
}

static uint32_t kick(void)
{
    uint32_t put = s_at & 0x0FFFFFFFu;
#ifdef _WIN32
    MemoryBarrier();
#else
    __sync_synchronize();
#endif
    *xbox_Nv2aRegPtr(DMA_PUT) = put;
    return put;
}

/* Work for the chip that ends in a "done" */
static void done(uint32_t value)
{
    *word(s_at) = RELEASE;
    *word(s_at + 4) = value;
    s_at += 8;
    kick();
}

/* The chip has run everything */
static void idle(void) { check(becomes(xbox_Nv2aRegPtr(DMA_GET), kick()), "the commands are run"); }

/* A few passes of the pushbuffer thread */
static void passes(void) { Sleep(50); }

static DWORD WINAPI makes_the_device(LPVOID turns)
{
    volatile uint32_t spin = (uint32_t)(uintptr_t)turns;
    while (spin) spin--;
    *word(DEVICE_PTR) = DEVICE_A;
    return 0;
}

int main(void)
{
    static uint8_t xbe[0x1000];          /* a program header without a section, made here */
    uint32_t v, i;

    memcpy(xbe, "XBEH", 4);
    v = 0x00010000u; memcpy(xbe + 0x104, &v, 4);       /* base address */
    v = 0x1000u;     memcpy(xbe + 0x108, &v, 4);       /* size of the headers */
    v = 0x00010000u + 0x400u; memcpy(xbe + 0x118, &v, 4);   /* certificate: zeroes */
    v = 0x00010000u + 0x800u; memcpy(xbe + 0x120, &v, 4);   /* section headers: none */
#ifdef _WIN32
    _putenv_s("RECOMP_PB_EXEC", "1");
#else
    setenv("RECOMP_PB_EXEC", "1", 1);
#endif
    if (!xbox_MemoryLayoutInit(xbe, sizeof(xbe))) { printf("FAILED: the console's memory\n"); return 1; }
    s_mem = xbox_GetMemoryOffset();
    if (!xbox_Nv2aRegPtr(DMA_PUT)) { printf("FAILED: the graphics chip's registers\n"); return 1; }
    idle();                              /* (as Direct3D starts the ring: PUT to its begin, and wait) */

    /* 1. The word is named by hand, but only after the chip has finished */
    done(3);
    idle();
    passes();
    nv2a_pb_set_semaphore_target(WORD_HAND);
    check(becomes(word(WORD_HAND), 3), "a done from before the word was named is written once it is");
    *word(WORD_HAND) = 77;
    passes();
    check(*word(WORD_HAND) == 77, "a done is written once, not again and again");
    done(4);
    check(becomes(word(WORD_HAND), 4), "a done after it was named");

    /* 2. From here on by the way to it, named before the device exists, as a game's start does */
    nv2a_pb_set_semaphore_source(DEVICE_PTR, WORD_AT);
    done(5);
    done(6);
    idle();
    passes();
    check(*word(WORD_HAND) == 4, "a word the title doesn't use is left alone");
    *word(DEVICE_PTR) = DEVICE_A;        /* a device, its word not there yet */
    passes();
    *word(DEVICE_A + WORD_AT) = WORD_A;
    check(becomes(word(WORD_A), 6), "the newest done is written once the device has its word");
    done(7);
    check(becomes(word(WORD_A), 7), "a done with everything in place");

    /* 3. A reset moves the word: the very next done goes there */
    *word(DEVICE_B + WORD_AT) = WORD_B;
    *word(DEVICE_PTR) = DEVICE_B;
    done(8);
    check(becomes(word(WORD_B), 8), "a done right after the word moved");
    check(*word(WORD_A) == 7, "the old word is left alone");

    /* 4. Nonsense in the title's memory: no write anywhere, and the done isn't lost for it */
    {
        static const uint32_t bad[] = { 0, 0x10u, 0x80100001u, 0x03FFFFFEu, 0x04000000u, 0x7FFFFFFCu, 0x84000000u, 0xFFFFFFFCu };
        for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            *word(DEVICE_PTR) = i & 1 ? bad[i] : DEVICE_B;
            *word(DEVICE_B + WORD_AT) = i & 1 ? WORD_B : bad[i];
            done(100 + i);
            idle();
            passes();
            check(*word(WORD_B) == (i ? 99 + i : 8), "a done isn't written with a wrong address");
            *word(DEVICE_B + WORD_AT) = WORD_B;
            *word(DEVICE_PTR) = DEVICE_B;
            check(becomes(word(WORD_B), 100 + i), "a done waits until the address is right");
        }
    }

    /* 5. The device appears at any moment around the last of three dones: that one must stand in the end */
    *word(DEVICE_A + WORD_AT) = WORD_A;
    for (i = 0; i < 2000 && !s_failed; i++) {
        HANDLE t;
        *word(DEVICE_PTR) = 0;
        *word(WORD_A) = 0;
        t = CreateThread(NULL, 0, makes_the_device, (LPVOID)(uintptr_t)((i * 7919u) % 60000u), 0, NULL);
        done(1000 + 4 * i);
        done(1001 + 4 * i);
        done(1002 + 4 * i);
        check(becomes(word(WORD_A), 1002 + 4 * i), "the last done, whenever the device appears");
        idle();
        check(*word(WORD_A) == 1002 + 4 * i, "and no older one after it");
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
    }
    check(s_at < RING + RING_BYTES, "the ring is big enough for this test");

    printf("RecompArch Xbox core: the graphics chip's done %s\n", s_failed ? "FAILED" : "OK (2000 random orders)");
    fflush(stdout);
    return s_failed;
}
