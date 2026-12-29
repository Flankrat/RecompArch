// Copyright 2008 Dolphin Emulator Project
// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The DSP emulated at the instruction level with Dolphin's DSP core and interpreter (dsp_lle.h).
// Modified for RecompArch from Dolphin (commit 44f6a70), Source/Core/Core/HW/DSPLLE/DSPLLE.cpp (2008: the CPU's registers, the
// update slices) and DSPHost.cpp (2009: what the DSP core asks of its host: memory, DMA, the interrupt to the CPU), and HW/DSP.cpp
// (2008: DSPManager::ReadARAM and WriteARAM, the DSP's external memory):
// - no thread of its own, no save states, no DSP JIT, no debugger's symbols; the ROMs are in the program;
// - RecompArch's: the recompiled microcode (aot/dsp_aot.h) and saving it for the next build, whether the DSP waits
//   (DSPLLE_Waiting), running ahead in pieces, an interrupt from the CPU kept until the DSP takes it, checks of DMA addresses,
//   the reports.
#include "dsp_lle.h"

#include <cstdlib>
#include <format>
#include <string>
#include <cstring>
#include <memory>
#include <vector>

#include "Common/CommonTypes.h"
#include "Common/Hash.h"
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"
#include "Core/DSP/Interpreter/DSPInterpreter.h"
#include "aot/dsp_aot.h"

#include "../../config.h"
#include "../dsp_ucode_store.h"
#include "../../cpu/cpu.h"
#include "../../hw/dsp.h"
#include "../../hw/hw.h"
#include "../../kernel/memory.h"
#include "../../log.h"
#include "../../platform/platform.h"

namespace
{
#include "dsp_roms.inc"

std::unique_ptr<DSP::DSPCore> s_core;   // (made at DSPLLE_Init: Dolphin's DSPLLE::m_dsp_core)
bool s_wii = false;
}   // namespace

