// Copyright 2008 Dolphin Emulator Project
// Copyright 2004 Duddie & Tratax
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <string>

#include "Common/Event.h"
#include "Core/DSP/DSPAnalyzer.h"
#include "Core/DSP/DSPBreakpoints.h"
#include "Core/DSP/DSPCaptureLogger.h"

class PointerWrap;

namespace DSP
{
class Accelerator;
class DSPCore;

namespace Interpreter
{
class Interpreter;
}

namespace JIT
{
class DSPEmitter;
}

// (the constants, register numbers and DSP_Regs: DSPCoreDefs.h, RecompArch)
}  // namespace DSP

#include "Core/DSP/DSPCoreDefs.h"

namespace DSP
{
struct DSPInitOptions
{
  // DSP IROM blob, which is where the DSP boots from. Embedded into the DSP.
  std::array<u16, DSP_IROM_SIZE> irom_contents{};

  // DSP DROM blob, which contains resampling coefficients.
  std::array<u16, DSP_COEF_SIZE> coef_contents{};

  // Core used to emulate the DSP.
  // Default: JIT64.
  enum class CoreType
  {
    Interpreter,
    JIT64,
  };
  CoreType core_type = CoreType::JIT64;

  // Optional capture logger used to log internal DSP data transfers.
  // Default: dummy implementation, does nothing.
  DSPCaptureLogger* capture_logger;

  DSPInitOptions() : capture_logger(new DefaultDSPCaptureLogger()) {}
};

// All the state of the DSP should be in this struct. Any DSP state that is not filled on init
// should be moved here.
struct SDSP
{
  explicit SDSP(DSPCore& core);
  ~SDSP();

  SDSP(const SDSP&) = delete;
  SDSP& operator=(const SDSP&) = delete;

  SDSP(SDSP&&) = delete;
  SDSP& operator=(SDSP&&) = delete;

  // Initializes overall state.
  bool Initialize(const DSPInitOptions& opts);

  // Shuts down any necessary DSP state.
  void Shutdown();

  // Resets DSP state as if the reset exception vector has been taken.
  void Reset();

  // Initializes the IFX registers.
  void InitializeIFX();

  // Writes to IFX registers.
  void WriteIFX(u32 address, u16 value);

  // Reads from IFX registers.
  u16 ReadIFX(u16 address);

  // Checks the whole value within a mailbox.
  u32 PeekMailbox(Mailbox mailbox) const;

  // Reads the low part of the value in the specified mailbox.
  u16 ReadMailboxLow(Mailbox mailbox);

  // Reads the high part of the value in the specified mailbox.
  u16 ReadMailboxHigh(Mailbox mailbox);

  // Writes to the low part of the mailbox.
  void WriteMailboxLow(Mailbox mailbox, u16 value);

  // Writes to the high part of the mailbox.
  void WriteMailboxHigh(Mailbox mailbox, u16 value);

  // Reads from instruction memory.
  u16 ReadIMEM(u16 address) const;

  // Reads from data memory.
  u16 ReadDMEM(u16 address);

  // Write to data memory.
  void WriteDMEM(u16 address, u16 value);

  // Fetches the next instruction and increments the PC.
  u16 FetchInstruction();

  // Fetches the instruction at the PC address, but doesn't increment the PC.
  u16 PeekInstruction() const;

  // Skips over the next instruction in memory.
  void SkipInstruction();

  // Sets the given flags in the SR register.
  void SetSRFlag(u16 flag) { r.sr |= flag; }

  // Whether or not the given flag is set in the SR register.
  bool IsSRFlagSet(u16 flag) const { return (r.sr & flag) != 0; }

  // Indicates that a particular exception has occurred
  // and sets a flag in the pending exception register.
  void SetException(ExceptionType exception);

  // Checks if any exceptions occurred an updates the DSP state as appropriate.
  bool CheckExceptions();

  // Notify that an external interrupt is pending (used by thread mode)
  void SetExternalInterrupt(bool val);

  // Coming from the CPU
  void CheckExternalInterrupt();

  // Stores a value into the specified stack
  void StoreStack(StackRegister stack_reg, u16 val);

  // Pops a value off of the specified stack
  u16 PopStack(StackRegister stack_reg);

  // Reads the current value from a particular register.
  u16 ReadRegister(size_t reg) const;

  // Writes a value to a given register.
  void WriteRegister(size_t reg, u16 val);

  // Advances the step counter used for debugging purposes.
  void AdvanceStepCounter() { ++m_step_counter; }
  u64* StepCounterPtr() { return &m_step_counter; }   // (RecompArch: aot/dsp_aot_view.h)

  // Sets the calculated IRAM CRC for debugging purposes.
  void SetIRAMCRC(u32 crc) { m_iram_crc = crc; }

  // Saves and loads any necessary state.
  void DoState(PointerWrap& p);

  // DSP static analyzer.
  Analyzer& GetAnalyzer() { return m_analyzer; }
  const Analyzer& GetAnalyzer() const { return m_analyzer; }

  DSP_Regs r{};
  u16 pc = 0;

  // This is NOT the same as r.cr.
  // This register is shared with the main emulation, see DSP.cpp
  // The engine has control over 0x0C07 of this reg.
  // Bits are defined in a struct in DSP.cpp.
  u16 control_reg = 0;
  u64 control_reg_init_code_clear_time = 0;

  u8 reg_stack_ptrs[4]{};
  u8 exceptions = 0;  // pending exceptions
  std::atomic<bool> external_interrupt_waiting = false;
  bool reset_dspjit_codespace = false;

