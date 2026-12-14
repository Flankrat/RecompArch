// SPDX-License-Identifier: GPL-2.0-only
// Memory-mapped I/O dispatch for 0xC8000000-0xCDFFFFFF.
#include <atomic>
#include "hw.h"
#include "../cpu/ppc_context.h"
#include "../kernel/crash.h"
#include "../kernel/threads.h"
#include "../log.h"
#include "../native_report.h"

#include <format>
#include <thread>
#include <utility>
#include <map>
#include <string>
#include <unordered_map>

enum class Block { CP, PE, VI, PI, MI, DSP, DI, SI, EXI, AI, GXFIFO, HLW, HLW_DI, EFB, UNKNOWN };

static Block Classify(uint32_t ea, uint32_t& off)
{
    if (ea < 0xCC000000)
    {
        off = ea;
        return Block::EFB;
    }
    if ((ea >> 24) == 0xCD)
    {
        uint32_t o = ea & 0xFFFFFF;
        if (o >= 0x6000 && o < 0x7000)
        {
            // Wii mirrors of DI/SI/EXI/AI
            off = o & 0x3FF;
            switch ((o >> 10) & 3)
            {
            case 0: return Block::HLW_DI;
            case 1: return Block::SI;
            case 2: return Block::EXI;
            default: return Block::AI;
            }
        }
        if (o >= 0x8000 && o < 0x9000)
        {
            off = o - 0x8000;
            return Block::GXFIFO;
        }
        off = o & 0x3FF;
        return Block::HLW;
    }
    uint32_t o = ea & 0xFFFFFF;
    switch (o >> 12)
    {
    case 0x0: off = o & 0xFFF; return Block::CP;
    case 0x1: off = o & 0xFFF; return Block::PE;
    case 0x2: off = o & 0xFFF; return Block::VI;
    case 0x3: off = o & 0xFFF; return Block::PI;
    case 0x4: off = o & 0xFFF; return Block::MI;
    case 0x5: off = o & 0xFFF; return Block::DSP;
    case 0x6:
        off = o & 0x3FF;
        switch ((o >> 10) & 3)
        {
        case 0: return Block::DI;
        case 1: return Block::SI;
        case 2: return Block::EXI;
        default: return Block::AI;
        }
    case 0x8: off = o & 0xFFF; return Block::GXFIFO;
    default: off = o; return Block::UNKNOWN;
    }
}

// (the game's interrupt handlers running: the DSP control register's accesses then are the
// interrupt's decoding and acknowledgement, which native_report.txt counts apart)
static bool InIrq() { return g_curThread && g_curThread->irqDepth > 0; }

// RECOMP_TRACE_DSPREG=<hex offset> (test aid): logs each distinct pair of recompiled callers
// that reads or writes that DSP block register (e.g. 0a, the control register), with how many
// times so far, the first time and then at powers of two: which game code still uses it
static void TraceDspReg(uint32_t off, bool write)
{
    static const int want = [] { const char* e = getenv("RECOMP_TRACE_DSPREG"); return e ? (int)strtol(e, nullptr, 16) : -1; }();
    if (want < 0 || (int)off != want) return;
    static std::map<uint64_t, uint32_t> seen;
    uint32_t fns[2] = {};
    const int k = Crash_GuestCallers(fns, 2);
    const uint64_t key = (uint64_t)fns[0] << 32 | (k > 1 ? fns[1] : 0) | (write ? 1 : 0);
    const uint32_t n = ++seen[key];
    if ((n & (n - 1)) == 0)
        LOG_INFO("DSP reg {:02x} {} by fn_{:08X} <- fn_{:08X} ({} times; lr {:08x})", off, write ? "written" : "read",
                 fns[0], k > 1 ? fns[1] : 0, n, g_curThread ? g_curThread->ctx.lr : 0);
}

