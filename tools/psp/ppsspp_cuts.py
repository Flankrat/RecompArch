# SPDX-License-Identifier: GPL-3.0-or-later
"""Which parts of PPSSPP RecompArch doesn't use, as data for tools/psp/fetch_ppsspp.py.

LEFT_OUT are files that are never downloaded. CUTS are pieces taken out of files we do use, and what stands
there instead. The reasons:

  - keys and decryption: encrypted programs, game files, disc images and saves are not opened. The code that
    handles them is left out, not only the keys. Programs and saves have to be plain.
  - what PPSSPP's own comments say was read out of the console's system software (tables, number lists,
    procedures). How the system behaves when it is tried out from outside stays.
  - changes to Sony's own programs while they run, and the interface of modified consoles.
  - licences that don't fit (aemu_postoffice is GPL-3.0-only), fonts and pictures of unclear origin.
  - what the PSP family doesn't need yet: PPSSPP's user interface, network play, films, other renderers.

families/psp/absent has headers under the same names for what the rest of PPSSPP still mentions, and
families/psp/absent.cpp the functions behind them.
"""

# git's sparse-checkout patterns (the last one that fits decides)
PATTERNS = """
/.gitmodules
/Common/
/Core/
/GPU/
/LICENSE.TXT
/ppsspp_config.h
/assets/compat.ini
/assets/knownfuncs.ini
/ext/*.c
/ext/*.h
/ext/*.cpp
/ext/at3_standalone/
/ext/basis_universal/
/ext/cityhash/
/ext/gason/
/ext/jpge/
/ext/libpng17/
/ext/libzip/
/ext/lzma-sdk/
/ext/native/
/ext/sfmt19937/
/ext/sha1/
/ext/snappy/
/ext/udis86/
/ext/vma/
/ext/vulkan/
/ext/xbrz/
/ext/zlib/
"""
# libraries PPSSPP takes in as submodules, at the commits it pins
SUBMODULES = ('ext/cpu_features', 'ext/libchdr', 'ext/rapidjson', 'ext/zstd')

LEFT_OUT = """
# keys and decryption
/ext/libkirk/
/Core/ELF/PrxDecrypter.*
/Core/HLE/sceAmctrl.*
/Core/HLE/sceChnnlsv.*
/Core/HLE/scePauth.*
/Core/HLE/scePspNpDrm_user.*
/Core/HLE/sceResmgr.*
/Core/HLE/PopsBoot.*
/Core/Util/PkgUnpack.*
/Core/Util/PSARUnpack.*
/Core/Util/KL4E.*
/Core/FileSystems/tlzrc.*
# read out of the system software, or only there for its menu and its PS1 emulator
/Core/HW/GpioMMIO.*
/Core/HW/PopsMMIO.*
/Core/HW/MeMMIO.cpp
/Core/MIPS/MeCore.cpp
/Core/HLE/sceNp2.*
/Core/HLE/sceHttp.*
/Core/HLE/sceChkreg.*
/Core/HLE/sceVshBridge.*
/Core/HLE/sceSysreg.*
/Core/HLE/sceUsbCam.*
/Core/HLE/sceAudiocodec.*
/Core/HLE/sceVideocodec.*
/Core/HLE/sceMpegbase.*
# only there for modified consoles
/Core/HLE/SystemCtrl.*
# built on those
/Core/HLE/sceAtrac.*
/Core/HLE/AtracCtx*
/Core/HLE/AtracBase.h
/Core/Util/AtracTrack.*
/Core/HLE/sceMpeg.cpp
/Core/HLE/scePsmf.cpp
/Core/HLE/sceMp4.cpp
/Core/HLE/sceAac.cpp
# licence, or not needed
/Core/HLE/AdhocTransportRelay.cpp
/Core/HLE/sceNp.cpp
/Core/RetroAchievements.*
/Core/FileLoaders/HTTPFileLoader.*
/Core/LuaContext.*
"""

