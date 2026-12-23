// SPDX-License-Identifier: GPL-3.0-or-later
// gb_family.cpp: the Game Boy as a console family of the hub: gb_console.h (the console itself)
// behind runtime/retro's RetroConsole.
#include "gameboy/gb_family.h"
#include "gameboy/gb_console.h"
#include "gameboy/gb_settings.h"
#include "retro/retro_family.h"

#include <algorithm>
#include <iterator>

namespace
{
struct Shades
{
    const char* id;
    uint32_t light, soft, dark, black;
};
constexpr Shades kShades[] = {   // our own colour sets (gb_settings.h)
    { "grey", 0xF4F4F4, 0xAFAFAF, 0x5E5E5E, 0x101010 },   { "green", 0xD6E8A4, 0x9DBB66, 0x4E7148, 0x1C2F24 },
    { "paper", 0xFBF1DC, 0xD2B48F, 0x8A6450, 0x33221F },  { "night", 0xDCEBFA, 0x86A9D6, 0x3D5A94, 0x141B38 },
    { "contrast", 0xFFFFFF, 0xB8B8B8, 0x484848, 0x000000 },
};

class GbFamilyConsole final : public RetroConsole
{
public:
    ~GbFamilyConsole() override { gb_console_free(m_gb); }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        const GbrGame* code = nullptr;
        if (game.Setting("compiled") == "0") note = "that is what its settings ask for";
        else if (game.library)
        {
            const auto get = (GbrGetGame)game.symbol(game.library, GBR_LIBRARY_EXPORT);
            if (get) code = get();
            else note = "the library holds no Game Boy code";
        }
        const std::string model = game.Setting("model");
        const char* why = nullptr;
        m_gb = gb_console_new(game.file.data(), game.file.size(), code,
                              model == "dmg" ? GB_CONSOLE_DMG : model == "pocket" ? GB_CONSOLE_POCKET
                              : model == "color" ? GB_CONSOLE_COLOR : GB_CONSOLE_AUTO, &why);
        if (!m_gb)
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
            constexpr int kStick = 14000;   // (a little under half way)
            auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
            if (held(0x0008) || p.lx > kStick) b |= GB_PAD_RIGHT;
            if (held(0x0004) || p.lx < -kStick) b |= GB_PAD_LEFT;
            if (held(0x0001) || p.ly > kStick) b |= GB_PAD_UP;
            if (held(0x0002) || p.ly < -kStick) b |= GB_PAD_DOWN;
            // the console's A is on the right: B or A of the pad for A, X or Y for B, so that both
            // "A = A" and "where the thumb expects it" work
            if (held(0x1000) || held(0x2000)) b |= GB_PAD_A;
            if (held(0x4000) || held(0x8000)) b |= GB_PAD_B;
            if (held(0x0010)) b |= GB_PAD_START;
            if (held(0x0020)) b |= GB_PAD_SELECT;
        }
        // (a real pad can't press both sides at once; some games go wrong when a keyboard does)
        if ((b & (GB_PAD_LEFT | GB_PAD_RIGHT)) == (GB_PAD_LEFT | GB_PAD_RIGHT)) b &= ~(unsigned)(GB_PAD_LEFT | GB_PAD_RIGHT);
        if ((b & (GB_PAD_UP | GB_PAD_DOWN)) == (GB_PAD_UP | GB_PAD_DOWN)) b &= ~(unsigned)(GB_PAD_UP | GB_PAD_DOWN);
        gb_console_run(m_gb, b);
    }

    RetroPicture Picture() const override { return { gb_console_picture(m_gb), GB_WIDTH, GB_HEIGHT, GB_WIDTH, 0 }; }
    RetroSound Sound() override
    {
        RetroSound s;
        s.pairs = gb_console_sound(m_gb, &s.samples);
        s.rate = GB_SOUND_RATE;
        return s;
    }
    double PicturesPerSecond() const override { return gb_console_rate(m_gb); }
    void Reset() override { gb_console_reset(m_gb); }
    double Rumble(uint32_t) const override { return gb_console_rumble(m_gb); }

    uint64_t SaveMark() const override { return gb_console_save_mark(m_gb); }
    std::vector<uint8_t> SaveRead() override
    {
        std::vector<uint8_t> v(gb_console_save_size(m_gb));
        v.resize(gb_console_save_read(m_gb, v.data(), v.size()));
        return v;
    }
    void SaveWrite(const std::vector<uint8_t>& data) override { gb_console_save_write(m_gb, data.data(), data.size()); }

    void ApplySettings(const RetroGame& game) override
    {
        const std::string want = game.Setting("colours");
        const auto it = std::find_if(std::begin(kShades), std::end(kShades), [&](const Shades& s) { return want == s.id; });
        const Shades& s = it == std::end(kShades) ? kShades[0] : *it;
        const uint32_t shades[4] = { s.light, s.soft, s.dark, s.black };
        gb_console_colors(m_gb, shades);
        gb_console_screen_colors(m_gb, game.Setting("screen_colours") != "0");
    }
    RetroCounts Counts() const override { return gb_console_counts(m_gb); }
    std::vector<RetroCode*> Code() override { return { gb_console_code(m_gb) }; }

private:
    GbConsole* m_gb = nullptr;
};

std::unique_ptr<RetroConsole> Make() { return std::make_unique<GbFamilyConsole>(); }
constexpr RetroFamilyDef kGameBoy = { "gb", "Game Boy", "core_gb", kRaGbSettings, RA_GB_SETTING_COUNT, Make };
}   // namespace

const RaFamily* Gb_Family(uint32_t hostAbi) { return RetroFamily<kGameBoy>(hostAbi); }