// RECOMP_TRACE_REG=<hex address> (test aid, e.g. cc00300c or 300c): the same for any hardware
// register, by its address (its low 16 bits are enough): which game code reads or writes it
// most, a polling loop shows up as one caller pair counting up
static void TraceReg(uint32_t ea, bool write)
{
    // (RECOMP_TRACE_REGPAGE=<hex address >> 12>, e.g. cc003: every register of that 4 KB page,
    // the PI's, each logged with its own address)
    static const uint32_t want = [] { const char* e = getenv("RECOMP_TRACE_REG"); return e ? (uint32_t)strtoul(e, nullptr, 16) : 0u; }();
    static const uint32_t page = [] { const char* e = getenv("RECOMP_TRACE_REGPAGE"); return e ? (uint32_t)strtoul(e, nullptr, 16) : 0u; }();
    if (page ? (ea >> 12) != page : (!want || (want > 0xFFFF ? ea != want : (ea & 0xFFFF) != want))) return;
    static std::map<std::pair<uint64_t, uint32_t>, uint32_t> seen;
    uint32_t fns[2] = {};
    const int k = Crash_GuestCallers(fns, 2);
    const auto key = std::make_pair((uint64_t)fns[0] << 32 | (k > 1 ? fns[1] : 0) | (write ? 1 : 0), ea);
    const uint32_t n = ++seen[key];
    if ((n & (n - 1)) == 0)
        LOG_INFO("reg {:08x} {} by fn_{:08X} <- fn_{:08X} ({} times; lr {:08x})", ea, write ? "written" : "read", fns[0],
                 k > 1 ? fns[1] : 0, n, g_curThread ? g_curThread->ctx.lr : 0);
}

static uint32_t Read16Block(Block b, uint32_t off, bool low = false)
{
    switch (b)
    {
    case Block::CP: return CP_Read16(off);
    case Block::PE: return PE_Read16(off);
    case Block::VI: return VI_Read16(off);
    case Block::MI: return MI_Read16(off);
    case Block::DSP: NativeReport_DspReg(off, false, InIrq(), low); TraceDspReg(off, false); return DSP_Read16(off);
    default: return 0;
    }
}

static void Write16Block(Block b, uint32_t off, uint16_t v, bool low = false)
{
    switch (b)
    {
    case Block::CP: CP_Write16(off, v); break;
    case Block::PE: PE_Write16(off, v); break;
    case Block::VI: VI_Write16(off, v); break;
    case Block::MI: MI_Write16(off, v); break;
    case Block::DSP: NativeReport_DspReg(off, true, InIrq(), low); TraceDspReg(off, true); DSP_Write16(off, v); break;
    default: break;
    }
}

static constexpr bool Is16(Block b)
{
    return b == Block::CP || b == Block::PE || b == Block::VI || b == Block::MI || b == Block::DSP;
}

// A read no device answers: usually the game following a bad pointer (0xCCCCCCCC and the
// like land here). Logged with the guest functions on the stack the first few times per
// address, then counted only, so a bad pointer read every frame doesn't flood the log.
static void UnmappedRead(uint32_t ea, int bits)
{
    static std::unordered_map<uint32_t, uint32_t> s_seen;   // CPU thread
    uint32_t n = ++s_seen[ea];
    if (n > 3)
    {
        if ((n & (n - 1)) == 0)   // 4, 8, 16, ...: still going
            LOG_WARN("MMIO read{} from unmapped {:08x}: {} times", bits, ea, n);
        return;
    }
    uint32_t fns[8];
    int k = Crash_GuestCallers(fns, 8);
    std::string where;
    for (int i = 0; i < k; i++) where += std::format("{}~fn_{:08X}", i ? " <- " : "", fns[i]);
    // the interpreter's last instruction (cpu/interpreter.cpp): where it was, if it was running
    extern volatile uint32_t g_interpPC;
    LOG_WARN("MMIO read{} from unmapped {:08x} (lr={:08x}; {}; interpreter last at {:08x})", bits, ea,
             g_curThread ? g_curThread->ctx.lr : 0, where.empty() ? "no recompiled caller" : where, (uint32_t)g_interpPC);
    // RECOMP_MMIO_CONTEXT=1: the guest registers too, the first time (which one held the pointer)
    static const bool ctxDump = getenv("RECOMP_MMIO_CONTEXT") != nullptr;
    if (ctxDump && n == 1 && g_curThread) Crash_DumpContext(g_curThread->ctx);
}

