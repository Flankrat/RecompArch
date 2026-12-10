# The DSP at the instruction level (LLE)

The GameCube's and Wii's audio DSP emulated instruction by instruction: its boot ROM and the
game's own microcode run as they are, instead of RecompArch's high-level versions of Nintendo's
AX and Zelda microcodes (`runtime/hw/dsp.cpp`). It is used for the games Dolphin runs with
`DSPHLE = False` (`runtime/dolphin_flags.h` `DF_DSP_LLE`); `RECOMP_DSP_LLE=1` (or `0`) turns it
on (or off) for any game, as a test aid.

## Where the code comes from

Everything under `Core/DSP/` is the Dolphin Emulator's DSP core and interpreter
(<https://github.com/dolphin-emu/dolphin>, `Source/Core/Core/DSP`, commit 44f6a70),
GPL-2.0-or-later, copyright the Dolphin Emulator Project and, for parts, Duddie & Tratax. Used here
under the GPL, version 2, as the rest of RecompArch. The files keep their copyright lines. Thanks
to the Dolphin team.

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
- `Core/DSP/DSPTables.cpp`: `std::format` for one `fmt::format`.
- `Core/DSP/DSPAccelerator.cpp`: includes `Common/MathUtil.h` itself.
- `Core/DSP/Jit/DSPEmitterBase.cpp`: makes no JIT (Dolphin's x64 DSP JIT isn't part of this
  port), so the DSP always runs in the interpreter, as Dolphin's "DSP LLE Interpreter" setting.

`Common/` holds small stand-ins for the Dolphin `Common` headers those files include (types, log
macros, assertions, page allocation, two hashes, an event, a do-nothing save-state writer, a
`BitField` for the accelerator's format register, `MathUtil::SaturatingCast`).

`aot/` is RecompArch's: the DSP's code recompiled ahead of time (`tools/dsp_recomp.py`,
`docs/fully-native.md`): `dsp_rom_aot.cpp`, generated from the free ROM, and `dsp_aot.cpp`, which
picks the recompiled program that matches the DSP's memory.

`dsp_lle.cpp` / `dsp_lle.h` are RecompArch's: what the DSP core asks of its host (memory, DMA,
the interrupt to the CPU), after Dolphin's `HW/DSPLLE/DSPHost.cpp`, and the CPU's side (the
mailboxes, the control register, the update slices), after `HW/DSPLLE/DSPLLE.cpp` and
`HW/DSP.cpp`. `runtime/hw/dsp.cpp` sends the DSP's registers here when it is in use.
