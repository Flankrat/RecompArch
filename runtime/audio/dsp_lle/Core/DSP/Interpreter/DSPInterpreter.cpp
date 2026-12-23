// Copyright 2008 Dolphin Emulator Project
// Copyright 2004 Duddie & Tratax
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/Interpreter/DSPInterpreter.h"
#include "Core/DSP/Interpreter/DSPIntInline.h"
#include "aot/dsp_aot.h"

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MemoryUtil.h"

#include "Core/DSP/DSPAnalyzer.h"
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"
#include "Core/DSP/Interpreter/DSPIntCCUtil.h"
#include "Core/DSP/Interpreter/DSPIntTables.h"
// (RecompArch: the time base comes through Host::TimeBase, not Dolphin's System object)

namespace DSP::Interpreter
{
// Correctly handle instructions such as `INC'L $ac0 : $ac0.l, @$ar0` (encoded as 0x7660) where both
// the main opcode and the extension opcode modify the same register. See the "Extended opcodes"
// section in the manual for more details.  No official uCode writes to the same register twice like
// this, so we don't emulate it by default (and also don't support it in the recompiler).
//
// Dolphin only supports this behavior in the interpreter when PRECISE_BACKLOG is defined.
// In ExecuteInstruction, if an extended opcode is in use, the extended opcode's behavior is
// executed first, followed by the main opcode's behavior. The extended opcode does not directly
// write to registers, but instead records the writes into a backlog (WriteToBackLog). The main
// opcode calls ZeroWriteBackLog after it is done reading the register values; this directly
// writes zero to all registers that have pending writes in the backlog. The main opcode then is
// free to write directly to registers it changes. Afterwards, ApplyWriteBackLog bitwise-ors the
// value of the register and the value in the backlog; if the main opcode didn't write to the
// register then ZeroWriteBackLog means that the pending value is being or'd with zero, so it's
// used without changes. When PRECISE_BACKLOG is not defined, ZeroWriteBackLog does nothing and
// ApplyWriteBackLog overwrites the register value with the value from the backlog (so writes from
// extended opcodes "win" over the main opcode).
// #define PRECISE_BACKLOG

Interpreter::Interpreter(DSPCore& dsp) : m_dsp_core{dsp}
{
  InitInstructionTables();
}

Interpreter::~Interpreter() = default;

void Interpreter::ExecuteInstruction(const UDSPInstruction inst)
{
  const DSPOPCTemplate* opcode_template = GetOpTemplate(inst);

  if (opcode_template->extended)
  {
    (this->*GetExtOp(inst))(inst);
  }

  (this->*GetOp(inst))(inst);

  if (opcode_template->extended)
  {
    ApplyWriteBackLog();
  }
}

void Interpreter::Step()
{
  auto& state = m_dsp_core.DSPState();

  m_dsp_core.CheckExceptions();
  state.AdvanceStepCounter();

  // RecompArch: the DSP's code recompiled ahead of time (runtime/audio/dsp_lle/aot, the fully
  // native mode): the instruction at pc runs as compiled code when it covers it, the same
  // handlers this would call; otherwise as before
  if (!Aot::Exec(*this, state))
  {
    const u16 opc = state.FetchInstruction();
    ExecuteInstruction(UDSPInstruction{opc});
  }

  const auto pc = state.pc;
  if (state.GetAnalyzer().IsLoopEnd(static_cast<u16>(pc - 1)))
    HandleLoop();
}

// Used by thread mode.
int Interpreter::RunCyclesThread(int cycles)
{
  auto& state = m_dsp_core.DSPState();

  while (true)
  {
    if ((state.control_reg & CR_HALT) != 0)
      return 0;

    if (state.external_interrupt_waiting.exchange(false, std::memory_order_acquire))
    {
      m_dsp_core.CheckExternalInterrupt();
    }

    Step();
    cycles--;
    if (cycles <= 0)
      return 0;
  }
}

// This one has basic idle skipping, and checks breakpoints.
int Interpreter::RunCyclesDebug(int cycles)
{
  auto& state = m_dsp_core.DSPState();

  // First, let's run a few cycles with no idle skipping so that things can progress a bit.
  for (int i = 0; i < 8; i++)
  {
    if ((state.control_reg & CR_HALT) != 0)
      return 0;

    if (m_dsp_core.BreakPoints().IsAddressBreakPoint(state.pc))
    {
      m_dsp_core.SetState(State::Stepping);
      return cycles;
    }
    Step();
    cycles--;
    if (cycles <= 0)
      return 0;
  }

  while (true)
  {
    // Next, let's run a few cycles with idle skipping, so that we can skip
    // idle loops.
    for (int i = 0; i < 8; i++)
    {
      if ((state.control_reg & CR_HALT) != 0)
        return 0;

      if (m_dsp_core.BreakPoints().IsAddressBreakPoint(state.pc))
      {
        m_dsp_core.SetState(State::Stepping);
        return cycles;
      }

      if (state.GetAnalyzer().IsIdleSkip(state.pc))
        return 0;

      Step();
      cycles--;
      if (cycles <= 0)
        return 0;
    }

    // Now, lets run some more without idle skipping.
    for (int i = 0; i < 200; i++)
    {
      if (m_dsp_core.BreakPoints().IsAddressBreakPoint(state.pc))
      {
        m_dsp_core.SetState(State::Stepping);
        return cycles;
      }
      Step();
      cycles--;
      if (cycles <= 0)
        return 0;
      // We don't bother directly supporting pause - if the main emu pauses,
      // it just won't call this function anymore.
    }
  }
}

// Used by non-thread mode. Meant to be efficient.
int Interpreter::RunCycles(int cycles)
{
  auto& state = m_dsp_core.DSPState();

  // (RecompArch: Dolphin's interpreter runs 8 steps, then 8 with idle skipping, then 200
  // without, one Step at a time. Here every step goes through the recompiled code where it
  // covers the pc (aot/dsp_aot.h Aot::Run, each exactly as one Step; Step where it doesn't),
  // and an idle loop ends the slice wherever it is reached after the first 8 steps, as
  // Dolphin's DSP JIT ends it at a block that is one. The single Steps of those 8 + 8 steps,
  // at the start of every slice, were half of the DSP's time in Super Mario Sunshine, whose
  // microcode ends nearly every slice in its idle loop.)
  //
  // One loop for both parts: the first 8 steps run without idle skipping, the rest end at an
  // idle loop. A recompiled run is asked for the whole rest of the slice at once (one call
  // instead of one for the first 8 steps and one for the rest): it may stop earlier than that,
  // never later, as it ends at an idle loop it reaches by a jump or by going on into it from
  // its second step on (tools/dsp_recomp.py run_function), which here can be within the first 8,
  // where the interpreter wouldn't skip it. The loop then goes on from where the run stopped,
  // with no idle check while i < 8, so the steps are the interpreter's either way.
  for (int i = 0;;)
  {
    if ((state.control_reg & CR_HALT) != 0)
      return 0;
    if (i >= 8 && state.GetAnalyzer().IsIdleSkip(state.pc))
      return 0;
    int n = Aot::Run(*this, state, cycles);
    if (n == 0)
    {
      Step();
      n = 1;
    }
    i += n;
    cycles -= n;
    if (cycles <= 0)
      return 0;
    // We don't bother directly supporting pause - if the main emu pauses,
    // it just won't call this function anymore.
  }
}

// (RecompArch) A recompiled run that has to end after 100 steps ends inside a block nearly every
// time, and the rest of the block, now and at the start of the next run, is single steps: with
// pieces that short, they took longer than the recompiled code. enough() looks at the mailboxes,
// at whether the DSP is halted, and at whether it is in an idle loop. A recompiled run ends by
// itself after a mailbox access (aot/dll_shim), a halt and at an idle loop, so all of those are seen
// here at the step they happen: after a mailbox changed, or at a halt or an idle loop, the
// piece's end is a real one, where enough() is asked. The others are run through. (The runs of a game
// library made before that go on after a mailbox access: with one, it is asked after every piece.)
int Interpreter::RunPieces(int max, int piece, bool (*enough)())
{
  auto& state = m_dsp_core.DSPState();
  int pieces = 0;
  if (!Aot::RunsStopAtMail())
  {
    for (; pieces < max && !enough(); pieces++)
      RunCycles(piece);
    return pieces;
  }
  while (pieces < max && !enough())
  {
    const int budget = (max - pieces) * piece;
    int steps = 0;
    bool ask = false;
    const u32 cpu_mail = state.PeekMailbox(Mailbox::CPU), dsp_mail = state.PeekMailbox(Mailbox::DSP);
    for (;;)
    {
      const int i = steps % piece;   // (steps into the piece: RunCycles' i)
      const bool halted = (state.control_reg & CR_HALT) != 0;
      const bool idle = state.GetAnalyzer().IsIdleSkip(state.pc);
      if (steps != 0 && i == 0 && (ask || halted || idle || steps == budget))
      {
        pieces += steps / piece;
        break;
      }
      // (RunCycles: a halted DSP ends the piece, and an idle loop after its first 8 steps)
      if (halted || (i >= 8 && idle))
      {
        pieces += steps / piece + 1;
        break;
      }
      const int wanted = ask ? piece - i : budget - steps;
      int n = Aot::Run(*this, state, wanted);
      if (n == 0)
      {
        Step();
        n = 1;
      }
      steps += n;
      if (state.PeekMailbox(Mailbox::CPU) != cpu_mail || state.PeekMailbox(Mailbox::DSP) != dsp_mail)
        ask = true;
    }
  }
  return pieces;
}

// NOTE: These have nothing to do with SDSP::r::cr!
void Interpreter::WriteControlRegister(u16 val)
{
  auto& state = m_dsp_core.DSPState();

  if ((state.control_reg & CR_HALT) != (val & CR_HALT))
  {
    // This bit is handled by Interpreter::RunCycles and DSPEmitter::CompileDispatcher
    INFO_LOG_FMT(DSPLLE, "DSP_CONTROL halt bit changed: {:04x} -> {:04x}, PC {:04x}",
                 state.control_reg, val, state.pc);
  }

  // The CR_EXTERNAL_INT bit is handled by DSPLLE::DSP_WriteControlRegister

  // reset
  if ((val & CR_RESET) != 0)
  {
    INFO_LOG_FMT(DSPLLE, "DSP_CONTROL RESET");
    m_dsp_core.Reset();
    val &= ~CR_RESET;
  }
  // init - unclear if writing CR_INIT_CODE does something. Clearing CR_INIT immediately sets
  // CR_INIT_CODE, which gets unset a bit later...
  if (((state.control_reg & CR_INIT) != 0) && ((val & CR_INIT) == 0))
  {
    INFO_LOG_FMT(DSPLLE, "DSP_CONTROL INIT");
    // Copy 1024(?) bytes of uCode from main memory 0x81000000 (or is it ARAM 00000000?)
    // to IMEM 0000 and jump to that code
    // TODO: Determine exactly how this initialization works
    state.pc = 0;

    Common::UnWriteProtectMemory(state.iram, DSP_IRAM_BYTE_SIZE, false);
    Host::DMAToDSP(state.iram, 0x81000000, 0x1000);
    Common::WriteProtectMemory(state.iram, DSP_IRAM_BYTE_SIZE, false);

    Host::CodeLoaded(m_dsp_core, 0x81000000, 0x1000);

    val &= ~CR_INIT;
    val |= CR_INIT_CODE;
    // Number obtained from real hardware on a Wii, but it's not perfectly consistent
    state.control_reg_init_code_clear_time = Host::TimeBase() + 130;
  }

  // update cr
  state.control_reg = val;
}

u16 Interpreter::ReadControlRegister()
{
  auto& state = m_dsp_core.DSPState();
  if ((state.control_reg & CR_INIT_CODE) != 0)
  {
    // (RecompArch: no CoreTiming to make check sooner: the game reads this again by itself)
    if (Host::TimeBase() >= state.control_reg_init_code_clear_time)
      state.control_reg &= ~CR_INIT_CODE;
  }
  return state.control_reg;
}

}  // namespace DSP::Interpreter