static uint32_t Read32Block(Block b, uint32_t off, uint32_t ea, bool low = false)
{
    switch (b)
    {
    case Block::PI: return PI_Read32(off);
    case Block::SI: return SI_Read32(off);
    case Block::EXI: return EXI_Read32(off);
    case Block::AI: NativeReport_AiReg(off, false); return AI_Read32(off);
    case Block::DI: return DI_Read32(off);
    case Block::HLW: return HLW_Read32(off);
    case Block::HLW_DI: return DI_Read32(off);
    case Block::EFB: return EFB_Read32(ea);   // served from a snapshot, no GPU sync
    case Block::DSP: NativeReport_DspReg(off, false, InIrq(), low); return DSP_Read32(off);
    default:
        UnmappedRead(ea, 32);
        return 0;
    }
}

static void Write32Block(Block b, uint32_t off, uint32_t v, uint32_t ea, bool low = false)
{
    switch (b)
    {
    case Block::PI: PI_Write32(off, v); break;
    case Block::SI: SI_Write32(off, v); break;
    case Block::EXI: EXI_Write32(off, v); break;
    case Block::AI: NativeReport_AiReg(off, true); AI_Write32(off, v); break;
    case Block::DI: DI_Write32(off, v); break;
    case Block::HLW: HLW_Write32(off, v); break;
    case Block::HLW_DI: DI_Write32(off, v); break;
    case Block::EFB: EFB_Write32(ea, v); break;
    case Block::DSP: NativeReport_DspReg(off, true, InIrq(), low); DSP_Write32(off, v); break;
    case Block::GXFIFO: GPFifo_Write32(v); break;
    default:
        LOG_WARN("MMIO write32 to unmapped {:08x} = {:08x}", ea, v);
        break;
    }
}

// The GPU's command port written by recompiled code (cpu/ppc_context.h st8..st64 at 0xCC008000):
// the stores append to the staging buffer inline, and this takes a whole burst (or whatever is
// staged, GX_PipeTake) into the gather pipe's stream, without the register dispatch above.
// (the native report counts the takes in gx_fifo.cpp GPFifo_WriteBytes, native_report.h)
static std::atomic<std::thread::id> s_pipeThread{};   // the thread that stages (the game's)
static inline void PipeTakeNow()
{
    const uint32_t n = g_ppcPipeN;
    if (!n) return;
    g_ppcPipeN = 0;   // (first: what it hands on can't come back here)
    GPFifo_WriteBytes(g_ppcPipeBuf, n);
}
extern "C" void gx_pipe_flush()
{
    s_pipeThread.store(std::this_thread::get_id(), std::memory_order_relaxed);
    PipeTakeNow();
}
void GX_PipeTake()
{
    if (s_pipeThread.load(std::memory_order_relaxed) == std::this_thread::get_id()) PipeTakeNow();
    // (and the game thread's staged EFB pokes, at the same points: a GPU sync, the GX natives'
    // register accesses, the game idling. From another thread it does nothing either)
    EFB_FlushPokes();
}
// (every hardware register access below takes the staged bytes first, so the pipe and the
// registers are seen in the order the game wrote them; it is always the game's thread)
static inline void PipeTakeForMmio()
{
    if (g_ppcPipeN) gx_pipe_flush();
}

