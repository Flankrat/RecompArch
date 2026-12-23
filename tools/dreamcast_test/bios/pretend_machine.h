// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch. pretend_machine.h: a small stand-in for the machine, for the units' own tests.
// Made from dc_bios.h alone. The same file lies in the tests folder of dcb1, dcb2 and dcb3.
#pragma once
#include "dreamcast/dc_bios.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

inline int g_checks = 0, g_failures = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failures; std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define CHECK_EQ(a, b) do { ++g_checks; const auto va = (a); const auto vb = (b); if (!(va == vb)) { ++g_failures; \
    std::printf("FAILED %s:%d: %s is 0x%llX, wanted 0x%llX\n", __FILE__, __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); } } while (0)
inline int report(const char* name)
{
    std::printf("%s: %d checks, %d failed\n", name, g_checks, g_failures);
    return g_failures ? 1 : 0;
}

struct PretendMachine
{
    static constexpr uint32_t kRam = 16u << 20;
    std::vector<uint8_t> memory = std::vector<uint8_t>(kRam), flash = std::vector<uint8_t>(128u << 10, 0xFF);
    uint64_t clock = 1000;
    std::vector<std::string> lines;

    int kind = DC_DISC_NONE;
    std::vector<DcTrack> tracks;
    std::map<uint32_t, std::vector<uint8_t>> sectors;       // sectors with contents of their own; the others get a pattern
    bool readsFail = false, whole = false;
    int64_t badSector = -1;
    uint32_t cyclesPerSector = 1000;
    std::vector<std::pair<uint32_t, uint32_t>> asked, reads;        // disc_ready_at, disc_read(_whole)
    std::vector<std::string> events;                        // interrupts and program functions, in order
    bool bit14 = false;                                     // the DMA-end interrupt's state: disc_dma_done sets it, disc_dma_seen or the program's handler clears it
    int dmaSeen = 0;                                        // how often disc_dma_seen came (not in `events`, so their lists stay as they were)

    int sound = DC_SOUND_NONE;
    uint32_t playFirst = 0, playEnd = 0;
    int playRepeats = 0;
    int restored = 0, settingsChanged = 0;
    std::vector<int> left;
    DcBiosHost host{};

    static PretendMachine& of(void* m) { return *static_cast<PretendMachine*>(m); }
    static uint8_t pattern(uint32_t sector, uint32_t at) { return uint8_t(sector * 7 + at * 13 + (at >> 8)); }

    uint8_t* at(uint32_t address, uint64_t size)
    {
        const uint32_t view = address >> 29;
        if (view != 0 && view != 4 && view != 5) return nullptr;
        const uint32_t physical = address & 0x1FFFFFFF;
        if (physical < 0x0C000000 || physical > 0x0CFFFFFF || physical - 0x0C000000 + size > kRam) return nullptr;
        return memory.data() + (physical - 0x0C000000);
    }
    uint32_t word(uint32_t address)
    {
        const uint8_t* p = at(address, 4);
        return p ? uint32_t(p[0] | p[1] << 8 | p[2] << 16) | uint32_t(p[3]) << 24 : 0xDEADDEAD;
    }
    void setWords(uint32_t address, std::initializer_list<uint32_t> words)
    {
        for (uint32_t w : words) { uint8_t* p = at(address, 4); for (int i = 0; i < 4; ++i) p[i] = uint8_t(w >> (8 * i)); address += 4; }
    }
    bool onDisc(uint64_t sector, uint64_t count) const
    {
        for (const DcTrack& t : tracks) if (sector >= t.start && sector + count <= uint64_t(t.start) + t.sectors) return true;
        return false;
    }
    int read(uint32_t sector, uint32_t count, uint8_t* out, uint32_t size)
    {
        reads.push_back({ sector, count });
        if (readsFail || !onDisc(sector, count)) return 0;
        if (badSector >= sector && badSector < int64_t(sector) + count) return 0;
        for (uint32_t i = 0; i < count; ++i, out += size)
        {
            const auto own = sectors.find(sector + i);
            for (uint32_t b = 0; b < size; ++b)
                out[b] = own != sectors.end() ? (b < own->second.size() ? own->second[b] : uint8_t(0)) : pattern(sector + i, b);
        }
        return 1;
    }

