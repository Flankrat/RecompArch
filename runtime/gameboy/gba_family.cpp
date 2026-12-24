// SPDX-License-Identifier: GPL-3.0-or-later
// gba_family.cpp: the Game Boy Advance as a console family of the hub: gba_console.h (the console itself)
// behind runtime/retro's RetroConsole.
#include "gameboy/gba_family.h"
#include "gameboy/gba_console.h"
#include "gameboy/gba_settings.h"
#include "retro/retro_family.h"

namespace
{
class GbaFamilyConsole final : public RetroConsole
{
public:
    ~GbaFamilyConsole() override { gba_console_free(m_gba); }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        const GbaGame* code = nullptr;
        if (game.Setting("compiled") == "0") note = "that is what its settings ask for";
        else if (game.library)
        {
            const auto get = (GbaGetGame)game.symbol(game.library, GBA_LIBRARY_EXPORT);
            if (get) code = get();
            else note = "the library holds no Game Boy Advance code";
        }
        const char* why = nullptr;
        m_gba = gba_console_new(game.file.data(), game.file.size(), code, &why);
        if (!m_gba)
        {
            error = why ? why : "The game can't be started.";
            return false;
        }
        if (why) note = why;
        return true;
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        unsigned b = 0;
        if (count && pads[0].connected)
        {
            const RaPad& p = pads[0];
            constexpr int kStick = 14000;    // (a little under half way)
            constexpr int kTrigger = 100;    // (of 255)
            auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
            if (held(0x0008) || p.lx > kStick) b |= GBA_PAD_RIGHT;
            if (held(0x0004) || p.lx < -kStick) b |= GBA_PAD_LEFT;
            if (held(0x0001) || p.ly > kStick) b |= GBA_PAD_UP;
            if (held(0x0002) || p.ly < -kStick) b |= GBA_PAD_DOWN;
            // A and B as on the Game Boy (gb_family.cpp); L and R: the shoulder buttons or the triggers
            if (held(0x1000) || held(0x2000)) b |= GBA_PAD_A;
            if (held(0x4000) || held(0x8000)) b |= GBA_PAD_B;
            if (held(0x0100) || p.lt > kTrigger) b |= GBA_PAD_L;
            if (held(0x0200) || p.rt > kTrigger) b |= GBA_PAD_R;
            if (held(0x0010)) b |= GBA_PAD_START;
            if (held(0x0020)) b |= GBA_PAD_SELECT;
        }
        // (a real pad can't press both sides at once; some games go wrong when a keyboard does)
        for (const unsigned both : { (unsigned)(GBA_PAD_LEFT | GBA_PAD_RIGHT), (unsigned)(GBA_PAD_UP | GBA_PAD_DOWN) })
            if ((b & both) == both) b &= ~both;
        gba_console_run(m_gba, b);
    }

    RetroPicture Picture() const override { return { gba_console_picture(m_gba), GBA_WIDTH, GBA_HEIGHT, GBA_WIDTH, 0 }; }
    RetroSound Sound() override
    {
        RetroSound s;
        s.pairs = gba_console_sound(m_gba, &s.samples);
        s.rate = gba_console_sound_rate(m_gba);
        return s;
    }
    double PicturesPerSecond() const override { return gba_console_rate(); }
    void Reset() override { gba_console_reset(m_gba); }
    double Rumble(uint32_t) const override { return gba_console_rumble(m_gba); }

    uint64_t SaveMark() const override { return gba_console_save_mark(m_gba); }
    std::vector<uint8_t> SaveRead() override
    {
        std::vector<uint8_t> v(gba_console_save_size(m_gba) + 256);   // (room for a clock's bytes)
        v.resize(gba_console_save_read(m_gba, v.data(), v.size()));
        // Whether a cartridge keeps anything shows only when the game first asks for it, long after the save must be
        // loaded, and "empty" would tell the kit not to load one. These bytes are never written: the mark doesn't move
        // before there is something real
        if (v.empty()) v.assign(1, 0xFF);
        return v;
    }
    void SaveWrite(const std::vector<uint8_t>& data) override { gba_console_save_write(m_gba, data.data(), data.size()); }

    void ApplySettings(const RetroGame& game) override
    {
        gba_console_screen_colors(m_gba, game.Setting("screen_colours") == "1");
    }
    RetroCounts Counts() const override { return gba_console_counts(m_gba); }
    std::vector<RetroCode*> Code() override { return { gba_console_code(m_gba) }; }

private:
    GbaConsole* m_gba = nullptr;
};

std::unique_ptr<RetroConsole> Make() { return std::make_unique<GbaFamilyConsole>(); }
constexpr RetroFamilyDef kAdvance = { RA_GBA_FAMILY, "Game Boy Advance", "core_gba", kRaGbaSettings, RA_GBA_SETTING_COUNT, Make };
}   // namespace

const RaFamily* Gba_Family(uint32_t hostAbi) { return RetroFamily<kAdvance>(hostAbi); }
