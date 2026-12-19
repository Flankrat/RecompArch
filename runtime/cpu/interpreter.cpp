// SPDX-License-Identifier: GPL-3.0-or-later
// interpreter.cpp: the interpreter's run loop and its entry points. Each instruction is
// executed by the ported Dolphin handlers (interp/interp_exec.h); this file decides where
// execution goes: into recompiled code when a call or jump reaches a function the build has,
// back to the caller when the code returns, and into the runtime for interrupts and rfi.
//
// Entry points (all one run with different inputs):
//   Interp_Run(entry)               a call of its own: returns when the code returns
//   Interp_RunVector(entry)         a game-written exception vector, until it returns to lr
//   Interp_RunPatch(addr, ret)      a patched instruction, until the code reaches addr + 4
//                                   (true) or returns for the patched function to ret (false)
//   Interp_RunRest(addr, ret)       the rest of a function, until it returns to ret
#include "ppc_context.h"
#include "cpu.h"
#include "discovered.h"
#include "hot_code.h"
#include "interp/interp_exec.h"
#include "../gecko/gecko.h"
#include "../log.h"
#include "../native_report.h"

#include <unordered_set>

// The address the interpreter is at (read by the profiler, the MMIO and hang reports)
volatile uint32_t g_interpPC = 0;
// Where interpreted code goes on if an interrupt is taken now (kernel/threads.cpp reads and
// clears it, so a handler's rfi comes back to the interpreted address); 0 outside a check
uint32_t g_irqInterpResume = 0;

namespace
{
// lr given to code the interpreter runs as a call of its own: when the code returns there the
// run is over. Never a real address (not word-aligned within reach of code).
constexpr uint32_t kReturnSentinel = 0xFFFFFFF0u;
// The end of a chain of return points (cpu.cpp Cpu_RunFromReturnPoint): a plain run as well
constexpr uint32_t kChainEnd = 0xFFFFFFFCu;
// Instructions between progress reports and interrupt checks
constexpr uint32_t kReportEvery = 4096;

// ---------------------------------------------------------------- instruction cache
// Direct-mapped: 8192 lines of 32 bytes (256 KiB). A line keeps the words it was filled with,
// so code that overwrites itself goes on from the cached copy until the line is dropped
// (icbi, HID0 ICFI, a dcbf of a non-zero line), as the console's CPU does.
constexpr uint32_t kLines = 8192;
constexpr uint32_t kNoLine = 1;   // a tag that is never a line address (not 32-byte aligned)
struct ICacheLine
{
  uint32_t tag = kNoLine;
  uint32_t words[8] = {};
};
ICacheLine s_icache[kLines];

inline uint32_t Fetch(uint8_t* base, uint32_t pc)
{
  ICacheLine& line = s_icache[(pc >> 5) & (kLines - 1)];
  const uint32_t tag = pc & ~31u;
  if (line.tag != tag) [[unlikely]]
  {
    for (uint32_t k = 0; k < 8; k++)
      line.words[k] = ld32n(base, tag + 4 * k);   // (plain big-endian reads: no translation)
    line.tag = tag;
  }
  return line.words[(pc >> 2) & 7];
}

// Guest memory of the runs (the same for every run: the program has one guest memory), for
// Interp_DataCacheFlushHint, which the dcbf handler calls with an address only
uint8_t* s_base = nullptr;

// Addresses already noted for the next build (Discovered_Note once per address)
std::unordered_set<uint32_t> s_noted;

void NoteOnce(uint32_t target, uint32_t lr)
{
  if (s_noted.insert(target).second)
    Discovered_Note(target, lr, DiscoveredKind::Loaded);
}

// A pending interrupt from interpreted code: taken now if one is waiting; `resume` is where
// this code would go on
inline void CheckIrq(PPCContext& ctx, uint8_t* base, uint32_t resume)
{
  g_irqInterpResume = resume;
  PPC_CHECK_IRQ();
  g_irqInterpResume = 0;
}

// One run: its inputs (see the file note) and where it is
struct Run
{
  PPCContext& ctx;
  uint8_t* base;
  uint32_t entry;
  uint32_t stop;   // 0: none
  uint32_t ret;    // the address that ends the run (the sentinel for a call of its own)
  uint32_t sp;     // the stack pointer at entry for patch/rest runs, else 0
  int kind;        // its kind for the native report
  bool plain;      // no stop, and ret is the sentinel or the chain end: may escape (TryEscape)
  Interpreter it;  // the handlers' view of ctx and memory, reused for every instruction

