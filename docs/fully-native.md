# Fully native mode (experimental)

The goal: a game built by RecompArch runs entirely as PC code made ahead of time from its disc,
seamlessly, with no interpreter and no emulated hardware layer in the way: the game's PowerPC code
(already recompiled), the audio DSP's programs, and the graphics calls. This page is the plan and
what was found when checking that it can be done. The setting is **Fully native (experimental)**
(Settings > System; `fully_native` in config.ini).

## Where things stand

| Part | Today | Fully native | Status |
|---|---|---|---|
| Game code (main.dol, modules) | recompiled; interpreter for what a build missed | recompiled, every build checked | **step 1 done** |
| Code reached while playing that a build missed | noted, interpreted, next build adds it | noted, game stops, next build adds it | **done** |
| Controllers, OS contexts | native (PPC_OVERRIDE) | same | done before |
| Audio DSP | native mixers (AX, JAudio) where the game's sound program has one; otherwise its microcode recompiled (or interpreted until a build has it) | the native sound layer (2b); the DSP's programs recompiled for the rest | **2b steps 1-4 done** (Dec 11 2026); recompiled programs: stages 1-4 done |
| Graphics | GPU command stream decoded as the game writes it | GX calls and command-port writes as native calls | planned |

## Targets

Native layers are written once against the runtime's own interfaces (the renderer's backends,
the audio output, the platform layer), never against one operating system, so a game made
native this way is native on every system RecompArch builds for: Windows and Linux first (the
priority), then Android. Nothing here may assume x86 or Direct3D.

## 0. The measure: native layers and the native report

The goal is a game as close to a PC port as the disc allows, worked out for every game by the
build. A layer of the console (graphics, video, sound, disc, controllers, memory card, OS) can be
made native for a game when its Nintendo SDK library is named in the game and no other code
touches that layer's hardware:

- **At build time**, `tools/native_layers.py` writes `out/<ID>/native_layers.txt` for every
  release: per layer the library functions named (`sdk_libs.txt`, eight decompiled reference
  games in `tools/data/sdk_lib_refs.json`, 2,443 functions), the functions outside the SDK that
  still read or write its hardware registers (a `lis` of 0xCC00/0xCD00 and a load or store into
  the layer's block), and for graphics the functions with GX's vertex writes compiled inline
  (the native layer's work list). "ready" or "blocked", with the reasons.
- **While playing**, the program counts every hardware register access per part of the console
  (`runtime/native_report.h`, from `hw/mmio.cpp`), the game code the interpreter ran and how
  the sound was made, and writes `native_report.txt` next to the installed game every 30 s and
  at the end. The next build reads it back into `native_layers.txt`, as it reads the code the
  interpreter ran from `recomp_discovered.txt`.
- **Lowered register accesses** (Dec 14 2026). A load or store of the game's own code whose base
  register the function built with `lis rX,0xCC00` (plus `addi`/`ori`/`mr`/an update form) on
  every way to it calls that block's accessor directly (`tools/recomp.py` hw_target, a forward
  constant pass per function; `ppc_context.h` `PPC_HW`, `hw/mmio.cpp` Lowered*) instead of the
  generic `mmio_read32` path, with the same steps (the staged pipe taken first, the trace, the
  DSP/AI register counts, the device). The generated code still compares the address with the
  one found and takes the generic path when they differ, so the result never changes. Counted
  on `lowered <block> <reads> <writes> <per second>` lines, no longer on `hw <block>`: Rogue
  Leader's and Rebel Strike's ARAM pagers (PI mask, DSP control) and Pokemon XD's FIFO pointer
  reads. Halfwords and words of 0xCC00xxxx only; the command port, the Wii's 0xCD space and the
  EFB stay generic. `RECOMP_NO_MMIO_LOWER=1` while generating (no lowering) or while playing
  (the lowered calls take the generic path).

A native function does its work only when the game's copy is a build it knows. A known build is a
`CodeShape` (`runtime/cpu/code_shape.h`; `tools/code_shape.py` for naming functions at build time):
the function's length, which words differ from game to game and in what way (a call's target, half
of an address, a small-data offset), and a hash of all the rest. The variables and calls the
native needs are then read from the game's own copy. The sources hold no game code
(`tools/tests/test_no_game_code.py`).