    PretendMachine()
    {
        DcBiosHost& h = host;
        h.m = this;
        h.ram = [](void* m, uint32_t a, uint32_t s) { return of(m).at(a, s); };
        h.now = [](void* m) { return of(m).clock; };
        h.log = [](void* m, const char* line) { of(m).lines.push_back(line); };
        const uint32_t calls[DC_CALL_COUNT] = { 0x8C000200, 0x8C000204, 0x8C000208, 0x8C00020C, 0x8C000210 };
        std::memcpy(h.call_address, calls, sizeof calls);
        h.end_address = 0x8C000220;
        h.vector_base = 0x8C001000;
        h.restore_entries = [](void* m) { ++of(m).restored; };
        h.disc_kind = [](void* m) { return of(m).kind; };
        h.disc_tracks = [](void* m, DcTrack* out, int max)
        {
            const auto& t = of(m).tracks;
            for (int i = 0; i < max && i < int(t.size()); ++i) out[i] = t[size_t(i)];
            return int(t.size());
        };
        h.disc_read = [](void* m, uint32_t s, uint32_t c, uint8_t* out) { return of(m).read(s, c, out, 2048); };
        h.disc_has_whole = [](void* m) { return int(of(m).whole); };
        h.disc_read_whole = [](void* m, uint32_t s, uint32_t c, uint8_t* out) { return of(m).whole ? of(m).read(s, c, out, 2352) : 0; };
        h.disc_ready_at = [](void* m, uint32_t s, uint32_t c) { of(m).asked.push_back({ s, c }); return uint32_t(uint64_t(c) * of(m).cyclesPerSector); };
        h.disc_dma_done = [](void* m) { of(m).events.push_back("dma"); of(m).bit14 = true; };
        h.disc_dma_seen = [](void* m) { ++of(m).dmaSeen; of(m).bit14 = false; };     // clearing twice changes nothing
        h.sound_play = [](void* m, uint32_t first, uint32_t end, int repeats)
        {
            PretendMachine& x = of(m);
            CHECK(first < end);
            x.playFirst = first; x.playEnd = end; x.playRepeats = repeats; x.sound = DC_SOUND_PLAYING;
        };
        h.sound_pause = [](void* m) { of(m).sound = DC_SOUND_PAUSED; };
        h.sound_resume = [](void* m) { of(m).sound = DC_SOUND_PLAYING; };
        h.sound_stop = [](void* m) { of(m).sound = DC_SOUND_NONE; };
        h.sound_state = [](void* m, uint32_t* sector) { if (sector) *sector = of(m).playFirst; return of(m).sound; };
        h.call_program = [](void* m, uint32_t a, uint32_t r4)
        {
            char text[40];
            std::snprintf(text, sizeof text, "call %X %X", unsigned(a), unsigned(r4));
            of(m).events.push_back(text);
        };
        h.flash = flash.data();
        // An order of its own, so that no unit can have the places by heart
        const DcSettingsPart parts[5] = { { 0x1A000, 0x2000 }, { 0x18000, 0x2000 }, { 0x1C000, 0x4000 }, { 0x10000, 0x8000 }, { 0, 0x10000 } };
        std::memcpy(h.settings_part, parts, sizeof parts);
        h.settings_changed = [](void* m) { ++of(m).settingsChanged; };
        for (int i = 0; i < 24; ++i) h.system_info[i] = uint8_t(0x40 + i);
        h.system_number_at = 8;
        h.font_address = 0xA0100020;
        h.leave_game = [](void* m, int reason) { of(m).left.push_back(reason); };
    }
    PretendMachine(const PretendMachine&) = delete;
};
