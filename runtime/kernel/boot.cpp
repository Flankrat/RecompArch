// SPDX-License-Identifier: GPL-2.0-only
// Sets up directly what a console leaves in memory by the time a game starts (IOS's memory
// layout, the boot ROM's work, the apploader's results), for Wii and GameCube games alike.
#include "boot.h"
#include "memory.h"
#include "../hw/hw.h"
#include "../ios/disc.h"
#include "../log.h"
#include "../region.h"
#include "../cpu/ppc_context.h"
#include "../cpu/cpu.h"

#include <cstring>
#include <algorithm>
#include <vector>
#include <zlib.h>

// ios/dev_fs.cpp: the system menu's setting.txt as it is in memory (0x100 bytes, obfuscated)
std::vector<uint8_t> BuildSettingTxt();

// Reads a whole host file; false if it can't be opened or read
static bool ReadHostFile(const std::string& path, std::vector<uint8_t>& out)
{
    out.clear();
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    bool ok = true;
    uint8_t buf[65536];
    for (;;)
    {
        const size_t n = fread(buf, 1, sizeof buf, f);
        out.insert(out.end(), buf, buf + n);
        if (n < sizeof buf)
        {
            ok = !ferror(f);
            break;
        }
    }
    fclose(f);
    return ok;
}

// A big-endian word in a host buffer (DOL headers)
static uint32_t BE32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static uint32_t LoadDolAndFst(const std::string& dataDir, uint32_t fstTop);

// A section that holds a whole program instead of code (tools/dol.py embedded_dol: Rogue
// Squadron II's text section 2 is a DOL that the game copies into its virtual memory, then
// uses that memory for other things): a DOL header whose sections all lie inside it and run
// in the virtual address space below 0x80000000. Not the game's code as built, so it isn't
// compared with memory to find out whether another program took main.dol's place.
static bool HoldsProgram(const uint8_t* p, uint32_t size)
{
    if (size < 0x100) return false;
    bool text = false;
    for (int i = 0; i < 18; i++)
    {
        uint32_t off = BE32(p + i * 4), addr = BE32(p + 0x48 + i * 4), n = BE32(p + 0x90 + i * 4);
        if (!n) continue;
        if (off < 0x100 || (uint64_t)off + n > size || (addr & 3) || addr < 0x10000000 || (uint64_t)addr + n > 0x80000000)
            return false;
        text |= i < 7;
    }
    return text;
}

// The program a section holds (HoldsProgram), as is or zlib-compressed (compressed size, full
// size, then the stream: Rogue Squadron III's; tools/dol.py embedded_dol), into out
static bool ProgramInside(const uint8_t* p, uint32_t size, std::vector<uint8_t>& out)
{
    if (HoldsProgram(p, size))
    {
        out.assign(p, p + size);
        return true;
    }
    if (size <= 10) return false;
    const uint32_t csize = BE32(p), usize = BE32(p + 4);
    if ((uint64_t)csize + 8 > size || p[8] != 0x78 || ((p[8] << 8) | p[9]) % 31 || usize >= (64u << 20)) return false;
    out.resize(usize);
    uLongf n = usize;
    if (uncompress(out.data(), &n, p + 8, csize) != Z_OK || n != usize || !HoldsProgram(out.data(), usize))
    {
        out.clear();
        return false;
    }
    return true;
}

// The globals a GameCube's boot ROM (IPL) and apploader leave in low memory (Dolphin's
// EmulatedBS2_GC, YAGCD). A GameCube game's OS reads these instead of the Wii's IOS values.
static void SetupGameCubeGlobals()
{
    constexpr uint32_t L = 0x80000000;   // low memory, through the cached mirror
    Write32(L | 0x0020, 0x0D15EA5E);   // booted by the IPL
    Write32(L | 0x0024, 0x00000001);   // boot info version
    Write32(L | 0x0028, MEM1_SIZE);    // physical memory size
    Write32(L | 0x002C, 0x00000003);   // console type: retail (production board)
    // 0x00CC (TV mode) is set by SetBootTvFormat from the release's region.
    Write32(L | 0x00D0, 0x01000000);   // ARAM size: 16 MiB, no expansion
    Write32(L | 0x00F0, MEM1_SIZE);    // simulated memory size
    // Clock speeds: a GameCube's 162 MHz bus and 486 MHz CPU. The game derives its timer rate
    // from the bus speed (OS_BUS_CLOCK / 4), so the timebase runs at the GameCube's rate too.
    // The Wii's bus speed with a Wii-rate timebase kept time right as well, but other values
    // derived from the bus speed were then 1.5x too high: ARInit's ARAM refresh setting went
    // over its limit and Batman: Vengeance stopped in an assert (OSPanic) at boot.
    Write32(L | 0x00F8, 162000000);
    Write32(L | 0x00FC, 486000000);
    Timebase_SetFrequency(162000000ull / 4);
    Write16(L | 0x30E0, 0);            // no buttons held at boot (PAD, reset handling)
}

