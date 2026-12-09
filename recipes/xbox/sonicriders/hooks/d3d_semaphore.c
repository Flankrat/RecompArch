// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
// Sonic Riders (Xbox, USA): tells the pushbuffer executor where the game's Direct3D keeps its
// GPU semaphore, so D3D's fence wait sees the GPU make progress.
//
// The XDK's Direct3D is linked into the game (the XBE's D3D section). Its device keeps the
// pushbuffer write sequence at device+0x2C and, at device+0x30, a pointer to the word the GPU
// writes as it finishes work (BACK_END_WRITE_SEMAPHORE_RELEASE, NV2A method 0x1D70). The fence
// wait (0x001CFBB1..0x001CFBC8, the end of the function the kick-off path calls) spins until
// that word catches up:
//
//     mov edx, [esi+0x30]      ; the semaphore's address
//     mov esi, [esi+0x2C]      ; the write sequence
//   loop:
//     mov ecx, [edx]           ; how far the GPU has got
//     ... cmp / jb loop
//
// xboxrecomp's pushbuffer executor (RECOMP_PB_EXEC, turned on by the host for games with a D3D
// section) writes those releases, but only once it is told the word's address with
// nv2a_pb_set_semaphore_target() (xboxrecomp docs/technical/d3d8ltcg-device-context.md,
// "When Something Does Read the Pushbuffer"). Without it Sonic Riders stopped after its first
// clear: the watchdog showed the main thread in this loop with NV2A PUT == GET.
//
// The device pointer is the global the D3D code loads (mov esi, [0x001DCC78]). The device is
// made at run time and D3D rewrites device+0x30 on a reset, so a small thread follows it.
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

void nv2a_pb_set_semaphore_target(uint32_t guest_va);   // xboxrecomp src/kernel/nv2a_backend.h
void *xbox_GetMemoryBase(void);                           // xboxrecomp src/kernel/xbox_memory_layout.h
ptrdiff_t xbox_GetMemoryOffset(void);

#define D3D_DEVICE_PTR 0x001DCC78u   // the D3D library's global device pointer (USA XBE)

// a guest 32-bit word (guest VA + the toolkit's memory offset)
static uint32_t guest32(uint32_t va)
{
    return *(volatile uint32_t *)(uintptr_t)((ptrdiff_t)va + xbox_GetMemoryOffset());
}

static DWORD WINAPI follow_semaphore(LPVOID unused)
{
    uint32_t told = 0;
    (void)unused;
    for (;;) {
        Sleep(told ? 100 : 2);   // often until the device is made; then only a reset moves it
        if (!xbox_GetMemoryBase()) continue;   // guest memory not mapped yet
        uint32_t dev = guest32(D3D_DEVICE_PTR);
        if (!dev) continue;
        uint32_t sem = guest32(dev + 0x30);
        if (sem && sem != told) {
            nv2a_pb_set_semaphore_target(sem);
            told = sem;
        }
    }
}

// started before the game (a CRT initializer: the host has no per-game start call)
static void start_follow(void)
{
    CloseHandle(CreateThread(NULL, 0, follow_semaphore, NULL, 0, NULL));
}
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) void (*const sonicriders_d3d_start)(void) = start_follow;
// (named and kept by the linker: nothing refers to it, and an unreferenced entry would go)
#pragma comment(linker, "/include:sonicriders_d3d_start")