extern "C" uint32_t mmio_read32(uint32_t ea)
{
    PipeTakeForMmio();
    TraceReg(ea, false);
    uint32_t off;
    Block b = Classify(ea, off);
    NativeReport_Mmio((int)b, false);   // (native_report.h: what the game still uses of the hardware)
    if (Is16(b))
        return (Read16Block(b, off) << 16) | Read16Block(b, off + 2);
    return Read32Block(b, off, ea);
}

extern "C" uint32_t mmio_read16(uint32_t ea)
{
    PipeTakeForMmio();
    TraceReg(ea, false);
    uint32_t off;
    Block b = Classify(ea, off);
    NativeReport_Mmio((int)b, false);
    if (Is16(b))
        return Read16Block(b, off);
    uint32_t v = Read32Block(b, off & ~3u, ea & ~3u);
    return (off & 2) ? (v & 0xFFFF) : (v >> 16);
}

extern "C" uint32_t mmio_read8(uint32_t ea)
{
    TraceReg(ea, false);
    uint32_t v = mmio_read16(ea & ~1u);
    return (ea & 1) ? (v & 0xFF) : (v >> 8);
}


extern "C" void mmio_write32(uint32_t ea, uint32_t v)
{
    PipeTakeForMmio();
    TraceReg(ea, true);
    uint32_t off;
    Block b = Classify(ea, off);
    NativeReport_Mmio((int)b, true);
    // (another register written: the game's EFB pokes so far go to the GX thread first, as before
    // its commands (gx_fifo.cpp Gather): a FIFO pointer written can let it run on. Not for a poke)
    if (b != Block::EFB) EFB_FlushPokes();
    if (Is16(b))
    {
        Write16Block(b, off, (uint16_t)(v >> 16));
        Write16Block(b, off + 2, (uint16_t)v);
        return;
    }
    Write32Block(b, off, v, ea);
}

extern "C" void mmio_write16(uint32_t ea, uint32_t v)
{
    PipeTakeForMmio();
    TraceReg(ea, true);
    uint32_t off;
    Block b = Classify(ea, off);
    NativeReport_Mmio((int)b, true);
    if (b != Block::EFB) EFB_FlushPokes();   // (as mmio_write32)
    if (b == Block::GXFIFO)
    {
        GPFifo_Write16((uint16_t)v);
        return;
    }
    if (Is16(b))
    {
        Write16Block(b, off, (uint16_t)v);
        return;
    }
    // 16-bit write into a 32-bit register: read-modify-write
    uint32_t cur = Read32Block(b, off & ~3u, ea & ~3u);
    if (off & 2) cur = (cur & 0xFFFF0000) | (v & 0xFFFF);
    else cur = (cur & 0xFFFF) | (v << 16);
    Write32Block(b, off & ~3u, cur, ea & ~3u);
}

extern "C" void mmio_write8(uint32_t ea, uint32_t v)
{
    PipeTakeForMmio();
    TraceReg(ea, true);
    uint32_t off;
    Block b = Classify(ea, off);
    NativeReport_Mmio((int)b, true);
    if (b == Block::GXFIFO)
    {
        GPFifo_Write8((uint8_t)v);
        return;
    }
    LOG_WARN("MMIO write8 {:08x} = {:02x}", ea, v);
    uint32_t cur = mmio_read16(ea & ~1u);
    if (ea & 1) cur = (cur & 0xFF00) | (v & 0xFF);
    else cur = (cur & 0xFF) | ((v & 0xFF) << 8);
    mmio_write16(ea & ~1u, cur);
}