// ------------------------------------------------------------------ what the DSP core asks for
// (Dolphin's HW/DSPLLE/DSPHost.cpp)
namespace DSP::Host
{
// The DSP's external memory (the accelerator, raw reads at 0xffd3/0xffdd), as Dolphin's
// DSPManager::ReadARAM: a GameCube's ARAM; on a Wii, MEM2 for addresses with bit 28 set (its
// "ARAM" is MEM2) and MEM1 for the rest (Wii Sports' microcode reads main RAM that way).
u8 ReadHostMemory(u32 addr)
{
    if (!s_wii) return DSP_ARAM()[addr & (kAramSize - 1)];
    if (addr & 0x10000000) return *PhysPtr(0x10000000 | (addr & (MEM2_SIZE - 1)));
    uint32_t p = addr & 0x01FFFFFF;   // (MEM1's mask, as Dolphin's GetRamMask)
    return p < MEM1_SIZE ? *PhysPtr(p) : 0;
}

// (Dolphin's DSPManager::WriteARAM: always into the "ARAM", MEM2 on a Wii)
void WriteHostMemory(u8 value, u32 addr)
{
    if (!s_wii) DSP_ARAM()[addr & (kAramSize - 1)] = value;
    else *PhysPtr(0x10000000 | (addr & (MEM2_SIZE - 1))) = value;
}

// DMA between main memory and the DSP's memories: the DSP's are 16-bit words in the host's
// byte order, main memory is big-endian (Dolphin: Memory::CopyFromEmuSwapped). size in bytes.
void DMAToDSP(u16* dst, u32 addr, u32 size)
{
    if (!PhysRangeOk(addr & 0x1FFFFFFF, size))
    {
        LOG_WARN("DSP LLE: DMA from {:08x} ({} bytes) is outside RAM", addr, size);
        std::memset(dst, 0, size);
        return;
    }
    const u8* src = PhysPtr(addr & 0x1FFFFFFF);
    for (u32 i = 0; i < size / 2; i++) dst[i] = (u16)((src[2 * i] << 8) | src[2 * i + 1]);
}

void DMAFromDSP(const u16* src, u32 addr, u32 size)
{
    if (!PhysRangeOk(addr & 0x1FFFFFFF, size))
    {
        LOG_WARN("DSP LLE: DMA to {:08x} ({} bytes) is outside RAM", addr, size);
        return;
    }
    u8* dst = PhysPtr(addr & 0x1FFFFFFF);
    for (u32 i = 0; i < size / 2; i++)
    {
        dst[2 * i] = (u8)(src[i] >> 8);
        dst[2 * i + 1] = (u8)src[i];
    }
}

void OSD_AddMessage(std::string str, u32) { LOG_INFO("DSP LLE: {}", str); }
bool OnThread() { return false; }   // (it runs on the CPU's thread, in slices: DSPLLE_Update)
bool IsWiiHost() { return s_wii; }

// The DSP interrupts the CPU (Dolphin: GenerateDSPInterruptFromDSPEmu(INT_DSP), at once)
void InterruptRequest() { DSP_RaiseInterrupt(); }

void CodeLoaded(DSPCore& dsp, u32 addr, size_t size)
{
    // (a microcode loaded from main memory: name it by its hash, as Dolphin's log does)
    if (PhysRangeOk(addr & 0x1FFFFFFF, (uint32_t)size)) CodeLoaded(dsp, PhysPtr(addr & 0x1FFFFFFF), size);
}

void CodeLoaded(DSPCore& dsp, const u8* ptr, size_t size)
{
    auto& state = dsp.DSPState();
    const u32 iram_crc = Common::HashEctor(ptr, size);
    state.SetIRAMCRC(iram_crc);
    static int logged = 0;
    if (logged < 8 && ++logged) LOG_INFO("DSP LLE: microcode loaded, {} bytes, crc {:08x}", size, iram_crc);
    // (Dolphin also lists its symbols, for its debugger: none here)
    dsp.ClearIRAM();
    DSP::Aot::IramChanged();   // (what was there is gone; CodeLoadedAt finds the new code's version)
    state.GetAnalyzer().Analyze(state);   // where its idle loops are (idle skipping)
}

void CodeLoadedAt(DSPCore& dsp, u16 iram_word, u32 words)
{
    auto& state = dsp.DSPState();
    // the microcode as the game uploaded it (big-endian words), saved for the next build
    // (dsp_ucode_store.h), then its recompiled version, if the game's library has one
    std::vector<uint8_t> bytes;
    for (u32 i = 0; i < words && iram_word + i < DSP::DSP_IRAM_SIZE; i++)
    {
        bytes.push_back((uint8_t)(state.iram[iram_word + i] >> 8));
        bytes.push_back((uint8_t)state.iram[iram_word + i]);
    }
    DspUcode_Save(bytes.data(), (uint32_t)bytes.size(), iram_word);
    DSP::Aot::IramLoaded(state, iram_word, words);
    if (DSP::Aot::g_enabled && !DSP::Aot::IramCovered())
        LOG_WARN("DSP: microcode at {:04x} ({} words) has no recompiled version yet: it runs in the DSP interpreter. "
                 "It was saved: build the game's code again to recompile it.", iram_word, words);
}

u64 TimeBase() { return Timebase_Now(); }
}   // namespace DSP::Host

static int s_gamePrograms = 0;
static uint64_t s_runTicks = 0;   // host time spent running the DSP (DSPLLE_Update), for the report

// native_report.cpp: how the game's sound was made ("dsp <mode> ...")
std::string DSPLLE_ReportLine()
{
    if (!s_core) return "dsp high-level";   // (our versions of Nintendo's microcodes, hw/dsp.cpp)
    // (run-ms: what running the DSP cost the CPU thread in all, the number to compare when
    // changing how it runs: a game's own CPU time varies by about a second run to run)
    return std::format("dsp {} recompiled-steps {} interpreted-steps {} game-microcodes {} run-ms {}",
                       DSP::Aot::g_enabled ? "recompiled" : "interpreted", DSP::Aot::CompiledSteps(),
                       DSP::Aot::InterpretedSteps(), s_gamePrograms,
                       s_runTicks * 1000 / Platform_PerfFrequency());
}
int DSPLLE_GameProgramCount() { return s_gamePrograms; }

void DSPLLE_SetGamePrograms(const void* const* programs, int version)
{
    DSP::Aot::ClearPrograms();
    int n = 0;
    for (; programs && programs[n]; n++)
        if (version >= 2) DSP::Aot::RegisterFree2(*static_cast<const DSP::Aot::FreeProgram2*>(programs[n]), version >= 3);
        else DSP::Aot::RegisterFree(*static_cast<const DSP::Aot::FreeProgram*>(programs[n]));
    s_gamePrograms = n;
    if (n) LOG_INFO("DSP: the game's code library has {} recompiled microcode{}", n, n == 1 ? "" : "s");
}

// ------------------------------------------------------------------ the CPU's side
// (Dolphin's HW/DSPLLE/DSPLLE.cpp, without its DSP thread: it always runs here, in slices)
bool DSPLLE_Active() { return s_core != nullptr; }

