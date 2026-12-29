// SPDX-License-Identifier: GPL-3.0-or-later
// sms_family.cpp: the Master System, the Game Gear and the SG-1000 as console families of the hub: sms_machine.h (the console itself)
// behind runtime/retro's RetroConsole. Built three times, each into a library of its own beside the program (cmake/sms.cmake), which
// says which console it is with SMS_FAMILY_sms, SMS_FAMILY_gg or SMS_FAMILY_sg.
#include "retro_mesen/sms_machine.h"
#include "retro_mesen/sms_settings.h"
#include "retro/retro_family.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace
{
#if defined(SMS_FAMILY_gg)
constexpr int kConsole = SMS_GAME_GEAR;
constexpr RetroFamilyDef kNames = { "gg", "Game Gear", "core_sms", kRaGgSettings, RA_GG_SETTING_COUNT, nullptr };
#elif defined(SMS_FAMILY_sg)
constexpr int kConsole = SMS_SG1000;
constexpr RetroFamilyDef kNames = { "sg", "SG-1000", "core_sms", kRaSgSettings, RA_SG_SETTING_COUNT, nullptr };
#elif defined(SMS_FAMILY_sms)
constexpr int kConsole = SMS_MASTER_SYSTEM;
constexpr RetroFamilyDef kNames = { "sms", "Master System", "core_sms", kRaSmsSettings, RA_SMS_SETTING_COUNT, nullptr };
#else
#error "which console?"
#endif

class SmsFamilyConsole final : public RetroConsole
{
public:
    ~SmsFamilyConsole() override
    {
        sms_machine_free(m_sms);
        sms_file_free(&m_file);
        retro_code_free(m_code);
    }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        if (game.Setting("compiled") == "0") note = "that is what its settings ask for";
        else if (game.library)
        {
            const auto get = (SmsGetGame)game.symbol(game.library, SMS_LIBRARY_EXPORT);
            m_game = get ? get(SMS_LIBRARY_ABI) : nullptr;
            if (!get) note = std::string("the library holds no ") + kNames.name + " code";
            else if (!m_game || m_game->abi != SMS_LIBRARY_ABI) note = "the code was made by another version: build the game again", m_game = nullptr;
            else if (m_game->file_size != game.file.size() || m_game->file_crc32 != sms_crc(game.file.data(), game.file.size()))
                note = "the code was made from another file", m_game = nullptr;
        }
        const char* why = nullptr;
        if (!sms_file_read(game.file.data(), game.file.size(), kConsole, &m_file, &why))
        {
            error = why;
            return false;
        }
        const std::string region = game.Setting("region");
        m_options.pal = region == "pal";
        m_options.japan = region == "japan";
        Options(game);
        m_code = retro_code_new("sms", nullptr, 0, nullptr, 0);
        if (Make({})) return true;
        error = "There isn't enough memory for this game.";
        return false;
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        uint8_t held[2] = {};
        for (uint32_t p = 0; p < count && p < Pads(); p++)
            if (pads[p].connected) held[p] = Buttons(pads[p]);
        m_ran = true;
        sms_machine_frame(m_sms, held[0], held[1]);
        m_picture = sms_machine_picture(m_sms, m_pixels.data());
        uint32_t pairs = 0;
        const int16_t* s = sms_machine_sound(m_sms, &pairs);
        m_sound.assign(s, s + (size_t)pairs * 2);
    }

    RetroPicture Picture() const override { return { m_pixels.data(), m_picture.width, m_picture.height, m_picture.width, m_picture.aspect }; }
    RetroSound Sound() override { return { m_sound.data(), m_sound.size() / 2, SMS_SOUND_RATE }; }
    double PicturesPerSecond() const override { return sms_machine_rate(m_sms); }
    // (off and on again. The first Master System's own reset button is only read by a few games)
    void Reset() override
    {
        const std::vector<uint8_t> kept = SaveRead();
        Make(kept);
    }
    uint32_t Pads() const override { return kConsole == SMS_GAME_GEAR ? 1 : 2; }
    void ApplySettings(const RetroGame& game) override
    {
        Options(game);
        sms_machine_options(m_sms, &m_options);
    }

    // The save file: the memory in the cartridge, 8, 16 or 32 KB; nothing for a game that never writes there. Which one a game is, its
    // file doesn't say, so before the first picture every game is one that saves: only then is its save looked for.
    uint64_t SaveMark() const override
    {
        uint64_t h = 14695981039346656037ull;
        uint32_t used = 0;
        const uint8_t* k = sms_machine_kept(m_sms, &used);
        for (uint32_t i = 0; i < used; i += 8)
        {
            uint64_t w = 0;
            std::memcpy(&w, k + i, 8);
            h = (h ^ w) * 1099511628211ull;
            h ^= h >> 29;
        }
        return h;
    }
    std::vector<uint8_t> SaveRead() override
    {
        uint32_t used = 0;
        const uint8_t* k = sms_machine_kept(m_sms, &used);
        if (k && !m_ran) used = SMS_KEPT_SIZE;
        return used ? std::vector<uint8_t>(k, k + used) : std::vector<uint8_t>();
    }
    // The console takes it when it is switched on, so it is switched on again: this comes before the first picture
    void SaveWrite(const std::vector<uint8_t>& data) override { Make(data); }

    RetroCounts Counts() const override
    {
        SmsMachineTime t;
        sms_machine_time(m_sms, &t);
        // (in cycles, not instructions: only their proportions are shown. Without the time the processor waits for the next picture, most
        // of it in many games: nobody's code runs then, and next to it the rest would look like nothing)
        RetroCounts n = {};
        n.compiled = t.compiled;
        n.missed_ram = t.in_ram;
        n.missed_rom = t.all - t.compiled - t.in_ram - t.waiting;
        return n;
    }
    std::vector<RetroCode*> Code() override
    {
        // "place address" lines. In the game's list: the place in the file, and which 8 KB of the processor's addresses it was
        // seen in (the same bank may be mapped elsewhere)
        std::string text(sms_machine_missed(m_sms, nullptr, 0) + 1, 0);
        sms_machine_missed(m_sms, text.data(), text.size());
        for (const char* p = text.c_str(); *p;)
        {
            char* end;
            const uint32_t place = (uint32_t)std::strtoul(p, &end, 10), addr = (uint32_t)std::strtoul(end, &end, 10);
            if (end == p) break;
            retro_code_miss(m_code, place, (uint8_t)(addr >> 13));
            p = *end ? end + 1 : end;
        }
        return { m_code };
    }

private:
    void Options(const RetroGame& game)
    {
        m_options.sprites = game.Setting("sprites") == "1";
        m_options.sms_colours = game.Setting("colours") == "sms";
    }

    // The console with this cartridge, switched on; false: the one before stays
    bool Make(const std::vector<uint8_t>& kept)
    {
        // (all of it and empty: what SaveRead gave before the first picture, no save. A smaller empty one is a save the game has deleted)
        const bool any = !kept.empty() && (kept.size() != SMS_KEPT_SIZE || std::any_of(kept.begin(), kept.end(), [](uint8_t v) { return v != 0; }));
        SmsMachine* m = sms_machine_new(&m_file, kConsole, &m_options, any ? kept.data() : nullptr, any ? (uint32_t)kept.size() : 0);
        if (!m) return false;
        if (m_sms) (void)Code();   // (what the one before noted)
        sms_machine_free(m_sms);
        m_sms = m;
        if (m_game) sms_machine_code(m_sms, m_game->blocks, m_game->count);
        return true;
    }

    static uint8_t Buttons(const RaPad& p)
    {
        constexpr int kStick = 14000;   // (a little under half way)
        const auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
        unsigned b = 0;
        if (held(0x0001) || p.ly > kStick) b |= SMS_UP;
        if (held(0x0002) || p.ly < -kStick) b |= SMS_DOWN;
        if (held(0x0004) || p.lx < -kStick) b |= SMS_LEFT;
        if (held(0x0008) || p.lx > kStick) b |= SMS_RIGHT;
        if (held(0x0010)) b |= SMS_PAUSE;            // Start
        if (held(0x1000) || held(0x4000)) b |= SMS_1;   // A, X
        if (held(0x2000) || held(0x8000)) b |= SMS_2;   // B, Y
        // (a real pad can't press both sides at once; some games go wrong when a keyboard does)
        if ((b & (SMS_LEFT | SMS_RIGHT)) == (SMS_LEFT | SMS_RIGHT)) b &= ~(unsigned)(SMS_LEFT | SMS_RIGHT);
        if ((b & (SMS_UP | SMS_DOWN)) == (SMS_UP | SMS_DOWN)) b &= ~(unsigned)(SMS_UP | SMS_DOWN);
        return (uint8_t)b;
    }

    SmsMachine* m_sms = nullptr;
    SmsFile m_file = {};
    SmsOptions m_options = {};
    const SmsGame* m_game = nullptr;
    bool m_ran = false;
    RetroCode* m_code = nullptr;
    SmsPicture m_picture = { SMS_WIDTH, 192, 4.0f / 3 };
    std::vector<uint32_t> m_pixels = std::vector<uint32_t>(SMS_WIDTH * SMS_LINES, 0xFF000000u);
    std::vector<int16_t> m_sound;
};

std::unique_ptr<RetroConsole> MakeConsole() { return std::make_unique<SmsFamilyConsole>(); }
constexpr RetroFamilyDef kSms = { kNames.id, kNames.name, kNames.core, kNames.settings, kNames.settingCount, MakeConsole };

const RaFamily* Sms_Family(uint32_t hostAbi)
{
    const RaFamily* made = RetroFamily<kSms>(hostAbi);
    if (!made) return nullptr;
    // A library is asked by the console's id (runtime/install/library_consoles.h), a family in the program by its core
    static const RaFamily table = [&] {
        RaFamily t = *made;
        t.probe = [](const RaHost*, const RaGameInfo* g) -> int { return g && g->console && !std::strcmp(g->console, kNames.id) ? 1 : 0; };
        return t;
    }();
    return &table;
}
}   // namespace

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t host_abi) { return Sms_Family(host_abi); }
