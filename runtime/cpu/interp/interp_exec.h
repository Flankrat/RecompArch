// SPDX-License-Identifier: GPL-3.0-or-later
// interp_exec.h: executes one PowerPC instruction with the ported Dolphin handlers
// (Interpreter_*.cpp) and says what happened. Where execution goes after a branch, an rfi
// or a bad word is the run loop's business (runtime/cpu/interpreter.cpp).
#pragma once

#include "ExceptionUtils.h"
#include "Interpreter.h"

#include <cstdint>

enum class InterpOutcome : uint8_t
{
  Next,      // done: go on at pc + 4
  Again,     // a floating-point program exception whose handler went back to this instruction
  Branch,    // a branch was taken (kind, target and link below); LR/CTR are already updated
  Rfi,       // rfi: the loop returns from the exception (the runtime's ppc_rfi)
  Invalid,   // not an instruction (unassigned, not on Gekko/Broadway, or privileged with MSR.PR)
};

enum class InterpBranchKind : uint8_t
{
  B,       // b, ba, bl, bla
  Bc,      // bc family
  Bclr,    // bclr family
  Bcctr,   // bcctr family
};

struct InterpStep
{
  InterpOutcome outcome;
  InterpBranchKind kind;   // (Branch only)
  bool link;               // (Branch only) the LK bit: LR was set to pc + 4
  uint32_t target;         // (Branch only)
};

// The same for one instruction on its own (interp_exec.cpp)
InterpStep Interp_Execute(PPCContext& ctx, uint8_t* base, uint32_t pc, uint32_t word);

// dcbf with the data cache off (Dolphin's heuristic for its instruction cache): defined by the
// run loop (interpreter.cpp), which decides whether its cached copy of the line is dropped
void Interp_DataCacheFlushHint(uint32_t ea);