  // DSP hardware stacks. They're mapped to a bunch of registers, such that writes
  // to them push and reads pop.
  // Let's make stack depth 32 for now, which is way more than what's needed.
  // The real DSP has different depths for the different stacks, but it would
  // be strange if any ucode relied on stack overflows since on the DSP, when
  // the stack overflows, you're screwed.
  u16 reg_stacks[4][DSP_STACK_DEPTH]{};

  // When state saving, all of the above can just be memcpy'd into the save state.
  // The below needs special handling.
  u16* iram = nullptr;
  u16* dram = nullptr;
  u16* irom = nullptr;
  u16* coef = nullptr;

private:
  auto& GetMailbox(Mailbox mailbox) { return m_mailbox[static_cast<u32>(mailbox)]; }
  const auto& GetMailbox(Mailbox mailbox) const { return m_mailbox[static_cast<u32>(mailbox)]; }

  void FreeMemoryPages();

  void DoDMA();
  const u8* DDMAIn(u16 dsp_addr, u32 addr, u32 size);
  const u8* DDMAOut(u16 dsp_addr, u32 addr, u32 size);
  const u8* IDMAIn(u16 dsp_addr, u32 addr, u32 size);
  const u8* IDMAOut(u16 dsp_addr, u32 addr, u32 size);

  u16 ReadIFXImpl(u16 address);

  // For debugging.
  u32 m_iram_crc = 0;
  u64 m_step_counter = 0;

  // Accelerator / DMA / other hardware registers. Not GPRs.
  std::array<u16, 256> m_ifx_regs{};

  std::unique_ptr<Accelerator> m_accelerator;
  std::array<std::atomic<u32>, 2> m_mailbox;
  DSPCore& m_dsp_core;
  Analyzer m_analyzer;
};

enum class State
{
  Stopped,
  Running,
  Stepping,
};

class DSPCore
{
public:
  DSPCore();
  ~DSPCore();

  DSPCore(const DSPCore&) = delete;
  DSPCore& operator=(const DSPCore&) = delete;

  DSPCore(DSPCore&&) = delete;
  DSPCore& operator=(DSPCore&&) = delete;

  // Initializes the DSP emulator using the provided options. Takes ownership of
  // all the pointers contained in the options structure.
  bool Initialize(const DSPInitOptions& opts);

  // Shuts down the DSP core and cleans up any necessary state.
  void Shutdown();

  // Delegates to JIT or interpreter as appropriate.
  // Handle state changes and stepping.
  int RunCycles(int cycles);

  // Steps the DSP by a single instruction.
  void Step();

  // Resets DSP state as if the reset exception vector has been taken.
  void Reset();

  // Clears the DSP instruction RAM.
  void ClearIRAM();

  // Dictates whether or not the DSP is currently stopped, running or stepping
  // through instructions.
  void SetState(State new_state);

  // Retrieves the current execution state of the DSP.
  State GetState() const;

  // Indicates that a particular exception has occurred
  // and sets a flag in the pending exception register.
  void SetException(ExceptionType exception);

  // Notify that an external interrupt is pending (used by thread mode)
  void SetExternalInterrupt(bool val);

  // Coming from the CPU
  void CheckExternalInterrupt();

  // Checks if any exceptions occurred an updates the DSP state as appropriate.
  bool CheckExceptions();

  // Reads the current value from a particular register.
  u16 ReadRegister(size_t reg) const;

  // Writes a value to a given register.
  void WriteRegister(size_t reg, u16 val);

  // Checks the value within a mailbox.
  u32 PeekMailbox(Mailbox mailbox) const;

  // Reads the low part of the specified mailbox register.
  u16 ReadMailboxLow(Mailbox mailbox);

  // Reads the high part of the specified mailbox register.
  u16 ReadMailboxHigh(Mailbox mailbox);

  // Writes to the low part of the mailbox register.
  void WriteMailboxLow(Mailbox mailbox, u16 value);

  // Writes to the high part of the mailbox register.
  void WriteMailboxHigh(Mailbox mailbox, u16 value);

  // Logs an IFX register read.
  void LogIFXRead(u16 address, u16 read_value);

  // Logs an IFX register write.
  void LogIFXWrite(u16 address, u16 written_value);

  // Logs a DMA operation
  void LogDMA(u16 control, u32 gc_address, u16 dsp_address, u16 length, const u8* data);

  // Whether or not the JIT has been created.
  bool IsJITCreated() const;

  // Writes or loads state for savestates.
  void DoState(PointerWrap& p);

  // Accessors for the DSP breakpoint facilities.
  DSPBreakpoints& BreakPoints() { return m_dsp_breakpoints; }
  const DSPBreakpoints& BreakPoints() const { return m_dsp_breakpoints; }

  SDSP& DSPState() { return m_dsp; }
  const SDSP& DSPState() const { return m_dsp; }

  Interpreter::Interpreter& GetInterpreter() { return *m_dsp_interpreter; }
  const Interpreter::Interpreter& GetInterpreter() const { return *m_dsp_interpreter; }

private:
  SDSP m_dsp;
  DSPBreakpoints m_dsp_breakpoints;
  State m_core_state = State::Stopped;
  std::unique_ptr<Interpreter::Interpreter> m_dsp_interpreter;
  std::unique_ptr<JIT::DSPEmitter> m_dsp_jit;
  std::unique_ptr<DSPCaptureLogger> m_dsp_cap;
  Common::Event m_step_event;
};
}  // namespace DSP
