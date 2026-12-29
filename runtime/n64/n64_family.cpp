// SPDX-License-Identifier: GPL-3.0-or-later
// n64_family.cpp: the Nintendo 64 as a console family of the hub: n64_console.h (the console itself) behind runtime/retro's
// RetroConsole. A library of its own beside the program (cmake/n64.cmake, recomparch_n64).
#include "n64/n64_card.h"
#include "n64/n64_console.h"
#include "n64/n64_settings.h"
extern "C" {
#include "n64/n64_library.h"
}
#include "retro/retro_family.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

namespace
{
uint32_t Crc32(const std::vector<uint8_t>& data)
{
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; i++)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = ~0u;
    for (uint8_t b : data) c = table[(c ^ b) & 0xFF] ^ c >> 8;
    return ~c;
}

class N64FamilyConsole final : public RetroConsole
{
public:
    ~N64FamilyConsole() override
    {
        n64core::Stop();
        retro_code_free(m_code);
    }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        const int order = n64_card_order(game.file.data(), game.file.size());
        if (order < 0) return error = "This isn't a Nintendo 64 game.", false;
        if (game.Setting("compiled") == "0") note = "that is what its settings ask for";
        else if (game.library)
        {
            const auto get = (N64GetGame)game.symbol(game.library, N64_LIBRARY_EXPORT);
            m_game = get ? get(N64_LIBRARY_ABI) : nullptr;
            if (!get) note = "the library holds no Nintendo 64 code";
            else if (!m_game || m_game->abi != N64_LIBRARY_ABI) note = "the code was made by another version: build the game again", m_game = nullptr;
            else if (m_game->file_size != game.file.size() || m_game->file_crc32 != Crc32(game.file))
                note = "the code was made from another file", m_game = nullptr;
        }
        m_rom = game.file;
        for (size_t i = 0; order && i + 4 <= m_rom.size(); i += 4)
            for (uint32_t n = 0; n < 4; n++) m_rom[i + n] = game.file[i + (n ^ (uint32_t)order)];
        m_host = game.host;

        m_options.own_processor = true;
        m_options.code = m_game;
        m_options.live_signal_processor = true;
        m_options.renderer = game.Setting("renderer") != "0";
        const std::string scale = game.Setting("scale");
        m_options.scale = scale == "4" ? 4 : scale == "2" ? 2 : 1;
        m_options.expansion_pak = game.Setting("expansion_pak") != "0";
        m_options.pal = n64_card_pal(game.file.data(), order) != 0;
        const std::string save = game.Setting("save");
        const int kind = save == "none" ? 0 : save.size() == 1 && save[0] >= '1' && save[0] <= '6' ? save[0] - '0' : n64_card_save(game.file.data(), order);
        using enum n64core::SaveType;
        static constexpr n64core::SaveType kKinds[] = { None, Eeprom4k, Eeprom16k, Sram, Sram3, Flash, Sram4 };
        m_options.save = kind > 0 ? kKinds[kind] : None;
        m_options.rumble_paks = game.Setting("rumble_pak") != "0";
        const char* const pictures = std::getenv("RECOMP_RETRO_PICTURES");   // (tests: so many pictures, the same each time)
        m_options.settled_pictures = pictures && *pictures;
        m_options.pads = 0;
        for (uint32_t p = 0; p < kPads; p++)
        {
            RaPad pad = {};
            pad.struct_size = sizeof pad;
            if (m_host && m_host->pad && m_host->pad(m_host, p, &pad) == RA_OK && pad.connected) m_options.pads = p + 1;
        }
        m_options.pads = std::max(m_options.pads, 1u);   // (a game started without a controller: it may still come)
        m_code = retro_code_new("n64", nullptr, 0, nullptr, 0);
        return n64core::Start(m_rom, m_options, error);
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        for (uint32_t p = 0; p < count && p < kPads; p++) n64core::SetPad(p, pads[p].connected ? Buttons(pads[p]) : n64core::Pad{});
        // The kit asks for the rate once, before the program has set the picture chip; and while that is off, pictures come twice as
        // fast. So the console runs as much of its own time as one picture lasts here, which its sound measures: usually one
        // picture, sometimes two, or none (then the last one is shown again).
        const double lasts = kSoundRate / PicturesPerSecond();
        m_sound.clear();
        m_owed += lasts;
        for (int i = 0; m_owed >= lasts / 2 && i < 4; i++)
        {
            RunPicture();
            unsigned rate = 0;
            const std::vector<int16_t> sound = n64core::TakeSound(rate);
            m_sound.insert(m_sound.end(), sound.begin(), sound.end());
            m_owed -= (double)(sound.size() / 2);
        }
        m_picture = n64core::TakePicture();
        for (uint32_t p = 0; p < kPads; p++) m_rumble[p] = n64core::Rumbles(p);
    }

    void RunPicture()
    {
        n64core::RunFrame();
        if (m_options.renderer && !m_told)
        {
            m_told = true;
            if (!n64core::Renders() && m_host && m_host->notice)
                m_host->notice(m_host, RA_NOTICE_WARNING, "Nintendo 64",
                               "This PC's graphics card has no Vulkan that can draw this console's pictures, so most games stay black. A newer driver may help.");
        }
    }

    RetroPicture Picture() const override
    {
        return { m_picture.pixels.data(), m_picture.width, m_picture.height, m_picture.width, 4.0f / 3 };
    }
    RetroSound Sound() override { return { m_sound.data(), m_sound.size() / 2, (uint32_t)kSoundRate }; }
    double PicturesPerSecond() const override { return m_options.pal ? 50.0 : 48681818.0 / (3094 * 263); }
    void Reset() override { Restart(n64core::Save()); }
    uint32_t Pads() const override { return kPads; }
    double Rumble(uint32_t pad) const override { return pad < kPads && m_rumble[pad] ? 1 : 0; }

    uint64_t SaveMark() const override { return n64core::SaveMark(); }
    std::vector<uint8_t> SaveRead() override { return n64core::Save(); }
    // The cartridge is put in with it, so the console is switched on again: this comes before the first picture
    void SaveWrite(const std::vector<uint8_t>& data) override { Restart(data); }
    // The kind of memory may be a player's guess (n64_settings.h "save")
    bool SaveFits(const std::vector<uint8_t>& data) override { return data.size() == n64core::Save().size(); }

    RetroCounts Counts() const override
    {
        RetroCounts n = m_before;
        n.missed_ram += n64core::Interpreted();
        n.compiled += n64core::Instructions() - n64core::Interpreted();
        return n;
    }
    std::vector<RetroCode*> Code() override
    {
        // where the interpreted code lies in the cartridge and in memory: tools/n64/recompile.py read_missed
        for (const n64core::Load& load : n64core::Missed())
        {
            uint8_t place[8];
            for (int i = 0; i < 4; i++) place[i] = (uint8_t)(load.file >> (24 - 8 * i)), place[4 + i] = (uint8_t)(load.size >> (24 - 8 * i));
            retro_code_miss_ram(m_code, load.address, 0, load.address, place, sizeof place);
        }
        return { m_code };
    }

