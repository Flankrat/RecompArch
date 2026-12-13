// SPDX-License-Identifier: GPL-2.0-only
// HLE of the boot path (IOS memory setup + BS2 + apploader effects): Wii, or GameCube.
#include "boot.h"
#include "memory.h"
#include "../hw/hw.h"
#include "../ios/disc.h"
#include "../log.h"
#include "../region.h"
#include "../cpu/ppc_context.h"
#include "../cpu/cpu.h"

#include <cstring>
#include <vector>
#include <zlib.h>

std::vector<uint8_t> BuildSettingTxt();

static std::vector<uint8_t> LoadHostFile(const std::string& p)
{
    std::vector<uint8_t> v;
    FILE* f = nullptr;
    if (!fopen_s(&f, p.c_str(), "rb") && f)
    {
        fseek(f, 0, SEEK_END);
        v.resize(ftell(f));
        fseek(f, 0, SEEK_SET);
        fread(v.data(), 1, v.size(), f);
        fclose(f);
    }
    return v;
}

static inline uint32_t BE32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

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
    const uint32_t L = 0x80000000;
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

// The TV format of a console of the release's region, in both places the game's OS reads it:
// the boot ROM's global at 0x800000CC and the format bits of the VI's display config
// register (left there by the boot ROM / system menu). VIInit takes the register's format as
// the current mode, and newer SDKs' VIConfigure panic ("Tried to change mode from (0) to (1)")
// when the game's render mode doesn't match 0x800000CC, so the two must agree.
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
    const uint32_t L = 0x80000000;
    memset(GuestPtr(L), 0, 0x4000);
    if (g_isGameCube)
    {
        SetupGameCubeGlobals();   // (sets the GameCube's timebase rate first)
        SetBootTime();
        SetBootTvFormat();
        memcpy(GuestPtr(L), Disc_Header(), 0x20);   // disc id
        return LoadDolAndFst(dataDir, 0x81800000);   // the FST goes at the very top of MEM1
    }

    // --- IOS55 memory values
    Write32(L | 0x3100, MEM1_SIZE);
    Write32(L | 0x3104, MEM1_SIZE);
    Write32(L | 0x3108, 0x81800000);
    Write32(L | 0x310C, 0x00000000);
    Write32(L | 0x3110, 0x81800000);
    Write32(L | 0x3114, 0xDEADBEEF);
    Write32(L | 0x3118, MEM2_SIZE);
    Write32(L | 0x311C, MEM2_SIZE);
    Write32(L | 0x3120, 0x93600000);
    Write32(L | 0x3124, 0x90000800);
    Write32(L | 0x3128, 0x935E0000);
    Write32(L | 0x312C, 0xDEADBEEF);
    Write32(L | 0x3130, 0x935E0000);
    Write32(L | 0x3134, 0x93600000);
    Write32(L | 0x3138, 0x00000011);
    Write32(L | 0x313C, 0xDEADBEEF);
    Write32(L | 0x3140, 0x0037161F);
    Write32(L | 0x3144, 0x00030110);
    Write32(L | 0x3148, 0x93600000);
    Write32(L | 0x314C, 0x93620000);
    Write32(L | 0x3150, 0xDEADBEEF);
    Write32(L | 0x3154, 0xDEADBEEF);
    Write32(L | 0x3158, 0x0000FF01);
    Write8(L | 0x315D, 0xAD);
    Write32(L | 0x3160, 0);
    Write32(L | 0x0028, MEM1_SIZE);
    Write32(L | 0x00F0, MEM1_SIZE);

    // --- System menu / BS2 globals (Dolphin SetupWiiMemory)
    Write32(L | 0x0020, 0x0D15EA5E);
    Write32(L | 0x0024, 0x00000001);
    Write32(L | 0x002C, 0x00000023);   // RVL retail 3
    Write32(L | 0x0030, 0x00000000);
    Write32(L | 0x0034, 0x817FEC60);
    Write32(L | 0x00E4, 0x8008F7B8);
    Write32(L | 0x00F4, 0x8179B500);
    Write32(L | 0x00F8, 0x0E7BE2C0);   // bus speed
    Write32(L | 0x00FC, 0x2B73A840);   // CPU speed
    Write32(L | 0x30C0, 0);
    Write32(L | 0x30C4, 0);
    Write32(L | 0x30DC, 0);
    Write32(L | 0x30D8, 0xFFFFFFFF);
    Write16(L | 0x30E6, 0x8201);
    Write32(L | 0x30F0, 0);
    Write16(L | 0x315E, 0x0113);
    Write8(L | 0x315C, 0x80);
    Write16(L | 0x30E0, 0);
    Write32(L | 0x3184, 0x80000000);
    Write32(L | 0x3188, 0x0037161F);   // IOS version required by the title (set by the apploader)
    SetBootTvFormat();   // matches setting.txt VIDEO=
    SetBootTime();
    auto setting = BuildSettingTxt();
    memcpy(GuestPtr(L | 0x3800), setting.data(), setting.size());
    Write32(L | 0x3194, 0);
    Write32(L | 0x3198, (uint32_t)(Disc_PartitionOffset() >> 2));

    // disc id
    memcpy(GuestPtr(L), Disc_Header(), 0x20);
    memcpy(GuestPtr(L | 0x3180), Disc_Header(), 4);
    // below the IOS-reserved top of MEM1
    return LoadDolAndFst(dataDir, 0x817FEC60);
}

