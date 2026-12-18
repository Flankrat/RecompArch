// SPDX-License-Identifier: GPL-2.0-or-later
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
    constexpr uint32_t L = 0x80000000;   // cached low-memory base
    constexpr uint32_t busClockHz = 162000000;
    struct LowMemoryRow
    {
        uint32_t address;
        uint8_t width;   // bytes: 1, 2 or 4
        uint32_t value;
    };
    // (rows whose value is 0 are absent: low memory was cleared just before)
    const LowMemoryRow gameCubeBootGlobals[] = {
        // clocks
        { L | 0x00FC, 4, 486000000 },
        { L | 0x00F8, 4, busClockHz },
        // memory sizes: main memory twice, audio RAM without expansion
        { L | 0x0028, 4, MEM1_SIZE },
        { L | 0x00F0, 4, MEM1_SIZE },
        { L | 0x00D0, 4, 0x01000000 },
        // how the boot ROM left things: magic, info version, retail board
        { L | 0x0020, 4, 0x0D15EA5E },
        { L | 0x0024, 4, 1 },
        { L | 0x002C, 4, 3 },
    };
    for (const LowMemoryRow& row : gameCubeBootGlobals)
    {
        if (row.width == 4) Write32(row.address, row.value);
        else if (row.width == 2) Write16(row.address, (uint16_t)row.value);
        else Write8(row.address, (uint8_t)row.value);
    }
    // Guest timers count at a quarter of the bus clock, so they run at GameCube speed. Left at the
    // Wii's faster bus, everything derived from it came out 1.5x too high: the audio-RAM refresh
    // value overflowed and a game hit an OS panic during boot.
    // (The game: Batman: Vengeance, which stopped in an assert (OSPanic) at boot because ARInit's
    // ARAM refresh setting went over its limit. A GameCube's bus is 162 MHz, its CPU 486 MHz.)
    Timebase_SetFrequency((uint64_t)busClockHz / 4);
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
    // and what the system menu and the disc loader leave behind it. Words and narrower values are
    // kept in separate tables; zero values are skipped (low memory was just cleared).
    // What the system menu leaves for the game it starts follows Dolphin's Boot/Boot_BS2Emu.cpp
    // (SetupWiiMemory and EmulatedBS2_Wii); 0x800000E4 is the system menu's thread (OSInit sets
    // its own), and the settings block below is setting.txt as the system menu leaves it in memory.
    const uint32_t partitionPosition = (uint32_t)(Disc_PartitionOffset() >> 2);
    struct WiiWordValue
    {
        uint32_t address;
        uint32_t value;
    };
    const WiiWordValue wiiBootWords[] = {
        // the start-up globals the OS reads at their older places
        { 0x80000020, 0x0D15EA5E }, { 0x80000024, 1 }, { 0x8000002C, 0x00000023 },
        { 0x80000028, MEM1_SIZE }, { 0x800000F0, MEM1_SIZE },
        { 0x800000FC, 0x2B73A840 }, { 0x800000F8, 0x0E7BE2C0 },
        { 0x80000034, 0x817FEC60 }, { 0x800000F4, 0x8179B500 }, { 0x800000E4, 0x8008F7B8 },
        // main memory: sizes, end, arena end
        { 0x80003100, MEM1_SIZE }, { 0x80003104, MEM1_SIZE }, { 0x80003108, 0x81800000 }, { 0x80003110, 0x81800000 },
        // second memory, its arena, the inter-processor buffer and the reserved range after it
        { 0x80003118, MEM2_SIZE }, { 0x8000311C, MEM2_SIZE }, { 0x80003120, 0x93600000 },
        { 0x80003124, 0x90000800 }, { 0x80003128, 0x935E0000 },
        { 0x80003130, 0x935E0000 }, { 0x80003134, 0x93600000 },
        { 0x80003148, 0x93600000 }, { 0x8000314C, 0x93620000 },
        // filler words the system software leaves in unused slots
        { 0x80003114, 0xDEADBEEF }, { 0x8000312C, 0xDEADBEEF }, { 0x8000313C, 0xDEADBEEF },
        { 0x80003150, 0xDEADBEEF }, { 0x80003154, 0xDEADBEEF },
        // hardware and system software identity
        { 0x80003138, 0x00000011 }, { 0x80003158, 0x0000FF01 },
        { 0x80003140, 0x0037161F }, { 0x80003188, 0x0037161F }, { 0x80003144, 0x00030110 },
        // what the loader leaves: the storage-start marker, where the game id is, the partition
        { 0x800030D8, 0xFFFFFFFF }, { 0x80003184, 0x80000000 }, { 0x80003198, partitionPosition },
    };
    for (const WiiWordValue& word : wiiBootWords) Write32(word.address, word.value);
    // the few half-word and byte values (console flags, boot and loader flags, boot program version)
    struct WiiNarrowValue
    {
        uint32_t address;
        uint16_t value;
        bool halfWord;
    };
    const WiiNarrowValue wiiBootNarrowValues[] = {
        { 0x800030E6, 0x8201, true }, { 0x8000315E, 0x0113, true },
        { 0x8000315C, 0x80, false }, { 0x8000315D, 0xAD, false },
    };
    for (const WiiNarrowValue& narrow : wiiBootNarrowValues)
    {
        if (narrow.halfWord) Write16(narrow.address, narrow.value);
        else Write8(narrow.address, (uint8_t)narrow.value);
    }
    SetBootTvFormat();
    SetBootTime();
    // the system menu's settings block, up to its 0x100-byte slot
    const std::vector<uint8_t> settingText = BuildSettingTxt();
    const size_t settingTextLength = std::min<size_t>(settingText.size(), 0x100);
    if (settingTextLength) memcpy(GuestPtr(0x80003800), settingText.data(), settingTextLength);
    // the disc id and the rest of the header's first 0x20 bytes, plus its first word again
    memcpy(GuestPtr(0x80000000), header, 0x20);
    memcpy(GuestPtr(0x80003180), header, 4);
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
    uint32_t bss = BE32(dol.data() + 0xD8), zeroFillBytes = BE32(dol.data() + 0xDC);
    const uint32_t entry = BE32(dol.data() + 0xE0);
    // (counted in 64 bits and only within RAM: bss + zeroFillBytes could wrap past 0xFFFFFFFF, and
    // the loop then never ends)
    if (!PhysRangeOk(bss, zeroFillBytes))
    {
        LOG_ERROR("main.dol: its BSS ({:08x}, {} bytes) is outside RAM; not cleared", bss, zeroFillBytes);
        zeroFillBytes = 0;
    }
    // The zero-filled area is cleared word by word, except where a loaded section overlaps it
    // (those bytes came from the file). The non-empty sections' spans are collected once.
    struct SectionRange
    {
        uint64_t start, end;   // [start, end)
    };
    SectionRange sectionRanges[18];
    int sectionCount = 0;
    for (int section = 0; section < 18; section++)
    {
        const uint32_t loadAddress = BE32(dol.data() + 0x48 + section * 4);
        const uint32_t sectionSize = BE32(dol.data() + 0x90 + section * 4);
        if (sectionSize != 0) sectionRanges[sectionCount++] = { loadAddress, (uint64_t)loadAddress + sectionSize };
    }
    auto insideSomeSection = [&](uint64_t address) {
        return std::any_of(sectionRanges, sectionRanges + sectionCount,
                           [address](const SectionRange& range) { return address >= range.start && address < range.end; });
    };
    const uint64_t zeroAreaEnd = (uint64_t)bss + zeroFillBytes;
    for (uint64_t wordAddress = bss; wordAddress < zeroAreaEnd; wordAddress += 4)
        if (!insideSomeSection(wordAddress)) Write32(L | ((uint32_t)wordAddress & 0x1FFFFFFFu), 0);

    // The FST (as the game sees it, mods included) and BI2. The space kept for the FST is the
    // disc header's maximum (a word count on the Wii), at least the FST itself
    const std::vector<uint8_t>& fst = Disc_Fst();
    std::vector<uint8_t> bi2;
    if (!ReadHostFile(dataDir + "/sys/bi2.bin", bi2)) LOG_WARN("sys/bi2.bin is missing: the game's BI2 is left empty");
    uint64_t fileTableCap = BE32(Disc_Header() + 0x42C);
    if (!g_isGameCube) fileTableCap *= 4;
    fileTableCap = std::max<uint64_t>(fileTableCap, fst.size());
    // (the FST goes below fstTop: one bigger than the memory below it would wrap around)
    if (fileTableCap > 0x01000000) FATAL("the disc's file table is too big ({} bytes)", fileTableCap);
    // file table: just below fstTop with its full room, on a 32-byte boundary
    const uint32_t fileTableDest = (uint32_t)(fstTop - fileTableCap) & ~0x1Fu;
    if (!fst.empty()) memcpy(GuestPtr(fileTableDest), fst.data(), fst.size());
    Write32(L | 0x38, fileTableDest);
    Write32(L | 0x3C, (uint32_t)fileTableCap);
    // second boot header: an 0x2000-byte slot under the file table, also 32-byte aligned
    const uint32_t secondHeaderDest = (fileTableDest - 0x2000) & ~0x1Fu;
    const size_t secondHeaderLength = std::min<size_t>(bi2.size(), 0x2000);
    if (secondHeaderLength) memcpy(GuestPtr(secondHeaderDest), bi2.data(), secondHeaderLength);
    // the low-memory words that point at it (the Wii keeps one more: its arena end)
    const uint32_t secondHeaderPointerWords[] = { L | 0xF4, L | 0x34, L | 0x3110 };
    const size_t pointerWordCount = g_isGameCube ? 2 : 3;
    for (size_t pointerWord = 0; pointerWord < pointerWordCount; pointerWord++)
        Write32(secondHeaderPointerWords[pointerWord], secondHeaderDest);
    LOG_INFO("boot: game memory up to {:08x}; file table placed at {:08x} with room for {} bytes; program starts at {:08x}",
             secondHeaderDest, fileTableDest, fileTableCap, entry);
    return entry;
}
