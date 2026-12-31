# Credits

RecompArch is licensed under GPL-3.0-or-later: version 3 of the GNU General Public License or,
at your option, any later version (see [LICENSE](LICENSE)). It builds on the work below; the
licence texts of everything linked into the program are copied to `licenses/` next to the
exe when it is built. Source files say their licence in an SPDX line
(`SPDX-License-Identifier: GPL-3.0-or-later`); files ported from Dolphin keep Dolphin's copyright
and licence header (`GPL-2.0-or-later`) instead. On 18 December 2026 RecompArch moved from
GPL-2.0-only to GPL-2.0-or-later and, later that day, to GPL-3.0-or-later (the last commit
under GPL-2.0-or-later is `a3b07d8c2cdc81e1ceabe6cf4939b2944eef6fbe`, of that day); see
[docs/licence-history.md](docs/licence-history.md) for why.

## Foundation

- **[BlackKnightRecomp](https://github.com/yunophilia/BlackKnightRecomp)** by yunophilia
  (GPL-2.0-only): RecompArch began as a fork of it. It gave the project its start: the
  GameCube/Wii static recompiler, the runtime and the Sonic and the Black Knight support and
  test system that the first versions of RecompArch were built on. In December 2026 the code
  that came from it was replaced by clean-room rewrites and by ports from other sources, so
  that RecompArch could move to GPL-2.0-or-later, and from there to GPL-3.0-or-later. Text
  that still matches it is kept only where an interface, an API, a file format or a fact
  about the games dictates it, or where it is a common idiom;
  [docs/licence-history.md](docs/licence-history.md) describes how the rewrite was done and
  what was kept, and why. Thank you, yunophilia, for the project RecompArch grew from.
- **[Dolphin](https://github.com/dolphin-emu/dolphin)** by the Dolphin Emulator Project
  (GPL-2.0-or-later, used here under GPL-3.0-or-later): parts of the runtime are ported from or
  closely follow Dolphin; the SDK function names come from Dolphin's signature database. The
  Dolphin wiki and source are also the main hardware reference (VI, DSP, IOS, EXI, SI).
  Files ported from Dolphin keep its copyright and licence header, with a note of what was
  changed below it; code that uses a hardware or game quirk Dolphin found names the Dolphin
  file it comes from in a comment.

  | RecompArch | From Dolphin (`Source/Core/...`) | How |
  |---|---|---|
  | `runtime/audio/ax.cpp`, `ax_gc.cpp`, `ax_ucode.h`, `ax_voice.h`, `ax_structs.h` | `Core/HW/DSPHLE/UCodes/AXWii.cpp`, `AX.cpp`, `AX.h` + `AXWii.h`, `AXVoice.h`, `AXStructs.h` (commit 44f6a70) | ported (AX audio HLE, Wii and GameCube), kept close to Dolphin's text; the sample accelerator is Dolphin's `Core/DSP/DSPAccelerator.cpp` in `runtime/audio/dsp_lle`, and the resampling table its free `dsp_coef.bin` (`dsp_lle/dsp_roms.inc`); `ax_hle_compat.h` supplies the parts of Dolphin's framework they use. Each file lists its changes |
  | `tools/sigdb.py` | `Core/PowerPC/SignatureDB/SignatureDB.cpp` (`HashSignatureDB::ComputeCodeChecksum`, `Apply`), `DSYSignatureDB.cpp` (`Load`) (commit 44f6a70) | ported (the signature checksum and the `.dsy` reader, which name the SDK functions); keeps Dolphin's header and lists its changes |
  | `runtime/hw/dsp_zelda.cpp` | `Core/HW/DSPHLE/UCodes/Zelda.cpp` (mail protocol, ZeldaAudioRenderer) | ported, adapted |
  | `runtime/audio/dsp_lle/Core/DSP/` (the DSP at the instruction level, for games Dolphin runs with DSP LLE) | `Core/DSP/` (the DSP core, interpreter, tables, analyzer, accelerator, stacks, memory map) (commit 44f6a70); `dsp_lle/dsp_roms.inc` holds Dolphin's free DSP ROMs (`Data/Sys/GC/dsp_rom.bin`, `dsp_coef.bin`) | ported: the emulation is Dolphin's; only what it takes to build without the rest of Dolphin is changed, and `runtime/audio/dsp_lle/README.md` lists every change. The files keep Dolphin's (and Duddie & Tratax's) copyright lines |
  | `runtime/audio/dsp_lle/dsp_lle.cpp` | `Core/HW/DSPLLE/DSPLLE.cpp`, `DSPHost.cpp`, `Core/HW/DSP.cpp` (`DSPManager::ReadARAM`, `WriteARAM`) (commit 44f6a70) | ported, adapted (the CPU's side of the DSP, and what the DSP asks of its host); the file header lists what is RecompArch's |
  | `runtime/hw/gci_folder.cpp` | `Core/HW/GCMemcard/GCMemcard.cpp`, `GCMemcardDirectory.cpp` | card format and GCI folder, adapted |
  | `runtime/save_export.cpp` | `Core/HW/GCMemcard/GCMemcard.cpp` (`ImportFile`, `Format`), `Core/HW/EXI/EXI_DeviceMemoryCard.cpp`, `Core/Config/MainSettings.cpp` (card paths), `Common/NandPaths.cpp` (`GetTitleDataPath`) | follows: writes Dolphin's own files (GCI folder, its default 2043-block `MemoryCardA.<region>.raw`, NAND title folders) the way Dolphin lays them out |
  | `runtime/hw/dsp.cpp` | `Core/HW/DSP.cpp` (control register, `UpdateInterrupts`, `GenerateDSPInterrupt`, ARAM and audio DMA registers, `Do_ARAM_DMA` timing), `Core/HW/DSPHLE/MailHandler.cpp`, `DSPHLE.cpp` (control register and mailbox halves, `SetUCode`), `DSPHLE/UCodes/ROM.cpp`, `INIT.cpp`, `AX.cpp` (`HandleMail`, `InitializeShared`, `SignalWorkEnd`), `Common/Hash.cpp` (`HashEctor`) (commit 44f6a70) | ported into RecompArch's register entry points and scheduler; the file header lists what was adapted and what stays as RecompArch had it |
  | `runtime/gx/shadergen.cpp` | `VideoCommon/PixelShaderGen.cpp`, `VertexShaderGen.cpp`, `LightingShaderGen.cpp` | follows: TEV, lighting and fog formulas |
  | `runtime/gx/vertex_loader.cpp`, `GX_ComputeLayout` in `runtime/gx/gx_fifo.cpp` | `VideoCommon/VertexLoader.cpp`, `VertexLoader_Position.cpp`, `VertexLoader_Normal.cpp`, `VertexLoader_Color.cpp`, `VertexLoader_TextCoord.cpp`, `VertexLoaderUtils.h`, `VertexLoaderBase.cpp` (`GetVertexSize`, `GetVertexComponents`), `CPMemory.h` (commit 44f6a70) | ported (the software vertex loader: every attribute, format and index width), kept close to Dolphin's text; no JIT loaders or loader cache, and one fixed host vertex. The file lists its changes |
  | `RunCommands` in `runtime/gx/gx_fifo.cpp` | `VideoCommon/OpcodeDecoding.h` (`Callback`, `detail::RunCommand`, `RunCommand`, `Run`), `OpcodeDecoding.cpp` (`RunCallback`) (commit 44f6a70) | ported (the command decode loop with a callback class), kept close to Dolphin's text; the callback feeds RecompArch's register loads, display lists and draws, a command split across two bursts is left for the next one, and unknown opcodes end the burst. The file lists its changes |
  | `runtime/gx/ubershader.cpp` | `VideoCommon/UberShaderPixel.cpp`, `UberShaderVertex.cpp`, `UberShaderCommon.cpp`; `ShaderCache.cpp` (hybrid mode) | follows: ubershaders reading the GX state from constants, and drawing with them while specialized shaders compile (Dolphin's Hybrid / Exclusive Ubershaders) |
  | `runtime/gx/native_shader.cpp` | `VideoCommon/Spirv.cpp` (`CompileShaderToSPV`) (commit 413bd3d) | adapted: GLSL to SPIR-V with glslang for the Vulkan backend's native shaders |
  | `runtime/ps3/rsx/card/card_vulkan.cpp` (one function, `Program`) | the same | the way glslang is called, after `native_shader.cpp`: the PlayStation 3's small programs to SPIR-V |
  | `runtime/gx/shader_language.cpp`, `.h` | `VideoBackends/Vulkan/ShaderCompiler.cpp` (`SHADER_HEADER`), `VideoBackends/OGL/ProgramShaderCache.cpp` (`CreateHeader`) (commit 413bd3d) | follows: one generator for HLSL and GLSL, with a header that defines HLSL's type and function names for GLSL |
  | `runtime/gx/gfx_opengl.cpp` (shader workers), `Window_GLCreateSharedContext` in `runtime/platform/win32/window.cpp`, `linux/window.cpp` | `VideoBackends/OGL/ProgramShaderCache.cpp` (`SharedContextAsyncShaderCompiler`, `glFinish` before a program goes back), `Common/GL/GLInterface/WGL.cpp` (`CreateSharedContext`, `CreatePBuffer`) (commit 44f6a70) | follows: OpenGL programs compiled and linked on worker threads, each with a context sharing the main one's objects; on Windows a 1x1 pbuffer as its surface |
  | `runtime/gx/fifo_record.cpp` | `Core/FifoPlayer/FifoRecorder.cpp`, `FifoPlayer.cpp` (`LoadRegisters`) | follows: recording the command stream with the GP state and the RAM it reads, and putting the registers back through the GP (but the ones that start something) before playing it; the file format is RecompArch's own |
  | `Render_FifoPlayField` in `runtime/gx/renderer.cpp` | `VideoCommon/BPStructs.cpp` (display copy with immediate XFB off in the FIFO player), `Core/HW/VideoInterface.cpp` (`FakeVIUpdate`) (commit 44f6a70) | follows: with no VI running in playback, each frame shows the XFB the newest display copy went to, at that copy's size |
  | `tools/regress.py` | [FifoCI](https://github.com/dolphin-emu/fifoci) | idea only: replaying recordings with each build and showing the frames that changed (run locally here; no code from it) |
  | `runtime/gx/renderer.cpp` (texture coordinate scale) | `VideoCommon/PixelShaderManager.cpp` (`SetTexCoordChanged`), `BPMemory.h` (`TCInfo`) | follows: the SU_SSIZE/SU_TSIZE scale per texture coordinate |
  | `runtime/hw/vi.cpp` | `Core/HW/VideoInterface.cpp` (`Preset`, the register write semantics, `UpdateInterrupts`, `GetXFBAddressTop`, `GetXFBAddressBottom`, the field half-line counts, `GetTicksPerSample`, `Update`'s interrupt matching) (commit 44f6a70) | ported onto RecompArch's beam worked out from guest time; the file header lists what was adapted |
  | `runtime/hw/exi.cpp` (IPL device, SRAM) | `Core/HW/EXI/EXI_DeviceIPL.cpp` (byte transfer, chip select, the RTC update), `Core/HW/Sram.cpp` (`sram_dump`, `FixSRAMChecksums`) (commit 44f6a70) | ported; the channel registers around it are RecompArch's own (`EXI_Channel.cpp` as a reference only) |
  | `runtime/hw/hollywood.cpp` | `Core/HW/WII_IPC.cpp` (commit 44f6a70) | ported (IPC control register, Broadway/Starlet flags, GPIO); the file header lists what was adapted |
  | `runtime/hw/mmio.cpp` (PI), `runtime/hw/si.cpp` (registers), `runtime/hw/exi.cpp` (channels) | `Core/HW/ProcessorInterface.cpp`, `Core/HW/SI/SI.cpp`, `Core/HW/EXI/EXI_Channel.cpp` | reference only: register layouts and behaviour, RecompArch's own code |
  | `runtime/audio/stream_adpcm.cpp`, `.h` | `Core/HW/StreamADPCM.cpp`, `StreamADPCM.h` | ported (the disc-streamed audio's ADPCM decoder) |
  | `runtime/kernel/hle_os.cpp` (`GuestFormat`) | `Core/HLE/HLE_OS.cpp` (`GetStringVA`), `Core/HLE/HLE_VarArgs.h` (`VAList`) (commit 44f6a70) | ported (the printf formatting of the game's OSReport and OSPanic text, its arguments read as the PowerPC EABI passes them), adapted to `PPCContext` and guest memory; the function's header lists its changes |
  | `runtime/hw/di.cpp` (streamed audio) | `Core/HW/DVD/DVDInterface.cpp` (`AudioStream`, `RequestAudioStatus`, `AdvanceDTK`, `DTKStreamingCallback`) | follows: track queueing, status replies, block pacing |
  | `runtime/hw/dsp.cpp` (AI) | `Core/HW/AudioInterface.cpp` | reference only: the AI interrupt at AIIT, the streaming volume (RecompArch's own code) |
  | `runtime/gx/texture_decode.cpp`, `.h` | `VideoCommon/TextureDecoder_Generic.cpp`, `TextureDecoder_Common.cpp`, `TextureDecoder_Util.h`, `LookUpTables.h` (commit 44f6a70); `VideoCommon/TextureConversionShader.cpp` (the EFB copy tile encoders) | ported (the generic texture decoder for every GX format, CMPR and the block-size helpers, kept close to Dolphin's text; odd sizes are decoded as whole blocks and cropped); the EFB copy encoder follows Dolphin's tile encoder shaders on the CPU |
  | `runtime/gx/renderer.cpp` (palette textures) | `VideoCommon/TextureCacheBase.cpp` (`GetTexture`: entries per address, matched by palette hash) | follows: a cache entry per palette for a palette texture |
  | `runtime/ios/device.h`, `device.cpp` | `Core/IOS/Device.h`, `Device.cpp`, `DeviceStub.h`, `DeviceStub.cpp`; from `Core/IOS/IOS.h` the reply type (`IPCReply`, `Ticks`, `MakeIPCReply`) and the IPC command numbers (commit 44f6a70) | ported (requests, return codes, the device base class), with RecompArch's kernel stand-in and `HleDeviceFile` (a Dolphin-style device as one open file of RecompArch's framework); `dolphin_compat.h` supplies the parts of Dolphin's framework every IOS port uses, once (the USB port's `usb_compat.h` builds on it). Each file lists its changes |
  | `runtime/ios/ios.cpp` | `Core/IOS/IOS.cpp` (`EnqueueIPCRequest`, `EnqueueIPCReply`, `HandleIPCEvent`, `UpdateIPC`, `ExecuteIPCCommand`, `HandleIPCCommand`, `OpenDevice`, `BootIOS`, `FinishIOSBoot`, `GetIOSBootTicks`) | follows: request and reply timing and order, the reply written into the request block, the fd table, an IOS reload; the device routing, buffer checks and leaving the game are RecompArch's |
  | `runtime/ios/fs_proxy.h`, `fs_proxy.cpp`, `fs_filesystem.h`, `fs_common.cpp`, `fs_timing.h` | `Core/IOS/FS/FileSystemProxy.h`, `FileSystemProxy.cpp`, `FileSystem.h`, `FileSystemCommon.cpp` | ported (`/dev/fs`: its ioctls, handles, reply timing, the backend interface); the NAND behind it is RecompArch's own host folder, `runtime/ios/nand_host.cpp` (Dolphin's `FS/HostBackend` only as the reference for result codes, and for handles that share one open file, which can neither be deleted nor renamed: no name escaping, no `fst.bin`, so players' NAND folders open unchanged) |
  | `runtime/ios/nand_init.cpp` (WiiConnect24 files) | `Core/WiiRoot.cpp` (`CopySysmenuFilesToFS`) | follows: the Wii Menu's files put into the NAND when missing, never over existing ones |
  | `runtime/ios/sysconf.h`, `sysconf.cpp` | `Core/SysConf.h`, `SysConf.cpp` | ported (the SYSCONF file and its defaults); RecompArch's own settings are set on top in `nand_init.cpp` |
  | `runtime/ios/settings_handler.h`, `settings_handler.cpp` | `Common/SettingsHandler.h`, `SettingsHandler.cpp` | ported (`setting.txt`'s encryption) |
  | `runtime/ios/es.cpp` | `Core/IOS/ES/ES.cpp`, `ES/Views.cpp`, `ES/TitleInformation.cpp`, the TMD and ticket views of `ES/Formats.cpp`, `IOS/IOSC.cpp` (the device ID) | ported: the `/dev/es` queries games make, over the installed disc's TMD and ticket |
  | `runtime/ios/version_info.h`, `version_info.cpp` | `Core/IOS/VersionInfo.h`, `VersionInfo.cpp` | ported (the IOS versions and their features; IOS reloads and the USB modules use them) |
  | `runtime/ios/stm.cpp` | `Core/IOS/STM/STM.h`, `STM.cpp` | ported (`/dev/stm/immediate`, `/dev/stm/eventhook`); power off and reset end or restart the program |
  | `runtime/ios/di.cpp` | `Core/IOS/DI/DI.h`, `DI.cpp`; the drive's answers in `Core/HW/DVD/DVDInterface.cpp`, `.h` (`ExecuteCommand`: inquiry, disc ID, BCA, request error, the commands a retail drive refuses) | ported (`/dev/di`'s commands, their checks and answers; the BCA answer New Super Mario Bros. Wii checks: 0x33 zero bytes, then 1); how reads are done and replies timed is RecompArch's own, `runtime/ios/di_backend.cpp` |
  | `runtime/ios/dev_sdio.cpp` | `Core/IOS/SDIO/SDIOSlot0.cpp`, `.h` (commit 44f6a70); the card's ID and the reply to a reset from Dolphin 5.0's `Core/IPC_HLE/WII_IPC_HLE_Device_sdio_slot0.cpp` | ported, adapted (`/dev/sdio/slot0`: the SD commands and their replies); the file header lists what is RecompArch's |
  | `runtime/ios/wc24_seed.inc` | `Data/Sys/Wii/shared2/wc24` | Dolphin's WiiConnect24 seed files (settings, download and friend lists, mailboxes), stored as their non-zero runs; restored bit for bit |
  | `runtime/ios/dev_kd.cpp` | `Core/IOS/Network/KD/NetKDRequest.cpp`, `NetKDTime.cpp`, `NWC24Config.h` | follows: `/dev/net/kd/request` and `/dev/net/kd/time` answers and result codes, without the network side |
  | `runtime/input/wiimote_report.h` | `Core/HW/WiimoteEmu` (with WiiBrew's Wiimote pages) | follows: report layouts |
  | `runtime/gx/hires.cpp`, `.h` | `VideoCommon/HiresTextures.cpp` (`HiresTexture::Update`, `Clear`, `Search`, `GetNameArbPair`, `GetTextureDirectoriesWithGameId`), `TextureInfo.cpp` (`CalculateTextureName`), `Assets/CustomTextureData.cpp` (`ParseDDSHeader`, `LoadDDSTexture`, with Microsoft's `DDS.h` structures), `TextureUtils.cpp` (`TextureDumper`) (commit 44f6a70) | ported (HD texture pack names, folders and lookup, .dds reading, texture dumps), kept close to Dolphin's text; XXH64 written from the public algorithm; several pack folders and other releases' game IDs, case-insensitive names, .dds read from memory with cube maps and arrays as layers for graphics mods. The file lists its changes |
  | `runtime/dolphin_game_flags.inc`, `dolphin_game_values.inc` | `Data/Sys/GameSettings` | generated by `tools/dolphin_flags.py`: which games need EFB copies, MMU, bounding box, vertex rounding, no forced texture filtering, the low dcbz hack, no progressive scan, exact depth or texture sampling, ...; their missing colour, memory card size, suggested aspect ratio and stereo convergence |
  | `tools/data/dolphin_patches.json` (applied by `tools/stage.py`) | `Data/Sys/GameSettings` `[OnFrame]` patches | generated by `tools/dolphin_flags.py`: the patches Dolphin turns on by default |
  | `runtime/gx/renderer.cpp`, `shadergen.cpp` (vertex rounding) | `VideoCommon/VertexShaderGen.cpp`, `VertexShaderManager.cpp` (pixel centre at native size), `BPFunctions.cpp` (`SetViewport` rounding), `VideoConfig.h` (`UseVertexRounding`) | follows: 2D vertices and the viewport on whole native pixels above 1x |
  | `runtime/gx/shadergen.cpp` (manual texture sampling) | `VideoCommon/PixelShaderGen.cpp` (`manual_texture_sampling`, custom texture sizes: `readTexture`, `readTextureLinear`, `WrapCoord`, `sampleTexture`) | follows: the console's LOD, bilinear weights and wrapping, for games Dolphin runs with FastTextureSampling off |
  | `runtime/gx/renderer.cpp` (fast depth off), `shadergen.cpp` (indirect texcoord past the texgens) | `VideoCommon/PixelShaderGen.cpp` (`fast_depth_calc`, the Luigi's Mansion texcoord quirk) | follows: depth worked out per pixel; texcoord 0 for one that doesn't exist |
  | `runtime/gx/video.cpp` (`GameWide`) | `VideoCommon/Widescreen.cpp` (`GetWidescreenOverride`) | follows: a game's suggested 4:3 overrides the widescreen setting |
  | `runtime/gx/gx_fifo.cpp` (opcodes that do nothing) | `VideoCommon/CommandProcessor.cpp` (`HandleUnknownOpcode`) | follows: 0x01-0x07 and 0x3F skipped one byte at a time |
  | `GX_ResetFifo` in `runtime/gx/gx_fifo.cpp` | `VideoCommon/CommandProcessor.cpp` (`CommandProcessorManager::ResetFifo`), `Core/HW/ProcessorInterface.cpp` (`PI_FIFO_RESET`) (commit 44f6a70) | follows: a FIFO reset also puts the command processor's control register, watermarks and counter select back to their defaults, in RecompArch's own code |
  | `runtime/cpu/interpreter.cpp` (dcbf, low dcbz), `tools/recomp.py` (`low_dcbz_hack`; the same in `tools/blood/emit.blood`) | `Core/PowerPC/Interpreter/Interpreter_LoadStore.cpp` (`dcbf`, `dcbz`) | follows: dcbf drops the line from the interpreter's instruction cache; dcbz skips 0x80000000-0x80007FFF for LowDCBZHack games |
  | `runtime/cpu/interp/` (CPU interpreter: `Interpreter_Integer.cpp`, `Interpreter_FloatingPoint.cpp`, `Interpreter_Paired.cpp`, `Interpreter_LoadStore.cpp`, `Interpreter_LoadStorePaired.cpp`, `Interpreter_Branch.cpp`, `Interpreter_SystemRegisters.cpp`, `Interpreter_FPUtils.h`, `Interpreter.h`, `ExceptionUtils.h`, `FloatUtils.cpp`/`.h`, `FloatRules.h`, `interp_state.h`) | `Core/PowerPC/Interpreter/` (the same files; `Interpreter_Tables.cpp` for which handler serves which opcode), `Common/FloatUtils.cpp`/`.h`, `Core/PowerPC/Gekko.h`, `ConditionRegister.h`, `PowerPC.h`, `PowerPC.cpp` (the register definitions, FPRF update and paired-single accessors in `interp_state.h`), `Common/BitField.h` (its deleted copy assignment) (commit 44f6a70) | ported (GPL-2.0-or-later, Dolphin Emulator Project): the instruction handlers, kept close to Dolphin's text, run on RecompArch's thread context through `interp_state.h`; `FloatUtils` also gives `runtime/cpu/cpu.cpp` its reciprocal estimates (`ppc_fres`, `ppc_frsqrte`); `FloatRules.h` holds the FPRF classification, NaN quieting, default NaN and FPSCR exception update moved out of `FloatUtils.h`/`Interpreter_FPUtils.h`, shared with `runtime/cpu/ppc_context.h`. Each file lists its changes |
  | `runtime/hw/exi.cpp` (memory card size) | `Core/HW/EXI/EXI.cpp` (`MemoryCardSize` override) | follows: 4 Mbit << the game's value |
  | `runtime/input/motion.cpp` (Nunchuk shake) | `Core/HW/WiimoteEmu/Extension/Nunchuk.cpp` (Shake intensity -1) | follows: the Nunchuk's shake opposite the remote's |
  | `runtime/gx/freelook.cpp` | `VideoCommon/FreeLookCamera.cpp`, `Core/FreeLookManager.cpp` | follows: the camera types, their controls and defaults |
  | `runtime/gx/graphics_mods.cpp` | `VideoCommon/GraphicsModSystem` (`Config/`, `Runtime/GraphicsModManager.cpp`, `Runtime/Actions/`), `VideoCommon/Assets/MaterialAsset.cpp`, `ShaderAsset.cpp`, `TextureAsset.cpp`, `TextureSamplerValue.cpp`, `DirectFilesystemAssetLibrary.cpp` (`LoadTexture`), `Resources/MaterialResource.cpp` | follows: mod files, targets, the skip / move / scale / print / custom_pipeline actions, materials' properties, their textures and samplers |
  | `runtime/gx/postprocess.cpp` (graphics mods' materials) | `VideoCommon/Resources/ShaderResource.cpp` (`GeneratePostProcessingVertexShader` / `PixelShader`), `TextureCacheBase.cpp` (`ApplyMaterialToCacheEntry`), `Resources/InvalidTextures.cpp` | follows: the shaders around a material's code, its uniforms and samplers (`HAS_SAMPLER_<n>`, `samp_<name>`), the passes over an EFB copy, the magenta texture for a sampler with none (2D, array and cube map kinds) |
  | `data/graphic_mods` | `Data/Sys/Load/GraphicMods` | Dolphin's graphics mods and their shaders, as they are |
  | `runtime/gx/renderer.cpp` (stereoscopic 3D), `data/shaders/postprocess/Anaglyph`, `Passive` | `VideoCommon/VideoConfig.cpp`, `Data/Sys/Shaders/Anaglyph`, `Passive` | follows: the stereo modes, depth and convergence; Dolphin's shaders as they are |
  | `kApprox` in `runtime/gx/renderer.cpp` (blending when the backend has no logic ops) | `VideoCommon/RenderState.cpp` (`BlendingState::ApproximateLogicOpWithBlending`) (commit 44f6a70) | ported: the owner's table of a blend equation for each of the 16 logic ops, entry for entry as Dolphin's (GPL-2.0-or-later) |
  | `runtime/hw/exi.cpp` (microphone, slots) | `Core/HW/EXI/EXI_DeviceMic.cpp` | follows: the GameCube Microphone's commands and status |
  | `runtime/hw/si.cpp` (GBA), `runtime/hw/gba_core.cpp` | `Core/HW/SI/SI_DeviceGBA.cpp`, `SI_DeviceGBAEmu.cpp`, `SI_Device.cpp` (`SIDevice_GetGBATransferTime`), `Core/HW/GBACore.cpp` (commit 44f6a70) | ported, adapted (the GBA link over TCP and the integrated GBA, with mGBA); the file headers list what was changed |
  | `runtime/ios/usb/` | `Core/IOS/USB/` (HID v4/v5, VEN, OH0, emulated Skylanders portal, Infinity base, Wii Speak, Logitech mic, `LibusbDevice`), `Core/LibusbUtils.cpp`, `Core/USBUtils.cpp`, `AudioCommon/Microphone.cpp`, `DolphinQt` portal / base windows; without Dolphin's code that makes figure files and reads or edits what is in them | ported (kept close to Dolphin's through `usb_compat.h`, on the framework shared by the IOS ports: `runtime/ios/dolphin_compat.h`, `device.h`) |
  | `runtime/install/title_db.cpp`, `data/titles/` | `Core/TitleDatabase.cpp`, `Data/Sys/wiitdb-*.txt` (GameTDB's) | follows: the lists, the player's `Load/wiitdb.txt`, and which language's list is read |
  | `runtime/ui/covers.cpp`, `runtime/ui/game_list.cpp` (box art) | `UICommon/GameFile.cpp`, `Core/ConfigManager.cpp` (`GetGameTDBImageRegionCode`) | follows: the cover's ID, region and custom covers |
- **[PPSSPP](https://github.com/hrydgard/ppsspp)** by Henrik Rydgård and the PPSSPP Project (GPL-2.0-or-later, used here
  under GPL-3.0-or-later): the base for playing PSP games, as Dolphin is for GameCube/Wii. Its system,
  sound and picture code is in the library `recomparch_psp` beside the program, built from its own source, fetched by
  `tools/psp/fetch_ppsspp.py`, at commit 06d5847 of Aug 12 2026: later versions hold much that was read out of the console's
  system software. `tools/psp/ppsspp_cuts.py` lists what is left out and why (keys and decryption, what was read out of the
  system software, the interface of modified consoles, fonts, PPSSPP's user interface and network). The files below are adapted from it, keep its
  copyright and licence and say what was changed.
  PPSSPP itself holds work of others: from Dolphin most of `Common/` (memory, what the processor can do, code writers, clock,
  log), from [PSPSDK](https://github.com/pspdev/pspsdk) numbers and structures (BSD; Copyright (c) 2005 adresd, Marcus R. Brown,
  James Forshaw, John Kelley, Jesper Svennevid; the notice opens PPSSPP's `LICENSE.TXT` and goes along with every package,
  as `licenses/PPSSPP.txt`; where the source is: `PPSSPP-SOURCE.txt` there).
  Twelve of the old Dolphin files there still say "version 2.0" or "GPLv2" without "or later" (`CPUDetect`, `CodeBlock.h` and
  the ones for other processors). They fit all the same: Dolphin put this code under GPL-2.0-or-later in 2015, as its own
  copies say today, and PPSSPP calls itself GPL-2.0-or-later.

  | RecompArch | From PPSSPP (commit 161d8cf; `families/psp/`: 06d5847) | How |
  |---|---|---|
  | `runtime/psp/vfpu_math.cpp` | `Core/MIPS/MIPSVFPUUtils.cpp` (`vfpu_dot`, `vfpu_sin` and the other functions with their tables, `vrnd_*`, `vfpu_h2f`, `vfpu_f2h`; by fp64 and PPSSPP's authors, from measurements on PSPs) | ported: the arithmetic and tables unchanged, on float bits instead of floats, only the portable dot product |
  | `runtime/psp/vfpu_ops.h` | `Core/MIPS/InterpreterVFPU.cpp`, `MIPSVFPUUtils.cpp` (`vfpu_mul`, `vfpu_div`, `vfpu_minmax_key`); `docs/cpu-equivalence.md` (what a PSP gives for NaNs and denormals) | adapted: one function per operation |
  | `tools/mips/vfpu.py` | `Core/MIPS/InterpreterVFPU.cpp`, `MIPSVFPUUtils.cpp` (register numbering), `MIPSTables.cpp` (encodings) | adapted: writes C at build time; which registers and prefixes each vector instruction uses |
  | `tools/blood/mips/vector.blood` | the same | the same as `tools/mips/vfpu.py`, which it translates into Blood |
  | `tools/mips/allegrex.py` | `Core/MIPS/MIPSTables.cpp`, `MIPSCodeUtils.h` (`AllegrexBitOp`), `Interpreter.cpp` | follows: which words mean which instruction, what each does in odd cases (division by zero, control registers), how many cycles it costs, after which branches the clock is looked at |
  | `tools/blood/mips/allegrex.blood`, `tables.blood` | the same | the same: what the Python file has from there, translated into Blood |
  | `runtime/psp/fpu_ops.h`, `allegrex_ops.h` | `docs/cpu-equivalence.md`, `Core/MIPS/Interpreter.cpp` | reference only: the float unit's rules for NaNs, rounding and tiny numbers, and what a division by zero leaves behind |
  | `tools/psp/prx.py` | `Core/ELF/ElfReader.cpp` (`LoadInto`, `LoadRelocations`, `LoadRelocations2`), `Core/HLE/sceKernelModule.cpp` (the import and export tables) | ported to Python; it also writes down every relocated place |
  | `tools/psp/pbp.py` | `Core/ELF/PBPReader.h` | reference only: the order of a package's parts |
  | `families/psp/gpu_choice.cpp` | `GPU/GPU.cpp` | adapted: only the software renderer |
  | `families/psp/absent/Core/HLE/plain_module.inc` | `Core/HLE/sceKernelModule.cpp` (`__KernelLoadELFFromPtr`) | adapted: only plain programs, encrypted ones are refused |
  | `families/psp/psp_base.cpp` | `headless/Headless.cpp` (`RunAutoTest`, `main`) | follows: how a program is started and run frame by frame |
  | `families/psp/compiled.cpp` (the loop) | `Core/MIPS/MIPSTables.cpp`: `RunUntilDowncountZeroFast`, `MIPSInterpret_RunUntil` | written anew after them: which steps the interpreter takes, what they cost and what stops them |
  | `runtime/psp/psp_cpu.h` (the processor state) | `Core/MIPS/MIPS.h`: the order of `MIPSState`'s fields | the layout only, compared when the console is built |
  | `families/psp/absent/`, `absent.cpp` | names of functions and types from PPSSPP's headers | reference only: empty stand-ins for the parts left out |
  | `families/psp/atrac_test.cpp` | `Core/HLE/AtracCtx.cpp` (`Atrac::CreateDecoder`, how the ATRAC3 decoder is set up) | follows: the same decoder set-up, on our own test files |
  | `families/psp/absent/Core/HLE/sceAudiocodec.h`, `families/psp/atrac_bitrate.h` | names only (`SceAudiocodecCodec`, `IsAtrac3StreamJointStereo`, `Bitrate`) | our own: the codec block's size, the joint-stereo rule and the bit rate written from public ATRAC3 facts, without PPSSPP's sceAudiocodec files or its bit-rate formula |
  | `families/psp/audiocodec.h`, `audiocodec.cpp`, `audiocodec_hle.cpp`, `audiocodec_test.cpp`, `tools/psp/audiocodec_check.sh`, `tools/tests/psp/acodecplay/` | `Core/HW/SimpleAudioDec.h`, `Core/HW/Atrac3Standalone.cpp` (the decoder wrapper it calls), `Core/HLE/AtracCtx.cpp` (`Atrac::CreateDecoder`: the ATRAC3 decoder set-up, by way of `atrac_test.cpp`), `Core/HLE/HLE.h` / `FunctionWrappers.h` (how a library's function table is given) | our own sceAudiocodec (clean-room tier T2, unit A): the layout of the game's codec block comes from a note written for us from facts in LightMP3 (Sakya, GPL-2.0-or-later) and cooleyes' libpmp (GPL-2.0-or-later), reverse-engineered by them for interoperability, no code taken; names and prototypes from PSPSDK's `pspaudiocodec.h` (BSD, hitchhikr); decoding by at3_standalone (FFmpeg, LGPL-2.1-or-later), minimp3 (CC0) and, only when built with `RECOMP_PSP_SYSTEM_AAC=ON`, the system's libavcodec for AAC (FFmpeg, LGPL-2.1-or-later, linked, not shipped). Never seen by its writer: PPSSPP's sceAudiocodec files or any other emulator's |
  | `tools/tests/data/psp_golden.json` | PPSSPP run on this project's own made-up instructions and programs | checksums of its results |
  - Parts of PPSSPP's own code come from [JPCSP](https://github.com/jpcsp/jpcsp) (GPL-3.0-or-later), as its comments say: the font
    code, pieces of the thread manager and of the sound mixer.
  - Libraries in PPSSPP's source that are built with it: FFmpeg's ATRAC3 decoders (at3_standalone, LGPL-2.1-or-later), Basis
    Universal, jpge and cpu_features (Apache-2.0), cityhash, gason, udis86, libzip, snappy, zstd, libchdr, SFMT and RapidJSON
    (BSD / MIT), libpng, zlib, LZMA SDK, minimp3 (their own free licences or public domain), HqMAME/xBRZ by Zenju (GPL).
    Their notices: `licenses/PPSSPP-libraries.txt` in every package, written by `tools/psp/licences.py` from the source itself.
  - **PSP program decryption with the player's own key file** (`runtime/install/psp_decrypt/`, built only with
    `RECOMP_PLAYER_KEYS=ON`; owner's order of Dec 23 2026): adapted from PPSSPP at commit 06d5847. Every built-in key table
    (306 of them) was removed by a script and replaced by an empty buffer that the player's key file fills by name; none of
    PPSSPP's key values is in RecompArch. KIRK commands 12, 13, 16 and 17 (not used to decrypt programs) were cut out.
    Save data (`runtime/install/psp_save_crypt.h`) uses PPSSPP's save cipher the same way: its 6 tables removed too.
    Notices: `data/licenses/psp-decrypt.txt`.

    | RecompArch | From PPSSPP 06d5847 | Licence | How |
    |---|---|---|---|
    | `psp_decrypt/ext/libkirk/kirk_engine.c`, `kirk_engine.h` | `ext/libkirk/` (KIRK engine by Draan and the PSP scene names in its header) | GPL-3.0-or-later | adapted: keys removed, missing-value checks, commands 12-17 cut; KIRK 1/10 refuse a block whose data size and offset don't fit the buffer (a cut-short file read past its end), decrypted keys and AES key schedules wiped before returning |
    | `psp_decrypt/ext/libkirk/AES.c`, `AES.h` | `ext/libkirk/AES.c` (rijndael-alg-fst by Rijmen, Bosselaers, Barreto, public domain, via OpenBSD; CBC and CMAC parts of libkirk) | public domain / GPL-3.0-or-later | unchanged; the one AES block (`recomp_aes`) of the PSP's, the PS Vita's and the Nintendo 3DS's decryption |
    | `psp_decrypt/ext/libkirk/bn.c`, `ec.c` | `ext/libkirk/` (Segher Boessenkool) | GPL-2.0 or GPL-3.0, used under GPL-3.0 | unchanged |
    | `psp_decrypt/ext/libkirk/kirk_common.h` | `ext/libkirk/kirk_common.h` | as libkirk | unchanged |
    | `psp_decrypt/Core/ELF/PrxDecrypter.cpp` | `Core/ELF/PrxDecrypter.cpp` (no header of its own; PPSSPP: GPL-2.0-or-later) | GPL-2.0-or-later, used under GPL-3.0-or-later | adapted: keys removed, missing-value checks, our own header in place of PPSSPP's `Common/`; `pspDecryptPRX` takes the output buffer's size and gives it to KIRK as the output bound (KIRK's input stays the file's own bytes, as in PPSSPP) and wipes KIRK's state before returning |
    | `psp_decrypt/Core/HLE/sceChnnlsv.cpp` | `Core/HLE/sceChnnlsv.cpp` (save-data cipher and MAC) | GPL-2.0-or-later (its header), used under GPL-3.0-or-later | adapted: its 6 key tables removed (`psp_save_*` in the key file), missing-value checks, game-facing HLE wrappers and module tables left out, KIRK set up per call with 20 bytes of system randomness in its generator (one setup per call seeded only by the clock in seconds gave two saves in the same second the same IV) and wiped afterwards |
    | `psp_decrypt/Core/Dialog/SavedataCrypt.cpp` | `Core/Dialog/SavedataParam.cpp`: `EncryptData`, `DecryptData`, `UpdateHash`, `BuildHash` | GPL-2.0-or-later (its header), used under GPL-3.0-or-later | taken out of the class; `UpdateHash` writes PPSSPP's result for the fuse-key hash (16 bytes of 0x01) without running the steps that always fail; for checking a save (`PspSave_CheckSfoHash`) it keeps the file's own 11D0 hash instead |
    | `psp_decrypt/psp_save_chnnlsv.h` | `Core/HLE/sceChnnlsv.h`: the two context structs and the six `sceSd*` prototypes | GPL-2.0-or-later (its header), used under GPL-3.0-or-later | PPSSPP's includes and HLE registration left out; our own declarations (`psp_save_begin`/`end`, `psp_savedata`) added |
    | `psp_decrypt/*.slots.inc`, `psp_key_slots.h`, `psp_key_switch.h`, `psp_prx_decrypt.h`, `ext/libkirk/SHA1.h`, `psp_sha1.cpp` | ours | GPL-3.0-or-later | names and sizes only; SHA-1 goes to the program's own |

    Not used: PPSSPP's `PrxDecrypter.h` (its header says GPL version 2.0 without "or later"), libkirk's `SHA1.c`/`SHA1.h` (no
    licence statement of their own), `amctrl.c` (encrypted game data and downloads; it states no licence either), and every key table.
  - **PS3 programs, downloads and locked disc images with the player's own files** (`runtime/install/ps3_plain.cpp`,
    `ps3_plain.h`, `ps3_aes.h`; decryption only with `RECOMP_PLAYER_KEYS=ON`; owner's decision of Dec 23 2026): written in C++
    after the SELF/SPRX, NPDRM, .rif/act.dat and .rap layouts and steps of [libsce](https://github.com/LittleBigRefresh/libsce)
    (LittleBigRefresh, MIT, Zig, commit a21647b: `src/certified_file.zig`, `Self.zig`, `sce.zig`, `npdrm_keyset.zig`,
    `unself.zig`). libsce keeps every key outside its code, in two JSON files; those files are not used or copied. A script
    read them in memory for the NAMES and sizes of the values only (`ps3_key_names.inc`); the values come by those names from
    the player's key file `keys/ps3.key`. The steps of the .rap licence's five rounds (a permutation-ordered XOR, chain and
    128-bit subtraction with borrow) are libsce's; the code, here and in the test, is written in our own form. AES
    written from FIPS-197 (the S-box computed from its definition in section 5.1.1: the inverse by exponentiation, then
    equation 5.1), inflate from RFC 1950/1951 (structured like zlib's puff.c by Mark Adler, zlib licence), the disc layer's
    sector layout from public descriptions. RPCS3's code was not read. libsce's vendored `aes/aes.c` (PolarSSL,
    GPL-2.0-or-later) is not used.
    Notice: `data/licenses/ps3-libsce.txt`.
- **[JPCSP](https://github.com/jpcsp/jpcsp)** (GPL-3.0-or-later): PSP downloaded games with the player's own files
  (`runtime/install/psp_npdrm/npdrm.cpp`, `runtime/install/psp_npdrm.h`): the BB MAC and BB cipher of
  `src/jpcsp/crypto/AMCTRL.java`, `PGD.java`'s `DecryptPGD` and `DRM.java`'s licence-file / act.dat steps
  (`GetKeyFromRif`, `DecryptActdat`, `GetConsoleKey`), commit 00ac4d6d, ported to C++. Every value JPCSP keeps in
  `KeyVault.java` (and `DRM.java`'s own table) was removed: the steps read them by name from the player's key file.
  `KeyVault.java` itself is not used; KIRK commands 4 and 7 run on libkirk's AES with the player's KIRK rows instead of
  JPCSP's `KIRK.java`. Notices: `data/licenses/psp-decrypt.txt`. Not used: PPSSPP's `amctrl.c` (no licence statement).
- **[powerpc-rs](https://github.com/encounter/powerpc-rs)** (formerly ppc750cl) by Luke Street
  (MIT OR Apache-2.0, used here under MIT): the recompiler's PowerPC instruction tables,
  `tools/ppc_isa.py`, are generated from its `isa.yaml` (commit 4643ee0: the base set, the
  Gekko/Broadway paired singles, and fsqrt/fsqrts from its 64-bit set) by
  `tools/gen_ppc_isa.py`; the file keeps its MIT notice. `tools/ppc.py` decodes with them
  (tlbia, which isa.yaml doesn't have, comes from the PowerPC Programming Environments Manual).
- **[Aurora](https://github.com/encounter/aurora)** by Luke Street (MIT): the Wii Remote
  replacement `runtime/input/wpad_hle.cpp` keeps these parts of the WPAD code in its
  `lib/revolution/wpad/wpad.cpp` (commit f77492f): the layout of the per-channel record,
  setters that hand back the callback they replace, the accept-connection flag (always on
  here), the status value 3, and reporting a connection before an extension change. Two
  things do not come from Aurora but keep the behaviour this program had before its rewrite:
  when completions run (a request made from inside a callback finishes in the same pass) and
  what probing a bad channel answers (-1, with device type 253). It runs behind an adapter to
  the game's own WPAD functions (guest registers, guest memory and guest callbacks); the file
  keeps Aurora's MIT notice and lists what was changed.
- **[Free Riders Recompiled](https://github.com/YuutaTsubasa/Free-Riders-Recompiled)** by
  YuutaTsubasa, knuckleslee and contributors (GPL-3.0-or-later): Kinect / NUI emulation
  research for Sonic Free Riders and the pad mapping for every race action that its players
  tested, and how a Kinect's cameras become a skeleton without Microsoft's runtime.
  RecompArch's Kinect input (`runtime/motion/`: without a sensor, and with a real Kinect on its
  open driver) copies or adapts these parts of it (commit e2ea76b3); each file says so at the top, with FRR's copyright and licence,
  and lists what was changed:

  | RecompArch | From Free Riders Recompiled (`src/...`) | How |
  |---|---|---|
  | `runtime/motion/motion_race.h`, `motion_race.cpp` | `nui_race.h`, `nui_race.cpp` (`RaceInput`, `race_axis`, `race_reach_bits`, `race_bike_trick_hand`) | adapted: the pad table, spin detection, lean without the negative zero, reach, the bike trick's hand, now as game-neutral race actions; the actions FRR answers in its detector hooks (shake, paddle, wipe, hold hands) and the air-trick window are worked out here |
  | `runtime/motion/motion_body.h`, `motion_body.cpp` (`MenuHand`, `StandingPose`) | `nui_skeleton.h`, `nui_skeleton.cpp` (`NuiSkeletonEmulation`) | adapted: the menu hand (raise rule, stick, pointer, parking, SKIP), the measured cursor law and the standing pose's numbers; no guest memory. `BodyPoser` (the race poses) is RecompArch's own |
  | `runtime/motion/motion_smooth.h`, `motion_smooth.cpp` (`MenuHandSteadying`) | `pose_stability.h`, `pose_stability.cpp` (`MenuHandSteadying`) | adapted (the menu hand steadying); `PoseSmoother` is RecompArch's own |
  | `runtime/motion/motion_slots.h`, `motion_slots.cpp` (`PlayerSlots`, `ExpireBodies`) | `kinect_sensor.h`, `kinect_sensor.cpp` (`KinectPlayerSlots`, `kinect_expire_frame`) | adapted (two player slots, the half-second expiry); the frame writers are RecompArch's own |
  | `runtime/motion/pose_estimator.h`, `pose_estimator.cpp` | `pose_estimator.h`, `pose_estimator.cpp`, `pose_estimator_none.cpp`, `camera_capture.h` (`CameraFrame`) | adapted: the landmark and picture types, the one pose interface for the webcam and the Kinect |
  | `runtime/motion/camera_capture.h`, `camera_capture.cpp` | `camera_capture.h`, `camera_capture.cpp` | adapted (webcam, batch 14): YUY2 / NV12 / YUV_420_888 conversion, the upright turn, the camera by name; the camera controls left out |
  | `runtime/motion/camera_capture_win32.cpp`, `camera_capture_v4l2.cpp`, `camera_capture_android.cpp` | `camera_capture_win32.cpp`, `camera_capture_v4l2.cpp`, `camera_capture_android.cpp` | adapted: Media Foundation loaded at run time, no SDL on Android (the app asks the permission), the camera gate |
  | `runtime/motion/pose_mediapipe.h`, `pose_mediapipe.cpp` | `pose_mediapipe.h`, `pose_mediapipe.cpp` | adapted: the MediaPipe detector anchors and decode, model inputs, landmark decode |
  | `runtime/motion/pose_onnx.cpp` | `pose_mediapipe_onnx.cpp`, `pose_estimator_onnx.cpp` | adapted: ONNX Runtime loaded at run time (never linked), only the MediaPipe models |
  | `runtime/motion/pose_skeleton.h`, `pose_skeleton.cpp` | `pose_skeleton.h`, `pose_skeleton.cpp`, `pose_nui_joints.h` | adapted: the 17 points to the 20 Kinect joints, scale, mirror |
  | `runtime/motion/pose_filter.h`, `pose_filter.cpp` | `pose_smoothing.h/.cpp`, `pose_stability.h/.cpp` (`PoseStabilizer`) | adapted: the 1-Euro smoothing and the limb stabiliser |
  | `runtime/motion/camera_race.h`, `camera_race.cpp` | `camera_race_motion.h`, `camera_arm_activity.h`, `camera_leg_activity.h`, `camera_overthrow.h` | adapted: lean, crouch / jump, lean forward, brake, kick and throw from the body; reading the sensor's skeleton and handing out family.h's race actions (`CameraRaceInput`) is RecompArch's own |
  | `runtime/motion/camera_player.h`, `camera_player.cpp` | `camera_player.h`, `camera_player.cpp`, `camera_input.h` (`CameraInputSelection`) | adapted: the camera's worker thread, the pad taking over; the off switch, preview copy and test hooks are RecompArch's own |
  | `runtime/motion/sensor_depth.h`, `sensor_depth.cpp` (batch 13: a real Kinect) | `kinect_depth_body.h`, `kinect_depth_body.cpp`, `kinect_v2_depth.h`, `kinect_v2_depth.cpp` | adapted: the skeleton from the pose model's landmarks placed on the depth picture (with FRR's measured joint places for a v1 / v2 runtime), the colour-to-depth grid, the player cut, the depth-and-player format, the halving of libfreenect's depth, and a Kinect v2's depth moved into a virtual v1 (FRR's fit and sensor views; its player and ideal views are not carried) |
  | `runtime/motion/sensor_smooth.h`, `sensor_smooth.cpp` | `nui_transform_smooth.h`, `nui_transform_smooth.cpp`, `kinect_smoothing.h`, `kinect_smoothing.cpp` | adapted: the Kinect library's NuiTransformSmooth (Holt smoothing with a jitter radius), on RecompArch's bodies |
  | `runtime/motion/sensor_kinect.h`, `sensor_kinect.cpp` (`Tracker`) | `kinect_sensor_freenect.cpp` (`FreenectKinect::track`), `kinect_sensor_freenect2.cpp` (`FreenectKinectV2::run`) | adapted: the tracking steps on a driver's pictures; the library loading, the worker and the service's side are RecompArch's own |
  | `runtime/motion/kinect_driver/driver_freenect.cpp`, `driver_freenect2.cpp` (the Kinect driver library) | `kinect_sensor_freenect.cpp`, `kinect_sensor_freenect2.cpp` | adapted: the libfreenect / libfreenect2 device code, for Windows and Linux, cameras only |

  `runtime/motion/camera_gate.*` (the camera rules) and the hub's camera page
  (`runtime/ui/camera_ui.*`) are RecompArch's own.

  Facts FRR found (the Kinect library's addresses in the game, the skeleton frame's layout,
  the voice words, the two-skeleton limit) are used in RecompArch's own words elsewhere
  (`runtime/family/family.h`, `runtime/motion/motion_voice.*`, `motion_depth.*`,
  `motion_service.*`); no FRR code is in `cores/`, `family.h` or `recipes/`. Nothing comes from
  the "No Kinect Patch".
- **[melonDS](https://github.com/melonDS-emu/melonDS)** by Arisotura and the melonDS team
  (GPL-3.0-or-later): the base of the Nintendo DS support.
  Its files keep their names, copyright and licence headers; a changed one says so right below its
  header (commit 068ef39). The melonDS team has no part in RecompArch and doesn't support it.

  | RecompArch | melonDS (`src/...`) | How |
  |---|---|---|
  | `runtime/nds/melonds/` (the console: both processors, memory, 2D and 3D pictures, sound, cartridge, touch, clock) | the same names in `src/`, and `freebios/` | taken as they are; in 21 files the parts for the Nintendo DSi, the encryption of cartridges, a real console's wireless calibration, the driver for an SD card, the "SNES Gaussian" sound option or an unused include are left out, or RecompArch's own save chip (`runtime/nds/nds_save.*`) answers. `README.txt` there lists what else is left out. In `ARM.cpp`, `ARMJIT.h`, `CP15.cpp` and `NDS.cpp` a small hook lets code compiled ahead of time (`runtime/nds/nds_code_hook.h`) run in place of the interpreter and hear of writes to code. In `NDS.cpp` the lock on the lower part of the second processor's BIOS isn't applied to the free one, whose division never ended with it. The 3D picture is drawn by a thread of its own as in melonDS; in `GPU3D_Soft.*` (and with one line each in `GPU.cpp`, `GPU3D.cpp` and `GPU_Soft.*`) that thread and the console wait for each other in RecompArch's own way |
  | `tools/nds_recomp.py` (the time of each instruction; the cases in which the two processors differ) | `ARM.h`, `ARM.cpp` (`AddCycles_*`) (commit 068ef39) | follows: these times, in code of RecompArch's own |
  | `tools/blood/arm/nds.blood` | the same | the same: what the Python file has from there, translated into Blood |
  | `runtime/nds/nds_platform.cpp` | `Platform.h` | written new to its declarations |
  | `runtime/nds/melonds/NDSCart/BTSerialPeer.*`, `CarNavi.*`, `CartRetailNavi.*`, the timer for a cartridge in `NDSCart.*`, `tools/nds_test/navi_test.cpp` | the fork [Flankrat/melonDS](https://github.com/Flankrat/melonDS), branch `kuruma-de-ds` (commit 57516c68, GPL-3.0-or-later): the same names in `src/NDSCart/`, `tests/kuruma/main.cpp` | taken as they are, but for two map colours in place of twenty (the test without its patches): the Bluetooth chip in Kuruma de DS's cartridge and the car navigation unit it talks to. The fork builds on Davey-Hughes's keyboard for Typing Adventure (melonDS pull request 2755), and thanks windwakr, kynex7510 (PTSM) and shonumi, whose published findings about these cartridges showed what the chip is asked |
  | `tools/arm/v5te.py` (BKPT raises the undefined instruction exception; LDRD into its own base register keeps the loaded value) | `ARM_InstrTable.h`, `ARMInterpreter_LoadStore.cpp` (`A_LDRD`) (commit 068ef39) | follows: these two behaviours, in code of RecompArch's own |
  | `tools/blood/arm/emit_ext.blood`, `decode_arm.blood` | the same | the same: what the Python file has from there, translated into Blood |
  | `tools/arm/semantics.py` (LDM with writeback and its base register in the list, on ARMv5TE: the moved address stays if the base is the only register or not the last one) | `ARMInterpreter_LoadStore.cpp` (`A_LDM`) (commit 068ef39) | follows: this one behaviour, in code of RecompArch's own |
  | `tools/blood/arm/semantics.blood` | the same | the same: what the Python file has from there, translated into Blood |

  In that folder with licences of their own: **FreeBIOS** by Gilead Kutnick (BSD-2-Clause,
  `freebios/drastic_bios_readme.txt`), the free replacement of the console's system calls, with its
  division changed by RecompArch (`freebios/src/bios_common.s`: the rest's sign, and -2147483648);
  **[FatFs](http://elm-chan.org/fsw/ff/)** by ChaN (`fatfs/LICENSE.txt`);
  **[blip-buf](https://code.google.com/archive/p/blip-buf/)** by Shay Green (LGPL-2.1-or-later,
  `blip-buf/license.txt`).

- **[Cemu](https://github.com/cemu-project/Cemu)** by the Cemu contributors (MPL-2.0): the base of the
  Wii U support (a library beside the program, `recomparch_wiiu`; its licence: `licenses/Cemu-LICENSE.txt`). Files taken from it stay under the MPL-2.0; each
  says so at its top, with the file it comes from and what was changed (commit cf79c58):

  | RecompArch | Cemu (`src/...`) | How |
  |---|---|---|
  | `tools/rpx.py` | `Cafe/OS/RPL/rpl.cpp`, `rpl_structs.h`, `Cafe/HW/MMU/MMU.h` | the layout of `.rpx` / `.rpl` files, the order of the linking steps, the memory areas, the names of the system libraries; written new |
  | `runtime/cpu/ppc_espresso.h`, `tools/cafe_recomp.py` | `Cafe/HW/Espresso/Interpreter/PPCInterpreterLoadStore.hpp`, `PPCInterpreterInternal.h` | what a reservation (`lwarx` / `stwcx.`) means between cores, the numbers of the user-mode registers; written new |
  | `tools/blood/espresso.blood` | the same | the same: what the Python file has from there, translated into Blood |
  | `runtime/cafe/common/` | `Common/betype.h`, `MemPtr.h`, `StackAllocator.h`, `CafeStaticVar.h`, `.cpp`, `Cafe/OS/common/OSUtil.h`, `OSCommon.h` (variable argument lists), `Cafe/HW/Espresso/PPCCallback.h` | ported: big-endian values and addresses in guest memory, calls between the game and the system's functions |
  | `runtime/cafe/coreinit/` | `Cafe/OS/libs/coreinit/coreinit_Alarm`, `_Atomic`, `_Coroutine`, `_DynLoad`, `_FG`, `_FS`, `_GHS`, `_Init`, `_IPCBuf`, `_LockedCache`, `_MEM`, `_MEM_BlockHeap`, `_MEM_ExpHeap`, `_MEM_FrmHeap`, `_MEM_UnitHeap`, `_Memory`, `_MessageQueue`, `_Misc`, `_MPQueue`, `_OSScreen` (without Cemu's font), `_Scheduler.h`, `_Spinlock`, `_Synchronization`, `_SysHeap`, `_SystemInfo`, `_Thread`, `_ThreadQueue`, `_Time` | ported: the console's threads, locks, alarms, clocks, memory heaps, C library helpers, text output and start of a program as games see them |
  | `runtime/cafe/cafe_threads.cpp` | the other half of `coreinit_Thread.cpp`, `coreinit_Scheduler.cpp` | written new (which thread runs when, host threads, fibers); a thread's time share and its small variation have Cemu's numbers |
  | `runtime/cafe/coreinit/fsa_types.h`, `iosu_fsa.h` | `Cafe/IOSU/fsa/fsa_types.h`, `iosu_fsa.h` | ported: what a file request and its answer look like |
  | `runtime/cafe/proc_ui/` | `Cafe/OS/libs/proc_ui/proc_ui` | ported: how a program is told to give up the screen and to end |
  | `runtime/cafe/cemu/Cafe/HW/Latte/` | `Cafe/HW/Latte/` (`Common`, `Core`, `ISA`, `LegacyShaderDecompiler`, `Renderer`, `Renderer/Vulkan`) | ported: works through a game's graphics commands and draws them with Vulkan, translates its shaders. Without Cemu's window and swapchain, graphic packs, OpenGL, Metal, scaling shaders, the compression dictionaries of its shader cache and its code for where textures lie in memory (`runtime/cafe/cafe_tiles.cpp` is RecompArch's own) |
  | `runtime/cafe/cemu/Cafe/OS/libs/gx2/`, `TCL/` | `Cafe/OS/libs/gx2/`, `TCL/` | ported: the console's graphics library as games call it |
  | `runtime/cafe/cemu/Cafe/OS/libs/snd_core/` | `Cafe/OS/libs/snd_core/` (`ax.h`, `ax_internal.h`, `ax_aux`, `ax_exports`, `ax_ist`, `ax_mix`, `ax_multivoice`, `ax_out`, `ax_voice`) | ported: the console's sound library AX (snd_core, sndcore2) as games call it; its finished frames go to RecompArch's host (`cafe_sound.h`) instead of Cemu's sound devices, every 3 ms of guest time |
  | `runtime/cafe/cemu/Cafe/OS/libs/snd_user/` | `Cafe/OS/libs/snd_user/` | ported: the mixer above AX (snd_user, snduser2) as games call it. Without the effects (AXFX): `runtime/cafe/cafe_sound_effects.cpp` is RecompArch's own and gives back silence for them |
  | `runtime/cafe/cemu/util/` | `util/ChunkedHeap`, `VirtualHeap`, `containers` (`IntervalBucketContainer.h`, `LookupTableL3.h`), `helpers` (`ClassWrapper.h`, `ConcurrentQueue.h`, `MemoryPool.h`, `Serializer`, `StateHasher.h`, `StringBuf.h`, `fspinlock.h`), `math` | ported: small helpers of the files above |
  | `runtime/cafe/cafe_shader_cache.cpp`, `runtime/cafe/cemu_names/` | the names in `Cemu/FileCache/FileCache.h`, `Common/precompiled.h`, `config/`, `Cafe/CafeSystem.h` (with three title numbers) | written new: what the ported files expect around them |
  | `runtime/cafe/cafe_pad.cpp`, `cafe_life.cpp` | `Cafe/OS/libs/vpad`, `Cafe/OS/libs/coreinit/coreinit_Misc.cpp` | follows: the layout of what the GamePad reports, what a program is told about itself; written new |
  | `runtime/cafe/cafe_little_libs.cpp` | `Cafe/OS/libs/dmae/dmae.cpp`, `Cafe/OS/libs/coreinit/coreinit_MCP.cpp` | follows: what copies and the console's settings answer; written new |
  | `runtime/cafe/cafe_files.cpp` | `Cafe/IOSU/fsa/iosu_fsa.cpp`, `Cafe/Filesystem` | follows: the answers a game gets, the most files open at once, the free space it is told; written new |
  | `runtime/cafe/cafe_loader.cpp`, `cafe_start.cpp` | `Cafe/OS/RPL/rpl.cpp` (the names of its functions), `Cafe/HW/MMU/MMU.cpp`, `coreinit.cpp` | follows: the console's memory areas, the order in which coreinit gets ready; written new |

- **[wudd](https://github.com/wiiu-env/wudd)** by Maschell (Copyright (C) 2016-2021, GPL-3.0-or-later): the layout of
  Wii U disc images and titles, and how a disc's encrypted tables are read, follow its source (commit f06ecbfc);
  rewritten in `runtime/install/wiiu_plain.cpp`.
- **[Mednafen](https://mednafen.github.io)** by the Mednafen Team (GPL-2.0-or-later): the reference
  for the Sega Saturn. Files taken from it keep its copyright and licence header, with a note of
  what was changed. So far (version 1.32.1, `src/ss`):

  | RecompArch | From Mednafen (`src/ss/...`) | How |
  |---|---|---|
  | `runtime/saturn/scu_dsp.h`, `scu_dsp.cpp` | `scu_dsp_common.inc`, `scu_dsp_gen.cpp`, `scu_dsp_mvi.cpp`, `scu_dsp_jmp.cpp`, `scu_dsp_misc.cpp`, and the DSP parts of `scu.inc` | adapted (the SCU DSP: every instruction, its DMA, timing and the CPUs' ports) into one set of functions that serves the interpreter and the recompiled programs; the files list the changes |
  | `runtime/saturn/mednafen/ss/`, `mednafen/hw_cpu/m68k/` | the console's hardware (both SH-2, SCU, SMPC, VDP1, VDP2, SCSP, CD block, cartridges, controllers) and the 68000, from `src/ss` and `src/hw_cpu/m68k` | as they are; eleven files changed, each with a note at its top (no BIOS file, no disc images, no arcade games, no debugger, saves as bytes, our SCU DSP, compiled SH-2 code) |
  | `runtime/saturn/mednafen/*.h`, `hash/`, `resampler/`, `string/`, `video/`, `cdrom/` | Mednafen's general headers those files need, from `src` (`resampler.h` is Speex's, BSD 3-clause; `gettext.h` is the Free Software Foundation's, LGPL-2.0-or-later) | as they are |
  | `runtime/saturn/machine.inc` | the start, saving and stopping code of `ss.cpp` | rewritten without files and settings |
  | `runtime/saturn/disc.cpp` | `cdrom/CDInterface.cpp` (three small definitions), `cdrom/CDAccess_Image.cpp` (`MakeSubPQ`: the packing of the Q channel's bits, the count down to a track's start), `ss.cpp` (`CalcGameID`: how the game number is trimmed); the interface in `cdrom/CDInterface.h`, `CDUtility.h` (from `src`) | those parts adapted, the file header says where they are; the rest written new: a disc in the form its CD block reads, and how its lists of games are asked |
  | `tools/saturn_sh2.py`, `runtime/saturn/sh2_code.h`, `sh2_run.inc` | `sh7095.h`, `sh7095.inc`, `sh7095_ops.inc` and the run loop of `ss.cpp` | adapted: the SH-2's clock rules, `MAC.L`/`MAC.W` and the pipeline's state, for compiled code that runs beside Mednafen's interpreter |
  | `tools/blood/superh/saturn.blood` | the same | the same: `tools/saturn_sh2.py`'s clock rules, translated into Blood; keeps the notice |

- **[Yabause](https://github.com/Yabause/yabause)** by Theo Berkau, Guillaume Duhamel and others, as kept in
  **[Kronos](https://github.com/FCare/Kronos)** by FCare and others (GPL-2.0-or-later): `runtime/saturn/bios.cpp`, our
  replacement for the Saturn's BIOS, follows its high-level BIOS (`yabause/src/sys/bios/src/bios.c`, commit
  e21fe2f9): which services there are, their arguments and results, and the layout of the backup memory. The picture
  and SCU registers' starting values are those of `yabause/src/ctrl/src/yabause.c` (Guillaume Duhamel, Theo Berkau,
  Anders Montonen). The services themselves are SH-2 programs of our own. No file of the console was used.

## PlayStation 2 groundwork

- **[PCSX2](https://github.com/PCSX2/pcsx2)** by the PCSX2 Dev Team (GPL-3.0-or-later): the
  reference for the PlayStation 2. Files that take from it keep its copyright and licence line with
  a note of what was changed.

  | RecompArch | From PCSX2 | How |
  |---|---|---|
  | `runtime/ps2/ee_float.h` | `pcsx2/PS2Float.cpp` by [GitHubProUser67](https://github.com/GitHubProUser67), from pull request [12001](https://github.com/PCSX2/pcsx2/pull/12001) (commit 81fe6c9a; offered to PCSX2, not merged as of December 22, 2026) | adapted (the console's exact floating point: multiplier, divider, square root, overflow rules), rewritten as plain functions; `tools/ps2_test/fpu_pcsx2.inc` holds results worked out with the original |
  | `runtime/ps2/ee_ops.h` | `pcsx2/MMI.cpp`, `R5900OpcodeImpl.cpp`, `FPU.cpp` (commit af289635) | follows (what each instruction does; its undocumented results are marked in the file), rewritten |
  | `tools/mips/r5900.py`, `runtime/ps2/ee_isa.inc` | `pcsx2/R5900OpcodeTables.cpp` (commit af289635) | follows (which instructions exist, and their names) |
  | `tools/blood/mips/tables.blood` | the same | the same: what the Python file has from there, translated into Blood |
  | `runtime/ps2/vu_ops.h`, `vu_isa.inc` | `pcsx2/VUops.cpp`, `VUflags.cpp`, `x86/microVU_Lower.inl`, `x86/microVU_Misc.h` (commit af289635) | follows (what each vector unit instruction does and which bits name it; the steps and coefficients of the elementary functions, with corrections from recorded results), rewritten |
  | `runtime/ps2/vu.h`, `vu.cpp`, `ee_vu.cpp` | `pcsx2/VUops.cpp`, `VU0microInterp.cpp`, `VU0.cpp` (commit af289635) | follows (how long results take, what waits for what), rewritten |
  | `tools/ps2/vu_find.py` | `pcsx2/Vif_Codes.cpp` (commit af289635) | follows (what the bits of the order MPG mean) |
  | `runtime/ps2/gs.h`, `gs.cpp`, `gs_rows.h` | `pcsx2/GS/GSRegs.h`, `GSTables.cpp`, `GSLocalMemory.h`, `GSLocalMemory.cpp`, `GSClut.cpp`, `GSState.cpp`, `GSDrawingContext.cpp`, `GS/Renderers/SW/GSRendererSW.cpp`, `GSRasterizer.cpp` (commit af289635) | follows (which bits of the graphics chip's registers mean what, how pixels are laid out in its memory, the colour table, transfers, which pixels pass the tests; what was tried on a console), written new |
  | `runtime/ps2/vif.h`, `vif.cpp` | `pcsx2/Vif_Codes.cpp`, `Vif_Unpack.cpp`, `Vif_Transfer.cpp`, `Vif.cpp`, `Vif1_Dma.cpp` (commit af289635) | follows (what the data units' orders and registers do), written new |
  | `runtime/ps2/gif.h`, `gif.cpp` | `pcsx2/Gif_Unit.h`, `Gif.h` (commit af289635) | follows (who may send to the graphics chip when), written new |
  | `runtime/ps2/hardware.h`, `hardware.cpp` | `pcsx2/Dmac.cpp`, `Hw.cpp`, `SPR.cpp`, `Vif1_Dma.cpp`, `Gif.cpp`, `GS.cpp`, `Counters.cpp`, `HwWrite.cpp` (commit af289635) | follows (how transfers read their lists, which bits of the registers mean what; the timers: which bits of their registers mean what, when they count and raise interrupts, how narrow stores to them merge), written new |
  | `runtime/ps2/ipu.h`, `ipu.cpp` | `pcsx2/IPU/IPU.cpp`, `IPU_MultiISA.cpp`, `IPUdma.cpp`, `IPUdither.cpp`, `yuv2rgb.cpp` (commit af289635; the second one GPL-2.0-or-later) | follows (what the film decoder's orders and registers do, when an order ends, its whole-number steps from brightness and colours to red, green and blue), written new |
  | `runtime/ps2/sound.h`, `sound.cpp` | `pcsx2/SPU2/spu2sys.cpp`, `Mixer.cpp` (commit af289635) | follows (the levels of the sound-data input's and the core's volumes), written new |
  | `runtime/ps2/ee_wide.h` | the same rules as `ee_float.h` (pull request 12001) | our own way to keep the exact numbers in doubles |
  | `runtime/ps2/vu_built.h`, `tools/ps2/vu_translate.py` | `pcsx2/VUops.cpp`, `VUflags.cpp`, `VU1microInterp.cpp`, `x86/microVU.h`, `x86/microVU_Compile.inl` (commit af289635) | follows (how long results take, what waits for what; the idea of building a block once per state of the pipeline), rewritten |

- **[ps2autotests](https://github.com/unknownbrackets/ps2autotests)** by its contributors (ISC): results
  recorded on a real console. `tools/ps2_test/fpu_hardware.inc` and `vu_hardware.inc` hold its results
  of floating-point and vector unit instructions, `ee_hardware.inc` those of the whole-number, multimedia,
  load, store and branch instructions, as
  numbers, with its notice.
- **[PS2SDK](https://github.com/ps2dev/ps2sdk)** by the ps2dev contributors: its documentation of file
  layouts, system call numbers and the link between the console's processors; from its sound module audsrv
  (commit f59ffda), the calls, their numbers and answers, the ring sizes and the bytes each format uses per
  block that `runtime/ps2/sound.h` and `sound.cpp` answer with. No code is used.
- **[Play!](https://github.com/jpd002/Play-)** by Jean-Philip Desjardins (BSD 2-clause, commit fcca0c4a):
  `runtime/ps2/iop.h` and `iop.cpp` answer the I/O processor's calls about files, pads and memory cards with
  code written new; the odd cases games rely on follow Play!'s modules. `runtime/ps2/iop_modules.h`,
  `iop_modules.cpp` and `iop_library.cpp` run the programs a disc brings for that processor: which functions
  they find in which library, by which number, their structures in memory and their error numbers follow
  Play!'s `Source/iop/IopBios.cpp` and the modules beside it, written new. `runtime/ps2/system.cpp`: the idea
  that the table of system calls has to lie in memory. `runtime/ps2/ipu.h` and `ipu.cpp`: the film decoder's
  orders follow his `Source/ee/IPU.cpp`, written new. Its copyright line is in the files of the I/O
  processor and of the film decoder, and its notice in `data/licenses/play.txt`.
- **mymc** by Ross Ridge (public domain): the memory card's
  layout in `runtime/ps2/memory_card.h` and `memory_card.cpp` follows his description and his program;
  the code is written new. The card file is the 8 MB `.ps2` form PCSX2 uses, so players can bring their cards.

## Nintendo 64 (in development: in the program, not shown yet)

The console's hardware is ares's; the processor, the recompiler and the family are RecompArch's own. The processor part (`tools/mips/vr4300.py`,
`vr4300_model.py`, `n64_finder.py`, `n64_code.py`, `n64_emit.py`, `runtime/n64/vr4300_ops.h`, `vr4300_run.h`) was written from
public documents, on RecompArch's own MIPS code (`tools/mips/isa.py`, `flow.py`). It holds no code of another project.

| What | From | How |
|---|---|---|
| the hardware: signal processor, drawing chip's commands, picture, sound, memory, cartridge, pads; the processor, only for a homebrew cartridge's loader | [ares](https://github.com/ares-emulator/ares) 99a40a4 by the ares team, Near and others (ISC): the files listed in `cmake/ares-n64-files.txt` | unchanged, downloaded by the build |
| drawing on the graphics card | parallel-RDP and parts of Granite by Hans-Kristian Arntzen (Themaister) (MIT), volk by Arseny Kapoulkine (MIT), Vulkan-Headers (Apache-2.0), as they lie in ares | the same |
| what those files need | [sljit](https://github.com/zherczeg/sljit) (BSD-2-Clause), [sse2neon](https://github.com/DLTcollab/sse2neon) (MIT), [xxHash](https://github.com/Cyan4973/xxHash) (BSD-2-Clause) | the same |
| `runtime/n64/ares_stub/`, `n64_console.cpp`, `n64_processor.cpp` | written for RecompArch, with the names ares's files call | |

Not used, downloaded or shipped: the console's start-up programs and the lock-out chips' programs in ares's archive, and `ares/n64/cic`
(`cmake/ares-n64.cmake` says why). What the start-up program leaves behind, and the header of a cartridge, are described on
[n64brew.dev](https://n64brew.dev/wiki/Main_Page).

- **[libdragon](https://github.com/DragonMinded/libdragon)** (Unlicense): how its cartridges hold their program (`tools/n64/homebrew.py`, our
  own code); its examples are what the console is tried with. None of its code is here.
- **[ares](https://github.com/ares-emulator/ares)** by the ares team, Near and contributors (ISC): also the reference
  for the processor. The results of 1206 single instructions run by its interpreter (commit 99a40a48) decide what the processor's
  manual leaves open: division by zero, 32-bit instructions on registers that aren't sign-extended, odd floating-point
  registers.
- **NEC's VR4300, VR4305, VR4310 User's Manual** (U10504EJ7V0UM00): what each instruction, register and exception does. The
  comments name its sections.
- **[LLVM](https://llvm.org)** (Apache-2.0 with LLVM exceptions): its reading of 4925 instruction words, to check the table.

## Online services

- **[GameTDB](https://www.gametdb.com)**: the hub's box art (View > Box art) is the cover scans
  from art.gametdb.com, downloaded by the hub as Dolphin's "Download Game Covers from
  GameTDB.com" does (the same address scheme, the disc's own game ID and Dolphin's choice of
  cover region from the disc's region and the language setting; a custom cover next to the disc
  image, `<image name>.cover.png` or `cover.png`, is used first, as in Dolphin's game list;
  nothing is shipped with the program). The game titles the hub shows for games without a
  recipe come from GameTDB's title lists, `data/titles/wiitdb-<language>.txt`, the files
  Dolphin ships in `Data/Sys` (copied as they are, line endings aside), looked up as Dolphin's
  title database does. Thank you to GameTDB and the people who scan and upload the covers and
  keep the titles.

## Sponsors

- **[Sentry](https://sentry.io)** sponsors RecompArch with a Sponsored Business plan for its
  open-source work. The crash reports players choose to send (see the README's "Crash
  reports") go to RecompArch's Sentry project, which is how we find out which games crash
  where, and fix them. Thank you, Sentry.

## Libraries in the program

| Library | Used for | Licence |
|---|---|---|
| [nod](https://github.com/encounter/nod) (our build: [Flankrat/nod](https://github.com/Flankrat/nod), branch `user-keys`, without built-in console keys) | reading disc images (ISO, RVZ, WBFS, ...) | MIT |
| [Dear ImGui](https://github.com/ocornut/imgui) | launcher and settings UI | MIT |
| [libarchive](https://libarchive.org) | mod archives | BSD-2-Clause |
| [zlib](https://zlib.net) | compression (libarchive) | zlib |
| liblzma from [XZ Utils](https://tukaani.org/xz/) | compression (libarchive) | 0BSD |
| [nlohmann/json](https://github.com/nlohmann/json) | JSON (mods, settings) | MIT |
| [Monocypher](https://monocypher.org) 4.0.3 by Loup Vaillant and contributors | checking the signature of updates (Ed25519); encrypting the release key's file | BSD-2-Clause OR CC0-1.0 |
| [DejaVu Sans](https://dejavu-fonts.github.io/) Bold by the DejaVu fonts team, from Bitstream Vera (Bitstream, Inc.) and the Arev fonts (Tavmjong Bah) | the boot ROM font served to GameCube games, a bitmap drawn from it by `tools/rom_font.py` (`runtime/hw/rom_font_ansi.inc`) | Bitstream Vera licence and Arev licence (DejaVu's own changes public domain); both notices in `licenses/rom-font-DejaVu-LICENSE.txt` |
| [rcheevos](https://github.com/RetroAchievements/rcheevos) by RetroAchievements.org | RetroAchievements: login, achievement sets, unlocks, disc hashes | MIT |
| [libchdr](https://github.com/rtissera/libchdr) by Romain Tisserand and contributors (libchdr commit 72db1971), from MAME's CHD code by Aaron Giles | reading CHD disc images (`runtime/disc`) | BSD-3-Clause |
| inside libchdr: the [LZMA SDK](https://www.7-zip.org/sdk.html)'s decoder by Igor Pavlov (public domain), [miniz](https://github.com/richgel999/miniz) by Rich Geldreich, RAD Game Tools and Valve Software (MIT; also unpacks CSO), [zstd](https://github.com/facebook/zstd)'s decoder by Meta Platforms, [dr_flac](https://github.com/mackron/dr_libs) by David Reid | unpacking a CHD's blocks | public domain; MIT; BSD-3-Clause option of its BSD-3-Clause OR GPL-2.0 licence; public domain or MIT-0 |
| MD5 from [rcheevos](https://github.com/RetroAchievements/rcheevos) (`src/rhash/md5.c`, v12.5.0), by L. Peter Deutsch (Aladdin Enterprises) | MD5 of mod downloads, on Linux and Android (Windows uses its own CNG) | zlib-style permissive licence (its notice is in the source file) |
| SHA-1 by Steve Reid, [clibs/sha1](https://github.com/clibs/sha1) `sha1.c` at commit d651812 | SHA-1 of installed game files and mods, on Linux and Android (Windows uses its own CNG) | public domain |
| [sentry-native](https://github.com/getsentry/sentry-native) | sending crash reports the player chose to send (no crash backend, no automatic sessions) | MIT |
| [mpack](https://github.com/ludocode/mpack) by Nicholas Fraser (inside sentry-native) | the crash reports' MessagePack encoding | MIT |
| [libunwindstack-ndk](https://github.com/getsentry/libunwindstack-ndk) (inside sentry-native, Android only; from the Android Open Source Project) | stack traces for crash reports on Android (sentry-native always builds it in on Android) | Apache-2.0 |
| [libunwind](https://github.com/libunwind/libunwind) (sentry-native's copy, Linux only) | stack traces for crash reports on Linux | MIT |
| nod's Rust crate dependencies (built into nod's static library) | what nod uses inside: decompression, hashing, encryption and the like | each crate's own licence (MIT, Apache-2.0, BSD, zlib, ...); the list and texts ship as `licenses/nod-crates.txt` |
| [SDL3](https://libsdl.org) (Linux, macOS) | window, input, audio; on macOS also draws the hub | zlib |
| [dxvk-native](https://github.com/doitsujin/dxvk) (Linux) | Direct3D 11 on Vulkan | zlib |
| [MoltenVK](https://github.com/KhronosGroup/MoltenVK) 1.4.2 (macOS, experimental: its `libMoltenVK.dylib`, unchanged, beside the program; it holds SPIRV-Cross, SPIRV-Tools, cereal and Khronos' Vulkan and SPIR-V headers) | Vulkan on Apple's Metal | Apache-2.0 (`licenses/MoltenVK-LICENSE.txt`); its parts Apache-2.0, BSD-3-Clause and MIT-style (`licenses/MoltenVK-parts.txt`) |
| [vkd3d-shader](https://gitlab.winehq.org/wine/vkd3d) (Linux and macOS: linked; Windows: libvkd3d-shader-1.dll, built unchanged from its 2.1 release with `tools/build_vkd3d_windows.sh`) | shader compilation for the Vulkan and OpenGL backends | LGPL-2.1-or-later |
| [xdelta3](https://github.com/jmacd/xdelta-gpl) by Joshua MacDonald (its GPL line, v3.1.0) | applying the xdelta/VCDIFF patches a mod brings | GPL-2.0-or-later |
| [mGBA](https://mgba.io) by Vicki Pfau and contributors (the commit Dolphin's submodule pins) | the integrated GBA | MPL-2.0 |
| [ONNX Runtime](https://github.com/microsoft/onnxruntime) 1.30.0 by Microsoft (Windows, Linux, Android; in `pose/`, loaded only when a game's Kinect input is Webcam) | running the webcam's pose models | MIT (+ its ThirdPartyNotices, shipped in `licenses/`) |
| MediaPipe person detection and pose models (`person_detection_mediapipe_2023mar.onnx`, `pose_estimation_mediapipe_2023mar.onnx`), from Google's [MediaPipe](https://github.com/google-ai-edge/mediapipe), converted by [OpenCV Zoo](https://github.com/opencv/opencv_zoo) (commit 47534e27) | finding the player's body in the webcam's picture | Apache-2.0 |
| [libusb](https://libusb.info) (1.0.29, as Dolphin's) (Windows, Linux) | USB passthrough of real devices to Wii games; for the Kinect driver library, the same libusb built as a library of its own (`libusb-1.0.dll` / `libusb-1.0.so`) | LGPL-2.1-or-later |
| [libfreenect](https://github.com/OpenKinect/libfreenect) by the OpenKinect contributors (0.7.5; inside `recomparch_kinect`, Windows, Linux) | a real Kinect for Xbox 360 (its cameras), when a player chooses one for a game | Apache-2.0 option of its Apache-2.0 OR GPL-2.0 licence |
| [libfreenect2](https://github.com/OpenKinect/libfreenect2) by the OpenKinect contributors (0.2.1, CPU depth pipeline; inside `recomparch_kinect`, Windows, Linux) | a real Kinect for Xbox One (its cameras), when a player chooses one for a game | Apache-2.0 option of its Apache-2.0 OR GPL-2.0 licence |
| [stb_image](https://github.com/nothings/stb) by Sean Barrett and contributors (inside `recomparch_kinect`) | decoding the Kinect for Xbox One's JPEG colour pictures | public domain (or MIT, its choice) |
| [glslang](https://github.com/KhronosGroup/glslang) (vulkan-sdk-1.4.341.0; the GLSL front end only) | compiling the post-processing shaders (Dolphin's GLSL format) and Vulkan's native shaders, and the PlayStation 3's small programs (`runtime/ps3/rsx/card`), to SPIR-V | BSD-3-Clause, BSD-2-Clause, MIT and Apache-2.0 (SPIRV-Tools' `hex_float.h` / `bitutils.h`), in its `LICENSE.txt`; its generated parser carries Bison's GPL-3.0 notice with Bison's exception, which lets it be used under any licence |
| [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) (vulkan-sdk-1.4.341.0; core, GLSL and HLSL writers) | turning those shaders into HLSL/GLSL for each backend | MIT option of its Apache-2.0 OR MIT licence |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), [SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers) (build; Vulkan's C headers also ship in the Windows build kit, for the original Xbox's graphics-card renderer) | headers | MIT option of their dual licence; Vulkan's C headers name Apache-2.0 only, and ship with its text |

The kit that builds a game's code on the player's computer brings these, as programs of their own:

| Library | Used for | Licence |
|---|---|---|
| [LLVM](https://llvm.org)'s clang and lld (Windows, Linux: LLVM's own releases; Android: built with `tools/build_android_toolchain.sh`) | compiling a game's code | Apache-2.0 WITH LLVM-exception; what its releases contain: zlib, Zstandard, rpmalloc, libxml2 (`licenses/README-tools.txt`) |
| [Blood](https://github.com/anomalyco/blood) by Anomaly (0.0.28): the parts of its standard library that are compiled into `tools/blood/recomparch-lift`, our own program | turning a game's code into C++ quickly | MIT; what its library derives from: `licenses/blood-THIRD-PARTY-NOTICES.txt` |
| [CPython](https://www.python.org) (Linux: as built by [python-build-standalone](https://github.com/astral-sh/python-build-standalone)) | running the build's scripts | PSF-2.0; the libraries in it (OpenSSL, libffi, SQLite and others) keep their own licences: `licenses/python-parts.txt`, on Windows `licenses/Python-LICENSE.txt` |

The Android app (`android/`) also has these, from Google's Maven repository:

| Library | Used for | Licence |
|---|---|---|
| [AndroidX](https://developer.android.com/jetpack/androidx) Core KTX, AppCompat, Preference and RecyclerView | the app's screens, lists and settings | Apache-2.0 |
| [Material Components for Android](https://github.com/material-components/material-components-android) | the app's look (buttons, dialogs, cards) | Apache-2.0 |
| [Kotlin standard library](https://github.com/JetBrains/kotlin) (pulled in by the Kotlin code and Core KTX) | the app's Kotlin code | Apache-2.0 |

Their licence ships in the app's `licenses/` folder (`androidx-material-kotlin-LICENSE.txt`).

## Other cores (console families)

| Toolkit | Used for | Licence |
|---|---|---|
| [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) | Xbox 360 core (`cores/x360`): codegen and runtime (kernel, XAM, Xenos GPU, XMA audio, input); derived from [Xenia](https://github.com/xenia-project/xenia) | BSD-3-Clause (its `rexglue` command-line tool: GPL-2.0-or-later); the libraries it bundles keep their own licences (its `licenses/` folder): among them glslang and Vulkan-Headers with Apache-2.0 code, FFmpeg and libmspack (LGPL-2.1) |
| Azahar (the continuation of the Citra emulator) | Nintendo 3DS family (`runtime/n3ds`): the console's system, graphics and sound in the family's library are parts of Azahar, commit 47578f8, changed for RecompArch: https://github.com/Flankrat/recomparch-azahar (its README.md says what was changed; the libraries in it and their licences: `externals/EXTERNALS.md`, and below under "In the Nintendo 3DS family's library"). Also the reference for how the console behaves. Followed in our own code: which part of a game file is the game, how its code is laid out and unpacked, how homebrew is relocated, a thread's first floating-point settings, and what the tables of a game's code modules mean (its `ncch_container.cpp`, `3dsx.cpp`, `thread.cpp`, `cro_helper.cpp`, commit 47578f8), and how a processor core is asked to run and how time is counted (`runtime/n3ds/system/compiled_cpu.cpp`, after its `src/core/arm/fastinterp/fastinterp.cpp` and `handlers/arm_misc.inc`, commit 47578f8); the graphics chip's shader programs compiled ahead (`tools/n3ds/pica_shader.py`, `runtime/n3ds/gpu`) do what its shader interpreter does (`video_core/shader/shader_interpreter.cpp`, quirks included), use its number type and are compared with it (`tools/n3ds_test/pica_shader_check`); the instruction layout is 3dbrew's, as also in nihstro (BSD-3-Clause, by Tony Wasserka, in Azahar's externals) | GPL-3.0-or-later (some files GPL-2.0-or-later) |
| [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) | original Xbox core (`cores/xbox`): x86-to-C pipeline and runtime (kernel, the graphics chip's command reader and rasteriser, input), only the files `cores/xbox/toolkit-files.txt` lists | MIT; its APU library comes from [xemu](https://github.com/xemu-project/xemu), LGPL-2.1-or-later, and holds, as xemu does, David Bryant's decoder from [ADPCM-XQ](https://github.com/dbry/adpcm-xq) (BSD-3-Clause, `licenses/xboxrecomp-ADPCM-XQ.txt`) and the state variable filter by Steve Harris and andy@vellocet from the [SWH plugins](https://github.com/swh/ladspa) (GPL) |
| [nxdk](https://github.com/XboxDev/nxdk), its `lib/xboxkrnl/xboxkrnl.exe.def` by Stefan Schmidt | the original Xbox kernel's functions by number and name (`cores/xbox/toolkit/tools/xbe_parser/kernel_exports.py`, written from it at commit `112f0f4a5207`), and with their kinds and argument sizes (`cores/xbox/kernel/xk_numbers.c`, the same commit) | CC0-1.0 |
| [Beetle PSX](https://github.com/libretro/beetle-psx-libretro) by the libretro team, a continuation of [Mednafen](https://mednafen.github.io)'s PlayStation module by the Mednafen Team | PlayStation core: processor, picture, sound, disc drive, controllers. Fetched at a fixed commit with our patches (`tools/ps1/fetch_core.py`, which lists what is left out); 30 files that had lost their copyright notice get it back from Mednafen 1.32.1 and five of PGXP's from its author's other files; 13 files that were split off from Mednafen's get the notice of the file they come from; twelve files whose authors give no licence sentence are not used, with small files of our own in their place | GPL-2.0-or-later; its disc code has parts by Carsten Gnoerlich (from dvdisaster) and Andreas Mueller (GPL-2.0-or-later); PGXP by iCatButler (GPL-2.0-or-later); its helpers (`libretro-common`) MIT. Both texts lie next to the program: `licenses/Beetle-PSX-COPYING.txt`, `licenses/libretro-common-LICENSE.txt` |
| [capstone](https://www.capstone-engine.org) | the disassembler xboxrecomp's pipeline reads an Xbox game's code with (in the Windows build kit's Python) | BSD-3-Clause |
| [MinGW-w64](https://www.mingw-w64.org), from [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) | the Windows headers, start-up code and import libraries the Xbox cores' code is built against (x86_64-w64-mingw32), in the Windows build kit's `tools/mingw` | Zope Public License 2.1, with public-domain and MIT-style parts (`licenses/mingw-w64/`) |
| LLVM's [libc++, libc++abi, libunwind and compiler-rt](https://llvm.org) (as built by llvm-mingw) | the C++ standard library and run-time support of the Xbox cores' code: libc++ (with libc++abi) and libunwind in one shared `rexcxx.dll` beside ReXGlue's DLLs that ReXGlue's DLLs, its codegen tool and each game's library use (compiler-rt's builtins linked into each) | Apache-2.0 WITH LLVM-exception (`licenses/llvm-mingw-LICENSE.txt`) |
| [DirectX-Headers](https://github.com/microsoft/DirectX-Headers) | Microsoft's Direct3D 12 / DXGI headers for that build (ReXGlue's Direct3D 12 driver) | MIT |
| [CMake](https://cmake.org) and [Ninja](https://ninja-build.org) | the build tools of the Xbox cores' CMake projects on a player's PC (Windows build kit's `tools/cmake`, `tools/ninja`) | BSD-3-Clause (with the licences of the libraries CMake contains, `licenses/cmake/`); Apache-2.0 |
| [PSL1GHT](https://github.com/ps3dev/PSL1GHT) | PlayStation 3: the names of the system libraries' functions, for reports about a program (`tools/ps3/import_names.txt`); and as the reference for numbers, arguments and structures of the system's functions and the graphics processor's registers (`runtime/ps3`, no code taken); the layout of the graphics processor's small programs, from the descriptions in its shader compiler rsx-cgc (Apache-2.0, `runtime/ps3/rsx/rsx_shaders.cpp`, facts only) | MIT (notice in `import_names.txt`) |
| IBM, Sony and Toshiba's public documents "Synergistic Processor Unit Instruction Set Architecture" (v1.2) and "Cell Broadband Engine Architecture" (v1.01) | PlayStation 3: what the helper processors' instructions, channels and transfers do (`runtime/ps3/spu`, `runtime/ps3/lv2/lv2_spu.cpp`; facts only, nothing copied) | documents, not in this repository |
| [GCC](https://gcc.gnu.org)'s header `spu_mfcio.h` (version 9.5.0, the last with the SPU compiler) | PlayStation 3: the numbers of the helper processors' channels and transfer commands (`runtime/ps3/lv2/lv2_spu.cpp`, facts only); our test program for them (`tools/ps3_test/programs/spus_code.c`) is compiled with it | GPL-3.0-or-later with the GCC Runtime Library Exception 3.1 |
| [envytools](https://github.com/envytools/envytools) | PlayStation 3: the numbers of the kinds of values corners are made of and of one register (`runtime/ps3/rsx/rsx_draw.cpp`, facts only) | MIT |
| [Mesa](https://gitlab.freedesktop.org/mesa/mesa)'s nouveau driver | PlayStation 3: that the mark which starts a strip anew and the number added to every corner's number go to the chip as they are (`nv30_vbo.c`; `runtime/ps3/rsx/rsx_draw.cpp`, a fact only) | MIT |

Two files of the PlayStation support in this repository are taken from other programs, changed, and keep their
notices (`runtime/ps1/`): `ps1_machine.c` has the memory map, the bus timing, the event list and the power-on
order of Mednafen's `psx.cpp`; `ps1_system.c`, the console's system as native code, comes from
[PCSX-ReARMed](https://github.com/notaz/pcsx_rearmed)'s `psxbios.c` (October 2022), by the PCSX team, the PCSX-df team,
Ryan Schultz, gameblabla, dmitrysmagin and senquack (GPL-2.0-or-later). Its comments name nocash's public
hardware documents as a source; its events, interrupts and handlers' chains are our own, written after the same documents. No system file of the console is used,
needed or included. In `ps1_bus.h` and `ps1_join.h` the waits that compiled code counts (loads, the multiplier, the
instruction cache) follow the core's own processor (Mednafen's `cpu.c`, GPL-2.0-or-later). `ps1_cards.c` and `ps1_disc.c`,
the calls for memory cards and for files on the disc, are our own, written after nocash's public documents.

An Xbox or Xbox 360 game plays inside RecompArch's own program, as a "console family": its
game's library (the game's recompiled code with its core's runtime, built on the player's PC
from their disc) is loaded by the process that plays it, behind the plain-C interface
`runtime/family/family.h`. Until December 2026 these games were programs of their own, apart
from the GameCube/Wii exe, because ReXGlue's Apache-2.0 parts could not be combined with version
2 of the GPL; under GPL-3.0-or-later they can. The Windows release carries ReXGlue's SDK (its
DLLs, headers, libraries and codegen tool, built from its source with the patches below),
the part of xboxrecomp's source they need with its patches, capstone and the cores' CMake projects, so the player's PC
builds each game's library (`tools/build_xbox_code.py`); their licences are in the release's
`licenses/` folder (`rexglue/`, `xboxrecomp-*`, `capstone-LICENSE.txt`, `RecompArch-cores-*`).
On Windows all of the cores' code (ReXGlue's SDK in the release, and each game's library on the
player's PC) is built for x86_64-w64-mingw32 with the program's own clang, against MinGW-w64 and
LLVM's libc++ rather than Microsoft's C++ library and Windows SDK, which may not be shipped; the
release carries those parts and CMake and Ninja (table above; `licenses/README-build-kit.txt`), so
players install nothing. The libraries built that way use the C runtime Windows itself carries.
The Linux release carries the Xbox 360 core's part of that: ReXGlue's SDK as the Linux build
made it (its `.so` files and static libraries, headers and codegen tool, from the same source and
patches, with the same libraries bundled and the same licence terms) and `cores/x360`, with
`licenses/rexglue/` (and its `SOURCE.txt`, the corresponding source of the LGPL parts) and
`licenses/RecompArch-cores-x360-LICENSE.txt`; and, as on Windows, `cores/xbox` with xboxrecomp's
patched source and capstone (its Linux library), with their licence files.
An Android app built with the Xbox 360 build kit (`tools/package_android.sh -x`; not in releases
yet) builds an Xbox 360 game's library on the phone and carries, besides ReXGlue's Android
libraries and codegen tool (as above, `licenses/rexglue/` with `SOURCE.txt`):

| Tool | Used for | Licence |
|---|---|---|
| [CMake](https://cmake.org) 3.31.6 by Kitware and contributors, built for Android with the patches in `tools/android-toolchain/` (its modules unchanged) | running the core's CMake project on the phone | BSD-3-Clause; the libraries built into it keep their own licences, all shipped as `licenses/cmake-*`: curl (curl licence), libarchive (BSD-2-Clause), zlib, zstd and bzip2 (BSD-style), liblzma (0BSD / public domain), expat, jsoncpp, libuv and librhash (MIT-style), nghttp2 (MIT), KWSys (BSD-3-Clause) |
| [Ninja](https://ninja-build.org) 1.12.1, built for Android with the patch in `tools/android-toolchain/` | running the compiles | Apache-2.0 |
| Parts of the [Android NDK](https://developer.android.com/ndk) r29 (29.0.14206865): its CMake toolchain files, the arm64 sysroot (Bionic's and the Linux kernel's user-space headers, libc++'s headers, the Android 13 link stubs and start files) and clang's runtime libraries (compiler-rt builtins, libunwind, libatomic) | compiling and linking the game's recompiled C++ against the same C++ library ReXGlue was built with | Bionic: BSD-style and others; Linux headers: GPL-2.0 with the Linux syscall note (headers only); libc++, compiler-rt and libunwind: Apache-2.0 WITH LLVM-exception; the NDK's `NOTICE` and `NOTICE.toolchain` ship as `licenses/android-ndk-NOTICE.txt` and `licenses/android-ndk-toolchain-NOTICE.txt` |

RecompArch's own files of the Xbox 360 core, `cores/x360/` and `recipes/x360/`, are under the
MIT licence (the LICENSE file in each), which fits inside the GPL-3.0-or-later rest of
RecompArch.
`cores/xbox/` is MIT too: its host program (`cores/xbox/host/main.c`) is based on
xboxrecomp's MIT-licensed `templates/new-game` (its licence is in `cores/xbox/LICENSE-xboxrecomp`).
`cores/xbox/toolkit/` holds RecompArch's own reader of an Xbox program's header (MIT), which takes
the place of xboxrecomp's and keeps its interface, and the kernel's names from nxdk (CC0-1.0).
`cores/xbox/kernel/` holds RecompArch's own kernel functions and the seam to them (MIT) and nxdk's list of exports (CC0-1.0).
The functions (`xk_group1.c` to `xk_group5.c`) were written in a closed folder, from a note on what the console does, by a
writer who hadn't seen xboxrecomp's. The notes took facts, no code and no text, from: nxdk's headers (CC0-1.0) and
libraries (MIT); Microsoft's public driver documentation (CC BY 4.0); Microsoft's Open Specification
[MS-ERREF] (codes and names of status values; the error number that belongs to each was asked of a running Windows)
and, for one of these numbers, [MS-CIFS];
FIPS 180-4 and RFC 2104; Intel's software developer's manual (the processor's floating point state); the results in
Cxbx-Reloaded's `xbox_kernel_test_suite` (GPL-3.0) and one behaviour from Cxbx-Reloaded (GPL-2.0-or-later); xemu's
behaviour (facts only, no code); and xboxdevwiki.net with the Xbox-Linux project's description of the management chip.
One piece is code, not facts: the table of the 29 display modes in `xk_group5.c` comes from nxdk under its MIT licence;
its credit stands over the table, and nxdk's MIT text is `cores/xbox/kernel/NXDK-MIT.txt`, also in the packages' licences.
`xk_host.c` (what these functions ask of the PC) and `xk_seam.c` are RecompArch's own, written by the fitter.
The patches in `cores/xbox/patches/` are changes to xboxrecomp's files and carry those files'
licences: `0001-raster-depth-plane`, `0002-self-suspend-early-resume`, `0003-raster-stencil`,
`0006-present-hook`, `0008-kernel-log-path`, `0009-posix-get-thread-id` (the thread ID on
Linux, batch 11), `0010-mingw-xaudio2-default-library` (the MinGW-w64 build's link),
`0011-guest-priorities-above-the-host-s-ordinary-threads` (a title's workers get the processor on
a busy PC), `0012-posix-hosted-build` (on Linux the host program supplies pictures, sound and
pads), `0014-posix-x86-64-trapped-registers` (Linux: more instructions that touch the hardware),
`0015-hidden-thread-local-registers` (Linux: the game's registers found faster),
`0020-frame-capture-and-times`, `0021-raw-render-back-end` (what RecompArch's own
graphics-card renderer, `cores/xbox/gpu/`, is given), `0022-show-a-frame-when-it-is-finished`,
`0023-answer-kickoffs-at-every-command`, `0025-blend-skinned-vertices` (fixed-function meshes
that bend, D3D's vertex blending; for both renderers, not behind the console-fixes switch),
`0026-read-the-other-channel-orders`, `0027-dot-product-texture-coordinates`,
`0028-two-dimensional-copies`, `0029-surfaces-of-five-bits-a-colour`,
`0030-leave-out-what-no-game-uses`, `0031-textures-outside-memory`,
`0032-keep-the-gpu-s-done-until-its-place-is-known` (a game never waits for a lost signal),
`0040-waking-waiting-and-timing-out-in-the-console-s-order` (threads and USB),
`0041-scan-the-whole-lap-at-a-ring-wrap` (no commands lost where the title's pushbuffer ring wraps;
for both renderers, not behind the console-fixes switch),
`0042-guest-cpu-by-priority` (Linux: the order of a title's threads kept by the runtime),
`0043-drawing-threads-count-apart` (software drawing: threads no longer wait for each other),
`0044-threads-that-end-or-are-held` (Linux: the end of a thread, and one held by an interrupt),
`0045-tell-whether-a-thread-has-suspended-itself` (for the tests),
`0050-ask-our-own-kernel-functions-first`, `0051-directory-object-argument-sizes`,
`0052-tell-what-guest-memory-is-there`, `0053-tell-whether-the-physical-window-is-there`,
`0054-hold-the-physical-window-with-the-ram`, `0060-fill-eight-pixels-at-a-time` (the software
renderer's triangles in vectors; its new files `nv2a_fill.h` and `nv2a_fill_rows.h` are RecompArch's own, MIT too) and
`0061-whole-numbers-for-every-value` (the software renderer; its new file `nv2a_whole.h` is RecompArch's own, MIT too) change
xboxrecomp's own files (MIT), and so do the single comment lines in `cores/xbox/toolkit-edits.json`;
`0004-mute-opens-no-audio-device`, `0005-meter-the-final-mix`, `0007-apu-mix-sink` and the parts of
0012 and 0042 in `src/apu/` change `src/apu/apu_core.c` and the other sound files, which come from
xemu, so those are under LGPL-2.1-or-later like the files they change;
`0024-load-the-encode-processors-program` changes `src/apu/apu_dsp.c` and is under
LGPL-2.1-or-later for the same reason.
Our own Xbox 360 test program (`tools/x360_test/`) is written from ReXGlue's and Xenia's description of
the console's file format and system calls (headers under `include/rex/kernel/types/`, `include/rex/xenos/`,
`src/kernel/`, BSD-3-Clause); no code of theirs, and nothing of the console's maker, is in it.

The patches in `cores/x360/patches/rexglue/` are changes to ReXGlue's files and stay under
ReXGlue's licence, BSD-3-Clause (written by RecompArch's contributors):
`0001-gpu-frame-export-hand-each-title-frame-to-the-host-p.patch` (the frame export: each
title frame handed to the host program as a shared Direct3D 12 image),
`0002-gpu-frame-export-vulkan-frames-and-the-host-s-graphics.patch` (the same for Vulkan, into
images the host provides or exports of the driver's own, and the host's graphics card chosen
for both drivers), `0010-android-build-the-SDK-for-Android-arm64-with-the-NDK.patch` (the
SDK built for Android arm64: AArch64 fibers, Bionic's gaps, the Android shared memory),
`0011-memory-one-Android-build-for-4-KiB-and-16-KiB-pages-never-map-over.patch` (guest memory
on phones with 4 KiB or 16 KiB pages, never mapped over the app's own memory),
`0020-gpu-command-processor-forget-the-old-write-pointer-w.patch` (the GPU command processor
forgets the old write pointer),
`0030-gpu-frame-export-frames-through-memory-when-the-vulkan-device-can-t-share.patch` (frames
copied through memory when the Vulkan device can share neither images nor semaphores),
`0040-gpu-frame-export-AHardwareBuffer-targets-on-Android.patch` (images the host provides as
Android AHardwareBuffers, and frames through memory when shared images can't be made),
`0050-build-MinGW-w64-clang-for-x86_64-w64-mingw32-with-libc.patch` (the SDK built for
x86_64-w64-mingw32 with libc++, so it ships without Visual Studio's C++ library),
`0060-build-one-shared-C-runtime-rexcxx-for-MinGW-w64.patch` (one shared C++ runtime,
rexcxx.dll: libc++, libunwind and ReXGlue's host allocator together, used by every DLL and
program instead of a static libc++ in each) and
`0070-xex-hold-no-console-keys-read-only-images-that-are-not-encrypted.patch` (the SDK holds no
key of a console and reads only executables that aren't encrypted; `tools/fetch_cores.py` cuts
the key tables out of the source first).

The launcher's reader of Xbox and Xbox 360 discs (runtime/install/xbox_disc.cpp: the XDVDFS
file system, XEX2 and XBE headers for the title ID) is written for RecompArch from public
descriptions of those formats. So is `runtime/install/xex_plain.cpp`, which stores an encrypted
`default.xex` decrypted with the key file the player supplies; for the layout of the image data it
follows ReXGlue's `src/filesystem/xex.cpp` (BSD-3-Clause) without its code.

### Game Boy and Game Boy Color (`runtime/gameboy/`, `tools/gameboy/`)

[SameBoy](https://github.com/LIJI32/SameBoy) by Lior Halphon (1.0.5, commit ea667ad7; Expat licence) is the reference for the
Game Boy and Game Boy Color, as Dolphin is for GameCube/Wii. Its licence is in
`licenses/SameBoy-LICENSE.txt` next to the program.

| What | From SameBoy | How |
|---|---|---|
| the hardware (picture, sound, timers, cartridges, DMA) | the files listed in `cmake/sameboy-files.txt` | unchanged, downloaded by the build |
| `runtime/gameboy/gb_exec.c` | `Core/sm83_cpu.c`, `Core/gb.c` (`GB_run`), `Core/memory.c` (`GB_read_memory`) | includes the first unchanged; what happens between two instructions and in an opcode fetch follows them |
| `tools/gameboy/sm83.py` | `Core/sm83_cpu.c` | the order of memory accesses in each instruction follows it; the code is our own |
| `runtime/gameboy/gb_console.c`, `gb_family.cpp` | its public functions (`Core/gb.h` and the like) | calls them; the start-up program (`gb_start.c`) and the colour sets are our own |

Not used, downloaded or shipped: SameBoy's start-up programs, `Core/sgb.c` and border pictures (`cmake/sameboy.cmake` says why).

Checked with [SingleStepTests/sm83](https://github.com/SingleStepTests/sm83) (MIT) and
[mooneye-test-suite](https://github.com/Gekkio/mooneye-test-suite) by Joonas Javanainen (MIT); neither is part of the repository.

### Game Boy Advance (`runtime/gameboy/gba_*`, `tools/gameboy/gba_recomp.py`)

[mGBA](https://mgba.io) by Vicki Pfau and contributors (commit 0b40863f, MPL-2.0; already in the program for the integrated
GBA) is the reference for the Game Boy Advance and supplies everything but the processor's work on the game's own code. mGBA itself isn't changed;
its source at that commit is at https://github.com/mgba-emu/mgba/tree/0b40863f64d0940f333fa1c638e75f86f8a26a33.

| What | From mGBA | How |
|---|---|---|
| `runtime/gameboy/gba_exec.c` | `src/arm/arm.c` (`ARMRunLoop`, `ARMStep`, `ThumbStep`) | takes the loop's place; its `interpret()` is adapted from the other two and stays available under the MPL-2.0 too |
| `runtime/gameboy/gba_abi.h`, `tools/arm/emit_blocks.py` | `src/arm/isa-arm.c`, `isa-thumb.c` | what an instruction costs, and when the costs are read, follows them; the code is our own |
| `tools/blood/arm/blocks.blood` | the same | the same: what the Python file has from there, translated into Blood |
| `runtime/gameboy/gba_console.c` | `src/gba/core.c` (`_GBACoreRunFrame`), and its public interfaces | how one picture is run; the rest is our own, on mGBA's library as it is |

The hub plays Advance games through `runtime/gameboy/gba_family.cpp` (RecompArch's own, on the family kit of `runtime/retro/`). No file of the console is
needed: its system calls are answered by mGBA's own replacement (`src/gba/bios.c`, `hle-bios.s`, MPL-2.0), and none is looked for. The colour
set "like the real screen" is RecompArch's own. mGBA's licence is `licenses/mGBA-LICENSE.txt` next to the program.

Where mGBA and the console differ, [NanoBoyAdvance](https://github.com/nba-emu/NanoBoyAdvance) (commit 55b5cf0, GPL-3.0-or-later) was read for
what the console does; no code of it is used. Checked with [gba-tests](https://github.com/jsmolka/gba-tests) by Julian Smolka (MIT), which
isn't part of the repository.

### Motorola 68000 (`tools/m68k/`, `runtime/m68k/`)

The 68000 front end (for the Genesis / Mega Drive and the Saturn's sound processor) is written for RecompArch,
except for the two functions named below. The hub's
Genesis (`core_md`), `recomparch_m68k_test` and `recomparch_sega_test` use it. What an instruction does follows Motorola's
*M68000 Family Programmer's Reference Manual*; the order and time of its bus accesses, and what an address error
leaves behind, were worked out and checked with
[SingleStepTests/m68000](https://github.com/SingleStepTests/m68000) (MIT), whose data was made with
[MAME](https://www.mamedev.org/)'s 68000. Known cycle tables of the 68000 were used beside them; the names of the steps in
`tools/m68k/semantics.py` (np, nr, nw, n) are the notation of such tables. Which table it was isn't recorded.
The times of divisions (`m68k_divu_idle` and `m68k_divs_idle` in `runtime/m68k/m68k_ops.h`) are derived from Jorge Cwik's
routine (Copyright (c) 2005, GPL-2.0-or-later, used under GPL-3.0-or-later; compared with the copy in
[Moira](https://github.com/dirkwhoffmann/Moira) 990e3d57, `Tests/ThirdParty/UAE/src/newcpu_common.cpp`). The count of legal opcodes was
compared with [Musashi](https://github.com/kstenerud/Musashi) by Karl Stenerud (MIT). The tests and Musashi aren't part of the repository.

### PlayStation Vita (`runtime/vita/`, `tools/vita/`: homebrew runs)

- **[Vita3K](https://github.com/Vita3K/Vita3K)** by the Vita3K team (GPL-2.0-or-later, used here under
  GPL-3.0-or-later): the reference for the PlayStation Vita. Ported files keep its header.

  | RecompArch | From Vita3K (commit 187b09e) | How |
  |---|---|---|
  | `tools/vita/relocations.py` | `vita3k/kernel/src/relocation.cpp` | ported to Python, adapted |
  | how message pipes behave, in `runtime/vita/kernel/vita_kernel.cpp` | `vita3k/kernel/src/sync_primitives.cpp` (`MsgPipe`) | the behaviour only, no code |
  | how the graphics library keeps its books, in `runtime/vita/kernel/vita_gxm*` | `vita3k/modules/SceGxm/SceGxm.cpp`, `gxm/include/gxm/types.h` | the behaviour, error numbers' occasions and the layout of shader files; no code |
  | `tools/vita/system_functions.txt` | `vita3k/nids/include/nids/nids.inc`, `vita3k/modules/` | written by `tools/vita/survey.py`: names and numbers of system functions, and which ones Vita3K has its own version of |
  | seven error numbers in `runtime/vita/kernel/vita_kernel.h` | `vita3k/kernel/include/kernel/types.h` | the numbers only, no code |
  | where an instruction's fields and a shader file's head lie, what a move does, and where a sampling instruction's (SMP) fields lie and how its source banks are numbered, in `runtime/vita/gpu/vita_shader.cpp` | `vita3k/shader/src/usse_translator_entry.cpp`, `vita3k/shader/src/usse_decode_helpers.cpp`, `vita3k/shader/src/translator/data.cpp`, `vita3k/shader/src/translator/special.cpp`, `vita3k/shader/include/shader/usse_types.h`, `vita3k/gxm/include/gxm/types.h` (also the shader file's sampler entries and their cube bit), `vita3k/shader/src/translator/texture.cpp` | the layout and meaning only; the translator is our own (moves and one form of sampling only, straight to SPIR-V); which registers hold which texture is our own choice for our own test shaders (`vita_shader.h`); the one fact that the sampling instruction's second source names the register holding the texture's words comes from `vita3k/shader/src/translator/texture.cpp` (fact only, no code) |
  | `runtime/install/vita_decrypt/vita_self_decrypt.cpp` (built only with `RECOMP_PLAYER_KEYS=ON`) | `vita3k/packages/src/sce_utils.cpp` (`get_segments`, `decrypt_fself`), `vita3k/packages/include/packages/sce_types.h` (header layouts, the key lookup) | adapted, keeps Vita3K's notice: **every key value removed** (Vita3K's `register_keys` table and `KeyStore` are gone; each value is asked for by name from the player's key file, `keys/vita.key`); only games' programs; OpenSSL replaced by libkirk's public-domain Rijndael; every offset checked; the program made plain in place instead of rebuilt; logging removed. The list of changes is at the top of the file. Vita3K's file credits [TeamMolecule's sceutils](https://github.com/TeamMolecule/sceutils) (MIT, Copyright (c) 2018 molecule) for the original work; notices in `data/licenses/vita-decrypt.txt` |
  | where a game's licence keeps its content ID and key, in `runtime/install/vita_plain.cpp` | `vita3k/packages/include/packages/license.h` (`SceNpDrmLicense`), `vita3k/modules/module_parent.cpp` (the licence's key is the program's) | the layout only, no code |

- [UVLoader](https://github.com/yifanlu/UVLoader) by Yifan Lu (Apache-2.0): two of the cases in that file (writing
  addresses into Thumb instructions) come from it by way of Vita3K. The licence's text, as UVLoader ships it:
  `data/licenses/UVLoader-Apache-2.0.txt`.

- [vita-toolchain](https://github.com/vitasdk/vita-toolchain) by the VitaSDK contributors (MIT): the layout of the
  Vita's program files (`src/self.h`, `src/sce-elf-defs.h`), read as documentation; no code from it is used.
- [VitaSDK's headers](https://github.com/vitasdk/vita-headers) by the VitaSDK contributors (MIT): names, numbers and structures of the
  system functions in `runtime/vita/kernel/`, read as documentation; nothing is copied from them.
- [vita2d](https://github.com/xerpi/libvita2d) by Sergi Granell (MIT, `data/licenses/vita2d-MIT.txt`): our own versions of its small shaders,
  written from their sources (`libvita2d/shader/*.cg`, commits a4707de, 3635d60, 3927e29), in `runtime/vita/gpu/known_shaders.glsl` (compiled:
  `known_shaders.inc`); and how it counts a texture's line, in `runtime/vita/gpu/vita_card.cpp` (`vita2d_texture.c`, the fact only).
- [SDL](https://github.com/libsdl-org/SDL) by Sam Lantinga and contributors (zlib, `data/licenses/SDL-zlib.txt`): the same for the shaders of
  its Vita renderer (`src/render/vitagxm/shader_src/*.cg`, SDL2 at e6b2d02, changed: known_shaders.glsl says how); and that a priority of 0 for a new
  thread means its maker's, in `runtime/vita/kernel/` (`src/thread/vita/SDL_systhread.c`, the fact only).
- [PPSSPP](https://github.com/hrydgard/ppsspp) (GPL-2.0-or-later): one behaviour, that clearing an event flag keeps the bits it is given
  (`Core/HLE/sceKernelEventFlag.cpp`, commit 161d8cf; the PSP's, taken over for the Vita). No code.

### Hitachi SuperH: SH-4 and SH-2 (`tools/superh/`, `runtime/superh/`)

The SuperH front end (for the Dreamcast's SH-4 and the Saturn's SH-2) is written for RecompArch; no emulator code is in it.
The Dreamcast (`runtime/dreamcast`) and the tests use it.
What an instruction does and how many cycles it takes follow Hitachi's
published SH-1/SH-2 and SH-4 programming manuals, from knowledge of them: they weren't open while it was written.
[Flycast](https://github.com/flyinghead/flycast)'s SH-4 code (its floating-point file, opcode list and interpreter loop) had
been read before, and the cycle counts were compared with its table: they agree in every row. Checked with
[SingleStepTests/sh4](https://github.com/SingleStepTests/sh4) (MIT; recorded with the Reicast emulator, not on a console) and
against [QEMU](https://www.qemu.org/)'s SH-4. None of their code is in the repository.

### Zilog Z80 (`tools/z80/`, `tools/cpu8/`, `runtime/z80/`)

Written for RecompArch like the 68000 (for the Genesis / Mega Drive's sound, Master System, Game Gear and SG-1000); the hub's
games of all four, `recomparch_z80_test` and `recomparch_sega_test` use it. The behaviour Zilog's manual leaves out (the WZ and Q registers, undocumented
instructions, flags of block instructions) was found out by the emulation community over many years; the code for it is
written from memory of those published rules. One piece follows a known implementation closely and is marked as derived:
the flags of INIR and its kin while they repeat (`z80_block_again` in `runtime/z80/z80_ops.h`), from
[MAME](https://github.com/mamedev/mame)'s `z80.cpp` by Juergen Buchmueller (BSD-3-Clause; its text is in the file). Checked
with [SingleStepTests/z80](https://github.com/SingleStepTests/z80) (MIT), which isn't part of the repository.

### WDC 65816 and Sony SPC700 (`tools/w65816/`, `runtime/w65816/`, `tools/spc700/`, `runtime/spc700/`)

The SNES's main processor and the processor of its sound side, written for RecompArch like the two above.
What the 65816 does follows WDC's data sheet. The order of the bus accesses of both was worked out
and checked with [SingleStepTests/65816](https://github.com/SingleStepTests/65816) and
[SingleStepTests/spc700](https://github.com/SingleStepTests/spc700) (MIT), which aren't part of the repository. What the SPC700
does beyond its manual was found out by the SNES community. One function follows a known description step by step: the
division (`spc700_div` in `runtime/spc700/spc700_ops.h`), as anomie described the chip's nine steps in his SPC700 notes;
[MAME](https://github.com/mamedev/mame) uses the same steps. No console file is needed by them or part of them.

SNES game files (`runtime/snes/snes_cartridge.c`, `tools/snes/cartridge.py`): how a header is recognised follows
[bsnes](https://github.com/bsnes-emu/bsnes) by byuu and contributors (`scoreHeader` in `bsnes/heuristics/super-famicom.cpp`,
11fa5e76, GPL-3.0-or-later) and [MAME](https://github.com/mamedev/mame) (`snes_validate_infoblock` in
`src/devices/bus/snes/snes_slot.cpp`, a067d683, by Fabio Priuli and Cowering, BSD-3-Clause): a start below 8000 is refused, then the program's
first instruction, the checksum pair and the map byte count. Which instructions are refused or liked comes from bsnes' lists. The code,
the points and the look at the title are RecompArch's own.

### The SNES as a whole (`runtime/retro_mesen/`)

The SNES (`runtime/retro_mesen`) runs on the picture chip, memory transfers, timers and sound chip of
[MesenCE](https://github.com/nesdev-org/MesenCE) (b21adf2, GPL-3.0-or-later, Copyright (C) 2014-2026 Sour, 2026 contributors), and on its Super FX
(`Core/SNES/Coprocessors/GSU/`, with `BaseCoprocessor.h`) and its SA-1 (`Core/SNES/Coprocessors/SA1/`, without its `Sa1Cpu`), S-DD1 (`SDD1/`; the unpacker is by Andreas Naive, public domain), SPC7110 with
its clock (`SPC7110/`; the unpacker is based on bsnes' by byuu, neviksti and talarubi) and OBC1 (`OBC1/`) for cartridges that
have one: the build downloads the 84 files listed in `cmake/mesen.cmake`, unchanged but for the SPC7110's clock (`runtime/retro_mesen/patches/snes`). With them come miniz (public domain, unlicense.org) and
magic_enum (MIT, Daniil Goncharov). `snes_machine.cpp` is derived from MesenCE's `Core/SNES/SnesConsole.cpp`, `SnesCpu.cpp`, `Spc.cpp`,
`SnesControlManager.cpp`, `Input/SnesController.cpp`, for the Super FX's and SA-1's pages and clock `BaseCartridge.cpp`, and for the SA-1's
processor (RecompArch's 65816) the accesses, their cost and the state after a reset of `Coprocessors/SA1/Sa1Cpu.cpp` and `SnesCpu.Shared.h`;
`mesen_rest.h` gives MesenCE's names to parts written for RecompArch. The chips' wiring in `runtime/snes/snes_cartridge.c` and
`tools/snes/cartridge.py` follows the mappings of MesenCE's `Gsu.cpp`, `Sa1.cpp`, `Sdd1.cpp`, `Sdd1Mmc.cpp`, `Spc7110.cpp` and `Obc1.cpp`, and the RAM size and battery rule those of
`BaseCartridge.cpp`; how the smaller chip of a 1.5 or 3 MB SA-1 program repeats follows [bsnes](https://github.com/bsnes-emu/bsnes)
(`Bus::mirror`, GPL-3.0-or-later). The Super FX recompiler (`tools/gsu/emit_blocks.py`,
`runtime/gsu/gsu_blocks.h`) is written for RecompArch from the chip's published description; what each instruction does to the registers, flags
and clock follows MesenCE's `Gsu.cpp` and `Gsu.Instructions.cpp`, against which the machine test checks it instruction by instruction. MesenCE's
65816 and SPC700 aren't used, and its two files with data out of the console (the sound chip's table and start-up program) are never downloaded. In their place stand
`runtime/snes/smooth4.c` and `runtime/snes/snes_boot.c`, written for RecompArch. When the 65816 goes on after WAI follows bsnes and MesenCE. So do the pointers
of its (d,X) in emulation, and the read its two-cycle instructions make before an interrupt.

The hub plays SNES games through `runtime/retro_mesen/snes_family.cpp` (RecompArch's own, on the family kit of `runtime/retro/`); a package has
the same licence texts as for the NES below.

### The NES as a whole (`runtime/retro_mesen/`)

The NES (`nes_machine.h`) runs on the picture chip, sound chip and cartridge boards of [MesenCE](https://github.com/nesdev-org/MesenCE)
(b21adf2, GPL-3.0-or-later, Copyright (C) 2014-2026 Sour, 2026 contributors): the build downloads the files listed in
`cmake/mesen_nes.cmake`, unchanged but for four files that get RecompArch's `runtime/retro_mesen/patches` (the list of changes to a program chip; sample timer, sprite memory, background
reads, as [AccuracyCoin](https://github.com/100thCoin/AccuracyCoin) by Chris Siebert, MIT, describes them; none of its code is here). With them come blip_buf (Shay Green, LGPL-2.1-or-later), miniz (public domain, unlicense.org)
and magic_enum (MIT, Daniil Goncharov). `nes_machine.cpp` and `nes_boards.cpp` are derived from MesenCE's `Core/NES/NesConsole.cpp`,
`NesCpu.cpp`, `NesSoundMixer.cpp`, `NesControlManager.cpp`, `Input/NesController.h` and `MapperFactory.cpp`; `mesen_shared.h`, `nes_rest.h`
and `nes_left_out.h` give MesenCE's names to parts written for RecompArch. `nes_old_headers.h` holds facts from MesenCE's game database
(`UI/Dependencies/MesenNesDB.txt`), which was made from NewRisingSun's NES 2.0 header database, NesCartDB and Nestopia UE's database: the
checksums of some 650 cartridges with "European" or the variant of their board. The colours are calculated from the signal's measured
heights ([NESdev wiki](https://www.nesdev.org/wiki/NTSC_video)). MesenCE's processor and palettes aren't used, and its files with data out of a
console or a cartridge's chip are never downloaded.

The hub plays NES games through `runtime/retro_mesen/nes_family.cpp` (RecompArch's own, on the family kit of `runtime/retro/`). Next to the program,
`licenses/` holds MesenCE's licence (`MesenCE-LICENSE.txt`, fetched with its files) and where its source is (`MesenCE-SOURCE.txt`),
blip_buf's (`blip_buf-LICENSE.txt`, LGPL-2.1: the same library and text as melonDS's `blip-buf/license.txt`) and magic_enum's notice
(`magic_enum-LICENSE.txt`, kept in `data/licenses/`). miniz is public domain and needs none.

### The WonderSwan as a whole (`runtime/retro_mesen/`)

The WonderSwan and WonderSwan Color (`ws_machine.h`) run on the picture chip, sound chip, timers, memory copies, serial line, EEPROMs,
cartridge chips and clock chip of [MesenCE](https://github.com/nesdev-org/MesenCE) (b21adf2, GPL-3.0-or-later, Copyright (C) 2014-2026
Sour, 2026 contributors): the build downloads the files listed in `cmake/mesen_ws.cmake`, unchanged, each checked against its SHA-256.
With them come miniz (public domain, unlicense.org) and magic_enum (MIT, Daniil Goncharov). `ws_machine.cpp` is derived from MesenCE's
`Core/WS/WsCpu.cpp`, `WsMemoryManager.h` and `WsControlManager.cpp` (where the processor meets the other chips, what the buttons answer);
`ws_rest.h` gives MesenCE's names to parts written for RecompArch. The processor is RecompArch's V30MZ (below), not MesenCE's.
The processor starts with MesenCE's power-on register values; the ports are set as the start-up program leaves them, from facts on the
[WSdev wiki](https://ws.nesdev.org/wiki/) (what a cartridge's last bytes mean, how the ports are left). MesenCE's `Core/WS/WsConsole.cpp`
(it holds the grey palette the start-up program leaves) is never downloaded; facts about the start state were looked up in it. Its
start-up programs are never downloaded or used.

The hub plays WonderSwan games through `runtime/retro_mesen/ws_family.cpp` (RecompArch's own, on the family kit of `runtime/retro/`), which
is built with the above into a library beside the program (`recomparch_ws`, `cmake/ws.cmake`). `licenses/MesenCE-WonderSwan.txt` in a
package says whose files it is made of and where their source is; MesenCE's licence and magic_enum's notice lie beside it. The library of
a player's own game holds nothing of MesenCE's console: RecompArch's V30MZ (below) and that game's code.

### The TurboGrafx-16 / PC Engine as a whole (`runtime/retro_mesen/pce_*`, `runtime/huc6280/`, `tools/huc6280/`, `tools/pce/`)

The TurboGrafx-16 and the SuperGrafx (`pce_machine.h`; games on cards and CDs) run on the picture chips, sound chip, timer and
memory map, and for CDs on the drive, its sound chip, fader and the Arcade Card, of [MesenCE](https://github.com/nesdev-org/MesenCE) (b21adf2, GPL-3.0-or-later, Copyright (C) 2014-2026 Sour, 2026
contributors): the build downloads the files listed in `cmake/pce.cmake`, unchanged, each checked against its SHA-256. With them come
blip_buf (Shay Green, LGPL-2.1-or-later), miniz (public domain, unlicense.org), magic_enum (MIT, Daniil Goncharov) and,
in its resampler, interpolation adapted from Paul Bourke's (free to use with credit).

The HuC6280 processor is written for RecompArch from one description (`tools/huc6280/semantics.py`) that makes both the interpreter and
the recompiled code. What each instruction does and in which cycle follows MesenCE's `Core/PCE/PceCpu.cpp` and `PceCpu.Instructions.cpp`,
and `pce_machine.cpp` follows its `PceConsole.cpp`, `PceControlManager.cpp`, `Input/` and `PceDefaultVideoFilter.h`; `pce_rest.h` gives
MesenCE's names to parts written for RecompArch; the CD unit's registers there follow its `CdRom/PceCdRom.cpp` and the disc's track
questions its `Shared/CdReader.h`. MesenCE's processor and anything that reads a console's system program are never downloaded. CD
games run with the player's own System Card file, which RecompArch neither brings nor contains. The family (`pce_family.cpp`) is RecompArch's own, a library beside the program. In
`licenses/` are the same texts as for the NES.

Compared with, never copied: MesenCE's whole console, instruction by instruction and picture by picture, and the instruction tests of
[SingleStepTests/huc6280](https://github.com/SingleStepTests/huc6280) (MIT). The test cards were written for RecompArch. Free programs
that were played while it was made: the examples of [HuDK](https://github.com/BlockoS/HuDK) (MooZ, MIT) and of
[HuCC](https://github.com/pce-devel/huc) (John Brandwood, Boost 1.0), the
[240p Test Suite](https://github.com/ArtemioUrbina/240pTestSuite) (Artemio Urbina, GPL-2.0-or-later) and the samples of
[P.C.Engine](https://github.com/yhzmr442/P.C.Engine) (yhzmr442, GPL-3.0). None of them is in this repository or in a package.

### The Master System, the Game Gear and the SG-1000 as a whole (`runtime/retro_mesen/sms_*`, `tools/sms/`)

The three consoles (`sms_machine.h`) run on the picture chip, sound chip, memory map and cartridge boards of
[MesenCE](https://github.com/nesdev-org/MesenCE) (b21adf2, GPL-3.0-or-later, Copyright (C) 2014-2026 Sour, 2026 contributors): the build
downloads the files listed in `cmake/sms.cmake`, each checked against its SHA-256, and uses them unchanged but for `Core/SMS/SmsVdp.cpp`.
That one gets `runtime/retro_mesen/patches_sms` (the lists of a line's sprites could be written past their end), and `cmake/sms.cmake` takes out
the 32 colours that the console's start-up program leaves. With them come blip_buf (Shay Green, LGPL-2.1-or-later), miniz (public domain,
unlicense.org) and magic_enum (MIT, Daniil Goncharov).

`sms_machine.cpp` is derived from MesenCE's `Core/SMS/SmsConsole.cpp` (how a console starts and runs a picture), `SmsCpu.cpp` (the registers it
starts with, when time passes), `SmsControlManager.cpp` and `Input/SmsController.h` (the pads) and `SmsMemoryManager.cpp` (what is a save);
`sms_cart.h` and `tools/sms/cart.py` tell cartridge boards as its `SmsConsole.cpp` does, by the same checksums; `sms_rest.h` gives MesenCE's
names to parts written for RecompArch. The processor is RecompArch's Z80 (above), not MesenCE's. MesenCE's FM sound chip (`emu2413`, which holds
a table of sounds out of the chip) and anything that reads a console's start-up program are never downloaded. The families (`sms_family.cpp`)
and the recompiler are RecompArch's own; the families are libraries beside the program. In `licenses/` are the same texts as for the NES.

Compared with, never copied: MesenCE's own Z80 on the same chips, access by access. The test programs were written for RecompArch. Free
programs that were played while it was made: the examples of [CVBasic](https://github.com/nanochess/CVBasic) (Oscar Toledo G.,
BSD-2-Clause), built with his [Gasm80](https://github.com/nanochess/gasm80), and of [devkitSMS](https://github.com/sverx/devkitSMS) (sverx),
[Tunnel](https://github.com/liamhays/tunnel) (Liam Hays, GPL-3.0), [Balloon Master](https://github.com/joergsf4/balloon-master) (Retro Computer Dresden, MIT) and
[Grid Rider](https://github.com/DanielMerchan/sms-gridrider) (RetroCodeCats, MIT). None of them is in this repository or in a package.

### Sega Genesis / Mega Drive (`runtime/retro_sega/`, `tools/genesis/`, `tools/sega_test/`)

The console is **[BlastEm](https://www.retrodev.com/blastem/)** by Michael Pavone and contributors (GPL-3.0-or-later): its
picture and sound chips, bus, controllers and cartridge hardware, and its list of cartridges with unusual hardware. None of
its files is in this repository: `cmake/blastem.cmake` downloads the ones it lists, unchanged, from commit
b910633a2564a167939891c1c66b8b8de0c6f22f of [libretro's mirror](https://github.com/libretro/blastem). BlastEm's own
processors aren't used; RecompArch's 68000 and Z80 take their place. RecompArch itself (the hub's Genesis games, not in
the Android app), `recomparch_sega_test` and `recomparch_md_family_test` are linked with it. BlastEm's licence
text comes with the program in `licenses/`. The test programs were written for RecompArch.

| RecompArch | From BlastEm | How |
|---|---|---|
| `runtime/retro_sega/m68k.h`, `sega_m68k.c` | `m68k.cpu`, `m68k_util.c` | derived: the names and fields the console uses, when it is called, when an interrupt is taken, what an access does, the saved state's layout |
| `runtime/retro_sega/z80.h`, `sega_z80.c` | `z80.cpu`, `z80_util.c` | derived: the same for the Z80, with its reset and bus requests |
| `runtime/retro_sega/sega_console.c` | `libblastem.c`, `util.c`, `config.c` | derived: pictures, sound, the save file's layout, small helpers, the reader of its lists |
| `runtime/retro_sega/sega_left_out.c`, `left_out/` | the headers of its Sega CD, 32X, Pico, Copera and other parts | empty stand-ins for functions this build leaves out |
| `tools/sega_test/expected.inc` | run, not copied | the numbers the test program gets on BlastEm with its own processors |

### MOS 6502 and NES cartridges (`tools/m6502/`, `runtime/m6502/`, `tools/nes/`, `runtime/nes/`)

Written for RecompArch like the 68000 and the Z80, without code from an emulator; only `recomparch_m6502_test` and
`recomparch_nes_test` use it yet. What the instructions do follows MOS's programming manual; the order of the bus accesses,
the moment interrupts are noticed, the opcodes the manual leaves out, the `.nes` file formats and the cartridge
boards follow the descriptions in the [NESdev wiki](https://www.nesdev.org/wiki/), the work of its community, which also keeps the
[Visual6502](http://visual6502.org/) project's notes on interrupts. That a taken branch makes an NMI wait too was
seen on an Atari 800XL by HiassofT
([AtariAge forum](https://forums.atariage.com/topic/168550-a-taken-branch-before-nmi-delays-nmi-execution-by-one-full-instruction/)).
What SHA, SHX, SHY and TAS store when the console has just stopped the processor (`_store_with_high` in
`tools/m6502/semantics.py`) was learned from [MesenCE](https://github.com/nesdev-org/MesenCE)'s `Core/NES/NesCpu.h` (b21adf2,
GPL-3.0-or-later); so was its other way with an NMI at a branch, a build switch for comparisons with it. Checked with
[SingleStepTests/65x02](https://github.com/SingleStepTests/65x02) (MIT), which isn't part of the repository.

### NEC V30MZ (`tools/v30mz/`, `runtime/v30mz/`)

The WonderSwan's processor follows [MesenCE](https://github.com/nesdev-org/MesenCE) (Copyright (C) 2014-2026 Sour, 2026
contributors, GPL-3.0-or-later), commit b21adf2: `Core/WS/WsCpu.cpp` for what each instruction does, the flags the manual
leaves open, the order of accesses and the clocks, `Core/WS/WsCpuPrefetch.cpp` for the bytes fetched ahead. It is written
anew as a description that both an interpreter and a recompiler are made from. It is
compared with MesenCE, and with [SingleStepTests/v20](https://github.com/SingleStepTests/v20) (MIT), outside the repository.

### NEC V810 (`tools/v810/`, `runtime/v810/`)

The V810 front end (the Virtual Boy's processor) is written for RecompArch; no emulator code is in it. What an instruction does follows the *Virtual Boy Sacred Tech Scroll* by Guy
Perfect. Three things it leaves open were settled by reading two emulators, and the comments name the places: how a float
result of zero sets the flags and where a bit search stops
([Beetle VB](https://github.com/libretro/beetle-vb-libretro), that is Mednafen's Virtual Boy with David Tucker's V810,
GPL-2.0-or-later), the same search and the time bit strings take ([MAME](https://www.mamedev.org/)'s V810 by Tomasz Slanina
and Angelo Salese, BSD-3-Clause, which quotes NEC's tables). That an overflowing float result keeps its exponent less 192
follows Mednafen too. The finished front end was compared with both, instruction by instruction, outside the repository.
The clocks (instruction fetch and the instruction cache, a jump into a word's second half, loads and stores by size and by what
came before, system registers and floats, and when HALT takes effect) follow Beetle VB 3d8052c's V810 (David Tucker, Mednafen; GPL-2.0-or-later,
`mednafen/hw_cpu/v810/v810_oploop.inc` and `v810_cpu.cpp`): the numbers and rules only, written anew, no code taken.

### Virtual Boy (`runtime/retro_vb/`, `tools/vb_test/`)

[Beetle VB](https://github.com/libretro/beetle-vb-libretro) (commit 3d8052c), libretro's version of the Virtual Boy in
[Mednafen](https://mednafen.github.io/) by the Mednafen Team, is the reference for the Virtual Boy, as Dolphin is for
GameCube/Wii. The hub plays Virtual Boy games through `runtime/retro_vb/vb_family.cpp` (RecompArch's own, on the family kit of
`runtime/retro/`). A package names both projects in
`licenses/Beetle-VB.txt`, with the LGPL's text beside it (`blip_buf-LICENSE.txt`). The files below keep Beetle VB's licence header
(GPL-2.0-or-later, used here under GPL-3.0-or-later), and each lists its changes.

| RecompArch (`runtime/retro_vb/`) | From Beetle VB | How |
|---|---|---|
| `vb_vip.cpp` | `mednafen/vb/vip.c`, `vip_draw.inc` | ported (the picture chip): state in a struct, Beetle's own 3D and colour modes left out |
| `vb_vsu.cpp`, `vb_timer.cpp`, `vb_pad.cpp` | `mednafen/vb/vsu.c`, `timer.c`, `input.c` | ported (sound chip, timer, pad port): state in a struct |
| `vb_chips.h` | the variables of those files; macros from `mednafen/math_ops.h`, `masmem.h`, `git.h` | gathered in one header |
| `vb_console.cpp` | `libretro.cpp` (memory map, serving the chips, rolling the clock over) | follows, around RecompArch's own V810 |
| `blip/Blip_Buffer.cpp`, `.h` | `mednafen/sound/Blip_Buffer.c`, `mednafen/include/blip/Blip_Buffer.h` | almost unchanged (one fault mended, named in the file): Blip_Buffer 0.4.1, copyright (C) 2003-2006 Shay Green, LGPL-2.1-or-later |

`vb_bus.h`, `vb_picture.cpp` and the test programs are written for RecompArch. The four programs
(`tools/vb_test/programs.py`) make all their pictures and sounds themselves. The ported chips were compared with Beetle's
own files on random reads and writes, and the pictures of the four programs with the whole of Beetle VB, both outside the
repository.

## Game patches (recipes)

- **[Slippi](https://slippi.gg)**: Melee's game options are Slippi's Gecko codes, from
  [Slippi Ishiiruka](https://github.com/project-slippi/Ishiiruka)'s `GALE01r2.ini`, many built
  from [slippi-ssbm-asm](https://github.com/project-slippi/slippi-ssbm-asm) (GPL-3.0): UCF,
  widescreen, the tournament rule defaults, Salty Runback, Lagless FoD and more, by Fizzi,
  Achilles, UnclePunch, Dan Salvato, tauKhan, Magus, Myougi, mirrorbender, Zauron, Datel,
  donny2112, Jorgasms, strikebowler585, Ptomerty, Cilan and the other Slippi contributors
  (`recipes/gc/melee/options/`, under the GPL-3.0). Slippi states no "or later", so a build
  that includes these codes is distributed under GPL-3.0 only.
- **[Melee Unlocked](https://github.com/Hero88go/melee-unlocked)** by Hero88go and its
  contributors (GPL-3.0-or-later): the PAL stock icon codes, and the reference for how to
  recompile Melee with patches as options (each code compiled both ways, switched while
  playing). Its copy of the Melee decompilation's symbol list (from
  [doldecomp/melee](https://github.com/doldecomp/melee)) was used to check the recipe's
  SDK addresses.
- **Project+** by the Project+ Development Team (projectplusgame.com): the recipe's
  Project+ release runs their mod; nothing of it is in this repository (the player brings
  its files, `tools/mod_release.py`).
- **[doldecomp/brawl](https://github.com/doldecomp/brawl)** by the Brawl decompilation's
  contributors (CC0-1.0): `recipes/wii/brawl/symbols/` holds the function addresses, sizes
  and names from its symbol lists (`config/RSBE01_02`), imported with `tools/dtk_symbols.py`.

## Ideas and references

These projects inspired parts of RecompArch's design or plans. No code from the GPL-3.0
projects is used; features inspired by them are written from scratch from public format
documentation.

- Dolphin's RetroAchievements support (`Source/Core/Core/AchievementManager.cpp`): the model for
  how achievements fit a GameCube/Wii program (softcore login, per-frame checks, notices).
  RecompArch's own code (runtime/achievements) is written from rcheevos' integration guide.
- [UnleashedRecomp](https://github.com/hedge-dev/UnleashedRecomp) (GPL-3.0): the idea of a
  native PC program built from the user's own copy of a game.
- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) and
  [XenosRecomp](https://github.com/hedge-dev/XenosRecomp) (MIT): the modern Xbox 360
  static recompilation approach, which the ReXGlue SDK (above) builds on.
- [DolRecomp](https://github.com/ExpansionPak/DolRecomp) and ModernGekko (GPL-3.0):
  multi-`.rel` lifting and CodeWarrior `.map` ingestion concepts (planned).
- [WiiCompiled](https://github.com/patchzyy/WiiCompiled) (GPL-3.0): ideas for Dolphin-style
  input mapping and real Wii Remote support (planned).
- [KallistiOS](https://github.com/KallistiOS/KallistiOS) (KOS License, BSD-like): the open-source
  Dreamcast library. Its headers are the reference for what the hardware's registers mean
  (runtime/dreamcast) and for what the console's system calls do (runtime/dreamcast/bios); no code is taken from it.
  The order of the letters in the font programs ask the console for (tools/dreamcast/font.py) is taken from its `biosfont.h`.
  How a program's file is ordered on an ordinary CD (runtime/dreamcast/dc_disc.h) is what its `utils/scramble` by Marcus Comstedt does,
  and what a disc's header holds is described by its `utils/makeip`.
- [cdirip](https://github.com/jozip/cdirip) by DeXT/Lawrence Williams (GPL-2.0): what the fields of a .cdi disc image's list are
  (runtime/disc/disc_sheets.cpp); no code is taken from it.
- [DejaVu fonts](https://dejavu-fonts.github.io/) (Bitstream Vera and Arev licences; Arev glyphs (c) 2006 Tavmjong Bah) and
  [Noto Sans CJK JP](https://github.com/notofonts/noto-cjk) (SIL Open Font License 1.1): the letters of the font Dreamcast
  programs get, drawn as small bitmaps by tools/dreamcast/font.py (`runtime/dreamcast/dc_font_*.inc`, licences in
  `dc_font_LICENSE.txt`). Nothing of a console's own font is in it.
- In the Nintendo 3DS family's library, by way of Azahar (https://github.com/Flankrat/recomparch-azahar, `externals/EXTERNALS.md` has each
  one's commit): Boost (BSL-1.0), dds-ktx (BSD-2-Clause), ENet (MIT), FAAD2 (GPL-2.0-or-later), {fmt} (MIT), glslang (BSD-3-Clause, MIT,
  Apache-2.0, GPL-3.0 with the Bison exception), JSON for Modern C++ (MIT), LodePNG (Zlib), microprofile (public domain), microtar (MIT),
  nihstro (BSD-3-Clause), oaknut (MIT), robin-map (MIT), sirit (BSD-3-Clause), SoundTouch (LGPL-2.1-or-later), SPIRV-Headers (MIT),
  SPIRV-Tools (Apache-2.0), Teakra (MIT), Vulkan Memory Allocator (MIT), Vulkan-Headers (Apache-2.0 or MIT), Xbyak (BSD-3-Clause), xxHash
  (BSD-2-Clause) and Zstandard (BSD-3-Clause). Code from FAAD2 is copyright (c) Nero AG, www.nero.com
- [Rounded M+ 1c](https://github.com/google/fonts/tree/main/ofl/mplusrounded1c) by the Rounded M+ Project Authors (SIL Open Font
  License 1.1, `runtime/cafe/shared_font_LICENSE.txt`): the font Wii U and PlayStation Vita programs get for the console's
  own, unchanged, fetched by cmake/cafe.cmake. Nothing of a console's own font is in it.
- [GNU Unifont](https://unifoundry.com/unifont/) by Roman Czyborra, Paul Hardy and its contributors (glyphs under the SIL Open Font
  License 1.1, or the GNU GPL 2 or later with the font embedding exception, its `COPYING`; the Japanese glyphs of `izmg16-plane00.hex`
  come from the public-domain Izumi font, its `font/plane00/README`, and Unifont distributes them under the same dual licence): the letters
  of the four Nintendo 3DS shared fonts that tools/n3ds/system_font.py makes (cbf_std, cbf_zh-Hans-CN, cbf_ko-Hang-KR and
  cbf_zh-Hant-TW in the font archives runtime/n3ds/system/system_archives.cpp hands to the system). The console's symbols in
  them are RecompArch's own (tools/n3ds/console_symbols.py, GPL-3.0-or-later; what each code point means: 3dbrew's "System
  Font" page). The made fonts mix both, so they are under the GNU GPL 3 or later, by Unifont's "GPL 2 or later" choice. Unifont 18.0.02 (`unifont-18.0.02.hex.gz` from unifoundry.com, sha256
  d3ce17bd594725ae99c2b15b964852d3c697f041c24cb977ea263dbef8363b7c) and its source
  archive are fetched from there by cmake/n3ds.cmake; none of it is in this repository.
  A package that carries the made archives carries Unifont's `COPYING` and `OFL-1.1.txt` beside them, and says that their
  source is these two tools and the Unifont file named above. The font's file format comes from
  public documentation (3dbrew's RomFS page, libctru's font.h) and from what Azahar's code expects of it (`apt.cpp` LoadSharedFont,
  `apt/bcfnt/bcfnt.cpp`, `hle/romfs.cpp`, commit 47578f8; no code taken, no font file of Azahar's opened); nothing of a console's own font is in it.
- Marcus Comstedt's [Dreamcast programming pages](https://mc.pp.se/dc/): facts about the start of a program, the
  system calls and the GD-ROM (runtime/dreamcast/bios); no code is taken from them.
- [Flycast](https://github.com/flyinghead/flycast) (GPL-2.0-or-later where its files name a version): the
  reference emulator for the Dreamcast support. No Flycast code is in RecompArch so far.
  Seven numbers in `runtime/dreamcast` are credited to it (commit ec8e7148): the processor's name
  (`core/hw/sh4/modules/ccn.cpp`), the graphics chip's name and two start values of its picture timing
  (`core/hw/pvr/pvr_regs.cpp`), and three words by which controllers and memory units describe themselves
  (`core/hw/maple/maple_devs.cpp`). How several shadow volumes add up (`runtime/dreamcast/dc_draw.cpp`) is what its
  `core/rend/gles/gldraw.cpp` does.
- [MAME](https://www.mamedev.org/) `src/mame/sega/powervr2.cpp` (Olivier Galibert, BSD-3-Clause): what the
  forms of the Dreamcast's scan line interrupt mean; written new.
- [MAME](https://github.com/mamedev/mame) commit a9ce991f, `src/devices/sound/aica.cpp` (ElSemi, Deunan Knute, R. Belmont,
  BSD-3-Clause), `src/mame/sega/dc.cpp` (Samuele Zannoli, R. Belmont, ElSemi, David Haywood, Angelo Salese, Olivier Galibert,
  MetalliC) and `dccons.cpp` (Angelo Salese, R. Belmont), both LGPL-2.1-or-later: facts about the
  Dreamcast's sound chip used in `runtime/dreamcast/dc_aica.*` and `dc_machine.*` (where its timer, interrupt and reset
  registers are and what their bits do, the sound processor's memory map, its clock of 2.8224 MHz and that it is an
  ARM7DI without Thumb or long multiply); written new, no code taken. From `aica.cpp` also what the 64 voices do, with its
  tables of envelope times and of the low-frequency oscillator's speeds and depths, in `runtime/dreamcast/dc_voice.cpp`
  (written new around them; the BSD-3-Clause text is in the file and in
  `licenses/MAME-aica-LICENSE.txt`).
- [Kronos](https://github.com/FCare/Kronos) (GPL-2.0-or-later) and
  [Ymir](https://github.com/StrikerX3/Ymir) (GPL-3.0): facts about a Saturn disc's header and how
  its first program is found (`tools/saturn_ip.py`, `runtime/saturn/disc_start.cpp`); no code.
- Delfinovin: GameCube adapter to XInput
  bridge supported without admin rights (planned).

No game code or data is included in RecompArch; you need your own copy of each game.