  Run(PPCContext& c, uint8_t* b, uint32_t e, uint32_t st, uint32_t r, uint32_t s, int k, bool p)
      : ctx(c), base(b), entry(e), stop(st), ret(r), sp(s), kind(k), plain(p), it(c, b, e)
  {
  }

  // After native code, where "wherever lr says" goes: for patch/rest runs a stack pointer
  // above the entry one means the patched function has returned, so the run ends at ret
  uint32_t AfterNative() const { return (sp && ctx.r[1] > sp) ? ret : ctx.lr; }

  // A backward jump in a plain run may be a game loop reached by a longjmp-like jump: if the
  // code there can run compiled (hot_code.h), it runs natively and the run goes on where it
  // returns to. True with *pc set when it did.
  bool TryEscape(uint32_t target, uint32_t* pc)
  {
    if (!plain)
      return false;
    PPCFunc f = HotCode_Escape(target);
    if (!f)
      return false;
    f(ctx, base);
    *pc = AfterNative();
    return true;
  }

  // A taken branch with the link bit (LR is already pc + 4): the call goes to recompiled code
  // when the target has it, else the interpreter follows it (noted for the next build)
  uint32_t Call(uint32_t pc, const InterpStep& st)
  {
    const uint32_t next = pc + 4;
    const uint32_t target = st.target;
    if (st.kind == InterpBranchKind::B && target == next)
      return next;   // bl to the next instruction: reading the pc, not a call
    bool native = false;
    if (PPCFunc f = ppc_lookup(target))
    {
      f(ctx, base);
      native = true;
    }
    else if (target == kGeckoHandlerEntry && Gecko_HandlerCall())
    {
      native = true;   // the code engine ran the Gecko code handler
    }
    if (!native)
    {
      NoteOnce(target, ctx.lr);
      // a conditional call (bcl) going backward can close a loop like a backward bc: let a
      // waiting interrupt in and try the escape first (bl, bclrl, bcctrl go straight there)
      uint32_t to;
      if (st.kind == InterpBranchKind::Bc && target <= pc)
      {
        CheckIrq(ctx, base, target);
        if (TryEscape(target, &to))
          return to;
      }
      return target;
    }
    // back from native code: normally the next instruction. A hook that "called" the rest of
    // the function it replaced returns somewhere else (its epilogue goes to that function's
    // caller): follow lr then, or end a patch/rest run whose frame is gone.
    if (ctx.lr != next && (sp != 0 || ctx.lr == ret))
      return AfterNative();
    return next;
  }

  // Where a taken branch goes (st.outcome == Branch)
  uint32_t Branch(uint32_t pc, const InterpStep& st)
  {
    if (st.link)
      return Call(pc, st);
    uint32_t target = st.target;
    uint32_t to;
    switch (st.kind)
    {
    case InterpBranchKind::B:
      // a tail call into recompiled code
      if (target != stop && target != ret)
        if (PPCFunc f = ppc_lookup(target))
        {
          f(ctx, base);
          return AfterNative();
        }
      [[fallthrough]];
    case InterpBranchKind::Bc:
      if (target <= pc)
      {
        CheckIrq(ctx, base, target);
        if (TryEscape(target, &to))
          return to;
      }
      return target;
    case InterpBranchKind::Bclr:
      if (sp && ctx.r[1] > sp)
        return ret;   // the patched function returned, whatever lr was
      if (target != ret && TryEscape(target, &to))
        return to;
      return target;
    case InterpBranchKind::Bcctr:
    default:
      // a jump by address (a hook jumping back) into recompiled code
      if (target != stop && target != ret)
        if (PPCFunc f = ppc_lookup(target))
        {
          f(ctx, base);
          return AfterNative();
        }
      return target;
    }
  }

