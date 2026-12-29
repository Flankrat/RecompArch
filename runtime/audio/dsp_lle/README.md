# The DSP at the instruction level (LLE)

The GameCube's and Wii's audio DSP emulated instruction by instruction: its boot ROM and the
game's own microcode run as they are, instead of RecompArch's high-level versions of Nintendo's
AX and Zelda microcodes (`runtime/hw/dsp.cpp`). It is used for the games Dolphin runs with
`DSPHLE = False` (`runtime/dolphin_flags.h` `DF_DSP_LLE`); `RECOMP_DSP_LLE=1` (or `0`) turns it
on (or off) for any game, as a test aid.

## Where the code comes from

Everything under `Core/DSP/` is the Dolphin Emulator's DSP core and interpreter
(<https://github.com/dolphin-emu/dolphin>, `Source/Core/Core/DSP`, commit 44f6a70),
GPL-2.0-or-later, copyright the Dolphin Emulator Project and, for parts, Duddie & Tratax. Its "or
later" lets it be part of RecompArch, which is GPL-3.0-or-later. The files keep their copyright
lines and their GPL-2.0-or-later licence line. Thanks to the Dolphin team.

`dsp_roms.inc` holds Dolphin's free DSP ROMs (`Data/Sys/GC/dsp_rom.bin`, `dsp_coef.bin`, the
"v0.4" ROM Dolphin's `VerifyRoms` knows), written by the Dolphin team to stand in for Nintendo's,
which are not distributed.

## What is changed from Dolphin's files

Only what it takes to build them without the rest of Dolphin; the emulation is Dolphin's:

- `Core/DSP/Interpreter/DSPInterpreter.cpp`: the control register's init-code timer reads the
  time base through `Host::TimeBase()` (Dolphin: its System object's `GetFakeTimeBase`), and no
  longer asks CoreTiming to check again sooner (`ForceExceptionCheck`).
- `Core/DSP/DSPHost.h`: `Host::TimeBase()` added for that.
- `Core/DSP/Interpreter/DSPInterpreter.cpp`: `Step` first offers the instruction to the DSP code
  recompiled ahead of time (`aot/dsp_aot.h` `Aot::Exec`; off unless the fully native mode or
  `RECOMP_DSP_AOT=1` turns it on), which runs these same handlers; otherwise it fetches and
  executes as before.
- `Core/DSP/Interpreter/DSPInt*.cpp`: their handlers moved unchanged into `.inl` files of the same
  names, marked `inline`, with the helpers of `DSPInterpreter.cpp` (`SetSRFlag` to `nop`) in
  `DSPIntHelpers.inl`; `DSPIntInline.h` includes them all and the `.cpp` files keep the out-of-line
  copies. So the recompiled DSP code inlines each handler with its instruction word known.
- `Core/DSP/DSPCore.h`: its constants, register numbers and `DSP_Regs` moved unchanged into
  `DSPCoreDefs.h` (included by it), which needs no C++ library headers.
- `Core/DSP/Interpreter/DSPInterpreter.h`: the write-back log is two plain arrays instead of
  `std::array`s, and the header includes no C++ library headers, so a game's library (built
  without one) can use it (`aot/dll_shim`).
- `DSPIntHelpers.inl` `GetMultiplyProduct`: the unsigned product is computed in unsigned
  arithmetic. Dolphin's `static_cast<u32>(a * b)` multiplies the two `u16`s as `int`s, which
  overflows (undefined behaviour) above 0xB504 x 0xB504; GCC and clang built it differently, and
  the recompiled code, built by another compiler than the program, gave other results for
  `MULX` with both `$ax.l` (found by the differential test). The 32-bit product is the same.
- `Core/DSP/DSPHost.h` / `DSPHWInterface.cpp` `IDMAIn`: `Host::CodeLoadedAt` (where in
  instruction RAM the code went, and how long it is) after `CodeLoaded`, for saving each microcode
  for the build and picking its recompiled version.
- `DSPIntHelpers.inl` under `AOT_NOTED_RESULTS` (only in recompiled code, `aot/dll_shim`): the
  status register's result bits are noted instead of worked out by each instruction, and the
  product is kept as one number after a multiplication; the same values when they are read.
- `Core/DSP/Interpreter/DSPInterpreter.cpp` `RunCycles`: the steps the recompiled code covers run
  through `Aot::Run`, each exactly as one `Step` (same steps, same order, same cycle count).
  `RunPieces` (RecompArch's) is several `RunCycles` in a row without stopping between them. `HandleLoop` is public for it
  (`DSPInterpreter.h`), and `DSPAnalyzer.h` (`CodeFlagsData`) and `DSPCore.h` (`StepCounterPtr`)
  give it the loop-end flags and the step counter.
- `Core/DSP/DSPHWInterface.cpp` `DoDMA`: a DMA longer than 0x4000 bytes is logged and left out
  instead of Dolphin's `std::exit(0)`, which ended the whole program, a game included.
- `Core/DSP/DSPTables.cpp`: `std::format` for one `fmt::format`.
- `Core/DSP/DSPAccelerator.cpp`: includes `Common/MathUtil.h` itself; `ReadSamples` and `SampleBlock`
  (RecompArch's) read many ADPCM samples in one loop for the native mixers.
- `Core/DSP/Jit/DSPEmitterBase.cpp`: makes no JIT (Dolphin's x64 DSP JIT isn't part of this
  port), so the DSP always runs in the interpreter, as Dolphin's "DSP LLE Interpreter" setting.

`Common/` holds small stand-ins for the Dolphin `Common` headers those files include (types, log
macros, assertions, page allocation, two hashes, an event, a do-nothing save-state writer, a
`BitField` for the accelerator's format register, `MathUtil::SaturatingCast`).

`aot/` is RecompArch's: the DSP's code recompiled ahead of time (`tools/dsp_recomp.py`,
`docs/fully-native.md`): `dsp_rom_aot.cpp`, generated from the free ROM, and `dsp_aot.cpp`, which
picks the recompiled program that matches the DSP's memory, including the microcode recompiled
into a game's library. Both are built against `aot/dll_shim` (an `SDSP` and
`DSPCore` that work on the program's DSP state through `aot/dsp_aot_view.h`'s `View`).

`dsp_lle.cpp` is adapted from Dolphin and keeps its copyright lines: what the DSP core asks of its
host (memory, DMA, the interrupt to the CPU), from `HW/DSPLLE/DSPHost.cpp`, with the DSP's external
memory from `HW/DSP.cpp` (`DSPManager::ReadARAM`, `WriteARAM`), and the CPU's side (the mailboxes, the
control register, the update slices), from `HW/DSPLLE/DSPLLE.cpp`; its header lists what is RecompArch's. `dsp_lle.h` is RecompArch's. `runtime/hw/dsp.cpp` sends the DSP's registers here when it is in use.
