// SPDX-License-Identifier: GPL-3.0-or-later
// Hardware register dispatch for 0xC8000000-0xCDFFFFFF: every access goes to its block's handler.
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

// The register blocks. The first ten follow PPC_HW_* (cpu/ppc_context.h), and GXFIFO's index is
// PPC_HW_BLOCKS: the lowered accessors' table is indexed by this order.
enum class Block : uint32_t
{
    CP,        // command processor (0xCC000000)
    PE,        // pixel engine (0xCC001000)
    VI,        // video interface (0xCC002000)
    PI,        // processor interface (0xCC003000)
    MI,        // memory interface (0xCC004000)
    DSP,       // DSP interface (0xCC005000)
    DI,        // disc interface (0xCC006000)
    SI,        // serial interface (0xCC006400)
    EXI,       // expansion interface (0xCC006800)
    AI,        // audio streaming interface (0xCC006C00)
    GXFIFO,    // the GPU command port (0xCC008000)
    HLW,       // Hollywood (0xCD000000, Wii)
    HLW_DI,    // the Wii's mirror of the disc interface (0xCD006000)
    EFB,       // the EFB peek/poke window (0xC8000000)
    UNKNOWN,
};

// A register's offset in its block of the GameCube register space 0xCC00xxxx (Classify; the
// lowered accesses, which know their block at compile time): DI/SI/EXI/AI share a 4 KB page in
// 1 KB blocks
static constexpr uint32_t BlockOff(Block b, uint32_t ea)
{
    return (b == Block::DI || b == Block::SI || b == Block::EXI || b == Block::AI) ? (ea & 0x3FF) : (ea & 0xFFF);
}

// The block an address belongs to, and the offset its handler takes
static inline Block Classify(uint32_t ea, uint32_t& off)
{
    if (ea < 0xCC000000)
    {
        off = ea;
        return Block::EFB;
    }
    if ((ea >> 24) == 0xCD)
    {
        // Wii: the 0xCC006xxx page is mirrored at 0xCD006xxx, the command port at 0xCD008xxx,
        // and everything else is Hollywood's
        const uint32_t o = ea & 0xFFFFFF;
        if (o >= 0x6000 && o < 0x7000)
        {
            static constexpr Block kMirror[4] = { Block::HLW_DI, Block::SI, Block::EXI, Block::AI };
            off = o & 0x3FF;
            return kMirror[(o >> 10) & 3];
        }
        if (o >= 0x8000 && o < 0x9000)
        {
            off = o - 0x8000;
            return Block::GXFIFO;
        }
        off = o & 0x3FF;
        return Block::HLW;
    }
    Block b;
    switch ((ea & 0xFFFFFF) >> 12)
    {
    case 0: b = Block::CP; break;
    case 1: b = Block::PE; break;
    case 2: b = Block::VI; break;
    case 3: b = Block::PI; break;
    case 4: b = Block::MI; break;
    case 5: b = Block::DSP; break;
    case 6:
    {
        static constexpr Block kPage6[4] = { Block::DI, Block::SI, Block::EXI, Block::AI };
        b = kPage6[(ea >> 10) & 3];
        break;
    }
    case 8: b = Block::GXFIFO; break;
    default:
        off = ea & 0xFFFFFF;
        return Block::UNKNOWN;
    }
    off = BlockOff(b, ea);
    return b;
}

// (the game's interrupt handlers running: the DSP control register's accesses then are the
// interrupt's decoding and acknowledgement, which native_report.txt counts apart). Only an
// interrupt (external or decrementer) at the innermost exception level: a page fault's handler
// is no interrupt delivery. Rogue Leader's and Rebel Strike's DSI handlers page their ARAM
// virtual memory in and out with a synchronous ARAM copy, the DSP interrupt off in the PI mask
// meanwhile, and read the control register's ARAM bit and acknowledge it themselves (Rogue
// Leader's 8000801C and 8000821C, from its DSI handler 80008554): that is ARAM work, counted
// with the game's other DSP block accesses, not as the interrupts' ("irq DSP")
static bool InIrq()
{
    const GuestThread* t = g_curThread;
    if (!t || t->irqDepth <= 0) return false;
    const uint8_t exc = t->irqExc[t->irqDepth - 1];
    return exc == EXC_EXTERNAL || exc == EXC_DECREMENTER;
}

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

