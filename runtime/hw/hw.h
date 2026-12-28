// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

// The processor interface's interrupt cause bits (PI INTSR/INTMR at 0xCC003000/0xCC003004).
enum : uint32_t
{
    INT_CAUSE_PI = 1u << 0,           // processor interface error
    INT_CAUSE_RSW = 1u << 1,          // reset switch pressed
    INT_CAUSE_DI = 1u << 2,           // disc interface
    INT_CAUSE_SI = 1u << 3,           // serial interface (controllers)
    INT_CAUSE_EXI = 1u << 4,          // expansion interface (memory cards, IPL, ...)
    INT_CAUSE_AI = 1u << 5,           // audio streaming interface
    INT_CAUSE_DSP = 1u << 6,          // DSP interface (mail, ARAM DMA, audio DMA)
    INT_CAUSE_MEMORY = 1u << 7,       // memory interface
    INT_CAUSE_VI = 1u << 8,           // video interface (display interrupts)
    INT_CAUSE_PE_TOKEN = 1u << 9,     // pixel engine token reached
    INT_CAUSE_PE_FINISH = 1u << 10,   // pixel engine draw done
    INT_CAUSE_CP = 1u << 11,          // command processor FIFO
    INT_CAUSE_DEBUG = 1u << 12,       // external debugger
    INT_CAUSE_HSP = 1u << 13,         // high-speed port
    INT_CAUSE_WII_IPC = 1u << 14,     // Hollywood IPC with the Starlet (Wii)
    INT_CAUSE_RST_BUTTON = 1u << 16,  // reset button state: set while it is NOT held
};

// The game is a GameCube game (set by Disc_Open from the disc header's GameCube magic).
// Changes what the hardware looks like: the boot globals (kernel/boot.cpp), the disc
// read directly through the DI registers instead of IOS (hw/di.cpp), and 16 MiB of ARAM
// behind the DSP (hw/dsp.cpp, audio/ax.cpp).
extern bool g_isGameCube;
void HW_Init();
bool HW_PIInterruptPending();
void PI_SetInterrupt(uint32_t cause, bool set);

// Register handlers take the byte offset inside their block. Blocks made of 16-bit registers
// get 16-bit handlers and blocks of 32-bit registers get 32-bit ones; the dispatcher in
// mmio.cpp splits or joins accesses of another width.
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
// GX write-gather pipe (the command port at 0xCC008000)
void GPFifo_Write8(uint8_t v);
void GPFifo_Write16(uint16_t v);
void GPFifo_Write32(uint32_t v);
void GPFifo_WriteBytes(const uint8_t* b, uint32_t n);   // (the command port's staged bytes, gx_pipe_flush)
// The command port's staged bytes (cpu/ppc_context.h ppc_pipe_put) into the gather pipe, before
// anything that could look at it: every hardware register access, the GX natives' register
// reads, a GPU sync, WPAR, a FIFO reset, the game thread idling (hw/mmio.cpp). Only the thread
// that stages them (the game's) takes them: from another thread it does nothing
void GX_PipeTake();
// 0xC8000000 is the EFB peek/poke window. GX_SyncGPU waits until the GX thread has worked off
// everything queued and keeps it idle for as long as the returned lock is held.
#include <mutex>
std::unique_lock<std::mutex> GX_SyncGPU();
void GX_StartThread();
uint32_t EFB_Read32(uint32_t effectiveAddress);
void EFB_Write32(uint32_t ea, uint32_t v);   // pokes from the game thread are staged, then passed on in batches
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

// per-block setup (HW_Init calls these once)
void VI_Init();
void VI_SetBootFormat(bool pal);   // boot: the console region's video format (0 NTSC, 1 PAL)
void EXI_Init();
// The program is about to end (any thread but the game's): waits until the memory cards' last
// writes are in the .gci files, at most limitMs. False: they aren't, and the files are as before.
bool EXI_FinishCardSaves(uint32_t limitMs);
uint32_t EXI_RtcSeconds();   // local-time seconds counted from 2000-01-01 (the consoles' epoch)
void DSP_Init();
void SI_Init();
void SI_Poll();   // a video field passed: controllers latch their answer (hw/si.cpp)
void DI_Init();
void IPC_Init();
void GX_Init();
// IOS (ios/ios.cpp) answers the PPC's IPC requests through these two
void IPC_GenerateReply(uint32_t addr);
void IPC_GenerateAck();