// Stores the video format that goes with the region the game was released for (PAL or not)
// where the game's operating system picks it up, in two spots: the low-memory word at
// 0x800000CC and the format bits of the VI's display configuration. The two have to say the
// same: VIInit starts from the register's format, while VIConfigure in later SDKs stops the
// game with a panic when the render mode it is asked for differs from the word.
static void SetBootTvFormat()
{
    bool pal = strcmp(Region_Current().video, "PAL") == 0;
    Write32(0x80000000 | 0x00CC, pal ? 1 : 0);
    VI_SetBootFormat(pal);
}

// The time base starts at the real date, as the boot ROM leaves it after syncing with the
// real-time clock (Dolphin: SystemTimers' fake TB start = clock / 12 * seconds since 2000).
// Games read the date with OSGetTime (the time base): from 0 they all thought it was
// 1 January 2000 at boot. A GameCube's boot ROM also keeps that start at 0x800030D8.
static void SetBootTime()
{
    uint64_t tb = (uint64_t)EXI_RtcSeconds() * TB_FREQ;
    Timebase_Set(tb);
    g_tbBootValue = tb;
    if (g_isGameCube)
    {
        Write32(0x800030D8, (uint32_t)(tb >> 32));
        Write32(0x800030DC, (uint32_t)tb);
    }
}

uint32_t Boot_Setup(const std::string& dataDir)
{
    // low memory starts out clear, as the boot ROM leaves it
    memset(GuestPtr(0x80000000), 0, 0x4000);
    const uint8_t* header = Disc_Header();
    if (g_isGameCube)
    {
        SetupGameCubeGlobals();
        SetBootTime();
        SetBootTvFormat();
        // the disc ID and the rest of the header's first 0x20 bytes, where the IPL puts them
        memcpy(GuestPtr(0x80000000), header, 0x20);
        // the FST at the very top of MEM1
        return LoadDolAndFst(dataDir, 0x80000000 + MEM1_SIZE);
    }

    // Wii. First what IOS55 writes when it starts (Dolphin IOS/IOS.cpp SetupMemory with
    // IOS/VersionInfo.cpp's IOS55 entry): the memory layout it gives the PowerPC
    constexpr uint32_t L = 0x80000000;
    constexpr uint32_t kPlaceholder = 0xDEADBEEF;
    Write32(L | 0x3100, MEM1_SIZE);             // MEM1 physical size
    Write32(L | 0x3104, MEM1_SIZE);             // MEM1 simulated size
    Write32(L | 0x3108, 0x81800000);            // MEM1 end
    Write32(L | 0x310C, 0x00000000);            // MEM1 arena start
    Write32(L | 0x3110, 0x81800000);            // MEM1 arena end
    Write32(L | 0x3114, kPlaceholder);
    Write32(L | 0x3118, MEM2_SIZE);             // MEM2 physical size
    Write32(L | 0x311C, MEM2_SIZE);             // MEM2 simulated size
    Write32(L | 0x3120, 0x93600000);            // MEM2 end
    Write32(L | 0x3124, 0x90000800);            // MEM2 arena start
    Write32(L | 0x3128, 0x935E0000);            // MEM2 arena end
    Write32(L | 0x312C, kPlaceholder);
    Write32(L | 0x3130, 0x935E0000);            // IPC buffer start
    Write32(L | 0x3134, 0x93600000);            // IPC buffer end
    Write32(L | 0x3138, 0x00000011);            // Hollywood revision
    Write32(L | 0x313C, kPlaceholder);
    Write32(L | 0x3140, 0x0037161F);            // IOS version: IOS55, v5663
    Write32(L | 0x3144, 0x00030110);            // IOS build date
    Write32(L | 0x3148, 0x93600000);            // IOS reserved range start
    Write32(L | 0x314C, 0x93620000);            // ... and end
    Write32(L | 0x3150, kPlaceholder);
    Write32(L | 0x3154, kPlaceholder);
    Write32(L | 0x3158, 0x0000FF01);            // RAM vendor
    Write8(L | 0x315C, 0xDE);                   // boot flag
    Write8(L | 0x315D, 0xAD);                   // apploader flag
    Write16(L | 0x315E, 0xBEEF);                // (devkit boot program version, set below)
    Write32(L | 0x3160, 0x00000000);            // system menu sync
    Write32(L | 0x0028, MEM1_SIZE);             // the same in the legacy places: memory size,
    Write32(L | 0x0030, 0x00000000);            // arena low,
    Write32(L | 0x0034, 0x81800000);            // arena high (set again below)
    Write32(L | 0x00F0, MEM1_SIZE);             // and simulated size

    // Then what the system menu leaves for the game it starts (Dolphin Boot/Boot_BS2Emu.cpp
    // SetupWiiMemory and EmulatedBS2_Wii)
    Write32(L | 0x0020, 0x0D15EA5E);            // booted normally
    Write32(L | 0x0024, 0x00000001);            // boot info version
    Write32(L | 0x002C, 0x00000023);            // console type: retail Wii
    Write32(L | 0x0034, 0x817FEC60);            // arena high below IOS's area (the BI2 later)
    Write32(L | 0x00E4, 0x8008F7B8);            // (the system menu's thread; OSInit sets its own)
    Write32(L | 0x00F4, 0x8179B500);            // (BI2 address; the loader sets it)
    Write32(L | 0x00F8, 0x0E7BE2C0);            // bus speed: 243 MHz
    Write32(L | 0x00FC, 0x2B73A840);            // CPU speed: 729 MHz
    Write32(L | 0x30C0, 0x00000000);            // EXI
    Write32(L | 0x30C4, 0x00000000);
    Write32(L | 0x30D8, 0xFFFFFFFF);            // (left by any NAND title)
    Write32(L | 0x30DC, 0x00000000);            // time
    Write16(L | 0x30E0, 0x0000);                // no buttons held (PADInit)
    Write16(L | 0x30E6, 0x8201);                // console type flags
    Write32(L | 0x30F0, 0x00000000);            // apploader
    Write8(L | 0x315C, 0x80);                   // OSInit
    Write16(L | 0x315E, 0x0113);                // devkit boot program version 1.13
    Write32(L | 0x3184, 0x80000000);            // where the game ID is
    Write32(L | 0x3188, 0x0037161F);            // the IOS version the apploader saw
    SetBootTvFormat();
    SetBootTime();
    // setting.txt, as the system menu leaves it in memory
    const std::vector<uint8_t> setting = BuildSettingTxt();
    memcpy(GuestPtr(L | 0x3800), setting.data(), std::min<size_t>(setting.size(), 0x100));
    // the game's partition: its type (data) and offset / 4
    Write32(L | 0x3194, 0);
    Write32(L | 0x3198, (uint32_t)(Disc_PartitionOffset() >> 2));
    // the disc ID, and its first 4 bytes kept apart for the OS's check at boot
    memcpy(GuestPtr(L), header, 0x20);
    memcpy(GuestPtr(L | 0x3180), header, 4);
    // the FST below IOS's reserved top of MEM1
    return LoadDolAndFst(dataDir, 0x817FEC60);
}