// ---------------------------------------------------------------- the dispatch
// Executes the instruction word `word` found at `pc` with the handlers' Interpreter `it`
// (made once for a thread context and memory, Interpreter(ctx, base, 0), and reused for every
// instruction of a run). The dispatch is a switch on the primary opcode and, inside, on the
// extended opcode (which handler serves which opcode follows Dolphin's
// Interpreter_Tables.cpp); afterwards the Interpreter object says what happened: a taken
// branch (its npc), an rfi, or a program exception the handler recorded (ExceptionUtils.h).
// Inline: the run loop (interpreter.cpp) has it in its own body, which saves a call and the
// result's round trip per instruction.
namespace interp_detail
{
using I = Interpreter;

constexpr u32 kFloatingPoint = static_cast<u32>(ProgramExceptionCause::FloatingPoint);
constexpr u32 kNotRunnable = static_cast<u32>(ProgramExceptionCause::IllegalInstruction) |
                             static_cast<u32>(ProgramExceptionCause::PrivilegedInstruction);

constexpr InterpStep kNext{InterpOutcome::Next, InterpBranchKind::B, false, 0};
constexpr InterpStep kInvalid{InterpOutcome::Invalid, InterpBranchKind::B, false, 0};

// A program exception the handler recorded: an illegal or privileged instruction is not one
// the run loop can run; a floating-point one goes to the runtime (the game's handler runs
// now), which says whether to run this instruction again. (The record is cleared for the
// next instruction.)
[[gnu::noinline]] inline InterpStep ProgramException(Interpreter& it)
{
  auto& s = it.m_ppc_state;
  const u32 cause = s.program_exception;
  s.program_exception = 0;
  if (cause & kNotRunnable)
    return kInvalid;
  if ((cause & kFloatingPoint) && ppc_fp_program_exception(s.ctx, s.base, s.pc))
    return {InterpOutcome::Again, InterpBranchKind::B, false, 0};
  return kNext;
}

inline InterpStep Done(Interpreter& it)
{
  if (it.m_ppc_state.program_exception) [[unlikely]]
    return ProgramException(it);
  return kNext;
}

inline InterpStep BranchDone(Interpreter& it, InterpBranchKind kind, bool link)
{
  auto& npc = it.m_ppc_state.npc;
  if (!npc.set)
    return kNext;
  npc.set = false;   // (for the next branch)
  return {InterpOutcome::Branch, kind, link, npc.value};
}

// Primary opcode 4: paired singles (A-form by SUBOP5; the indexed quantized loads/stores,
// SUBOP10 & 0x3F = 6, 7, 38, 39, are SUBOP5 6 and 7 with bit 5 telling the update forms
// apart; the rest by SUBOP10), and dcbz_l
inline bool Table4(Interpreter& it, UGeckoInstruction inst)
{
  switch (inst.SUBOP5)
  {
  case 10: I::ps_sum0(it, inst); return true;
  case 11: I::ps_sum1(it, inst); return true;
  case 12: I::ps_muls0(it, inst); return true;
  case 13: I::ps_muls1(it, inst); return true;
  case 14: I::ps_madds0(it, inst); return true;
  case 15: I::ps_madds1(it, inst); return true;
  case 18: I::ps_div(it, inst); return true;
  case 20: I::ps_sub(it, inst); return true;
  case 21: I::ps_add(it, inst); return true;
  case 23: I::ps_sel(it, inst); return true;
  case 24: I::ps_res(it, inst); return true;
  case 25: I::ps_mul(it, inst); return true;
  case 26: I::ps_rsqrte(it, inst); return true;
  case 28: I::ps_msub(it, inst); return true;
  case 29: I::ps_madd(it, inst); return true;
  case 30: I::ps_nmsub(it, inst); return true;
  case 31: I::ps_nmadd(it, inst); return true;
  case 6:
    if (inst.SUBOP10 & 32) I::psq_lux(it, inst); else I::psq_lx(it, inst);
    return true;
  case 7:
    if (inst.SUBOP10 & 32) I::psq_stux(it, inst); else I::psq_stx(it, inst);
    return true;
  default: break;
  }
  switch (inst.SUBOP10)
  {
  case 0: I::ps_cmpu0(it, inst); return true;
  case 32: I::ps_cmpo0(it, inst); return true;
  case 40: I::ps_neg(it, inst); return true;
  case 136: I::ps_nabs(it, inst); return true;
  case 264: I::ps_abs(it, inst); return true;
  case 64: I::ps_cmpu1(it, inst); return true;
  case 72: I::ps_mr(it, inst); return true;
  case 96: I::ps_cmpo1(it, inst); return true;
  case 528: I::ps_merge00(it, inst); return true;
  case 560: I::ps_merge01(it, inst); return true;
  case 592: I::ps_merge10(it, inst); return true;
  case 624: I::ps_merge11(it, inst); return true;
  case 1014: I::dcbz_l(it, inst); return true;
  default: return false;
  }
}

// Primary opcode 31: integer, load/store, cache, system (SUBOP10)
inline bool Table31(Interpreter& it, UGeckoInstruction inst)
{
  switch (inst.SUBOP10)
  {
  case 266: case 778: I::addx(it, inst); return true;
  case 10: case 522: I::addcx(it, inst); return true;
  case 138: case 650: I::addex(it, inst); return true;
  case 234: case 746: I::addmex(it, inst); return true;
  case 202: case 714: I::addzex(it, inst); return true;
  case 491: case 1003: I::divwx(it, inst); return true;
  case 459: case 971: I::divwux(it, inst); return true;
  case 75: I::mulhwx(it, inst); return true;
  case 11: I::mulhwux(it, inst); return true;
  case 235: case 747: I::mullwx(it, inst); return true;
  case 104: case 616: I::negx(it, inst); return true;
  case 40: case 552: I::subfx(it, inst); return true;
  case 8: case 520: I::subfcx(it, inst); return true;
  case 136: case 648: I::subfex(it, inst); return true;
  case 232: case 744: I::subfmex(it, inst); return true;
  case 200: case 712: I::subfzex(it, inst); return true;
  case 28: I::andx(it, inst); return true;
  case 60: I::andcx(it, inst); return true;
  case 444: I::orx(it, inst); return true;
  case 124: I::norx(it, inst); return true;
  case 316: I::xorx(it, inst); return true;
  case 412: I::orcx(it, inst); return true;
  case 476: I::nandx(it, inst); return true;
  case 284: I::eqvx(it, inst); return true;
  case 0: I::cmp(it, inst); return true;
  case 32: I::cmpl(it, inst); return true;
  case 26: I::cntlzwx(it, inst); return true;
  case 922: I::extshx(it, inst); return true;
  case 954: I::extsbx(it, inst); return true;
  case 536: I::srwx(it, inst); return true;
  case 792: I::srawx(it, inst); return true;
  case 824: I::srawix(it, inst); return true;
  case 24: I::slwx(it, inst); return true;
  case 54: I::dcbst(it, inst); return true;
  case 86: I::dcbf(it, inst); return true;
  case 246: I::dcbtst(it, inst); return true;
  case 278: I::dcbt(it, inst); return true;
  case 470: I::dcbi(it, inst); return true;
  // 758 dcba: in Dolphin's table, but its handler says it is not a Gekko instruction
  case 1014: I::dcbz(it, inst); return true;
  case 23: I::lwzx(it, inst); return true;
  case 55: I::lwzux(it, inst); return true;
  case 279: I::lhzx(it, inst); return true;
  case 311: I::lhzux(it, inst); return true;
  case 343: I::lhax(it, inst); return true;
  case 375: I::lhaux(it, inst); return true;
  case 87: I::lbzx(it, inst); return true;
  case 119: I::lbzux(it, inst); return true;
  case 534: I::lwbrx(it, inst); return true;
  case 790: I::lhbrx(it, inst); return true;
  case 150: I::stwcxd(it, inst); return true;
  case 20: I::lwarx(it, inst); return true;
  case 533: I::lswx(it, inst); return true;
  case 597: I::lswi(it, inst); return true;
  case 151: I::stwx(it, inst); return true;
  case 183: I::stwux(it, inst); return true;
  case 407: I::sthx(it, inst); return true;
  case 439: I::sthux(it, inst); return true;
  case 215: I::stbx(it, inst); return true;
  case 247: I::stbux(it, inst); return true;
  case 662: I::stwbrx(it, inst); return true;
  case 918: I::sthbrx(it, inst); return true;
  case 661: I::stswx(it, inst); return true;
  case 725: I::stswi(it, inst); return true;
  case 535: I::lfsx(it, inst); return true;
  case 567: I::lfsux(it, inst); return true;
  case 599: I::lfdx(it, inst); return true;
  case 631: I::lfdux(it, inst); return true;
  case 663: I::stfsx(it, inst); return true;
  case 695: I::stfsux(it, inst); return true;
  case 727: I::stfdx(it, inst); return true;
  case 759: I::stfdux(it, inst); return true;
  case 983: I::stfiwx(it, inst); return true;
  case 19: I::mfcr(it, inst); return true;
  case 83: I::mfmsr(it, inst); return true;
  case 144: I::mtcrf(it, inst); return true;
  case 146: I::mtmsr(it, inst); return true;
  case 210: I::mtsr(it, inst); return true;
  case 242: I::mtsrin(it, inst); return true;
  case 339: I::mfspr(it, inst); return true;
  case 467: I::mtspr(it, inst); return true;
  case 371: I::mftb(it, inst); return true;
  case 512: I::mcrxr(it, inst); return true;
  case 595: I::mfsr(it, inst); return true;
  case 659: I::mfsrin(it, inst); return true;
  case 4: I::tw(it, inst); return true;
  case 598: I::sync(it, inst); return true;
  case 982: I::icbi(it, inst); return true;
  case 310: I::eciwx(it, inst); return true;
  case 438: I::ecowx(it, inst); return true;
  case 854: I::eieio(it, inst); return true;
  case 306: I::tlbie(it, inst); return true;
  case 566: I::tlbsync(it, inst); return true;
  case 370:
    // tlbia (not in Dolphin's table): the runtime's translation cache is emptied, as for tlbie
    if (it.m_ppc_state.msr.PR)
    {
      GenerateProgramException(it.m_ppc_state, ProgramExceptionCause::PrivilegedInstruction);
      return true;
    }
    ppc_tlbie(it.m_ppc_state.ctx);
    return true;
  default: return false;
  }
}

// Primary opcode 59: single-precision arithmetic (SUBOP5)
inline bool Table59(Interpreter& it, UGeckoInstruction inst)
{
  switch (inst.SUBOP5)
  {
  case 18: I::fdivsx(it, inst); return true;
  case 20: I::fsubsx(it, inst); return true;
  case 21: I::faddsx(it, inst); return true;
  case 24: I::fresx(it, inst); return true;
  case 25: I::fmulsx(it, inst); return true;
  case 28: I::fmsubsx(it, inst); return true;
  case 29: I::fmaddsx(it, inst); return true;
  case 30: I::fnmsubsx(it, inst); return true;
  case 31: I::fnmaddsx(it, inst); return true;
  default: return false;
  }
}

// Primary opcode 63: double-precision arithmetic (SUBOP5), moves, compares, FPSCR (SUBOP10)
inline bool Table63(Interpreter& it, UGeckoInstruction inst)
{
  switch (inst.SUBOP5)
  {
  case 18: I::fdivx(it, inst); return true;
  case 20: I::fsubx(it, inst); return true;
  case 21: I::faddx(it, inst); return true;
  case 23: I::fselx(it, inst); return true;
  case 25: I::fmulx(it, inst); return true;
  case 26: I::frsqrtex(it, inst); return true;
  case 28: I::fmsubx(it, inst); return true;
  case 29: I::fmaddx(it, inst); return true;
  case 30: I::fnmsubx(it, inst); return true;
  case 31: I::fnmaddx(it, inst); return true;
  default: break;
  }
  switch (inst.SUBOP10)
  {
  case 264: I::fabsx(it, inst); return true;
  case 32: I::fcmpo(it, inst); return true;
  case 0: I::fcmpu(it, inst); return true;
  case 14: I::fctiwx(it, inst); return true;
  case 15: I::fctiwzx(it, inst); return true;
  case 72: I::fmrx(it, inst); return true;
  case 136: I::fnabsx(it, inst); return true;
  case 40: I::fnegx(it, inst); return true;
  case 12: I::frspx(it, inst); return true;
  case 64: I::mcrfs(it, inst); return true;
  case 583: I::mffsx(it, inst); return true;
  case 70: I::mtfsb0x(it, inst); return true;
  case 38: I::mtfsb1x(it, inst); return true;
  case 134: I::mtfsfix(it, inst); return true;
  case 711: I::mtfsfx(it, inst); return true;
  default: return false;
  }
}
}  // namespace interp_detail

