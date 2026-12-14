// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>

// PI interrupt causes
enum : uint32_t
{
    INT_CAUSE_PI = 0x1,
    INT_CAUSE_RSW = 0x2,
    INT_CAUSE_DI = 0x4,
    INT_CAUSE_SI = 0x8,
    INT_CAUSE_EXI = 0x10,
    INT_CAUSE_AI = 0x20,
    INT_CAUSE_DSP = 0x40,
    INT_CAUSE_MEMORY = 0x80,
    INT_CAUSE_VI = 0x100,
    INT_CAUSE_PE_TOKEN = 0x200,
    INT_CAUSE_PE_FINISH = 0x400,
    INT_CAUSE_CP = 0x800,
    INT_CAUSE_DEBUG = 0x1000,
    INT_CAUSE_HSP = 0x2000,
    INT_CAUSE_WII_IPC = 0x4000,
    INT_CAUSE_RST_BUTTON = 0x10000,
};

// The game is a GameCube game (set by Disc_Open from the disc header's GameCube magic).
// Changes what the hardware looks like: the boot globals (kernel/boot.cpp), the disc
// read directly through the DI registers instead of IOS (hw/di.cpp), and 16 MiB of ARAM
// behind the DSP (hw/dsp.cpp, audio/ax.cpp).
extern bool g_isGameCube;

void HW_Init();
bool HW_PIInterruptPending();
void PI_SetInterrupt(uint32_t cause, bool set);

// Per-block register handlers. 16-bit blocks get read16/write16, 32-bit blocks
// read32/write32; the dispatcher splits/merges accesses as needed.
uint16_t CP_Read16(uint32_t off);
void CP_Write16(uint32_t off, uint16_t v);
uint16_t PE_Read16(uint32_t off);
void PE_Write16(uint32_t off, uint16_t v);
uint16_t VI_Read16(uint32_t off);
void VI_Write16(uint32_t off, uint16_t v);
uint32_t PI_Read32(uint32_t off);
void PI_Write32(uint32_t off, uint32_t v);
uint16_t MI_Read16(uint32_t off);
void MI_Write16(uint32_t off, uint16_t v);
uint16_t DSP_Read16(uint32_t off);
void DSP_Write16(uint32_t off, uint16_t v);
uint32_t DSP_Read32(uint32_t off);
void DSP_Write32(uint32_t off, uint32_t v);
uint32_t SI_Read32(uint32_t off);
void SI_Write32(uint32_t off, uint32_t v);
uint32_t EXI_Read32(uint32_t off);
void EXI_Write32(uint32_t off, uint32_t v);
uint32_t AI_Read32(uint32_t off);
void AI_Write32(uint32_t off, uint32_t v);
// the AI's streaming side, for the disc drive's streamed audio (di.cpp): whether the
// streaming counter runs (PSTAT), its rate (32000 or 48000) and the volume register (AIVR)
bool AI_IsPlaying();
uint32_t AI_StreamRate();
uint32_t AI_StreamVolume();
uint32_t HLW_Read32(uint32_t off);
void HLW_Write32(uint32_t off, uint32_t v);
uint32_t DI_Read32(uint32_t off);
void DI_Write32(uint32_t off, uint32_t v);

// GX write-gather pipe
void GPFifo_Write8(uint8_t v);
void GPFifo_Write16(uint16_t v);
void GPFifo_Write32(uint32_t v);
void GPFifo_WriteBytes(const uint8_t* b, uint32_t n);   // (the command port's staged bytes, gx_pipe_flush)
// The command port's staged bytes (cpu/ppc_context.h ppc_pipe_put) into the gather pipe, before
// anything that could look at it: every hardware register access, the GX natives' register
// reads, a GPU sync, WPAR, a FIFO reset, the game thread idling (hw/mmio.cpp). Only the thread
// that stages them (the game's) takes them: from another thread it does nothing
void GX_PipeTake();

// EFB peek/poke (0xC8000000)
// Waits for the GX thread to drain; the lock keeps it idle while held.
#include <mutex>
std::unique_lock<std::mutex> GX_SyncGPU();
void GX_StartThread();
uint32_t EFB_Read32(uint32_t ea);
void EFB_Write32(uint32_t ea, uint32_t v);   // (game thread: staged, handed on a batch at a time)
// The game thread's staged pokes handed to the GX thread (gx/renderer.cpp), before it hands the GX
// thread commands (gx_fifo.cpp Gather): inline, as it runs for every gather pipe write. (Relaxed
// atomic: other threads may look, a plain load on x86; only the game thread flushes)
#include <atomic>
extern std::atomic<uint32_t> g_efbPokeStaged;
void EFB_FlushPokesNow();
inline void EFB_FlushPokes()
{
    if (g_efbPokeStaged.load(std::memory_order_relaxed)) EFB_FlushPokesNow();
}

// module init
void VI_Init();
void VI_SetBootFormat(bool pal);   // boot: the console region's video format (0 NTSC, 1 PAL)
void EXI_Init();
uint32_t EXI_RtcSeconds();   // the real-time clock: seconds since 2000-01-01, local time
void DSP_Init();
void SI_Init();
void SI_Poll();   // a video field passed: controllers latch their answer (hw/si.cpp)
void DI_Init();
void IPC_Init();
void GX_Init();

// IPC (used by IOS)
void IPC_GenerateReply(uint32_t addr);
void IPC_GenerateAck();