The scan sees the SDK's register pointers too (GX keeps `__cpReg` / `__peReg` in globals set in
GXInit), and an unnamed function between two named functions of one library counts as that
library's (the linker keeps a library together; small helpers such as GXClearGPMetric have
code too common to key). Code that isn't any layer's doesn't block one: the debugger link and
debug kernels Nintendo's SDK and CodeWarrior link in (DB/DBG, Odemu, AmcExi2, HIO, MetroTRK:
named, with at most 4 unnamed helpers between two of theirs), SN Systems' ProDG debug kernel,
which third-party games built with ProDG carry in their retail program (`sn_kernel`: found by
its strings, "Waiting for SN Debugger" and "snPause()", the state block its code keeps in r31,
the command and link-driver tables after its strings, and the helpers only it reaches; OSInit
calls its init, which finds no debugger and stays idle), and code nothing reaches
(`unreferenced`: no call, branch, address built or pointer in the data). And a library's own
static helpers the pack can't name at the end of its run, where `between_named` doesn't see
them (`library_helpers`: only that library's code calls it, nothing points at it, and one of
the 4 functions on either side is that library's; SI's CompleteTransfer had blocked every Wii
game's controllers). Also:
- a library's own functions in a different build of its SDK, unnamed but next to its named
  ones and touching only its hardware (`hardware_neighbours`: GX's performance counters after
  GXClearGPMetric in Batman Begins, TimeSplitters, Excite Truck, Pokemon XD), unless they draw
  (call GXBegin or GXCallDisplayList: then they are the game drawing next to a lookalike);
- reads alone don't block a layer, only writes: a read of a register the runtime keeps as the
  hardware would can't put the library's own picture of the hardware out of step (Pokemon XD
  reads the CPU FIFO's write pointer, Batman Begins' font code the video cable status). Not
  the DSP's: reading its mailbox takes the mail. `native_layers.txt` lists them apart;
- `between_named` counts at most 100 unnamed functions between two of a layer's library as
  its helpers (`LAYER_GAP`; the real ones run to 83): Clone Wars had 916 of its own between
  OSInitMutex and a lookalike OSSetSaveRegion, Melee 205 between OSGetSaveRegion and
  OSReport_PrintSpaces, and their drawing code among them counted as the OS's;
- GX pipe writes in a function only counted as another library's by position are the game
  drawing (the graphics layer's work list), not a block;
- `OSFatal` is named by its calls (__OSStopAudioSystem and OSSwitchFiber; `_by_calls`), so its
  static helpers count as the OS's (Enter the Matrix's ConfigureVideo sets the video clock).
- the registers the runtime keeps only in its hardware state, which every native function reads
  afresh, don't block a layer (`SHARED_REGS`: the interrupt controller's cause and mask, the
  DSP's control register): game code acknowledging or masking an interrupt there does what the
  library would (Animal Crossing's own DSP interrupt handler, Rogue Leader's own dispatcher);
- the EXI's channel 2 is no layer's (`EXI2`): it has no memory card slot, only debugging
  hardware (Rogue Squadron III's SN link driver).
Dec 12 2026, with all of these: every layer ready in all 38 games built. Before these rules, with the helpers rule: 26 games, graphics 30. Before
the helpers rule (pack of
2,443 functions, with these): the OS layer is ready in 36 of the 38 games built (Rogue Leader's
own interrupt code and Rogue Squadron III's link driver, whose table the kernel's strings
don't lead to, are the two), Spider-Man 2 every layer, Call of Duty all but graphics and
sound, Batman Begins all but graphics and video. Dec 10 2026 (516526d, pack of 2,034 functions): Super Mario Sunshine
has graphics, video, sound, disc, controllers and OS "ready" (memory card blocked by 2
functions), Brawl all but controllers (1 function). A layer that is made native gets its own check added here. TTYD's
report shows what to aim at: 650,000 command-port writes and 500,000 pixel-engine reads a
second.

OS functions that read hardware, natively (`runtime/kernel/native_os.cpp`, Dec 12 2026):
`OSGetResetButtonState`, which games call every frame or in a loop (Teenage Mutant Ninja Turtles
2 about 33 million reads of the PI's interrupt cause register in a 45 s boot, Batman: Dark
Tomorrow 4 million, 4x4 Evolution 2 and Timesplitters 1 million each). The SDK's code is the
same in the 21 GameCube games seen but for small-data offsets, call targets and the
game-choice mask (toolbox `fn_shapes.py` groups games by a function's code); it is checked word
for word, and its statics stay in the game's small data. Those reads are now 0. The first SDK
calls it `OSGetResetSwitchState` (the same debounce without the game-choice timer; Luigi's
Mansion, Pikmin), natively too: Pikmin's PI reads 99 a second to 41, Luigi's Mansion's to 0.
The Wii SDK's `OSGetResetSwitchState` reads no hardware and stays the game's.

`GXClearGPMetric` (`runtime/gx/native_gx.cpp`): four words, `__cpReg[2] = 4` (the command
processor's clear register), which Thousand-Year Door calls every frame (57 CP writes a second,
now 0; Brawl and Excite Truck too). Done natively only while its small-data word holds the CP's
register base, so a lookalike stays the game's code. The other performance counter functions
games call every frame, natively the same way (named by their code, `tools/sdk_libs.py` EXACT):
`GXReadPixMetric`, `GXReadMemMetric`, `GXReadVCacheMetric` (each counter two registers, read
high, low, high until the high half holds still) and `GXClearMemMetric`. Batman Begins' memory
interface reads 2,188 a second to 0 and pixel engine 788 to 0, TimeSplitters Future Perfect's
pixel engine 439 to 0. `GXReadGPMetric` (Batman Begins, every frame) reads the command
processor's four counters and works out the two metrics the game set with `GXSetGPMetric`
the way the SDK's own table does (its CP reads to 0).

The CPU's EFB accesses, `GXPokeARGB`, `GXPokeZ`, `GXPeekARGB`, `GXPeekZ` (`native_gx.cpp`, Dec 14
2026; named by their code, the same in every GameCube build of the hub; given whatever the
graphics layer's state, `tools/native_layers.py` EFB_ACCESSORS): the EFB address built as their
words build it, then straight to the renderer's `EFB_Write32` / `EFB_Read32` instead of the
hardware register dispatch. 4x4 Evolution 2 blacks its "Licensed by Nintendo" screen pixel by pixel through
`GXPokeARGB` (its own fn_80135DD4: x 0-511, y 0-447, 229,376 calls a frame, 58 million in a
boot: "hw EFB" 1.25-1.84 million writes a second). The renderer keeps the game thread's pokes in
a batch without a lock (`gx/renderer.cpp` EFB_Write32; a lock per poke was most of their cost)
and hands them to the GX thread when the batch is full and before the game thread hands it
commands or writes a register (`EFB_FlushPokes`: gx_fifo.cpp Gather, hw/mmio.cpp), so a draw or
copy sent after the pokes still finds them, as Dolphin merges its queued pokes and draws them
before the next use of the EFB (VideoCommon AsyncRequests, FramebufferManager::PokeEFB). Games
that poke from their own code (no SDK call) still go through the dispatch, but get the batching.
Where the time goes there (Dec 15 2026, sampled with the toolbox's `perf/thread_sample.py`): the
"Licensed by Nintendo" screen (fn_80135DD4, ~3.5 s) already runs at 60 fps, its game thread ~73%
idle. The 13-15 fps screen after it is Universal Interactive's logo (fn_800688D8, 0x50000 time
units, ~5.9 s): every frame it reads `universallogo`'s 640x480 paletted picture from the disc
again and scales it to 512 x 448 bilinearly in the game's own code (floats per channel, six
`__cvt_fp2unsigned` calls a pixel) before poking each pixel. That code is ~70% of the game
thread; the pokes (natives, staging, batches) ~3%; the GX thread ~4 ms a frame. The picture is
the same every frame and the screen lasts a fixed time, so only the frame rate shows it (an
estimate, not measured: ~340 guest instructions a pixel, 78 million a frame, would be a few
frames a second on a GameCube too). `RECOMP_EFB_TIMING=1` logs the pokes'
own cost once a second (gx/renderer.cpp).

`DVDCheckDisk` (`runtime/hw/native_dvd.cpp`, 15 games): the drive's state the SDK way, and for
the states where it looks at the lid, the DI cover register straight from the runtime's drive
(Batman Begins' DI 87 accesses a second to 0).

The memory card layer's EXI library, natively (`runtime/hw/native_exi.cpp`, Dec 14 2026):
`__EXIProbe` (CARDProbe's slot check, which save screens call in a loop: Super Mario Sunshine
30,000 times a second), and the transfers every card, clock and SRAM access goes through:
`EXISelect`, `EXIImm`, `EXIDma`, `EXISync`, `EXIDeselect`. They reach the runtime's EXI devices
directly, keep their state in the game's own `Ecb[]` and call the game's OS for interrupts. The
transfer functions are the GameCube SDK's three builds (`native_exi_sdk.inc`, 25 games, checked
by hash; the first SDK's `Ecb[]` entries are 56 bytes, the later ones 64). EXI accesses a
second: Thousand-Year Door 1,700 to 188, Pikmin 2,400 to 522 (then 234), Melee 2,000 to 212,
TimeSplitters Future Perfect 2,200 to 228. The first SDK has no `__EXIProbe`: its `EXIProbe` does
the same check itself (56-byte `Ecb[]` entries, no ID time), natively too (Rogue Leader, Pikmin,
Luigi's Mansion): Rogue Leader 1,600 to 612. The Wii SDK's builds of all six (Dec 15 2026; two
builds, 17 programs; the same steps with the registers at 0xCD006800, `Ecb[]` addressed with
lis/addi and the calls at other words, which each shape lists) natively too: on the Wii they are
the IPL ROM and clock reads (`__OSReadROM`'s font), Xenoblade Chronicles' 1,100 EXI and 196 DI
config register accesses in a 47 s boot (EXISync's USB adapter check), Excite Truck's and Super
Paper Mario's 560 and 100.

The video layer's retrace interrupt, natively (`runtime/hw/native_vi.cpp`, Dec 14 2026):
`__VIRetraceHandler` (acknowledge the display interrupts, count the retrace, the game's
callbacks, the changed VI registers written from the library's shadow copy, VIWaitForRetrace's
threads woken) and `getCurrentFieldEvenOdd`, for the GameCube SDK's three builds (22 games).
VI accesses a second: Thousand-Year Door 585 to 58, the other GameCube games of the sweep 1-58
(Pokemon XD's 408 are its own VI reads). The Wii SDK's handler (515 words, two builds, 8 games:
also the screen saver's dimming state, the cable status, queued settings) natively too: Brawl
678 to 58, Super Paper Mario 858 to 56, Donkey Kong Country Returns 842 to 219. A fourth
GameCube build (a 2002 one: the 2001-2002 handler with the 2003 one's third copy after the
flush) in Enter the Matrix, Batman: Dark Tomorrow and the Ocarina of Time MultiPack disc:
413 and 422 to 1, the MultiPack's menu 596 to 319 (the rest is its interpreted emulator DOL).
Excite Truck's early Wii SDK build (467 words, only that game in the hub: the same steps as the
later Wii builds, a smaller block, fixed screen saver times, seven queued-setting helpers) has
its own path, `RetraceWiiEarly` (the game's handler read the VI 865 times a second).

The disc layer's low level, natively (`runtime/hw/native_dvd.cpp`, Dec 14 2026): dvdlow.c's
`Read` (the DI read command, its DMA and its timeout alarm; one build in 21 GameCube games) and
`__DVDInterruptHandler` (the status and cover registers acknowledged, the command list's next
command, the library's callback; three builds, 23 games). `Read` and `getCurrentFieldEvenOdd`
are static functions whose names have no library prefix: `tools/sdk_libs.py` names them by their
code (EXACT) and `tools/native_layers.py` LAYER_STATICS gives them their library's layer. DI
accesses a second: Thousand-Year Door 554 to 172, TimeSplitters Future Perfect 1,416 to 442,
Rebel Strike 5,000 to 1,600, Sunshine 512 to 159, Pokemon XD 268 to 83. `DVDLowRead` (the
length register, the current read noted, then `Read` or the drive workaround's first
`DoJustRead`; its split and delayed reads stay the game's; one build in 25 games) natively too:
Rebel Strike 1,600 to 1,188, Melee 640 to 580.

The controllers layer's serial interface, natively (`runtime/hw/native_si.cpp`, Dec 14 2026):
`SIInterruptHandler` with its `CompleteTransfer` (a transfer's answer, the next queued packet,
the callback, a busy port's type asked again; the polled input and the RDST handlers),
`__SITransfer` and `SIGetResponseRaw`, the 2003-2005 SDK's (16 GameCube games). SI accesses a
second: Pokemon XD 5,273 to 59 (it probes its empty ports), Rebel Strike 1,525 to 56. The
2001-2002 SDK's builds too (Melee, Sunshine, Star Fox Adventures, Animal Crossing, Clone Wars,
4x4 Evolution 2): the same code with the library's Si block 68 bytes further on, so the native
code takes them with its base moved back; 4x4 Evolution 2 (which asks its ports' types all the
time) 1,732 to 0. The Wii SDK's `SIInterruptHandler`, `CompleteTransfer` and `__SITransfer` (Dec
15 2026; two builds, 17 programs, `native_si_wii.inc`): the same steps, the Si block starting at
its channel field with one more word before the types, the packets block laid out otherwise, and
SIGetResponseRaw's work done inside the handler; their port type checks were the last SI
accesses of the Wii games (Black Knight 93, Super Paper Mario 106 in a 47 s boot).

The Wii's IOS link, natively (`runtime/hw/native_ipc.cpp`, Dec 14 2026): the IPC library's
register accessors `IPCReadReg` / `IPCWriteReg` (named by their 4 words, `tools/sdk_libs.py`
EXACT, and given in every Wii game: `tools/native_layers.py` REGISTER_ACCESSORS, as an accessor
keeps no picture of the hardware). IOS link accesses a second: Brawl 15,000 to 2,100, Donkey
Kong Country Returns 2,500 to 520, Mario Kart Wii 1,300 to 375. The library's two interrupt
handlers, IPCInterruptHandler and IpcReplyHandler, natively too (Brawl's build; they
acknowledge each reply with a store of their own to 0xCD000030): Brawl 2,122 to 229, Mario Kart
Wii 375 to 235. The later IPCInterruptHandler build (Super Paper Mario, Zero Gravity, Excite
Truck: it also notes a reboot request as it sends it) natively too, so every Wii game of the
sweep is at about 236 a second; none of those come from a game function the register trace sees.
Donkey Kong Country Returns' later builds of both handlers (a 48-entry request queue; the
acknowledgement's two lis swapped) natively too: 520 to 229. Xenoblade Chronicles'
IPCInterruptHandler (Dec 15 2026: Brawl's steps, scheduled otherwise; the pack's hash didn't name
it, so it ran the game's code, 420 acknowledgements in a 47 s boot) named by EXACT and natively
too. And the Wii SDK's `VIGetNextField`
(the beam's position read from the VI itself; 11 games): its VI 227 to 55.

The OS library's reset code and the rest of the FIFO saving, natively (Dec 14 2026):
`OSGetResetCode` (`runtime/kernel/native_os.cpp`: the reset register, which games poll; three builds,
35 games) and `__GXSaveCPUFifoAux` in its two other builds (`runtime/gx/native_gx.cpp`:
Thousand-Year Door's, the same code with other registers, and the first SDK's, which calls its
GXFlush itself). Accesses a second: Thousand-Year Door PI 477 to 60 and CP 297 to 57, Pikmin PI
346 to 99 and CP 164 to 0. `EXIClearInterrupts` (one build, 25 games) natively too: Rogue Leader's
EXI 612 to 72.
The EXI library's interrupt handlers, `EXIIntrruptHandler` and `TCIntrruptHandler` (the
2003-2005 SDK's build, 16 games; the transfer handler copies an immediate read's bytes and runs
the callback with the SDK's exception context): Thousand-Year Door's EXI 189 to 0, Pokemon XD and
Rebel Strike to 0.
Then the other builds of both (Melee's, the 2002 SDK's, the first SDK's without the context,
the Wii SDK's): every GameCube game of the sweep at 0 EXI accesses a second while playing. The
2001-2002 SDKs' `Read` (its epilogue scheduled otherwise) and dvd.c's `stateBusy` for its reads
(the cover register touched, the next piece worked out and started with DVDLowRead; the other
commands stay the game's, told apart through its own jump table; Rebel Strike's command blocks
are in its virtual memory, reached through its page table): DI accesses a second Rebel Strike
1,184 to 398, Melee 580 to 65, Rogue Leader 474 to 53. What Rebel Strike has left is
cbForStateBusy reading the length register once per piece.
The streaming audio's status requests (stateBusy's commands 9-12 and `DVDLowRequestAudioStatus`,
which games that stream their music from the disc make every few frames), Thousand-Year Door's
stateBusy (a 17th command) and Star Fox Adventures' `__DVDInterruptHandler` (the code analysis
splits that function, so it wasn't named): Star Fox Adventures 424 to 68, Thousand-Year Door 129
to 43.
Then dvd.c's `cbForStateBusy` for its common cases (a read's next piece or its end, the audio
status's result; errors, cancels and the rare commands stay the game's; three builds): every
GameCube game of the sweep at 0-1 DI accesses a second while playing. And the Wii VI library's
`__VISendI2CData`, which bit-bangs I2C to the AV encoder over the Hollywood GPIO with busy-waits
between edges: the runtime has no encoder on that bus, so natively only its end state is made (the
lines it leaves, its two flags); the ~230 accesses a second every Wii game had left are gone.
Luigi's Mansion was the one GameCube game left (144 DI accesses a second): its `Read` and
`__DVDInterruptHandler` are the first SDK's build (no StopAtNextInt, and the handler cancels a
second alarm of the library's block, at +0x90, after the timeout). Both are taken now: 0.

## 1. Game code: nothing left out

`tools/coverage.py` measures, on every build (`out/<ID>/coverage.txt`), whether any code is left
out: every non-zero code word must be inside a recompiled function, every address the interpreter
ran while playing (`recomp_discovered.txt`) must be a function start, and no return point may be
left to the interpreter. It also lists jumps through a register whose target is only known while
playing. With the setting on, the build stops when coverage isn't complete
(`build_game_code.py --native`, or `fully_native` in the game's config.ini), and while playing the
game waits while what it reached is compiled (below) instead of interpreting its own code; only
if that can't be compiled does it stop (`runtime/cpu/cpu.cpp` `NativeMiss`). Either way
the address is noted first, so **what one player runs into is in every later build**, as it
already is for the usual builds.

Found (Dec 10 2026), ten built-in games: 0 code words outside functions, 0 interpreted addresses
left, at most one dynamic jump each (the SDK's `Run()`, which jumps to a program's entry point).

Code modules recompiled for any load address (`.rel`, `tools/rel_modules.py`) are in the same
report: each module's code words, at its stand-in address (its data between code sections left
out), the entries the interpreter found into the middle of a module's functions while playing,
and the module files that didn't link (those run in the interpreter, so the fully native build
stops on them too). Brawl (Dec 10 2026): 126 modules (Project+: 255), 2.9 million code words, all
in functions, none left unlinked.

Modules that always load at one place (`tools/modules.py`: a release's one `.rel` or `.rso`
module, or several sharing one place like Thousand-Year Door's areas) are in the report too,
with the addresses the interpreter ran inside them. Dec 10 2026: Thousand-Year Door 29 modules,
Zero Gravity, Black Knight (`.rso`) and Super Paper Mario one each, all code in functions.

Return points reached by longjmp-like jumps (a game's own context switch going on in the middle
of a function) run recompiled too since 2edbdb1: each one the game was seen to reach is noted
("return" in `recomp_discovered.txt`) and gets a continuation, the function's code entered at
that instruction; the program runs it, then each caller's continuation up the call chain
(`runtime/cpu/cpu.cpp` Cpu_RunFromReturnPoint). Star Wars: The Clone Wars, whose main thread
used to run interpreted for the rest of the game, now interprets nothing.

**Compiled while playing** (Dec 11 2026, `runtime/cpu/hot_code.cpp`, `tools/hot_entry.py`).
Until then a place the build made no way into (a return point no player had reached yet, a jump
through a register or a function pointer into the middle of a function) ran in the interpreter
until the game's code was built again. Now the program compiles that function, entered at that
address, into a small library of its own in the background, with the build kit it already has
for building games (the PC's and the phone's): the release's analysis as the last build left it,
the function's code generated as the build would (a continuation's goto at the address), its
calls to other functions through the program's lookup by address, the runtime's overrides
filled in by name (`runtime/cpu/hot_dll_support.cpp`, `PPC_HOT_DLL`), the build's own compiler
flags. The interpreter runs the place meanwhile, and goes back into recompiled code where it can:
at a loop's head or a return into main.dol's code that has a piece (`interpreter.cpp`
`INTERP_ESCAPE`), so a main loop resumed by a longjmp-like jump doesn't stay interpreted. In the
fully native mode the game waits for the piece instead. Pieces are kept in the game's build
folder (`hot/<the library's stamp>/`) for the next session, until the game's code is built again,
which then has those places itself (they are still noted). Star Wars: The Clone Wars with its
build's continuations left out (`RECOMP_NO_CONTINUATIONS=1`, a test aid): each return point
compiled in ~0.75 s while playing, then 0 instructions interpreted, also in the fully native mode
(a 0.7 s wait each, once). Code modules too (Dec 11 2026): an address in a recompiled module
linked now (`cpu.cpp` `Cpu_ModuleAt`: a module that always loads at one place, or one recompiled
for any load address at its stand-in address) gets that module's function compiled the same way
(`tools/hot_entry.py --module`; calls into the module's own functions are its stand-in address
plus where the game linked it), kept per module, since several take turns at one place. Return
points inside modules and the interpreter's way back into module code are not covered yet.

**Code a game loads its own way** (Dec 14 2026, `hot_code.h` `HotCode_FindLoaded`,
`tools/hot_entry.py --image`). Rogue Leader and Rebel Strike load most of their game code from
the disc themselves (packed, not as SDK modules) and call it through a pointer; it was the most
code still interpreted anywhere (Rebel Strike 25.5 million instructions in a 40 s boot, Rogue
Leader 5.4 million). A call into RAM that is no known code now compiles the function there from
its bytes as they are in memory: the program writes a window of RAM around it next to the piece,
the build kit finds the functions in it from that address (`analyze.py`) and compiles the one
entered, together with every function of the loaded code it goes on into without a call (a
branch, or falling through into the next one: reached through the lookup they would run in the
interpreter with the wrong return). The piece records the range of those functions and a hash
of their bytes, and is used only while the code in memory is still those bytes (checked on each
call: a game that loads other code at the same place gets a piece for that too, up to four
versions of one place; past that the place stays interpreted). Rebel Strike after two sessions
of compiling: 15,000 instructions interpreted in the third instead of 25.5 million; Rogue Leader
0.8 million instead of 5.4 million after two, the rest compiling. Code a game generates or
patches over and over (Project+'s code handler, a cheat) stays interpreted.

Carried over rebuilds (Dec 14 2026, `tools/build_game_code.py` `carry_loaded_code`). Pieces sit
in a folder named after the build's library stamp, so every rebuild of the game code used to
start them over (Rebel Strike 14 million interpreted again in the first session after a
rebuild). The game code build now takes the newest window image of every loaded-code piece from
the older folders and compiles those pieces again into the new folder ahead of time, several at
once; the first session after a rebuild runs none of that code interpreted (Rebel Strike 15.2
million to 0, Rogue Leader 4.9 million to 0, the Ocarina multi pack 11.8 million to 6,000). The
program also compiles pieces on up to three threads (a quarter of the cores) instead of one, so
a burst of new code is done sooner.

The disc's apploader, ahead of time (Dec 15 2026, `tools/disc_loader.py`, `tools/build_game_code.py`
`disc_loader_code`). A game with several programs on its disc starts the next one as the console
boots a disc (OSExec / `__OSBootDol`): it loads `sys/apploader.img` to 81200000 and runs it. An
apploader from SDK 2004 on carries a trailer, a whole DOL right after its body, that does the
loading at its own addresses (Call of Duty 2: Big Red One 81300000, Metroid Prime Trilogy
81330000; 500 to 700 functions). Neither is any program's code, so the first level load of Call
of Duty 2 interpreted 48 million instructions of it (45 million in one copy loop of the trailer,
as the interpreter doesn't leave a call it is in once the piece is ready). The build now reads the
apploader from the disc (header: entry, body size, trailer size; the trailer parsed as a DOL),
lays it out as it is once loaded, finds its functions (the analysis from both entries, plus the
code addresses its code builds with `lis`/`addi`: the apploader hands out init/main/close that
way) and compiles a piece for each, and for every address those pieces call through the lookup
there, named `disc_L<id of that picture of memory>_<address>`. The apploader's entry and its
init/main/close don't return: they jump (`lis r5,0x8130; addi r5,r5,-0x80; mtlr r5; blr`) to a
stub the entry copies just below the trailer (812FFF80; 8132FF80 on the Wii), which flushes the
instruction cache over the apploader (a 32768-round `icbi` loop), pops their frame and returns to
their caller. The interpreter ran it each time (`ppc_lr_jump`: half a million instructions in
Call of Duty 2, 1.8 million in Metroid Prime Trilogy, whose fully native mode sat at 0 fps on
it). `disc_loader.py` `find_stub` finds it (the one place outside the apploader those jumps go,
and the body's bytes the code makes the addresses of that end popping that frame), and puts it
in the picture there, so it gets a piece too. The runtime (`hot_code.cpp` `FindDiscPiece`) knows
these pieces by their address alone, whichever of the disc's programs runs the apploader, and
uses one only while the bytes of the functions it compiled are, in memory now, the ones it was
compiled from (the range and hash it records, as any loaded-code piece): not by the hash of the
256 bytes at the address, which past the stub are whatever was in memory. They are used where no
piece can be compiled too. A jump through lr (`cpu.cpp` `GoOnAt`, for `ppc_lr_jump` and a
loaded-code piece that ends in one) now runs a ready loaded-code piece there (never asks for
one: such a jump also starts a program just loaded), and while another recompiled program of
the disc is in main.dol's place (Call of Duty 2's levels start the next level the same way)
the disc's pieces are used too, and since Dec 28 2026 other loaded code gets pieces there as it does
while main.dol runs. Only for releases with other programs on the disc (tools/regions.py `Executable`); also
made for a library built before (a build that finds the code unchanged), and a piece that
doesn't compile isn't tried again for the same library.

A jump through the link register (Dec 14 2026, `tools/recomp.py` `is_code_jump`). The Ocarina
multi pack's loader for the next program (8130064C) wipes 4 MB of RAM, then jumps to the entry
with `mtlr r31; blr`. Compiled as a return, the jump went back into wiped memory (illegal
instruction 00000000 after the reset). A `blr` right after `mtlr` is now a jump into the game's
code when the function has no `mflr` before it and a `sync; isync` comes before the `mtlr` with
no call in between (the SDK's way of making sure freshly copied code is seen); a function's real
return (`lwz r0; mtlr r0; blr`) does not look like that.

A disc's other programs natively too (Dec 14 2026). The multi pack's Ocarina of Time (the
program `zlj_f` its menu starts) has its own copy of the 2002 SDK, but got only the dozen names
the SDK finder gives another program, so all of it ran against the hardware: DSP 378,000
accesses a second, EXI 143,000, DI 10,000, PI 11,000. The build now names its libraries and
checks its native layers like a release's own (`tools/build_generated.py` `native_layers_for`:
518 functions, every layer ready), and the natives keep what they found about the game's code
per program: in a `native_*.cpp` file (`#define PPC_OVERRIDE_MODE PER_PROGRAM`,
`runtime/game_addrs.h`) each file's state outside its overrides (`ON_PROGRAM_SWITCH`) and an
override body's own statics (`PROGRAM_STATICS`) are reset when another program takes over, so
they are looked up again there. (Until Dec 15 2026 a body was a template on the program, four
copies of each native, and a fifth program ran the game's own code: Call of Duty 2: Big Red One
has 14 level programs, `files/<level>.dol`, besides `frontend.dol`, which is main.dol.) Without that, the menu's
addresses were called from the new program (its `OSDisableInterrupts` at 800111FC, the middle
of a function in Ocarina). Now, after the switch: DSP 5 a second, EXI 1, DI 6, PI 2, nothing
interpreted, 60 fps.

## 2. Audio: recompile the DSP's programs

Every game's sound is a small program (a few KB) the game uploads to the DSP. There are a few
dozen of them across all games: Nintendo's AX, the JAudio/Zelda family, MusyX, a few custom
ones, plus the DSP's boot ROM (we ship Dolphin's free one). Recompiling those programs ahead of
time gives every engine at once, as accurate as running the real program, at native speed, with
no per-engine high-level reimplementation.

Why it is feasible: the programs are small, fixed per checksum, and their instruction set is
fully specified by the DSP interpreter we ship (`runtime/audio/dsp_lle`, Dolphin's), as
`interpreter.cpp` specifies the PowerPC's for `tools/recomp.py`. Dolphin itself had an x64 DSP
JIT that compiled these programs block by block, so block compilation with the DSP's hardware
loops, interrupts and DMA is proven. What a static version needs: code identified by checksum
(the instruction RAM is only written by DMA, and every load goes through `DSPHost CodeLoaded`),
an interrupt check between instructions as the interpreter does, the hardware loop ends (known
statically, `DSPAnalyzer`), and step counting for timing.

Stages:

1. **Decoded ahead of time** (done for the ROM): `tools/dsp_recomp.py` decodes every
   instruction at build time, using the interpreter's own tables, into direct calls of the
   interpreter's handlers with the instruction word as a constant
   (`runtime/audio/dsp_lle/aot/`). `Interpreter::Step` runs an address through it when the
   program covers it and the DSP's memory holds the code it was made from (CRC-32), else
   interprets as before. Checked bit for bit against the interpreter
   (toolbox `dsp/dsp_aot_test`): 32,656 single instructions from random states and a
   2,000,000-step run from reset, 0 differences, every step recompiled. Super Mario Sunshine
   plays with it (DSP LLE + `RECOMP_DSP_AOT=1`), sound without underruns.
2. **Inline semantics** (done, Dec 10 2026): the interpreter's handlers and helpers are inline
   definitions (Dolphin's code unchanged, moved to `.inl` files and marked inline:
   `Interpreter/DSPIntInline.h`), so the compiler inlines each into its case with the
   instruction word known. For a game's library, which is built without the C++ library and
   can't call the program, `tools/dsp_recomp.py` builds the same handlers against
   `aot/dll_shim`: an `SDSP`/`DSPCore` that work on the program's DSP state through a `View`
   of plain pointers (`aot/dsp_aot_view.h`), with only the hardware registers and an
   instruction's size as calls back into the program. The differential test caught one real
   difference this way: Dolphin multiplies two u16s as ints in MULX's unsigned case, which
   overflows (undefined) and GCC and clang built differently; fixed in unsigned arithmetic.
   Super Mario Sunshine's microcode (3,696 words): 28,648 random single steps each way, 0
   differences.
3. **Blocks** (done, Dec 22 2026; item 8): straight-line runs without going back to a
   dispatcher, the interrupt and loop checks only where they can matter.
4. **Microcode from the games** (done, Dec 10 2026): each microcode a game uploads is saved by
   its CRC-32 in the install (`dsp_ucode/<crc>_<address>.bin`, `runtime/audio/dsp_ucode_store.h`;
   both the high-level path and the instruction-level one save), the next build recompiles it
   into the game's library (`tools/build_generated.py dsp_microcode` -> `generated/<game>/dsp/`,
   built against the shim by `tools/build_game_dll.py`), which lists it
   (`RecompGame_DspPrograms`), and the program registers it when it loads the library
   (`runtime/cpu/game_dll.cpp`). Microcode with no recompiled version yet runs in the DSP
   interpreter, logged, and is in the next build. The fully native setting runs every game's DSP
   at the instruction level (`main.cpp`). Super Mario Sunshine plays with its microcode
   recompiled from its own library.
   Microcode is also found in main.dol at build time (done, 1ab2b47:
   `tools/dsp_recomp.py find_microcode`, by its exception-vector table; programs made from up
   to a whole instruction RAM match the part a game uploads), so a game's first run has it.
   Checked by A/B: Super Mario Sunshine's TAS gives the same audio peaks, status line by status
   line, with the recompiled microcode and with the DSP interpreter.
5. **Runs of steps** (stage 3, done, 2737ef2): `<name>_Run` runs instructions in a row, each
   exactly as one `Interpreter::Step` (exceptions, step counter, loop ends by the analyzer's
   flags), used by `RunCycles` in its 200-step stretches. Checked by `dsp_aot_test` tests 5-7
   (RunCycles from reset, Sunshine's microcode booted by the ROM, 64-step runs from random
   states): 0 differences. The per-instruction checks are made only where they can change
   (16b772a), and every handler call is inlined (70b46eb: clang's `[[clang::always_inline]]`),
   so each instruction's register numbers and immediates are constants in its code, as a JIT
   would have them: before that clang called the handlers out of line (8,082 calls in
   Sunshine's microcode) and the runs were no faster than the interpreter. In Sunshine the DSP's
   share of the game thread went from about 10% (interpreter) to under 1%.
6. **The default** (b15f03e; the setting was removed Dec 11 2026, when the native mixers came
   first, section 2b): System > "Recompiled sound" (on) ran the game's own microcode,
   recompiled, whenever its build has it; one the build doesn't have runs in the interpreter
   and is saved for the next build. Two runtime fixes made the DSP at the instruction level
   cheap enough for that: the OS idle loop sleeps after an interrupt that readies no thread
   (5d70189; it spun on a core between interrupts), and the DSP's event every 26 us is a lazy
   scheduler event that no longer keeps the timer thread spinning; the DSP is given the guest
   time it is owed when it runs, before the audio interface reads a buffer and when the CPU
   polls a mailbox. Sunshine's TAS: 206 s of CPU before, 38 s now (high-level audio: 26 s).
   Audio: interpreted vs recompiled, sample correlation median 1.000.
7. **Cheaper and off the game's thread** (Dec 11 2026). `native_report.txt`'s `dsp` line
   ends with `run-ms`, the host time spent running the DSP: the number to compare, since a
   game's own CPU time varies by about a second between identical runs. Brawl's 70 s boot run
   (about 272 M DSP steps) went from 2.63 s to 1.75 s of DSP time:
   * idle skipping in the recompiled runs, as Dolphin's DSP JIT does it (c2323c6), every step
     of a slice through them (487de2b; Dolphin's interpreter loop ran the first 16 one Step at
     a time, half the DSP's time in Sunshine), with idle-loop signatures for JAudio's DRAM-word
     wait loop too;
   * parking: while the DSP can only go on once the CPU does something (halted, or at an idle
     loop whose test would keep it there), its event isn't scheduled and the CPU's mailbox
     polls don't run it (487de2b);
   * less per instruction (ab99ac5: no calls for the empty extension, loop-end checks only
     where a loop can end) and, in game libraries, the DSP's registers and pc as local copies
     during a run, so the compiler keeps them in host registers (a810cd9, -24%).
   Not worth it then: direct jumps between the recompiled instructions for known branch targets
   and loop starts (no faster, microcode compile 3x slower). With blocks (item 8) they are.

   The DSP then runs on a thread of its own by default with 3 or more host cores (1c4f876,
   Dolphin's "DSP LLE on thread"; `RECOMP_DSP_THREAD=0/1`): the lazy event hands it the slice
   it is owed and the game goes on; everything else the CPU does with the DSP first waits for
   that slice to end, and an interrupt it raises reaches the CPU through the scheduler's poll
   hooks. In Sunshine the game thread's busy share went from ~35% to ~27%.

   A mail or control-register write from the CPU kicks the DSP (36730e4): it runs ahead of
   guest time at once (up to 1 ms, paid back), until it waits for the CPU again. Lazy slices
   woken 0.5-1 ms late while the game waited for real time had made a sound system that sends
   several commands an audio frame miss buffers: Melee's boot run replayed stale audio 63-162
   times (crackling, Kirby Air Ride too), now 0-4. Recompiled sound still costs more CPU in
   all than the high-level versions (they run Nintendo's mixing as native C++); on Android it
   stays off by default until it has been timed on a phone.
8. **Blocks** (Dec 22 2026; stage 3). `tools/dsp_recomp.py` cuts a program into blocks: straight
   runs of instructions entered only at the first. What `Step` looks at between two instructions
   is looked at once for a block, or only after the instructions it can follow from: the budget
   and the end of the loaded code before a block, an exception after an access to a hardware
   register (or a write that enables exceptions), an idle loop where one can start, a loop's end
   where one can be. The compiler then sees the whole block, so what a later instruction replaces is
   never worked out. That is most of the status register: nearly every instruction sets its six
   result bits and hardly any are read, so an instruction only notes its result and the bits
   are worked out where something reads them (`aot/dll_shim`, `SDSP::NotedFlag`). A loop that is one
   block gets a quick version for the usual settings (no address wrapping), and loads and
   stores in data memory are plain ones. Blocks go straight to each other's code.
   * A pending exception that is masked (exceptions disabled) no longer ends a run: until it was
     taken, everything went one step at a time.
   * Single steps (the start and end of a slice inside a block) go through the interpreter: a compiled
     function per instruction had to take over and hand back the DSP's registers for each and was
     no faster.
   * Running ahead (item 7's kick, and a CPU polling the DSP's mailbox) no longer stops the
     recompiled code every 100 steps to ask whether the DSP has done what is waited for
     (`Interpreter::RunPieces`): it asks after the DSP touched a mailbox or reached an idle loop,
     at the same step as before. A game's library built before this doesn't stop at a mailbox: it lists
     its programs under the older name (`RecompGame_DspPrograms2`), and is asked after every piece as before.
   Same steps, bit for bit: `tools/tests/test_dsp_recomp.py` compares made-up programs with the
   interpreter in CI.

## 2b. The native sound layer (Dec 11 2026: the direction for sound)

Recompiling the DSP's programs (section 2) made their instructions native, but the DSP is still
a second processor running beside the game, and its timing against the game (when it runs, when
it takes a mail, when its interrupt reaches the CPU) is emulated. That timing is where recompiled
sound kept going wrong: Melee's stale audio needed the DSP to answer the game's mails at once
(36730e4), and that made Call of Duty 2: Big Red One and Spider-Man 2 stop at boot in up to a
third of their runs, their memory card library waiting forever (d377287 halved it; the rest
went with the native mixers). A PC port has no second processor: the game calls its sound
library and the PC mixes. The native sound layer does that, sound engine by sound engine.

1. **Native mixers first** (this step): a game whose sound program has a native mixer is mixed
   by it, with no DSP program running: Nintendo's AX (GameCube and Wii versions,
   `runtime/audio/ax*.cpp`) and JAudio's DAC microcode (Dolphin's "Zelda",
   `runtime/hw/dsp_zelda.cpp`), both ported from Dolphin's high-level versions, which cover
   nearly every game (Dolphin's `UCodes.cpp` list). The program is picked by its microcode's CRC,
   from the microcodes earlier sessions saved (`dsp_ucode/`); a game whose program has no
   native mixer (MusyX, a game's own) runs it on the emulated DSP, recompiled (interpreted
   until a build has it). The "Recompiled sound" setting is gone (Dec 11 2026): its "off" had
   the AX mixer play a program it can't (it only fits AX), so every game now gets its native
   mixer or its own program, and a saved program asks for a rebuild only when no native mixer
   plays it (`cpu/build_queue.cpp`). `hw/dsp.cpp` Lle. Test aid: `RECOMP_DSP_NATIVE=0`, the DSP's
   own program for every game (recompiled, or interpreted until a build has it).
2. **The DSP library natively** (done): the game's mails to its sound program as function calls
   (`DSPSendMailToDSP`, `DSPCheckMailToDSP`, `DSPCheckMailFromDSP`, `DSPReadMailFromDSP`:
   `runtime/audio/native_dsp.cpp`, PPC_OVERRIDEs where `native_layers.txt` says sound is ready),
   no mailbox registers; the task code (`__DSPHandler`, `__DSP_exec_task`) stays the game's and
   calls them. The two checks differ only in the register they read, which the SDK library
   hash masks, so `tools/sdk_libs.py` names them by their exact code (EXACT); before that Melee's
   sound layer counted them as "other functions" on the DSP's registers and stayed blocked. They
   are 4 instructions long, under the size limit for names (`native_layers.py` MIN_WORDS), which
   now lets a short function in when its own code reads or writes its layer's hardware (a
   lookalike elsewhere wouldn't). `native_report.txt`'s dsp line counts the calls
   (`native-mail-calls`).
3. **Frames without the DSP task** (done, then turned off by default on Dec 12 2026: see the
   end of this step): on the hardware the DSP tells the CPU it has mixed a
   frame with a mail and an interrupt (AX: DSP_YIELD; JAudio: DSP_FRAME_END), and the game's
   DSP task manager (`__DSPHandler`) answers "continue" (for AX it also calls the AX task's
   resume callback, `__AXDSPResumeCallback`, which marks AX ready for its next frame). The
   native mixers mix a frame the moment its last mail arrives, so that mail, sent through the
   native `DSPSendMailToDSP`, now ends the frame there (`hw/dsp.cpp` DSP_SendMail with direct,
   `dsp_zelda.cpp` RenderAudio): no mail, no interrupt, no task manager, and for AX the runtime
   calls the resume callback itself (`audio/native_dsp.cpp`, which finds it by name: the game
   address table now carries a ready layer's names the program knows, `tools/game_addrs.py`,
   so `GameAddr` and `PPC_ORIGINAL` work for them). The task manager only answers "continue"
   while the sound task is the game's only DSP task, so the runtime counts the game's
   `DSPAddTask` calls (AX's own task is the first; JAudio adds its own with DSPAddPriorTask):
   once there is another, frames go through the task manager again, which has to see each
   frame end to switch tasks. A game whose `DSPAddTask` isn't named keeps the task manager.
   JAudio's sync requests (DSP_SYNC, every 16 voices) stay interrupts: each runs the game's own
   callback, which tells the DSP which voices to mix next. Test aid: `RECOMP_AX_DIRECT=0`.
   Measured (Dec 11 2026, 45 s boot TAS runs): Melee 6,111 frames ended so, DSP register
   accesses 66,158 to 54,027, its sound the same as with the task manager (sample correlation
   median 0.997); Brawl 9,853, 149,537 to 80,241; Super Mario Sunshine (JAudio) 1,751; all at
   full speed with 0-3 stale buffers and the same level. Brawl's and Sunshine's sound vary from
   run to run anyway (same build twice: median correlation 0.31 and 0.82; with and without
   this: 0.20, and 0.42-0.50 with the offset at +-20 ms either way). TTYD's sound is MusyX on
   the AX microcode, whose resume callback (`dspResumeCallback`) runs the synthesizer's next
   frame itself unless that frame's code is the one running, and then drops the audio
   interface's pending request: called where the frame's last mail is sent (inside that code)
   it would lose an audio tick that came meanwhile (tried Dec 12 2026: 14 stale audio buffers
   in a 50 s boot, none with the task manager). So only AX's own resume callback runs there;
   for any other the frame still ends with the DSP's yield mail and interrupt, and step 5's
   native dispatcher answers it (below).
   Turned off by default on Dec 12 2026 (`RECOMP_AX_DIRECT=1` turns it on again): the resume
   callback, run inside the game's own call that sent the frame's last mail, runs AX's user
   callback (`AXRegisterCallback`) there too, where on the hardware it runs later from the DSP's
   interrupt. Star Wars: The Clone Wars' sound engine (SoundEngineGC) stopped at boot waiting
   for it, every time. The frame's end is now answered natively where the game takes the DSP's
   interrupt instead (step 5's `DSP_TakeYield`), which keeps the hardware's order.
4. **The audio DMA and ARAM natively** (done): the AI library's DMA functions (`AIInitDMA`,
   `AIStartDMA`, `AIStopDMA` and the getters) and the AR library's `ARStartDMA` and
   `ARGetDMAStatus` call the DSP block's register handlers directly, in the order and with the
   values the library writes (`audio/native_dsp.cpp`), so the state, the buffer handed to the
   PC's audio and the completion interrupts are exactly as before, without a hardware access
   each. `AIGetDMABytesLeft` and `AIGetDMALength` differ only in their register, so
   `tools/sdk_libs.py` names them by exact code too, and `AIGetDMAStartAddr` (too short for its
   hash to name it) by its two builds' exact code: the GameCube SDK's, whose high half keeps
   bits 0x03FF0000, and the RVL SDK's, 0x1FFF0000 (the override reads the mask from the game's
   own instruction). Chibi-Robo and Star Fox Adventures read it every audio frame (MusyX):
   their DSP register accesses in a 50 s boot went from 19,216 to 636 and 11,178 to 1,101. Also native: `DSPAssertInt` (the CPU's
   interrupt to the DSP, which JAudio sends after every command) and `__AI_SRC_INIT` (the AI
   library's boot-time sync of the sample-rate converter: a busy loop of a few thousand reads
   of the sample counter, AI 0x08, timing it with OSGetTime; here its only lasting effect is
   the control register it leaves, written in one go).

   What is left is the interrupts. `native_report.txt` counts the DSP control register's
   (0x0A) accesses made while the game's interrupt handlers run apart, on an `irq DSP` line:
   the OS's dispatcher reading which interrupt came, and the AI, AR and DSP handlers
   acknowledging it before they call the game's callback (the audio tick, the end of an ARAM
   copy, the sound program's requests). The `hw DSP` and `hw AI` lines are then the sound
   layer's own use of the hardware, and `dspregs` / `airegs` list it by register. A little
   is left outside the handlers too: the OS's interrupt-mask code (unnamed, at 80347454 in
   Melee) reading the control register when the game masks and unmasks interrupts. Only an
   interrupt (external or decrementer) counts as a handler here, not a page fault: Rogue
   Leader's and Rebel Strike's DSI handlers (Rogue Leader's 80008554) page their ARAM virtual
   memory with a synchronous ARAM copy (8000801C writes a page out, 8000821C reads one in),
   the DSP interrupt masked in the PI meanwhile, reading the control register's ARAM bit
   before and acknowledging it after; some 225 times a second in Rogue Leader. That is ARAM
   work, on the `lowered DSP` line with the same pager's calls outside the fault handler.
5. **Interrupts natively** (done, `audio/native_irq.cpp`): the OS's external interrupt
   dispatcher (`__OSDispatchInterrupt`) runs in the runtime: which interrupt came is read from
   the runtime's own hardware state (PI, DSP, AI, EXI, MEM), the game's priority table (checked
   once against the SDK's, GameCube and Wii) picks it, the game's handler table gives its
   handler, and the game's own scheduler calls (OSDisableScheduler, OSEnableScheduler,
   __OSReschedule, taken from the dispatcher's own calls) and OSLoadContext end it as before.
   The audio tick and the end of an ARAM copy run natively when their handler in the table is
   the SDK's (`__AIDHandler`, `__ARHandler`; its code is read once for the callback, callback
   stack and "active" guard it keeps in small-data variables): the interrupt is acknowledged,
   an exception context made current, the game's callback called (on the AI callback stack if
   the game gave one) and the interrupted context made current again. SetInterruptMask (the
   device mask bits behind `__OSMaskInterrupts` / `__OSUnmaskInterrupts`) writes the runtime's
   hardware state on GameCube. The rule that a callback only runs while the game has
   interrupts on is the runtime's (`kernel/threads.cpp` takes the external interrupt only with
   MSR[EE] set), so callbacks still run where they did. The Wii's AX microcode also sends a
   DSP_SYNC mail with an interrupt for every frame, whose answer is the sound task's request
   callback: answered natively too (below). Still the game's:
   the DSP's own interrupt for JAudio's sync requests (`__DSPHandler`, its task manager: step
   5's caution about JAudio applies there) and any handler of another shape. The AX
   microcode's frame end for the game's only task, when the frame didn't end where its mail was
   sent (TTYD's MusyX, above), is answered natively too, when the DSP's handler has the SDK's
   shape (`__DSPHandler`: it acknowledges with the DSP bit, then makes an exception context
   current): `hw/dsp.cpp` DSP_TakeYield acknowledges the interrupt, takes the DSP_YIELD mail and
   answers "continue" as the task manager does for the only task, and the task's resume callback
   runs in an exception context (`RunYield`; the native report's `native-yields`); the Wii's
   DSP_SYNC likewise, with the request callback. Since step 3's direct frames are off by
   default, this is how every AX game's frames end (Brawl: 29,056 yields and syncs in a 50 s
   boot, one interrupt delivery through the game's code).
   JAudio's too (Dec 12 2026): Super Mario Sunshine's own task manager (osdsp_task.c
   `__DSPHandler`, named) gets its microcode's DSP_FRAME_END and DSP_SYNC answered natively
   (`DSP_TakeJAudioMail`: with no other task the frame end is answered DSP_MAIL_CONTINUE, the
   sync by its sound task's request callback; the task comes from the `DSPAddPriorTask`
   override), 20,425 in a 50 s boot. The older JAudio of Pikmin and Luigi's Mansion, and Animal
   Crossing's own driver, have a DSP interrupt handler of the simplest shape (acknowledge, an
   exception context, one call that tells the sound thread, the context back), which runs
   natively but for that one call (`SimpleDspHandler`). All four: no DSP interrupt delivery
   through the game's code left; sound against RECOMP_NATIVE_IRQ=0: Pikmin median sample
   correlation 1.000, Luigi's Mansion 0.833, Sunshine 0.434 (Sunshine's own run-to-run is
   0.31-0.82). TTYD, 50 s
   boot: 8,988 frame ends so, DSP interrupt deliveries through the game's code 8,998 to 1, its
   sound the same as the game's task manager (median sample correlation 0.999, the task
   manager's own run-to-run 0.78-0.94), no stale buffers in two runs; Star Fox Adventures (AX
   library unnamed) 8,653, deliveries 8,609 to 1. Dec 12 2026, 50 s
   boot TAS runs: the dispatcher native in all 13 games tried (Melee and Spider-Man 2 now too,
   their OS layers no longer blocked by debugger code), one DSP interrupt in the whole run for
   every AX game (Brawl, Mario Kart Wii, Kirby's Epic Yarn, Super Paper Mario, Angry Birds,
   Zero Gravity, Melee, Chibi-Robo, Spider-Man 2, and TTYD with its frame ends answered
   natively), about 18,000 for the JAudio games (Sunshine, Pikmin), all at their usual frame
   rates.
   What is left of the sound layer's hardware use in play: TTYD and Melee (traced with the
   test aid `RECOMP_TRACE_DSPREG=0a`, which logs the recompiled callers of one DSP register)
   read and write the control register only at boot, in `DSPInit` and the ARAM size probe
   `__ARChecksize` (a few thousand reads, once), and once in `__DSPHandler` for the sound
   program's start. Test aid: `RECOMP_NATIVE_IRQ=0`. The names the dispatcher and the mask code need, too small
   or too alike to name by their code (`OSDisableScheduler`, `OSEnableScheduler`,
   `__OSSetInterruptMask`, `__ARChecksize`), are named by their place in a named caller's calls
   (`tools/sdk_libs.py` `_by_calls`).

   The boot setup natively too: the OS's boot of the DSP (`__OSInitAudioSystem`: the ARAM size
   register, a DSP reset, its init program's ready mail, the two ARAM copies, finished at once
   instead of polled) and its stop on a reset (`__OSStopAudioSystem`), and the AI library's
   disc-stream and rate fields (`AISetStreamVolLeft` ... `AISetDSPSampleRate`,
   `__AI_set_stream_sample_rate`). And the libraries' own boots (`runtime/audio/native_init.cpp`,
   Dec 12 2026): `DSPInit`, `ARInit`, `__ARChecksize` (16 MB of ARAM, no expansion: no test
   patterns copied in and out), `AIInit` (the GameCube's and the Wii's) and JAudio's own
   `DSPInit2` (Pikmin, Luigi's Mansion, Animal Crossing). Their hardware part is the SDK's,
   written natively; their own variables (init flags, task lists, callbacks, the ARAM sizes,
   AIInit's timing bounds), whose small-data addresses differ per game, and their calls into the
   OS are read from the game's function the first time (each store and what it stores, each
   call and its arguments), and a function that doesn't read cleanly stays the game's, with a
   log line (`native boot: ...`). The older SDK's ARInit (Pikmin, Melee) works its ARAM refresh
   count out from the bus clock in floating point; that is done the same way. Test aid:
   `RECOMP_NATIVE_VERIFY=1` runs the game's own and checks every value the native one would
   store (Dec 12: all the same in 10 games, the refresh count and ARAM sizes too). Also the
   sound task's DSP_INIT mail (its state set running and its init callback, as `__DSPHandler`)
   and the Wii's `__OSSetInterruptMask` for the DSP and AI (the GameCube's code; its other
   devices stay the game's). With these, the sound libraries touch no hardware in Melee, Pikmin,
   Luigi's Mansion, Sunshine and Call of Duty 2: Big Red One over a 45 s boot; Rogue Leader and
   Rogue Squadron III's own ARAM pagers still read and acknowledge the control register once per
   page swap (their own code, not the SDK's).

Measured for step 1 (Dec 11 2026, boot TAS runs): Call of Duty 2: Big Red One 0 of 12 runs
stopped (recompiled: 4 of 30), Spider-Man 2 0 of 10 (recompiled: 3 of 8), Melee's boot 0 stale
buffers and 59.5 fps (recompiled: 0-8, 59.1), Brawl's boot as before (7 stale buffers; the
~400 it used to show were silent buffers of -1 and 0, which the count now leaves out) with less
CPU.

Measured for step 2 (Dec 11 2026, 45 s boot TAS runs, the DSP's register reads and writes in
`native_report.txt`): Brawl 149,537 (about 49,000 of the game's mail calls now native), Melee
101,692 to 66,158, TTYD 134,688 to 98,978, Super Mario Sunshine (JAudio) about 70% fewer; all 0 stale buffers at
full speed. Boots: Spider-Man 2 0 of 6 stopped, Call of Duty 2: Big Red One 1 of 17, an in-game
freeze about 24 s in (the game's main thread looping in its own code at 8031d000-8031f000, the
DSP idle) that a run with the native AX mixer before this step showed too (12 s in): not the
boot hang, still to find.

Measured for step 4 (Dec 11 2026, 45 s boot TAS runs, the DSP block's register reads plus
writes): Melee 101,030 to 32,083, TTYD 180,834 to 61,206, Super Mario Sunshine 97,269 to 75,874
(its JAudio sync requests are interrupts: more control-register traffic), Brawl 129,245 to
60,465 (70,141 before its `AIGetDMABytesLeft` was named); nearly all of what is left is the control
register (0x0A) of the interrupts. The audio and ARAM DMA registers went from thousands of
accesses to their setup at boot only; the sound as before (0-3 stale buffers, full speed).

## 3. Graphics: GX calls and command-port writes as native calls

The GPU is fixed-function (no program to recompile), so graphics are replaced at the API: the
game's GX library calls, and the GPU command writes the GX headers inline into game code.

Feasibility found (Dec 10 2026, `coverage.py`): those inlined writes are stores to the fixed
write-gather pipe address 0xCC008000 and the recompiler finds them statically: Melee 1,790 stores
in 103 functions, Super Mario Sunshine 3,751 in 184, Brawl 1,898 in 140. The store instruction
gives each value's type (float, 16-bit, 8-bit), so each can become a direct native call.

Plan:

1. **GX function identification** (names by identical code from decompiled games, toolbox
   `recomp/sdk_lib_coverage.py`, Dec 10 2026): with Melee, Sunshine, Pikmin, Skyward Sword,
   Brawl, Wind Waker, Twilight Princess and Pikmin 2 as references, Wii games get 131-205 GX
   functions named and most GameCube games 121-158 (TTYD 155, Chibi-Robo 147,
   Pokemon XD 149); a few third-party games stay at 48-88. The SDK finder (`tools/sdk_find.py`, `recipes/sdk_masters/`)
   records only what overrides need so far; extend it to the GX (and AX, ARQ, DVD, CARD)
   libraries, from games with decompilations (Melee, TTYD, Sunshine) to every SDK build by
   "same code" / "position", as it does today.
2. **GX state overrides**: the state functions (TEV, textures, matrices, vertex formats) call the
   renderer's state directly instead of encoding commands the renderer decodes again.
3. **Display lists converted once**: models are pre-built command lists in the game's files (all
   of Sunshine's). They are game data and have to be read, but only the first time
   `GXCallDisplayList` sees one (by address and hash): then a cached native vertex/index buffer.
4. **Command-port stores as native calls**: `tools/recomp.py` turns each store to the pipe into
   a call of a native vertex/command function: no command bytes written or decoded.
   Measured first (Dec 10 2026, the program's sampler in Super Mario Sunshine and Brawl): the
   game thread's command-port path (`mmio_write32`, `Gather`, `ToStream`) does not reach 0.1% of
   its samples; the game thread mostly waits. Direct calls would also change the program's
   interface to every game's library (a rebuild of all of them), for no measurable gain, so this
   step waits as a speed measure; it comes back as part of a native GX layer, which has to
   handle GX's vertex writes compiled into game code (`native_layers.txt` lists them per game).
   The GPU thread in Sunshine's gameplay (`gx_stats`, Dec 10 2026): 8-9 ms a frame of 33, of
   which decoding vertices and indices is about 1.4 ms.

   **Staging of the native GX layer** (each stage checked by screenshots against today's
   renderer, frame by frame, before it is used; turned on per game only where
   `native_layers.txt` says graphics is ready):
   a. binding: the build makes the named library functions (`sdk_libs.txt`) available to the
      runtime's overrides for the layers that are ready, as it does the SDK finder's names now;
   b. the draw path: GXBegin/GXEnd, the vertex functions and the inline vertex writes as direct
      calls into the renderer's vertex buffers, and GXCallDisplayList converted once per list;
   c. the state functions (TEV, textures, matrices, vertex formats, pixel engine) straight
      into the renderer's state, the SDK's own shadow state left as the library keeps it
      (the native functions update both while both exist);
   d. GXDrawDone / tokens / FIFO management as host waits; then the GX hardware path is unused
      for that game and its native report shows CP/PE/GX pipe at 0.
      Started Dec 12 2026 (`runtime/gx/native_gx.cpp`): `GXGetGPStatus` and `GXReadDrawSync`,
      which games poll until the GPU is idle or has reached their token. Natively they answer
      from where the graphics thread is, and a call right after one that saw it behind (a
      polling loop) waits for the graphics thread instead of spinning, so the loop ends at its
      second turn; a single call never waits. `GXGetGPStatus` also keeps the status in the
      library's own state (`__GXData->cpStatus`), found in the game's function. Command
      processor reads in a 30 s boot: Pokemon XD about 441 million to 53,000, Call of Duty 2
      20.5 million to 13,700; pixel engine reads in TTYD 31 million to 9,500. Test aid:
      `RECOMP_TRACE_REG=<address>` / `RECOMP_TRACE_REGPAGE=<address >> 12>` (hw/mmio.cpp) logs
      which game code reads or writes a register (or a 4 KB page of them) and how often.
      `GXGetFifoPtrs` (a FIFO's read and write pointers, which Spider-Man 2, Timesplitters and
      Star Fox Adventures poll until the GPU has drained it) the same way: checked by hash
      against the SDK's code (the same in every game seen but for four small-data offsets) and
      kept the game's own otherwise. Command processor reads in a 45 s boot with it: Spider-Man 2
      about 462,000 to 1,840, Timesplitters 3.2 million to 2,086, Call of Duty 2 13,700 to 749.
      A `GXReadDrawSync` too short for the hash (`lwz r3,__peReg(r13); lhz r3,14(r3); blr`) is
      named by its code and by GXInit storing the pixel engine's base (0xCC001000) into the
      word it reads (`tools/sdk_libs.py` `_pe_token`): Xenoblade Chronicles' (about 130,000
      token reads in 45 s) and Call of Duty's (65,000) are native now.
      The pixel engine's token and draw-done interrupt handlers run natively in the native
      dispatcher (`audio/native_irq.cpp` `KnownPeHandler`, Dec 13 2026): the SDK's two handlers
      in the older and newer GameCube builds and the Wii build (37 of the hub's games), checked
      by hash, the callbacks still the
      game's, DrawDone and the waiting threads (`GXWaitDrawDone`) set and woken as the SDK does.
      Pixel engine register accesses in play: none left (only GXInit's setup).
      The FIFO functions followed (Dec 13 2026, `native_gx.cpp`): breakpoints,
      `GXSetCPUFifo` / `GXSetGPFifo` (GameCube builds), `GXGetFifoPtrs`, `__GXSaveFifo` (Wii),
      `GXSaveGPFifo`, and the command processor's interrupt handler (GameCube and Wii builds,
      `native_irq.cpp`). Pointers into a paging game's virtual memory are looked up as its own
      code would (`Ea`, Rogue Leader), and code a game runs from virtual memory is read from the
      program inside main.dol as built (`Cpu_VirtualCode32`, Rebel Strike's GX library at
      7F63...). Command processor accesses in play are down to tens per 45 s in the games
      checked; left: the Wii builds of `GXSetCPUFifo` / `GXSetGPFifo` (a few calls a second).
      Then (Dec 14 2026, `native_gx.cpp`): `GXRedirectWriteGatherPipe` /
      `GXRestoreWriteGatherPipe` (named by their code, `sdk_libs.py` EXACT: Batman Begins skins
      its characters through them every frame, Call of Duty 2 has the same build; the WPAR
      writes still go through `ppc_mtspr`, so the gather pipe is reset as before) and the pixel
      engine pokes `GXPoke*` (the first GameCube SDK's build, 14 games: the Zelda Ocarina multi
      pack's emulator sets all eight every frame, its last PE register accesses).

   **Stages b and c, measured first (Dec 13 2026) and not done as a native API.** The command
   stream can't go away: display lists are recorded into RAM through the pipe
   (`GXBeginDisplayList`), some games fill FIFOs in RAM and hand them to the GP later (Pokemon
   XD, Digimon Rumble Arena 2), and frame-queue breakpoints are FIFO byte positions. A native GX
   layer would still have to produce byte-identical commands, so hand-written GX functions
   would only re-encode what the recompiled library (already native code) encodes now. And the
   graphics thread's command work is small: in TTYD's Rogueport (5,000 display lists a frame)
   parsing, vertex conversion, draw setup, state and submission are each about 0.5 ms a frame;
   a display-list cache would save at most about 1 ms there, as it has to hash each list and
   the vertex arrays animated models rewrite (Dolphin dropped its display-list cache too).
   What weak hardware does need is less time on the graphics thread's core. The sampler showed
   most of it was the thread spinning while idle (TTYD: 78% of its busy samples); with that
   fixed and unchanged transform loads no longer ending the batch (2b56509), its time on the
   core went from 5.5 to 4.1 ms a frame in TTYD, 8.1 to 5.7 ms in Sunshine's gameplay and
   3.4 to 0.6 ms on Sunshine's title screen; its busy share of samples in TTYD from 36% to 6%.

   **The native graphics layer from here (Dec 14 2026).** GX's command format stays the one
   internal command buffer (Aurora works the same way) and everything around it becomes
   native, in stages:
   - M1, done (a668f31): the command port is an inline staged append. A pipe store writes into
     a 32-byte staging buffer in the game library itself and calls the host only once per
     32 bytes (`gx_pipe_flush`, host API v4); any FIFO/PE/CP/PI register access takes what is
     staged first, so the order the hardware sees is unchanged. TTYD's game thread: busy share
     15.3% to 10.4%, the gather path gone from the profile.
   - M3, tried and not kept: a cache of pre-decoded display lists (checked by hash on every
     call) gave no gain in TTYD (graphics 4.64 against 4.47 ms a frame without it), as
     predicted above. It would only pay with write-tracking instead of hashing plus cached
     decoded vertices.
   - M5, done: the native report's "graphics" line says "native-command-layer" when no
     command bytes went through the hardware register path. It found that every game still
     sent the second word of its paired-single stores (at 0xCC008004) that way; the whole
     4 KB port page is now the pipe, as on the hardware, and all 18 sweep games report the
     native command layer.
   - Transform memory (c2cb32b): uploaded packed without the hardware's unused 0x100-0x3FF
     (3.5 KB instead of 6.5 KB per change, ~190 changes a frame in TTYD), and Vulkan reuses
     texel views made at start-up instead of creating one per change.
   - M2 (the recompiler skipping the address test at pipe stores it can see) is dropped: after
     M1 it is one predicted compare, nothing measurable.
   - Still to do: M4 (static vertices kept in a GPU buffer, only indices streamed) and an M3
     retry, both only worth it with write-tracking of guest memory, so unchanged data is known
     without hashing it. Measured: 91-99% of vertices repeat frame to frame, but that is only
     ~1.2 MB a frame (TTYD), so neither is worth it unless a phone shows vertex decoding as
     its limit.
   - The graphics API calls run on a thread of their own (Direct3D 11 and Vulkan,
     gfx_backend.cpp): the GX thread records them with copies of their data and the worker
     runs them, so the driver's work is on another core. TTYD: GX thread 2.2 -> 1.97 ms a
     frame, the game waiting for graphics 1.32 -> 1.01 ms.
5. Left as they are, and flagged per game by the coverage report: raw GPU register commands
   written inline, CPU reads of the screen buffer (Sunshine's goop), and Wii games that write the
   port through a pointer.

The backend stays our renderer (Dolphin-matched EFB copies, scaling, ubershaders, D3D11 / Vulkan
/ OpenGL). Aurora (github.com/encounter/aurora, MIT), the GX layer of the Metroid Prime and
Twilight Princess source ports, implements the same API natively from source and is the
reference for the API-level behaviour.

## How it is checked

Every stage is checked against the path it replaces: the DSP stages instruction by instruction
and over long runs (`dsp_aot_test`), graphics and audio by playing the same TAS script both ways
and comparing the frames and the sound. A stage turns on for a game only when it matches.