// What the apploader does: loads main.dol, clears its BSS, and puts the FST and BI2 at the
// top of the game's memory (fstTop: the end of the area); returns the DOL entry point.
static uint32_t LoadDolAndFst(const std::string& dataDir, uint32_t fstTop)
{
    constexpr uint32_t L = 0x80000000;
    // main.dol, as installed: a header (0x100 bytes) at least
    std::vector<uint8_t> dol;
    if (!ReadHostFile(dataDir + "/sys/main.dol", dol) || dol.size() < 0x100)
    {
        LOG_ERROR("main.dol: missing or too small ({} bytes) in {}", dol.size(), dataDir);
        return 0;
    }
    // the program was built from a changed main.dol (code mods, baked Gecko codes): the same
    // changes, so the game's data matches its code (tools/recomp.py make_dol_patch)
    const PPCRegionCode& code = Region_Code();
    if (code.dolSize)
    {
        dol.resize(code.dolSize);
        uint32_t applied = 0;
        for (uint32_t i = 0; i < code.dolPatchCount; i++)
        {
            const PPCDolPatch& p = code.dolPatches[i];
            if ((uint64_t)p.offset + p.size <= dol.size())
            {
                memcpy(dol.data() + p.offset, p.data, p.size);
                applied++;
            }
        }
        LOG_INFO("boot: patched main.dol in memory with {} edits from the game build (code mods and Gecko codes)", applied);
    }
    // its 18 sections (7 text, 11 data): file offsets at 0x00, load addresses at 0x48, sizes at 0x90
    for (int i = 0; i < 18; i++)
    {
        const uint32_t off = BE32(dol.data() + i * 4), addr = BE32(dol.data() + 0x48 + i * 4),
                       size = BE32(dol.data() + 0x90 + i * 4);
        if (size)
        {
            // (a section must lie in the file and in RAM: a damaged main.dol would otherwise
            // read past it or write outside the game's memory)
            if ((uint64_t)off + size > dol.size() || !PhysRangeOk(addr, size))
            {
                LOG_ERROR("main.dol: section {} ({:08x}, {} bytes at {:x}) is outside the file or RAM; skipped", i, addr, size, off);
                continue;
            }
            memcpy(PhysPtr(addr), dol.data() + off, size);
            // its code as the program was built from it (patches made while playing: cpu.cpp)
            if (i < 7 && !HoldsProgram(dol.data() + off, size)) Cpu_SetOriginalCode(addr, dol.data() + off, size);
            // (a program inside, in a text or data section: its text sections at the virtual
            // addresses it runs at, for reading its code)
            std::vector<uint8_t> inside;
            if (ProgramInside(dol.data() + off, size, inside))
            {
                const uint8_t* q = inside.data();
                for (int k = 0; k < 7; k++)
                    if (const uint32_t n = BE32(q + 0x90 + k * 4))
                    {
                        Cpu_SetVirtualCode(BE32(q + 0x48 + k * 4), q + BE32(q + k * 4), n);
                        LOG_INFO("main.dol: section {} holds a program; its code at {:08x} ({} bytes) kept for reading", i,
                                 BE32(q + 0x48 + k * 4), n);
                    }
            }
        }
    }
    // the BSS (cleared below) and the entry point
    uint32_t bss = BE32(dol.data() + 0xD8), bssSize = BE32(dol.data() + 0xDC);
    const uint32_t entry = BE32(dol.data() + 0xE0);
    // (counted in 64 bits and only within RAM: bss + bssSize could wrap past 0xFFFFFFFF, and
    // the loop then never ends)
    if (!PhysRangeOk(bss, bssSize))
    {
        LOG_ERROR("main.dol: its BSS ({:08x}, {} bytes) is outside RAM; not cleared", bss, bssSize);
        bssSize = 0;
    }
    // The BSS is cleared a word at a time, but not where a section lies inside it (a DOL's
    // small-data sections can be placed in the middle of its BSS range)
    for (uint64_t a = bss; a < (uint64_t)bss + bssSize; a += 4)
    {
        bool covered = false;
        for (int i = 0; i < 18 && !covered; i++)
        {
            const uint64_t at = BE32(dol.data() + 0x48 + i * 4), n = BE32(dol.data() + 0x90 + i * 4);
            covered = n && a >= at && a < at + n;
        }
        if (!covered) Write32(0x80000000u | ((uint32_t)a & 0x1FFFFFFFu), 0);
    }

    // The FST (as the game sees it, mods included) and BI2. The space kept for the FST is the
    // disc header's maximum (a word count on the Wii), at least the FST itself
    const std::vector<uint8_t>& fst = Disc_Fst();
    std::vector<uint8_t> bi2;
    if (!ReadHostFile(dataDir + "/sys/bi2.bin", bi2)) LOG_WARN("sys/bi2.bin is missing: the game's BI2 is left empty");
    uint64_t fstMax = BE32(Disc_Header() + 0x42C);
    if (!g_isGameCube) fstMax *= 4;
    fstMax = std::max<uint64_t>(fstMax, fst.size());
    // (the FST goes below fstTop: one bigger than the memory below it would wrap around)
    if (fstMax > 0x01000000) FATAL("the disc's file table is too big ({} bytes)", fstMax);
    // the FST at the top (32-byte aligned), BI2 0x2000 bytes below it
    const uint32_t fstAddr = (uint32_t)(fstTop - fstMax) & ~31u;
    if (!fst.empty()) memcpy(GuestPtr(fstAddr), fst.data(), fst.size());
    Write32(L | 0x0038, fstAddr);
    Write32(L | 0x003C, (uint32_t)fstMax);
    const uint32_t bi2Addr = (fstAddr - 0x2000) & ~31u;
    if (!bi2.empty()) memcpy(GuestPtr(bi2Addr), bi2.data(), std::min<size_t>(bi2.size(), 0x2000));
    Write32(L | 0x00F4, bi2Addr);
    // the game's memory ends below BI2 (arena high)
    Write32(L | 0x0034, bi2Addr);
    if (!g_isGameCube) Write32(L | 0x3110, bi2Addr);
    LOG_INFO("boot: game memory up to {:08x}; file table placed at {:08x} with room for {} bytes; program starts at {:08x}",
             bi2Addr, fstAddr, fstMax, entry);
    return entry;
}