PPC_FORCEINLINE InterpStep Interp_Execute(Interpreter& it, uint32_t pc, uint32_t word)
{
  using namespace interp_detail;
  it.m_ppc_state.pc = pc;
  const UGeckoInstruction inst(word);
  switch (inst.OPCD)
  {
  case 3: I::twi(it, inst); break;
  case 4:
    if (!Table4(it, inst))
      return kInvalid;
    break;
  case 7: I::mulli(it, inst); break;
  case 8: I::subfic(it, inst); break;
  case 10: I::cmpli(it, inst); break;
  case 11: I::cmpi(it, inst); break;
  case 12: I::addic(it, inst); break;
  case 13: I::addic_rc(it, inst); break;
  case 14: I::addi(it, inst); break;
  case 15: I::addis(it, inst); break;
  case 16:
    I::bcx(it, inst);
    return BranchDone(it, InterpBranchKind::Bc, inst.LK);
  case 17: I::sc(it, inst); break;
  case 18:
    I::bx(it, inst);
    return BranchDone(it, InterpBranchKind::B, inst.LK);
  case 19:
    switch (inst.SUBOP10)
    {
    case 16:
      I::bclrx(it, inst);
      return BranchDone(it, InterpBranchKind::Bclr, inst.LK_3);
    case 528:
      I::bcctrx(it, inst);
      return BranchDone(it, InterpBranchKind::Bcctr, inst.LK_3);
    case 257: I::crand(it, inst); break;
    case 129: I::crandc(it, inst); break;
    case 289: I::creqv(it, inst); break;
    case 225: I::crnand(it, inst); break;
    case 33: I::crnor(it, inst); break;
    case 449: I::cror(it, inst); break;
    case 417: I::crorc(it, inst); break;
    case 193: I::crxor(it, inst); break;
    case 150: I::isync(it, inst); break;
    case 0: I::mcrf(it, inst); break;
    case 50:
      I::rfi(it, inst);
      if (it.m_ppc_state.program_exception)
        return ProgramException(it);   // (privileged: MSR.PR set)
      return {InterpOutcome::Rfi, InterpBranchKind::B, false, 0};
    default: return kInvalid;
    }
    break;
  case 20: I::rlwimix(it, inst); break;
  case 21: I::rlwinmx(it, inst); break;
  case 23: I::rlwnmx(it, inst); break;
  case 24: I::ori(it, inst); break;
  case 25: I::oris(it, inst); break;
  case 26: I::xori(it, inst); break;
  case 27: I::xoris(it, inst); break;
  case 28: I::andi_rc(it, inst); break;
  case 29: I::andis_rc(it, inst); break;
  case 31:
    if (!Table31(it, inst))
      return kInvalid;
    break;
  case 32: I::lwz(it, inst); break;
  case 33: I::lwzu(it, inst); break;
  case 34: I::lbz(it, inst); break;
  case 35: I::lbzu(it, inst); break;
  case 36: I::stw(it, inst); break;
  case 37: I::stwu(it, inst); break;
  case 38: I::stb(it, inst); break;
  case 39: I::stbu(it, inst); break;
  case 40: I::lhz(it, inst); break;
  case 41: I::lhzu(it, inst); break;
  case 42: I::lha(it, inst); break;
  case 43: I::lhau(it, inst); break;
  case 44: I::sth(it, inst); break;
  case 45: I::sthu(it, inst); break;
  case 46: I::lmw(it, inst); break;
  case 47: I::stmw(it, inst); break;
  case 48: I::lfs(it, inst); break;
  case 49: I::lfsu(it, inst); break;
  case 50: I::lfd(it, inst); break;
  case 51: I::lfdu(it, inst); break;
  case 52: I::stfs(it, inst); break;
  case 53: I::stfsu(it, inst); break;
  case 54: I::stfd(it, inst); break;
  case 55: I::stfdu(it, inst); break;
  case 56: I::psq_l(it, inst); break;
  case 57: I::psq_lu(it, inst); break;
  case 59:
    if (!Table59(it, inst))
      return kInvalid;
    break;
  case 60: I::psq_st(it, inst); break;
  case 61: I::psq_stu(it, inst); break;
  case 63:
    if (!Table63(it, inst))
      return kInvalid;
    break;
  default: return kInvalid;   // 0-2, 5, 6, 9, 22, 30, 58, 62: unassigned on Gekko/Broadway
  }
  return Done(it);
}