// ------------------------------------------------------------------ lowered accesses
// The game's own code reaching a hardware register through an address it built just before
// (tools/recomp.py hw_target: "lis r3,0xCC00; lwz r0,0x3004(r3)", Rogue Leader's ARAM pager,
// Pokemon XD's FIFO write pointer reads) calls its block's accessor here directly
// (ppc_context.h PPCHwAccess, through the host API from a game's library). Each does exactly
// what mmio_read32... above do for that block (the staged pipe taken first, the register trace,
// the per-register counts, the device; the same size splitting), only without classifying the
// address, and is counted as "lowered <block>" in native_report.txt, not "hw <block>": the
// game's code reaching the device natively, which the generic path's lines no longer include.
static constexpr uint32_t BlockOff(Block b, uint32_t ea)
{
    // (Classify's offsets: the DI/SI/EXI/AI share a 4 KB page in 1 KB blocks)
    return (b == Block::DI || b == Block::SI || b == Block::EXI || b == Block::AI) ? (ea & 0x3FF) : (ea & 0xFFF);
}

template <Block B> static uint32_t LoweredRead32(uint32_t ea)
{
    PipeTakeForMmio();
    TraceReg(ea, false);
    NativeReport_Lowered((int)B, false);
    const uint32_t off = BlockOff(B, ea);
    if constexpr (Is16(B))
        return (Read16Block(B, off, true) << 16) | Read16Block(B, off + 2, true);
    else
        return Read32Block(B, off, ea, true);
}

template <Block B> static uint32_t LoweredRead16(uint32_t ea)
{
    PipeTakeForMmio();
    TraceReg(ea, false);
    NativeReport_Lowered((int)B, false);
    const uint32_t off = BlockOff(B, ea);
    if constexpr (Is16(B))
        return Read16Block(B, off, true);
    else
    {
        // (half of a 32-bit register, as mmio_read16)
        const uint32_t v = Read32Block(B, off & ~3u, ea & ~3u, true);
        return (off & 2) ? (v & 0xFFFF) : (v >> 16);
    }
}

template <Block B> static void LoweredWrite32(uint32_t ea, uint32_t v)
{
    PipeTakeForMmio();
    TraceReg(ea, true);
    NativeReport_Lowered((int)B, true);
    EFB_FlushPokes();   // (another register written: the staged EFB pokes first, as mmio_write32)
    const uint32_t off = BlockOff(B, ea);
    if constexpr (Is16(B))
    {
        Write16Block(B, off, (uint16_t)(v >> 16), true);
        Write16Block(B, off + 2, (uint16_t)v, true);
    }
    else
        Write32Block(B, off, v, ea, true);
}

template <Block B> static void LoweredWrite16(uint32_t ea, uint32_t v)
{
    PipeTakeForMmio();
    TraceReg(ea, true);
    NativeReport_Lowered((int)B, true);
    EFB_FlushPokes();   // (as mmio_write16)
    const uint32_t off = BlockOff(B, ea);
    if constexpr (Is16(B))
        Write16Block(B, off, (uint16_t)v, true);
    else
    {
        // a 16-bit write into a 32-bit register: read-modify-write, as mmio_write16
        uint32_t cur = Read32Block(B, off & ~3u, ea & ~3u, true);
        if (off & 2) cur = (cur & 0xFFFF0000) | (v & 0xFFFF);
        else cur = (cur & 0xFFFF) | (v << 16);
        Write32Block(B, off & ~3u, cur, ea & ~3u, true);
    }
}

// The table the recompiled code calls through (PPC_HW), by block (PPC_HW_* = Block order)
static_assert(PPC_HW_CP == (uint32_t)Block::CP && PPC_HW_AI == (uint32_t)Block::AI && PPC_HW_BLOCKS == (uint32_t)Block::GXFIFO,
              "PPC_HW_* must follow hw/mmio.cpp's Block order");
template <size_t... I> static constexpr PPCHwAccess MakeHwAccess(std::index_sequence<I...>)
{
    return { { &LoweredRead16<(Block)I>... }, { &LoweredRead32<(Block)I>... }, { &LoweredWrite16<(Block)I>... },
             { &LoweredWrite32<(Block)I>... } };
}
PPCHwAccess g_ppcHw = MakeHwAccess(std::make_index_sequence<PPC_HW_BLOCKS>{});