bool DSPLLE_Init(bool wii)
{
    DSP::DSPInitOptions opts;
    // the ROMs: big-endian words in the files (Dolphin's LoadDSPRom swaps each)
    for (u32 i = 0; i < DSP::DSP_IROM_SIZE; i++) opts.irom_contents[i] = (u16)((kDspIrom[2 * i] << 8) | kDspIrom[2 * i + 1]);
    for (u32 i = 0; i < DSP::DSP_COEF_SIZE; i++) opts.coef_contents[i] = (u16)((kDspCoef[2 * i] << 8) | kDspCoef[2 * i + 1]);
    opts.core_type = DSP::DSPInitOptions::CoreType::Interpreter;   // (no DSP JIT in this port)
    auto core = std::make_unique<DSP::DSPCore>();
    s_wii = wii;
    if (!core->Initialize(opts))
    {
        LOG_ERROR("DSP LLE: the DSP core didn't start");
        return false;
    }
    core->Reset();
    DSP::InitInstructionTable();
    // the DSP's code recompiled ahead of time (aot/dsp_aot.h) whenever the game's library has
    // it; RECOMP_DSP_AOT=0 (test aid): Dolphin's interpreter only
    const char* aot = getenv("RECOMP_DSP_AOT");
    DSP::Aot::SetEnabled(aot ? aot[0] == '1' : true);
    s_core = std::move(core);
    LOG_INFO("DSP LLE: the DSP runs its own code (Dolphin's DSP interpreter, Dolphin's free DSP ROM){}",
             wii ? ", Wii" : "");
    return true;
}

// The mailboxes: the CPU reads both (its own, to see whether the DSP took the last mail, and the
// DSP's) and writes only its own; reading the low half of the DSP's mail clears its "new" bit.
uint16_t DSPLLE_ReadMailHigh(bool cpuMailbox) { return s_core->ReadMailboxHigh(cpuMailbox ? DSP::Mailbox::CPU : DSP::Mailbox::DSP); }
uint16_t DSPLLE_ReadMailLow(bool cpuMailbox) { return s_core->ReadMailboxLow(cpuMailbox ? DSP::Mailbox::CPU : DSP::Mailbox::DSP); }

void DSPLLE_WriteMailHigh(uint16_t v)
{
    if (s_core->PeekMailbox(DSP::Mailbox::CPU) & 0x80000000)
    {
        static bool logged = false;   // (Dolphin warns every time: "Mailbox isn't empty ... strange")
        if (!logged && (logged = true)) LOG_WARN("DSP LLE: the CPU wrote a mail before the DSP read the last one");
    }
    s_core->WriteMailboxHigh(DSP::Mailbox::CPU, v);
}

void DSPLLE_WriteMailLow(uint16_t v)
{
    s_core->WriteMailboxLow(DSP::Mailbox::CPU, v);
}

uint16_t DSPLLE_ReadControl() { return s_core->GetInterpreter().ReadControlRegister(); }

uint16_t DSPLLE_WriteControl(uint16_t v)
{
    s_core->GetInterpreter().WriteControlRegister(v);
    // the CPU interrupts the DSP (a new mail for it): taken now, as Dolphin without its thread
    if (v & DSP::CR_EXTERNAL_INT)
    {
        s_core->CheckExternalInterrupt();
        s_core->CheckExceptions();
    }
    return DSPLLE_ReadControl();
}

std::string DSPLLE_DebugLine()
{
    if (!s_core) return "not started";
    const DSP::SDSP& s = s_core->DSPState();
    return std::format("pc={:04x} cr={:04x} exc={:02x} cpu-mail={:08x} dsp-mail={:08x} sr={:04x} idle-loop={}",
                       s.pc, s.control_reg, s.exceptions, s.PeekMailbox(DSP::Mailbox::CPU),
                       s.PeekMailbox(DSP::Mailbox::DSP), s.r.sr, s.GetAnalyzer().IsIdleSkip(s.pc));
}

