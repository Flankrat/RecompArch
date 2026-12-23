// SPDX-License-Identifier: GPL-3.0-or-later
// md_family.cpp: the Genesis / Mega Drive as a console family of the hub: sega_console.h (the console
// itself) behind runtime/retro's RetroConsole.
#include "retro_sega/md_family.h"
#include "retro_sega/md_settings.h"
#include "retro_sega/sega_console.h"
#include "retro_sega/sega_library.h"
#include "retro/retro_family.h"

#include <cstring>

namespace
{
uint32_t Crc32(const std::vector<uint8_t>& data)
{
    uint32_t crc = ~0u;
    for (const uint8_t b : data)
    {
        crc ^= b;
        for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

class MdFamilyConsole final : public RetroConsole
{
public:
    ~MdFamilyConsole() override
    {
        if (s_running == this) Close();
        retro_code_free(m_m68k);
        retro_code_free(m_z80);
    }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        const SegaGame* code = nullptr;
        if (game.Setting("compiled") == "0") note = "that is what its settings ask for";
        else if (game.library)
        {
            const auto get = (SegaGetGame)game.symbol(game.library, SEGA_LIBRARY_EXPORT);
            code = get ? get(SEGA_LIBRARY_ABI, &sega_host_table) : nullptr;
            if (!get) note = "the library holds no Genesis code";
            else if (!code || code->abi != SEGA_LIBRARY_ABI) note = "the code was made by another version: build the game again", code = nullptr;
            else if (code->rom_size != game.file.size() || code->rom_crc32 != Crc32(game.file))
                note = "the code was made from another file", code = nullptr;
        }
        // BlastEm has one console per program (sega_console.h). The hub plays one game per process; only a
        // test opens a second, after it has stopped the first.
        if (s_running) s_running->Close();
        s_running = this;
        // (the console looks at these while it is made)
        sega_m68k_use_blocks(code ? code->m68k : nullptr, code ? code->m68k_count : 0);
        sega_z80_use_blocks(code ? code->z80 : nullptr, code ? code->z80_count : 0);
        retro_code_free(m_m68k), retro_code_free(m_z80);   // (an object opened a second time: the old notes go)
        m_m68k = retro_code_new("m68k", nullptr, 0, nullptr, 0);
        m_z80 = retro_code_new("z80", nullptr, 0, nullptr, 0);
        sega_cpu_on_missed(Missed, this);
        std::memset(&sega_cpu_counts, 0, sizeof(sega_cpu_counts));

        m_host = game.host;
        m_stopped = false;
        const std::string region = game.Setting("region");
        SegaOptions options = {};
        options.region = region == "us" ? 'U' : region == "jp" ? 'J' : region == "eu" ? 'E' : 0;
        options.three_button = game.Setting("pads") == "three";
        char why[256] = {};
        m_open = sega_open(game.file.data(), (uint32_t)game.file.size(), &options, why, sizeof(why)) != 0;
        if (!m_open) error = std::string("The game can't be started: ") + why + ".";
        return m_open;
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        uint16_t held[SEGA_PADS] = {};
        for (uint32_t p = 0; p < count && p < SEGA_PADS; p++)
            if (pads[p].connected) held[p] = Buttons(pads[p]);
        if (!sega_run(held) && !m_stopped)
        {
            // (the console gave up: the last picture stays, and the player hears why)
            m_stopped = true;
            const char* why = "";
            sega_hang_count(&why);
            if (m_host->log) m_host->log(m_host, RA_LOG_ERROR, "md", (std::string("the game stopped: ") + why).c_str());
            if (m_host->notice) m_host->notice(m_host, RA_NOTICE_WARNING, "Genesis / Mega Drive", "The game has stopped: it did something this console can't do.");
        }
        // (families.h pictures carry their alpha; the console's have none)
        const SegaPicture s = sega_picture();
        if (!s.pixels || !s.width || !s.height) return;   // (before the first one is finished)
        m_pixels.resize((size_t)s.width * s.height);
        for (uint32_t y = 0; y < s.height; y++)
            for (uint32_t x = 0; x < s.width; x++) m_pixels[(size_t)y * s.width + x] = 0xFF000000u | s.pixels[(size_t)y * s.pitch + x];
        m_picture = { m_pixels.data(), s.width, s.height, s.width, s.aspect };
    }

    RetroPicture Picture() const override { return m_picture; }
    RetroSound Sound() override
    {
        RetroSound s;
        s.samples = sega_sound(&s.pairs);
        s.rate = (uint32_t)(sega_sound_rate() + 0.5);
        return s;
    }
    double PicturesPerSecond() const override { return sega_pictures_per_second(); }
    void Reset() override { sega_reset(); }
    uint32_t Pads() const override { return SEGA_PADS; }

    uint64_t SaveMark() const override
    {
        // (a console has at most 64 KB here, nearly always 8: looked through after every picture)
        std::vector<uint8_t>& v = m_saveNow;
        v.resize(sega_save_size());
        if (v.empty()) return 0;
        sega_save_read(v.data());
        uint64_t h = 14695981039346656037ull;
        for (size_t i = 0; i < v.size(); i += 8)
        {
            uint64_t w = 0;
            std::memcpy(&w, &v[i], v.size() - i < 8 ? v.size() - i : 8);
            h = (h ^ w) * 1099511628211ull;
            h ^= h >> 29;
        }
        return h;
    }
    std::vector<uint8_t> SaveRead() override
    {
        std::vector<uint8_t> v(sega_save_size());
        if (!v.empty()) sega_save_read(v.data());
        return v;
    }
    void SaveWrite(const std::vector<uint8_t>& data) override { sega_save_write(data.data(), (uint32_t)data.size()); }

    RetroCounts Counts() const override
    {
        const SegaCpuCounts& c = sega_cpu_counts;
        RetroCounts n;
        n.compiled = sega_m68k_compiled() + sega_z80_compiled();
        n.missed_rom = c.m68k_missed_rom;
        n.missed_ram = c.m68k_missed_ram + c.z80_missed;
        n.events = c.m68k_interpreted + c.z80_interpreted - n.missed_rom - n.missed_ram;
        return n;
    }
    std::vector<RetroCode*> Code() override { return { m_m68k, m_z80 }; }

private:
    void Close()
    {
        if (m_open) sega_close();
        m_open = false;
        sega_cpu_on_missed(nullptr, nullptr);
        sega_m68k_use_blocks(nullptr, 0);
        sega_z80_use_blocks(nullptr, 0);
        s_running = nullptr;
    }

    static uint16_t Buttons(const RaPad& p)
    {
        constexpr int kStick = 14000;   // (a little under half way)
        const auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
        unsigned b = 0;
        if (held(0x0001) || p.ly > kStick) b |= SEGA_UP;
        if (held(0x0002) || p.ly < -kStick) b |= SEGA_DOWN;
        if (held(0x0004) || p.lx < -kStick) b |= SEGA_LEFT;
        if (held(0x0008) || p.lx > kStick) b |= SEGA_RIGHT;
        // the lower row A B C on X A B (left to right, as on the console's pad), the upper row X Y Z on LB Y RB
        if (held(0x4000)) b |= SEGA_A;
        if (held(0x1000)) b |= SEGA_B;
        if (held(0x2000)) b |= SEGA_C;
        if (held(0x0100)) b |= SEGA_X;
        if (held(0x8000)) b |= SEGA_Y;
        if (held(0x0200)) b |= SEGA_Z;
        if (held(0x0010)) b |= SEGA_START;
        if (held(0x0020)) b |= SEGA_MODE;
        // (a real pad can't press both sides at once; some games go wrong when a keyboard does)
        if ((b & (SEGA_LEFT | SEGA_RIGHT)) == (SEGA_LEFT | SEGA_RIGHT)) b &= ~(unsigned)(SEGA_LEFT | SEGA_RIGHT);
        if ((b & (SEGA_UP | SEGA_DOWN)) == (SEGA_UP | SEGA_DOWN)) b &= ~(unsigned)(SEGA_UP | SEGA_DOWN);
        return (uint16_t)b;
    }

    static void Missed(void* user, int z80, uint32_t address)
    {
        MdFamilyConsole& me = *(MdFamilyConsole*)user;
        if (!z80) retro_code_miss(me.m_m68k, address, 0);
        else if (address < sizeof(me.m_noted))
        {
            // The whole sound memory, as it is now. A few times per place: another program may follow there.
            if (me.m_noted[address] >= 4) return;
            me.m_noted[address]++;
            retro_code_miss_ram(me.m_z80, address, 0, 0, sega_sound_ram(), sizeof(me.m_noted));
        }
    }

    static MdFamilyConsole* s_running;
    bool m_open = false, m_stopped = false;
    const RaHost* m_host = nullptr;
    std::vector<uint32_t> m_pixels;
    RetroPicture m_picture;
    mutable std::vector<uint8_t> m_saveNow;
    RetroCode *m_m68k = nullptr, *m_z80 = nullptr;
    uint8_t m_noted[0x2000] = {};
};

MdFamilyConsole* MdFamilyConsole::s_running = nullptr;

std::unique_ptr<RetroConsole> Make() { return std::make_unique<MdFamilyConsole>(); }
constexpr RetroFamilyDef kGenesis = { "md", "Genesis / Mega Drive", "core_md", kRaMdSettings, RA_MD_SETTING_COUNT, Make };
}   // namespace

const RaFamily* Md_Family(uint32_t hostAbi) { return RetroFamily<kGenesis>(hostAbi); }