private:
    static constexpr uint32_t kPads = 4;
    static constexpr double kSoundRate = 48000;

    void Restart(const std::vector<uint8_t>& save)
    {
        if (n64core::Instructions()) (void)Code();
        m_before = Counts();
        m_options.save_data = save;
        std::string error;
        n64core::Start(m_rom, m_options, error);
    }

    static n64core::Pad Buttons(const RaPad& p)
    {
        constexpr int kStick = 14000, kTrigger = 64;
        const auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
        n64core::Pad out;
        out.x = (int8_t)(p.lx / 258);
        out.y = (int8_t)(p.ly / 258);
        out.up = held(0x0001);
        out.down = held(0x0002);
        out.left = held(0x0004);
        out.right = held(0x0008);
        out.start = held(0x0010);
        out.a = held(0x1000);
        out.b = held(0x4000);
        out.l = held(0x0100);
        out.r = held(0x0200) || p.rt > kTrigger;
        out.z = p.lt > kTrigger;
        out.c_up = p.ry > kStick;
        out.c_down = p.ry < -kStick || held(0x2000);
        out.c_left = p.rx < -kStick || held(0x8000);
        out.c_right = p.rx > kStick;
        return out;
    }

    const RaHost* m_host = nullptr;
    const N64Game* m_game = nullptr;
    RetroCode* m_code = nullptr;
    RetroCounts m_before = {};   // of the console before a reset
    std::vector<uint8_t> m_rom;  // in the console's byte order
    n64core::Options m_options;
    n64core::Picture m_picture;
    std::vector<int16_t> m_sound;
    double m_owed = 0;           // sound the console still has to make for the pictures shown so far
    bool m_told = false, m_rumble[kPads] = {};
};

std::unique_ptr<RetroConsole> Make() { return std::make_unique<N64FamilyConsole>(); }
constexpr RetroFamilyDef kN64 = { "n64", "Nintendo 64", "core_n64", kRaN64Settings, RA_N64_SETTING_COUNT, Make };

const RaFamily* N64_Family(uint32_t hostAbi)
{
    const RaFamily* made = RetroFamily<kN64>(hostAbi);
    if (!made) return nullptr;
    // A library is asked by the console's id (runtime/install/library_consoles.h), a family in the program by its core
    static const RaFamily table = [&] {
        RaFamily t = *made;
        t.probe = [](const RaHost*, const RaGameInfo* g) -> int { return g && g->console && !std::strcmp(g->console, "n64") ? 1 : 0; };
        return t;
    }();
    return &table;
}
}   // namespace

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t host_abi) { return N64_Family(host_abi); }