// RECOMP_NO_MMIO_LOWER=1 (test aid, HW_Init): every entry is the generic path instead
// (mmio_read32...), so code built with lowering behaves and counts exactly as code built without
static void HwAccessGeneric()
{
    if (!getenv("RECOMP_NO_MMIO_LOWER")) return;
    for (uint32_t i = 0; i < PPC_HW_BLOCKS; i++)
    {
        g_ppcHw.read16[i] = mmio_read16;
        g_ppcHw.read32[i] = mmio_read32;
        g_ppcHw.write16[i] = mmio_write16;
        g_ppcHw.write32[i] = mmio_write32;
    }
    LOG_INFO("RECOMP_NO_MMIO_LOWER: the game's lowered hardware register accesses take the generic path");
}

// ------------------------------------------------------------------ PI
static std::atomic<uint32_t> s_piCause{ INT_CAUSE_RST_BUTTON };   // also set by the GX thread
static uint32_t s_piMask = 0;
static uint32_t s_piFifoBase, s_piFifoEnd, s_piFifoWptr;
static uint32_t s_piResetCode = 0;

bool HW_PIInterruptPending()
{
    return (s_piCause & s_piMask & 0xFFFF) != 0;
}

void PI_SetInterrupt(uint32_t cause, bool set)
{
    if (set) s_piCause.fetch_or(cause);
    else s_piCause.fetch_and(~cause);
    Irq_Update();
}

uint32_t PI_GetFifoWptr() { return s_piFifoWptr; }
void PI_SetFifoWptr(uint32_t v) { s_piFifoWptr = v; }
uint32_t PI_GetFifoBase() { return s_piFifoBase; }
uint32_t PI_GetFifoEnd() { return s_piFifoEnd; }

uint32_t PI_Read32(uint32_t off)
{
    GX_PipeTake();   // (the write pointer: the GX natives read it directly)
    switch (off)
    {
    case 0x00: return s_piCause;
    case 0x04: return s_piMask;
    case 0x0C: return s_piFifoBase;
    case 0x10: return s_piFifoEnd;
    case 0x14: return s_piFifoWptr;
    case 0x24: return s_piResetCode;
    case 0x2C: return 0x246500B1;   // Flipper/Hollywood revision
    default:
        LOG_WARN("PI read {:02x}", off);
        return 0;
    }
}

void PI_Write32(uint32_t off, uint32_t v)
{
    GX_PipeTake();
    switch (off)
    {
    case 0x00: s_piCause.fetch_and(~(v & 0xFFFF & ~INT_CAUSE_WII_IPC)); Irq_Update(); break;
    case 0x04: s_piMask = v; Irq_Update(); break;
    case 0x0C: s_piFifoBase = v & 0x1FFFFFE0; break;
    case 0x10: s_piFifoEnd = v & 0x1FFFFFE0; break;
    case 0x14: s_piFifoWptr = v & 0x1FFFFFE0; break;
    case 0x18:   // FIFO reset (gx/gx_fifo.cpp)
    {
        void GX_ResetFifo();
        if (v & 1) GX_ResetFifo();
        break;
    }
    case 0x24: s_piResetCode = v; LOG_INFO("PI reset code {:08x}", v); break;
    default:
        LOG_WARN("PI write {:02x} = {:08x}", off, v);
        break;
    }
}

// ------------------------------------------------------------------ MI (memory protection; stub)
static uint16_t s_mi[0x80];
uint16_t MI_Read16(uint32_t off) { return off < 0x100 ? s_mi[off / 2] : 0; }
void MI_Write16(uint32_t off, uint16_t v) { if (off < 0x100) s_mi[off / 2] = v; }

void HW_Init()
{
    HwAccessGeneric();
    VI_Init();
    EXI_Init();
    DSP_Init();
    SI_Init();
    DI_Init();
    IPC_Init();
    GX_Init();
}