# (file, start of the first line, start of the last line (the first such line from there on), what stands
# there instead). A first line has to be there exactly once when its turn comes.
CUTS = [
    # --- encrypted disc images inside a PBP
    ('Core/FileSystems/BlockDevices.h', '#include "ext/libkirk', '#include', ''),
    ('Core/FileSystems/BlockDevices.h', 'struct table_info {', '};', ''),
    ('Core/FileSystems/BlockDevices.h', 'class NPDRMDemoBlockDevice', '};', ''),
    ('Core/FileSystems/BlockDevices.cpp', '#include "ext/libkirk/amctrl', '#include "ext/libkirk/kirk', ''),
    ('Core/FileSystems/BlockDevices.cpp', '\t} else if (!memcmp(buffer, "\\x00PBP"', '\t\t}', ''),
    ('Core/FileSystems/BlockDevices.cpp', 'NPDRMDemoBlockDevice::NPDRMDemo', '}', ''),
    ('Core/FileSystems/BlockDevices.cpp', 'NPDRMDemoBlockDevice::~NPDRMDemo', '}', ''),
    ('Core/FileSystems/BlockDevices.cpp', 'bool NPDRMDemoBlockDevice::ReadBlock', '}', ''),
    # --- encrypted files read by a game: such a file is read as it is
    ('Core/HLE/sceIo.cpp', '#include "ext/libkirk', '#include', ''),
    ('Core/HLE/sceIo.cpp', '\t\tpgd_close(pgdInfo);', '\t\tpgd_close', ''),
    ('Core/HLE/sceIo.cpp', '\t\tbool hasPGD = pgdInfo', '\t\t}', '\t\tbool hasPGD = false;\n\t\tDo(p, hasPGD);\n\t\tif (hasPGD) {\n\t\t\tp.SetError(p.ERROR_FAILURE);\n\t\t\treturn;\n\t\t}\n'),
    ('Core/HLE/sceIo.cpp', '\tPGD_DESC *pgdInfo = nullptr;', '\tPGD_DESC', ''),
    ('Core/HLE/sceIo.cpp', 'static u32 npdrmRead', '}', ''),
    ('Core/HLE/sceIo.cpp', '\t\t\tif (f->npdrm) {', '\t\t\t}', ''),
    ('Core/HLE/sceIo.cpp', 'static s64 npdrmLseek', '}', ''),
    ('Core/HLE/sceIo.cpp', '\t\tif (f->npdrm)', '\t\t\treturn', ''),
    ('Core/HLE/sceIo.cpp', '\t// Define decryption key', '\t}', '\tcase 0x04100001:\n\t\treturn hleLogError(Log::sceIo, SCE_ERROR_PGD_INVALID_HEADER, "encrypted files are not supported");\n'),
    ('Core/HLE/sceIo.cpp', '\t\tif (f->pgdInfo)', '\t\telse', ''),
    # --- saves: only the plain form
    ('Core/Dialog/SavedataParam.cpp', 'int SavedataParam::EncryptData', '}', 'int SavedataParam::EncryptData(unsigned int, unsigned char *, int *, int *, unsigned char *, const u8 *) { return -1; }\n'),
    ('Core/Dialog/SavedataParam.cpp', 'int SavedataParam::DecryptData', '}', 'int SavedataParam::DecryptData(unsigned int, unsigned char *, int *, int *, const u8 *, const u8 *) { return -1; }\n'),
    ('Core/Dialog/SavedataParam.cpp', 'int SavedataParam::UpdateHash', '}', 'int SavedataParam::UpdateHash(u8 *, int, int, int) { return 0; }\n'),
    ('Core/Dialog/SavedataParam.cpp', 'int SavedataParam::BuildHash', '}', 'int SavedataParam::BuildHash(uint8_t *, const uint8_t *, unsigned int, unsigned int, int, const uint8_t *) { return -1; }\n'),
    ('Core/Dialog/SavedataParam.cpp', '#include "Core/HLE/sceChnnlsv.h"', '#include', ''),
    # --- modules: only plain ones
    ('Core/HLE/sceKernelModule.cpp', '#include "Core/ELF/PrxDecrypter.h"', '#include', '#include "Core/ELF/PlainHeader.h"\n'),
    ('Core/HLE/sceKernelModule.cpp', '\tif (head) {', '\t}', ''),
    ('Core/HLE/sceKernelModule.cpp', '\t{0XFEF27DC1', '\t{0XFEF27DC1', ''),
    ('Core/HLE/HLETables.cpp', '\t{0XC99DD47A', '\t{0XC99DD47A', ''),
    ('Core/HLE/HLETables.cpp', '\t{0x696594C8', '\t{0x696594C8', ''),
    ('Core/HLE/sceKernelModule.cpp', '#include "Core/HLE/scePspNpDrm_user.h"', '#include "Core/Util/PSARUnpack.h"', '#include "Core/Util/PSARUnpack.h"\n'),
    ('Core/HLE/sceKernelModule.cpp', '\tif (*magic == PSP_MAGIC', '\t}', '#include "Core/HLE/plain_module.inc"\n'),
    ('Core/HLE/sceKernelModule.cpp', '\tconst PSP_Header *head', '\tconst PSP_Header', ''),
    ('Core/HLE/sceKernelModule.cpp', '\tu8 prxSeed[16];', '\t}', '\tconst u8 *prxSeed = nullptr;\n\tconst bool havePrxSeed = false;\n'),
    ('Core/HLE/sceKernelModule.cpp', "// The firmware's semawm.prx", '}', ''),
    ('Core/HLE/sceKernelModule.cpp', '// Loads a module installed by the DRM BB', '}', ''),
    # --- fonts out of the system update on a disc
    ('Core/HLE/sceFont.cpp', '// Most UMDs carry a firmware updater', '}', ''),
    ('Core/HLE/sceFont.cpp', '\t} else if (!NandFontsComplete())', '\t\tInstall', ''),
    # --- hardware only Sony's own menu and PS1 emulator drive
    ('Core/HW/MMIO.cpp', '#include "Core/HW/GpioMMIO.h"', '#include', ''),
    ('Core/HW/MMIO.cpp', '#include "Core/HW/PopsMMIO.h"', '#include', ''),
    ('Core/HW/MMIO.cpp', '\t\tGpioMMIO::Device(),', '\t\tSysconSerialMMIO', ''),
    ('Core/HW/MMIO.cpp', '\t\tMeMMIO::SysregDevice', '\t\tMeMMIO::AudioDevice', ''),
    ('Core/HW/MMIO.cpp', '\tfor (MMIODevice *device : PopsMMIO', '\t}', ''),
    ('Core/HW/MMIO.cpp', '\tGpioMMIO::Device()->DoState', '\tSysconSerialMMIO', ''),
    # --- game downloads for one console, PS1 games, encrypted disc images in packages
    ('Core/PSPLoaders.cpp', '#include "Core/ELF/PrxDecrypter.h"', '#include', ''),
    ('Core/PSPLoaders.cpp', '// A game patch download that was meant', '}', ''),
    ('Core/PSPLoaders.cpp', 'static void InstallDrmBBPackage', '}', ''),
    ('Core/PSPLoaders.cpp', '\tInstallDrmBBPackage(id);', '\tInstallDrmBBPackage(id);', ''),
    ('Core/PSPLoaders.cpp', 'void DumpBlockDeviceAsync', '}', 'void DumpBlockDeviceAsync(const std::shared_ptr<BlockDevice> &, const Path &, Path, std::string) {}\n'),
    ('Core/PSPLoaders.cpp', 'bool Load_PSP_POPS', '}', 'bool Load_PSP_POPS(FileLoader *, std::string *error_string) {\n\t*error_string = "PlayStation 1 games are not run by the PSP part.";\n\treturn false;\n}\n'),
    ('Core/HLE/sceKernelModule.cpp', '\tif (PopsBootActive() && !strcmp(modinfo->name', '\t}', ''),
    ('Core/HLE/sceKernelSemaphore.h', '#include "ext/libkirk', '#include', ''),
    ('Core/System.cpp', '#include "ext/lua', '#include', ''),
    ('Core/Debugger/SymbolMap.cpp', '#include "ext/armips', '#include', ''),
    ('Core/Debugger/SymbolMap.cpp', 'void SymbolMap::GetLabels', '}', ''),
    # --- changes PPSSPP makes to Sony's own menu while it runs (one gets around a licence check), and what
    #     only modified consoles have
    ('Core/HLE/sceKernelModule.cpp', "// Finds the one place in [start, end) where", '}', ''),
    ('Core/HLE/sceKernelModule.cpp', '// Lets the XMB launch unsigned homebrew', '}', ''),
    ('Core/HLE/sceKernelModule.cpp', '// Lets the XMB launch PS1 EBOOTs', '}', ''),
    ('Core/HLE/sceKernelModule.cpp', '\tif (equals(module->nm.name, "vsh_module")) {', "\t// Let's also get a truncated version.", ''),
    ('Core/HLE/sceKernelModule.cpp', "// ARK's FLASH0.ARK (see", 'static bool g_arkFlash0Read', ''),
    ('Core/HLE/sceKernelModule.cpp', '\tg_arkFlash0.clear();', '\tg_arkFlash0Read', ''),
    ('Core/HLE/sceKernelModule.cpp', '// ARK-4 keeps its modules in FLASH0.ARK', '}', ''),
    ('Core/HLE/sceKernelModule.cpp', 'static bool ReadArkFlash0Archive', '}', ''),
    ('Core/HLE/sceKernelModule.cpp', "// A module load from flash0 that ARK's", '}', ''),
    ('Core/HLE/sceKernelModule.cpp', 'static bool ReadArkFlash0Override', '}', ''),
    ('Core/HLE/sceKernelModule.cpp', 'static bool ReadArkFlash0File', '}', ''),
    ('Core/HLE/sceKernelModule.cpp', '// On a PSP running ARK-4', '}', ''),
    ('Core/HLE/sceKernelModule.cpp', '// ARK-5 (PSP-Arkfive) adds', '}', ''),
    ('Core/HLE/sceKernelModule.cpp', '\tLoadArkVshCtrl();', '\tLoadArkVshCtrl();', ''),
    ('Core/HLE/sceKernelModule.cpp', '\tLoadArkXmbCtrl();', '\tLoadArkXmbCtrl();', ''),
    ('Core/HLE/sceKernelModule.cpp', '\tif (!ReadArkFlash0Override(name', '\tif (!ReadArk', '\tif (pspFileSystem.ReadEntireFile(name, fileData) < 0) {\n'),
    ('Core/HLE/sceKernelModule.cpp', '\tu32 arkModuleSize;', '\t}', ''),
    # --- read out of the system software, or named after it
    ('Core/HLE/sceGe.cpp', '\t\t\t\t// uofw says', '\t\t\t\t}', ''),
    ('Core/HLE/sceIo.cpp', '// See sceIoDevctl("usbpspcm:")', 'static SceUID', ''),
    ('Core/HLE/sceIo.cpp', "// iofilemgr.prx's sceIoDevctl", '}', 'static bool IoDevctlNeedsKernel(int) { return false; }\n'),
    ('Core/HLE/sceIo.cpp', '// usbpspcm.prx (6.61)', '}', ''),
    ('Core/HLE/sceIo.cpp', '\tg_usbPspcmThread = -1;', '\tg_usbPspcmThread', ''),
    ('Core/HLE/sceIo.cpp', "\t// The memory stick's raw device (see sceIoIoctl)", '\t}', ''),
    ('Core/HLE/sceIo.cpp', '\tif (startsWithNoCase(name, "msstor") && cmd == 0x02125802', '\t}', ''),
    ('Core/HLE/sceIo.cpp', '\t// lfatfs.prx (6.61', '\t}', ''),
    ('Core/HLE/sceIo.cpp', '\tif (!strcmp(name, "usbpspcm:")', '\t}', ''),
    ('Core/HLE/sceIo.cpp', '\t\tcase 0x0241d813:', '\t\t\treturn IoRenameFullPaths', ''),
    ('Core/HLE/sceIo.cpp', '\t\tcase 0x02415830:', '\t\t\treturn', ''),
    ('Core/HLE/sceIo.cpp', '// sceIoDevctl("ms0:", 0x02415830)', '}', ''),
    ('Core/HLE/sceIo.cpp', "\t// The memory stick's raw device, from msstor", '\t\treturn 0;', ''),
    ('Core/HLE/sceIo.cpp', '\t// The 0x60-byte system information block', '\t}', ''),
    ('Core/HLE/sceRtc.cpp', '// Real signature per uofw', '}', ''),
    ('Core/HLE/sceRtc.cpp', '\t{0XC2DDBEB5', '\t{0XC2DDBEB5', ''),
    ('Core/HLE/sceKernelMemory.cpp', "// Real name per uofw's", '// free size', ''),
    ('Core/HLE/sceKernelHeap.cpp', "\t// sceKernelSetParamSfo: the old NID", '\t// sceKernelSetParamSfo', ''),
    ('Core/HLE/sceKernelHeap.cpp', '\t{ 0x807179E7', '\t{ 0x807179E7', ''),
    ('Core/HLE/scePower.cpp', "\t// The old NID (jpcsp", '\t// The old NID', ''),
    ('Core/HLE/scePower.cpp', '\t{0XB37562AA', '\t{0XB37562AA', ''),
    ('Core/HLE/HLETables.cpp', "// Sony renumbered the kernel NIDs at these releases", '\treturn 0;', 'u32 GetHLENidAlias(std::string_view, u32) {\n\treturn 0;\n'),
    ('Core/HLE/sceRtc.cpp', "// Sony renumbered the kernel NIDs across", '// SceSysconSync', ''),
    ('Core/HLE/sceRtc.cpp', '\t{0X54B9C589', '\t{0X7D1FBED3, &WrapI_UU<sceRtcSetAlarmTick>,            "sceRtcSetAlarmTick",             \'i\', "xx" },  // 2.71', ''),
    ('Core/HLE/sceDisplay.cpp', "// 6.61's display_02g.prx", '}', ''),
    ('Core/HLE/sceDisplay.cpp', '\t{0X996881D2', '\t{0X996881D2', ''),
    ('Core/HW/SimpleAudioDec.cpp', '\t// libaac.prx, sceAacInit', '\t\treturn 0x0640;', ''),
    ('Core/Dialog/PSPHtmlViewerDialog.cpp', "// From sceUtility_Driver's InitStart", '}', 'static u32 HtmlViewerWorkSize(u32, u32) { return 0x400000; }\n'),
    ('Core/HLE/sceKernelMemory.cpp', '// The version lists match sysmem.prx', '}', 'static int SetSdkVersion(int version) {\n\tsdkVersion_ = version;\n\tflags_ |= SCE_KERNEL_HASCOMPILEDSDKVERSION;\n\treturn hleLogDebug(Log::sceKernel, 0);\n}\nstatic int sceKernelSetCompiledSdkVersion(int version) { return SetSdkVersion(version); }\n'),
    *[('Core/HLE/sceKernelMemory.cpp', f'static int sceKernelSetCompiledSdkVersion{which}(', '}', f'static int sceKernelSetCompiledSdkVersion{which}(int version) {{ return SetSdkVersion(version); }}\n')
      for which in ('370', '380_390', '395', '600_602', '500_505', '401_402', '507', '603_605', '606')],
    # the memory stick driver's own calls, which only Sony's menu makes
    ('Core/HLE/sceIo.cpp', '// See sceIoDevctl("fatmsOem0:")', 'static u32 g_mscmhcCounters', ''),
    ('Core/HLE/sceIo.cpp', '\tg_fatmsOemValue = 0;', '\tmemset(g_mscmhcCounters', ''),
    ('Core/HLE/sceIo.cpp', 'static u32 IoOpenFatSearch(u32 argAddr, int argLen);', 'static u32 IoRenameFullPaths', ''),
    ('Core/HLE/sceIo.cpp', '// Devctl 0x02425856: sets', '}', 'static u32 IoSetFatCodepage(u32, int) { return 0; }\n'),
    ('Core/HLE/sceIo.cpp', '\t\tcase 0x02415864:', '\t\t\treturn IoChstatFatComponentPath', ''),
    ('Core/HLE/sceIo.cpp', '\t\tcase 0x0201580B:', '\t\t}', ''),
    ('Core/HLE/sceIo.cpp', '\t\tcase 0x0202580A:', '\t\t\treturn hleLogDebug(Log::sceIo, 0);', ''),
    ('Core/HLE/sceIo.cpp', '\tif (!strcmp(name, "fatmsOem0:"))', '\t}', ''),
    ('Core/HLE/sceIo.cpp', '\t// loadexec asks the boot device whether', '\t}', ''),
    ('Core/HLE/sceIo.cpp', '// Reads a null-terminated UTF-16 string', '}', ''),
    ('Core/HLE/sceIo.cpp', '// Reads a null-terminated list of pointers', '}', ''),
    ('Core/HLE/sceIo.cpp', '// A path given as a list of UTF-16', '}', ''),
    *[('Core/HLE/sceIo.cpp', f'// sceIoDevctl("ms0:", 0x{number})', '}', '') for number in ('02435865', '02435860', '02415862', '02435861', '02435867')],
    ('Core/HLE/sceIo.cpp', '// Case-insensitive, like FAT.', '}', ''),
    ('Core/HLE/sceIo.cpp', "// The memory stick FAT driver's directory", '}', ''),
    ('Core/HLE/sceIo.cpp', 'static void WriteGuestUTF16', '}', ''),
    ('Core/HLE/sceIo.cpp', '// Fills a SceIoDirent with the next', '}', ''),
    ('Core/HLE/sceIo.cpp', "// On FAT, a name that's already", '}', ''),
    ('Core/HLE/sceIo.cpp', '// Reads the next entry of a search', '}', ''),
    ('Core/HLE/sceIo.cpp', '// ioctl 0x02425051 on a memory stick', '}', ''),
    ('Core/HLE/sceIo.cpp', '\tif (cmd == 0x02425069', '\t}', ''),
]