// A register of a 16-bit block read (the DSP's counted and traced first)
static inline uint32_t Read16Block(Block b, uint32_t off, bool low = false)
{
    switch (b)
    {
    case Block::CP: return CP_Read16(off);
    case Block::PE: return PE_Read16(off);
    case Block::VI: return VI_Read16(off);
    case Block::MI: return MI_Read16(off);
    case Block::DSP:
        NativeReport_DspReg(off, false, InIrq(), low);
        TraceDspReg(off, false);
        return DSP_Read16(off);
    default: return 0;
    }
}

// ... and written
static inline void Write16Block(Block b, uint32_t off, uint16_t v, bool low = false)
{
    switch (b)
    {
    case Block::CP: CP_Write16(off, v); break;
    case Block::PE: PE_Write16(off, v); break;
    case Block::VI: VI_Write16(off, v); break;
    case Block::MI: MI_Write16(off, v); break;
    case Block::DSP:
        NativeReport_DspReg(off, true, InIrq(), low);
        TraceDspReg(off, true);
        DSP_Write16(off, v);
        break;
    default: break;
    }
}

// the blocks made of 16-bit registers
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

// A register of a 32-bit block read. (The DSP case is not reached through the access functions,
// the DSP being a 16-bit block; it stays for DSP_Read32's sake, as the old dispatcher had it,
// reported but not traced.)
static inline uint32_t Read32Block(Block b, uint32_t off, uint32_t ea, bool low = false)
{
    switch (b)
    {
    case Block::PI: return PI_Read32(off);
    case Block::SI: return SI_Read32(off);
    case Block::EXI: return EXI_Read32(off);
    case Block::DI: return DI_Read32(off);
    case Block::HLW: return HLW_Read32(off);
    case Block::AI:
        NativeReport_AiReg(off, false);
        return AI_Read32(off);
    case Block::HLW_DI: return DI_Read32(off);
    case Block::EFB: return EFB_Read32(ea);   // (from the GX thread's snapshot: no GPU sync)
    case Block::DSP:
        NativeReport_DspReg(off, false, InIrq(), low);
        return DSP_Read32(off);
    default:
        UnmappedRead(ea, 32);
        return 0;
    }
}