// What the apploader does: loads main.dol, clears its BSS, and puts the FST and BI2 at the
// top of the game's memory (fstTop: the end of the area); returns the DOL entry point.
static uint32_t LoadDolAndFst(const std::string& dataDir, uint32_t fstTop)
{
    const uint32_t L = 0x80000000;
    std::vector<uint8_t> dol = LoadHostFile(dataDir + "/sys/main.dol");
    if (dol.size() < 0x100) { LOG_ERROR("main.dol missing"); return 0; }
    // the program was built from a changed main.dol (code mods, baked Gecko codes): the same
    // changes, so the game's data matches its code (tools/recomp.py make_dol_patch)
    const PPCRegionCode& code = Region_Code();
    if (code.dolSize)
    {
        dol.resize(code.dolSize);
        for (uint32_t i = 0; i < code.dolPatchCount; i++)
        {
            const PPCDolPatch& p = code.dolPatches[i];
            if ((uint64_t)p.offset + p.size <= dol.size()) memcpy(dol.data() + p.offset, p.data, p.size);
        }
        LOG_INFO("main.dol: {} changes from the build applied (code mods / Gecko codes)", code.dolPatchCount);
    }
    for (int i = 0; i < 18; i++)
    {
        uint32_t off = BE32(&dol[i * 4]);
        uint32_t addr = BE32(&dol[0x48 + i * 4]);
        uint32_t size = BE32(&dol[0x90 + i * 4]);
        if (size)
        {
            // (a section must lie in the file and in RAM: a damaged main.dol would otherwise
            // read past it or write outside the game's memory)
            if ((uint64_t)off + size > dol.size() || !PhysRangeOk(addr, size))
            {
                LOG_ERROR("main.dol: section {} ({:08x}, {} bytes at {:x}) is outside the file or RAM; skipped", i, addr, size, off);
                continue;
            }
            memcpy(GuestPtr(addr), dol.data() + off, size);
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
    uint32_t bss = BE32(&dol[0xD8]);
    uint32_t bssSize = BE32(&dol[0xDC]);
    uint32_t entry = BE32(&dol[0xE0]);
    // BSS overlaps sbss/sdata sections in DOLs: only clear ranges not covered by data sections.
    // (counted in 64 bits and only within RAM: bss + bssSize could wrap past 0xFFFFFFFF, and
    // the loop then never ends)
    if (!PhysRangeOk(bss, bssSize))
    {
        LOG_ERROR("main.dol: its BSS ({:08x}, {} bytes) is outside RAM; not cleared", bss, bssSize);
        bssSize = 0;
    }
    for (uint64_t a = bss; a < (uint64_t)bss + bssSize; a += 4)
    {
        bool covered = false;
        for (int i = 0; i < 18 && !covered; i++)
        {
            uint32_t sa = BE32(&dol[0x48 + i * 4]), ss = BE32(&dol[0x90 + i * 4]);
            covered = ss && a >= sa && a < (uint64_t)sa + ss;
        }
        if (!covered) Write32((uint32_t)a, 0);
    }

    // --- FST and BI2 placed at the top of MEM1
    const std::vector<uint8_t>& fst = Disc_Fst();   // with the mods' files (ios/disc.h)
    std::vector<uint8_t> bi2 = LoadHostFile(dataDir + "/sys/bi2.bin");
    const uint8_t* hdr = Disc_Header();
    uint32_t fstMax = BE32(hdr + 0x42C) << (g_isGameCube ? 0 : 2);   // a byte count on GameCube
    if (fstMax < fst.size()) fstMax = (uint32_t)fst.size();
    // (the FST goes below fstTop: one bigger than the memory below it would wrap around)
    if (fstMax > 0x01000000) FATAL("the disc's file table is too big ({} bytes)", fstMax);
    uint32_t fstAddr = (fstTop - fstMax) & ~0x1Fu;
    memcpy(GuestPtr(fstAddr), fst.data(), fst.size());
    Write32(L | 0x0038, fstAddr);
    Write32(L | 0x003C, fstMax);
    uint32_t bi2Addr = (fstAddr - 0x2000) & ~0x1Fu;
    if (!bi2.empty()) memcpy(GuestPtr(bi2Addr), bi2.data(), std::min<size_t>(bi2.size(), 0x2000));
    Write32(L | 0x00F4, bi2Addr);
    Write32(L | 0x0034, bi2Addr);   // arena high: the game's heap ends below BI2
    if (!g_isGameCube) Write32(L | 0x3110, bi2Addr);

    LOG_INFO("boot: DOL entry {:08x}, FST at {:08x} ({} bytes), arena hi {:08x}", entry, fstAddr, fst.size(), bi2Addr);
    return entry;
}