  // Runs until the code reaches ret (false) or stop (true)
  bool Go()
  {
    uint32_t pc = entry;
    uint32_t steps = 0;
    bool stopped = false;
    for (;;)
    {
      if (pc == ret)
        break;
      if (stop && pc == stop)
      {
        stopped = true;
        break;
      }
      g_interpPC = pc;
      if (steps == kReportEvery) [[unlikely]]
      {
        NativeReport_Interpreted(kind, entry, kReportEvery);
        steps = 0;
        CheckIrq(ctx, base, pc);
      }
      const uint32_t word = Fetch(base, pc);
      const InterpStep st = Interp_Execute(it, pc, word);
      steps++;
      switch (st.outcome)
      {
      case InterpOutcome::Next:
        pc += 4;
        break;
      case InterpOutcome::Again:
        break;   // (the floating-point exception handler wants this instruction run again)
      case InterpOutcome::Branch:
        pc = Branch(pc, st);
        break;
      case InterpOutcome::Rfi:
        ppc_rfi(ctx, base);
        pc = ctx.lr;
        break;
      case InterpOutcome::Invalid:
      default:
        FATAL("interpreter: cannot run {:08x} at {:08x}: not an instruction of this CPU (lr {:08x})", word,
              pc, ctx.lr);
      }
    }
    if (steps)
      NativeReport_Interpreted(kind, entry, steps);
    return stopped;
  }
};

bool RunInterpreter(PPCContext& ctx, uint8_t* base, uint32_t entry, uint32_t stop, uint32_t ret,
                    uint32_t sp, int kind)
{
  s_base = base;
  const bool own = ret == 0;
  const uint32_t linkBeforeCall = ctx.lr;
  if (own)
  {
    ctx.lr = kReturnSentinel;
    ret = kReturnSentinel;
  }
  const bool plain = stop == 0 && (ret == kReturnSentinel || ret == kChainEnd);
  Run run(ctx, base, entry, stop, ret, sp, kind, plain);
  const bool stopped = run.Go();
  if (own)
    ctx.lr = linkBeforeCall;
  return stopped;
}
}  // namespace

extern "C" void Interp_Run(PPCContext& ctx, uint8_t* base, uint32_t entry)
{
  RunInterpreter(ctx, base, entry, 0, 0, 0, kInterpRun);
}

void Interp_RunVector(PPCContext& ctx, uint8_t* base, uint32_t entry)
{
  RunInterpreter(ctx, base, entry, 0, ctx.lr, 0, kInterpVector);
}

bool Interp_RunPatch(PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t ret)
{
  return RunInterpreter(ctx, base, addr, addr + 4, ret, ctx.r[1], kInterpPatch);
}

void Interp_RunRest(PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t ret)
{
  RunInterpreter(ctx, base, addr, 0, ret, ctx.r[1], kInterpRest);
}

void Interp_ICacheInvalidate(uint32_t ea)
{
  if (ea == ~0u)
  {
    for (ICacheLine& line : s_icache)
      line.tag = kNoLine;
    return;
  }
  ICacheLine& line = s_icache[(ea >> 5) & (kLines - 1)];
  if (line.tag == (ea & ~31u))
    line.tag = kNoLine;
}

// dcbf with the data cache off (interp/interp_exec.h; Dolphin drops its instruction cache line
// there). A line of zeros in memory is never code a game means to run: loaders that clear
// memory with dcbz + dcbf through their own code (Zelda: Collector's Edition, the Ocarina of
// Time / Master Quest disc) go on from the cached copy. Any other line is dropped, so code
// loaded and then only flushed runs as loaded (Monster House, Scooby-Doo! Mystery Mayhem and
// Unmasked).
void Interp_DataCacheFlushHint(uint32_t ea)
{
  const uint32_t line = ea & ~31u;
  if (!s_base || !ppc_ram_mapped(line))
    return;
  uint32_t any = 0;
  for (uint32_t k = 0; k < 8; k++)
    any |= ld32n(s_base, line + 4 * k);
  if (any)
    Interp_ICacheInvalidate(line);
}