// ... and written
static inline void Write32Block(Block b, uint32_t off, uint32_t v, uint32_t ea, bool low = false)
{
    switch (b)
    {
    case Block::PI: PI_Write32(off, v); break;
    case Block::SI: SI_Write32(off, v); break;
    case Block::EXI: EXI_Write32(off, v); break;
    case Block::DI: DI_Write32(off, v); break;
    case Block::HLW: HLW_Write32(off, v); break;
    case Block::AI:
        NativeReport_AiReg(off, true);
        AI_Write32(off, v);
        break;
    case Block::HLW_DI: DI_Write32(off, v); break;
    case Block::EFB: EFB_Write32(ea, v); break;
    case Block::DSP:
        NativeReport_DspReg(off, true, InIrq(), low);
        DSP_Write32(off, v);
        break;
    case Block::GXFIFO: GPFifo_Write32(v); break;
    default: LOG_WARN("MMIO: write of {:08x} to unmapped {:08x}", v, ea); break;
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

// One access to a register whose block is known: every step the hardware register path takes,
// in one place for both ways in. The generic path (mmio_read32...) classifies the address first
// (Classify); the lowered one (Lowered*, tools/recomp.py hw_target: the game's own code reaching
// a register through an address it built) has its block fixed at compile time, and these inline
// into a direct call of the device. low: which line native_report.txt counts it on ("hw <block>"
// or "lowered <block>", and the DSP/AI register counts' irq split, NativeReport_DspReg).
static inline void CountAccess(Block b, bool write, bool low)
{
    if (low) NativeReport_Lowered((int)b, write);
    else NativeReport_Mmio((int)b, write);   // (native_report.h: what the game still uses of the hardware)
}

static inline uint32_t AccessRead32(Block b, uint32_t off, uint32_t ea, bool low)
{
    PipeTakeForMmio();
    TraceReg(ea, false);
    CountAccess(b, false, low);
    if (Is16(b))   // (two 16-bit registers, the high half at the lower address)
    {
        // the high half is read first: reading a mailbox's low half takes the mail
        const uint32_t high = Read16Block(b, off, low);
        return (high << 16) | Read16Block(b, off + 2, low);
    }
    return Read32Block(b, off, ea, low);
}

static inline uint32_t AccessRead16(Block b, uint32_t off, uint32_t ea, bool low)
{
    PipeTakeForMmio();
    TraceReg(ea, false);
    CountAccess(b, false, low);
    if (Is16(b))
        return Read16Block(b, off, low);
    uint32_t v = Read32Block(b, off & ~3u, ea & ~3u, low);
    return (off & 2) ? (v & 0xFFFF) : (v >> 16);   // (the half the address names)
}

static inline void AccessWrite32(Block b, uint32_t off, uint32_t v, uint32_t ea, bool low)
{
    PipeTakeForMmio();
    TraceReg(ea, true);
    CountAccess(b, true, low);
    // (another register written: the game's EFB pokes so far go to the GX thread first, as before
    // its commands (gx_fifo.cpp Gather): a FIFO pointer written can let it run on. Not for a poke)
    if (b != Block::EFB) EFB_FlushPokes();
    if (Is16(b))
    {
        Write16Block(b, off, (uint16_t)(v >> 16), low);
        Write16Block(b, off + 2, (uint16_t)v, low);
        return;
    }
    Write32Block(b, off, v, ea, low);
}

static inline void AccessWrite16(Block b, uint32_t off, uint32_t v, uint32_t ea, bool low)
{
    PipeTakeForMmio();
    TraceReg(ea, true);
    CountAccess(b, true, low);
    if (b != Block::EFB) EFB_FlushPokes();
    if (b == Block::GXFIFO)
    {
        GPFifo_Write16((uint16_t)v);
        return;
    }
    if (Is16(b))
    {
        Write16Block(b, off, (uint16_t)v, low);
        return;
    }
    // half of a 32-bit register: the other half as it reads now
    const uint32_t old = Read32Block(b, off & ~3u, ea & ~3u, low);
    const uint32_t merged = (off & 2) ? ((old & 0xFFFF0000) | (v & 0xFFFF)) : ((old & 0xFFFF) | ((v & 0xFFFF) << 16));
    Write32Block(b, off & ~3u, merged, ea & ~3u, low);
}

// ------------------------------------------------------------------ the generic path
// Any access recompiled code makes to 0xC8000000-0xCDFFFFFF (cpu/ppc_context.h ld32...): the
// address classified, then the access above
extern "C" uint32_t mmio_read32(uint32_t ea)
{
    uint32_t off;
    const Block b = Classify(ea, off);
    return AccessRead32(b, off, ea, false);
}

extern "C" uint32_t mmio_read16(uint32_t ea)
{
    uint32_t off;
    const Block b = Classify(ea, off);
    return AccessRead16(b, off, ea, false);
}

extern "C" uint32_t mmio_read8(uint32_t ea)
{
    TraceReg(ea, false);
    // the byte of its halfword: the high one at the even address
    const uint32_t h = mmio_read16(ea & ~1u);
    return (ea & 1) ? (h & 0xFF) : (h >> 8);
}

extern "C" void mmio_write32(uint32_t ea, uint32_t v)
{
    uint32_t off;
    const Block b = Classify(ea, off);
    AccessWrite32(b, off, v, ea, false);
}

extern "C" void mmio_write16(uint32_t ea, uint32_t v)
{
    uint32_t off;
    const Block b = Classify(ea, off);
    AccessWrite16(b, off, v, ea, false);
}

extern "C" void mmio_write8(uint32_t ea, uint32_t v)
{
    PipeTakeForMmio();
    TraceReg(ea, true);
    uint32_t off;
    const Block b = Classify(ea, off);
    NativeReport_Mmio((int)b, true);
    if (b == Block::GXFIFO)
    {
        GPFifo_Write8((uint8_t)v);
        return;
    }
    // registers aren't normally written a byte at a time: the halfword around it is read,
    // the byte replaced (the low one at the odd address), and written back
    LOG_WARN("MMIO: byte write of {:02x} to {:08x}", v & 0xFF, ea);
    const uint32_t h = mmio_read16(ea & ~1u);
    const uint32_t merged = (ea & 1) ? ((h & 0xFF00) | (v & 0xFF)) : ((h & 0x00FF) | ((v & 0xFF) << 8));
    mmio_write16(ea & ~1u, merged);
}

// ------------------------------------------------------------------ lowered accesses
// The game's own code reaching a hardware register through an address it built just before
// (tools/recomp.py hw_target: "lis r3,0xCC00; lwz r0,0x3004(r3)", Rogue Leader's ARAM pager,
// Pokemon XD's FIFO write pointer reads) calls its block's accessor here directly
// (ppc_context.h PPCHwAccess, through the host API from a game's library): the same access as
// the generic path (Access*), the block fixed instead of classified, counted as "lowered
// <block>" in native_report.txt, not "hw <block>": the game's code reaching the device natively.
template <Block B> static uint32_t LoweredRead32(uint32_t ea) { return AccessRead32(B, BlockOff(B, ea), ea, true); }
template <Block B> static uint32_t LoweredRead16(uint32_t ea) { return AccessRead16(B, BlockOff(B, ea), ea, true); }
template <Block B> static void LoweredWrite32(uint32_t ea, uint32_t v) { AccessWrite32(B, BlockOff(B, ea), v, ea, true); }
template <Block B> static void LoweredWrite16(uint32_t ea, uint32_t v) { AccessWrite16(B, BlockOff(B, ea), v, ea, true); }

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
    LOG_INFO("MMIO: RECOMP_NO_MMIO_LOWER is set: the lowered register accesses take the generic path");
}

// ------------------------------------------------------------------ PI: the processor interface
// The interrupt cause register (the GX thread raises causes too, hence atomic). The reset button
// bit reads 1 while the button isn't held. Every access is sequentially consistent (the default
// order): a cause raised on the GX thread comes with the data its handler reads, and a weaker
// order lets ARM64 see the cause before that data
static std::atomic<uint32_t> s_interruptCauseReg{ INT_CAUSE_RST_BUTTON };
static uint32_t s_interruptMaskReg = 0;
static uint32_t s_fifoBase = 0, s_fifoEnd = 0, s_fifoWptr = 0;   // the CPU's GX FIFO
static uint32_t s_resetCode = 0;

// an unmasked cause is pending (the reset button's state bit never interrupts)
bool HW_PIInterruptPending()
{
    return (s_interruptCauseReg.load() & s_interruptMaskReg & 0xFFFF) != 0;
}

void PI_SetInterrupt(uint32_t cause, bool set)
{
    if (set) s_interruptCauseReg.fetch_or(cause);
    else s_interruptCauseReg.fetch_and(~cause);
    Irq_Update();
}

// (gx/gx_fifo.cpp: the CPU's FIFO as the PI has it)
uint32_t PI_GetFifoWptr() { return s_fifoWptr; }
void PI_SetFifoWptr(uint32_t v) { s_fifoWptr = v; }
uint32_t PI_GetFifoBase() { return s_fifoBase; }
uint32_t PI_GetFifoEnd() { return s_fifoEnd; }

void GX_NoteWptrRead(uint32_t wptr);   // (gx/gx_fifo.cpp)

uint32_t PI_Read32(uint32_t off)
{
    GX_PipeTake();   // (the write pointer below must include what the game staged)
    switch (off)
    {
    case 0x00: return s_interruptCauseReg.load();
    case 0x04: return s_interruptMaskReg;
    case 0x0C: return s_fifoBase;
    case 0x10: return s_fifoEnd;
    case 0x14: GX_NoteWptrRead(s_fifoWptr); return s_fifoWptr;
    case 0x24: return s_resetCode;
    case 0x2C: return 0x246500B1;   // the Flipper/Hollywood revision, the same on both consoles
    default:
        LOG_WARN("PI: read of unknown register {:#x}", off);
        return 0;
    }
}

void GX_ResetFifo();   // (gx/gx_fifo.cpp)

void PI_Write32(uint32_t off, uint32_t v)
{
    GX_PipeTake();
    switch (off)
    {
    case 0x00:
        // write 1 to clear, the low 16 bits only; the IPC cause follows Hollywood's flags alone
        // (cleared here, a pending IOS reply would be lost)
        s_interruptCauseReg.fetch_and(~(v & 0xFFFF & ~INT_CAUSE_WII_IPC));
        Irq_Update();
        break;
    case 0x04:
        s_interruptMaskReg = v;
        Irq_Update();
        break;
    case 0x0C: s_fifoBase = v & 0x1FFFFFE0; break;
    case 0x10: s_fifoEnd = v & 0x1FFFFFE0; break;
    case 0x14: s_fifoWptr = v & 0x1FFFFFE0; break;
    case 0x18:
        if (v & 1) GX_ResetFifo();
        break;
    case 0x24:
        s_resetCode = v;
        LOG_INFO("PI: the game wrote reset code {:08x}", v);
        break;
    default:
        LOG_WARN("PI: write of {:08x} to unknown register {:#x}", v, off);
        break;
    }
}

// ------------------------------------------------------------------ MI: the memory interface
// Only stored: the native layers write and read back a pair of its registers (0x1C/0x1E)
static uint16_t s_miMemRegs[0x80];

uint16_t MI_Read16(uint32_t off)
{
    return off < 0x100 ? s_miMemRegs[off / 2] : 0;
}

void MI_Write16(uint32_t off, uint16_t v)
{
    if (off < 0x100) s_miMemRegs[off / 2] = v;
}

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