bool DSPLLE_Waiting()
{
    const DSP::SDSP& s = s_core->DSPState();
    if (s.exceptions || (s.control_reg & DSP::CR_EXTERNAL_INT)) return false;
    if (s.control_reg & DSP::CR_HALT) return true;
    if (!s.GetAnalyzer().IsIdleSkip(s.pc)) return false;
    // At an idle loop's start, which is where idle skipping stops it, before its test: whether
    // the test would keep it there, by the mailbox it reads (the loop's first instruction,
    // Dolphin's idle_skip_sigs: LRS $acX.m/$acX.h, @DMBH/@CMBH, or LR $ac0.m, @CMBH). Waiting
    // for the CPU's mail (@CMBH): while the CPU's mailbox is empty. Waiting for the CPU to
    // take its own mail (@DMBH): while the DSP's mailbox is still full. A loop on a DRAM word
    // (below): while the word keeps it looping. Any other: not parked.
    const u16 pc = s.pc;
    u16 w = s.ReadIMEM(pc);
    // a DRAM word's loop (JAudio's, and Dolphin's "Zelda experimental" signature): CLR $ACC0;
    // LR $AC0.M, @a; TST $ACC0; JNZ/JZ <its start>, or LR $AX0.H, @a; TSTAXH $AX0.H; JZ <start>.
    // Only an interrupt (from the CPU: pending ones keep it running, above) changes the word.
    u16 at = pc;
    if (w == 0x8100) w = s.ReadIMEM(++at);   // (CLR $ACC0)
    if ((w == 0x00de || w == 0x00da) && s.ReadIMEM((u16)(at + 1)) < 0x1000)
    {
        const u16 a = s.ReadIMEM((u16)(at + 1));
        const u16 test = s.ReadIMEM((u16)(at + 2)), jump = s.ReadIMEM((u16)(at + 3));
        const bool loopsBack = s.ReadIMEM((u16)(at + 4)) == pc;
        const bool zero = s.dram[a & DSP::DSP_DRAM_MASK] == 0;
        if (!loopsBack || test != (w == 0x00de ? 0xb100 : 0x8600)) return false;
        if (w == 0x00de && pc != at && jump == 0x0294) return !zero;   // (JNZ: loops while set)
        if (jump == 0x0295) return zero;                               // (JZ: while clear)
        return false;
    }
    w = s.ReadIMEM(pc);   // (a mailbox's loop: no CLR before it)
    u16 addr = 0;
    if ((w & 0xFE00) == 0x2600) addr = (u16)(0xFF00 | (w & 0xFF));        // LRS $30/$31, @addr
    else if ((w & 0xFFE0) == 0x00C0) addr = s.ReadIMEM((u16)(pc + 1));    // LR $reg, @addr
    const bool cpuMail = (s.PeekMailbox(DSP::Mailbox::CPU) & 0x80000000u) != 0;
    const bool dspMail = (s.PeekMailbox(DSP::Mailbox::DSP) & 0x80000000u) != 0;
    if (addr == 0xFFFE) return !cpuMail;
    if (addr == 0xFFFC) return dspMail;
    return false;
}

int DSPLLE_RunAhead(int cpuCycles, int piece, bool (*enough)())
{
    if (s_core->DSPState().control_reg & DSP::CR_EXTERNAL_INT)
    {
        // (the CPU's interrupt is looked at when a piece starts, until the DSP takes it)
        int used = 0;
        while (used + piece <= cpuCycles && !enough())
        {
            DSPLLE_Update(piece);
            used += piece;
        }
        return used;
    }
    const uint64_t t0 = Platform_PerfCounter();
    const int pieces = s_core->GetInterpreter().RunPieces(cpuCycles / piece, piece / 6, enough);
    s_runTicks += Platform_PerfCounter() - t0;
    return pieces * piece;
}

void DSPLLE_Update(int cpuCycles)
{
    const int dspCycles = cpuCycles / 6;   // (~1/6th of the CPU's cycles, as Dolphin)
    // The CPU's interrupt to the DSP (the control register's bit 1, a new mail) stays asserted
    // until the DSP takes it, which it does only with its external interrupts on (SR bit 11,
    // SDSP::CheckExternalInterrupt clears the bit only then). Dolphin looks at it only when the
    // CPU writes the bit (DSPLLE::DSP_WriteControlRegister); a DSP inside its interrupt handler
    // just then never got it. Ours runs in slices behind the CPU, so that was common: Super
    // Mario Sunshine's microcode sat in its wait loop (pc 0240) with the CPU's mail unread and
    // the game waited for it forever. So a pending one is taken when a slice starts.
    if (s_core->DSPState().control_reg & DSP::CR_EXTERNAL_INT)
    {
        s_core->CheckExternalInterrupt();
        s_core->CheckExceptions();
    }
    if (dspCycles > 0)
    {
        const uint64_t t0 = Platform_PerfCounter();
        s_core->RunCycles(dspCycles);
        s_runTicks += Platform_PerfCounter() - t0;
    }
}
