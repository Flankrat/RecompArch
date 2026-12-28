// SPDX-License-Identifier: GPL-3.0-or-later
// pce_family.cpp: the TurboGrafx-16 as a console family of the hub: pce_machine.h (the console itself) behind runtime/retro's
// RetroConsole. A library of its own beside the program (cmake/pce.cmake, recomparch_pce).
#include "retro_mesen/pce_library.h"
#include "retro_mesen/pce_machine.h"
#include "retro_mesen/pce_settings.h"
#include "disc/disc_image.h"
#include "retro/retro_family.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

namespace
{
class PceFamilyConsole final : public RetroConsole
{
public:
    ~PceFamilyConsole() override
    {
        pce_machine_free(m_pce);
        pce_card_free(&m_card);
        retro_code_free(m_code);
    }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        if (game.Setting("compiled") == "0") note = "that is what its settings ask for";
        else if (game.library && game.image.empty())   // (a CD game's code runs in memory, where it is always interpreted)
        {
            const auto get = (PceGetGame)game.symbol(game.library, PCE_LIBRARY_EXPORT);
            m_game = get ? get(PCE_LIBRARY_ABI) : nullptr;
            if (!get) note = "the library holds no TurboGrafx-16 code";
            else if (!m_game || m_game->abi != PCE_LIBRARY_ABI) note = "the code was made by another version: build the game again", m_game = nullptr;
            else if (m_game->file_size != game.file.size() || m_game->file_crc32 != pce_crc(game.file.data(), game.file.size()))
                note = "the code was made from another file", m_game = nullptr;
        }
        const char* why = nullptr;
        if (!game.image.empty())
        {
            if (!OpenDisc(game, error)) return false;
        }
        else if (!pce_card_read(game.file.data(), game.file.size(), &m_card, &why))
        {
            error = why;
            return false;
        }
        m_host = game.host;
        const std::string console = game.Setting("console");
        m_super = console == "supergrafx" || (console != "turbografx" && m_discSuper) || (console != "turbografx" && m_card.supergrafx);
        m_code = retro_code_new("pce", nullptr, 0, nullptr, 0);
        if (Make({})) return true;
        error = "There isn't enough memory for this game.";
        return false;
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        PcePads held = {};
        uint32_t connected = 0;
        for (uint32_t p = 0; p < count && p < kPads; p++)
            if (pads[p].connected)
            {
                held.held[p] = Buttons(pads[p]);
                held.connected |= (uint8_t)(1u << p);
                connected++;
            }
        // (a keyboard or pad for player 2 alone: the first socket has to have one, or most games see none at all)
        held.connected |= 1;
        held.six = m_six ? 0x1F : 0;
        held.tap = m_tap == "tap" || (m_tap != "one" && (connected > 1 || held.connected > 1));
        const bool before = pce_machine_stuck(m_pce) != 0;
        pce_machine_frame(m_pce, &held);
        if (!before && pce_machine_stuck(m_pce) && m_host && m_host->notice)
            m_host->notice(m_host, RA_NOTICE_WARNING, "TurboGrafx-16",
                           "The game has stopped by itself: it waits for the picture chip, which never lets it go on. Reset starts it again; its save is kept.");
        m_picture = pce_machine_picture(m_pce, m_edges, m_pixels.data());
        uint32_t pairs = 0;
        const int16_t* s = pce_machine_sound(m_pce, &pairs);
        m_sound.assign(s, s + (size_t)pairs * 2);
    }

    RetroPicture Picture() const override { return { m_pixels.data(), m_picture.width, m_picture.height, m_picture.width, m_picture.aspect }; }
    RetroSound Sound() override { return { m_sound.data(), m_sound.size() / 2, PCE_SOUND_RATE }; }
    double PicturesPerSecond() const override { return pce_machine_rate(m_pce); }
    // (the console has no reset button; the hub's switches it off and on, as holding RUN and SELECT does in most games)
    void Reset() override
    {
        const std::vector<uint8_t> kept = SaveRead();
        Make(kept);
    }
    uint32_t Pads() const override { return kPads; }
    void ApplySettings(const RetroGame& game) override
    {
        m_edges = game.Setting("edges") == "1";
        m_six = game.Setting("six_buttons") == "1";
        m_tap = game.Setting("tap");
    }

    // The save file: the console's 2 KB of backup memory. On a real console all cards share them; here each game has its own.
    uint64_t SaveMark() const override
    {
        uint64_t h = 14695981039346656037ull;
        const uint8_t* k = pce_machine_kept(m_pce);
        for (uint32_t i = 0; i < PCE_KEPT_SIZE; i += 8)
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
        const uint8_t* k = pce_machine_kept(m_pce);
        return { k, k + PCE_KEPT_SIZE };
    }
    // The console takes it when it is switched on, so it is switched on again: this comes before the first picture
    void SaveWrite(const std::vector<uint8_t>& data) override { Make(data); }

    RetroCounts Counts() const override
    {
        PceMachineTime t;
        pce_machine_time(m_pce, &t);
        RetroCounts n = {};   // (in cycles, not instructions: only their proportions are shown)
        n.compiled = t.compiled;
        n.missed_ram = t.in_ram;
        n.missed_rom = t.all - t.compiled - t.in_ram;
        return n;
    }
    std::vector<RetroCode*> Code() override
    {
        // "place address" lines. In the game's list: the place in the card, and which of the processor's eight windows it was
        // seen in (the same bank may be mapped elsewhere)
        std::string text(pce_machine_missed(m_pce, nullptr, 0) + 1, 0);
        pce_machine_missed(m_pce, text.data(), text.size());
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
    static constexpr uint32_t kPads = 4;   // (the tap has five sockets, the hub four players)

    // The disc, and the player's System Card in the slot
    bool OpenDisc(const RetroGame& game, std::string& error)
    {
        char path[2048] = "";
        std::vector<uint8_t> file;
        if (game.host && game.host->path && game.host->path(game.host, RA_PATH_SYSTEM_CARD, path, sizeof path) == RA_OK)
        {
            std::ifstream f(std::filesystem::path((const char8_t*)path), std::ios::binary);
            file.assign(std::istreambuf_iterator<char>(f), {});
        }
        const char* why = nullptr;
        if (file.empty())
            return error = "CD games need your System Card file. Add it in RecompArch's settings, on the TurboGrafx-16's page.", false;
        if (!pce_card_read(file.data(), file.size(), &m_card, &why)) return error = "Your System Card file can't be used. Add it again.", false;
        m_image = DiscImage_Open(game.image, &error);
        if (!m_image) return false;
        for (const DiscTrack& t : m_image->tracks())
            if (t.sectors) m_tracks.push_back({ (uint32_t)t.start, (uint32_t)(t.start + t.sectors), t.kind == DiscTrackKind::Audio });
        if (m_tracks.empty()) return error = "This disc has no tracks.", false;
        m_disc.user = m_image.get();
        m_disc.tracks = m_tracks.data();
        m_disc.count = (uint32_t)m_tracks.size();
        m_disc.data = [](void* d, uint32_t sector, uint8_t out[2048]) -> int { return ((DiscSource*)d)->read_data(sector, 1, out); };
        m_disc.music = [](void* d, uint32_t sector, int16_t out[1176]) -> int { return ((DiscSource*)d)->read_raw(sector, (uint8_t*)out); };
        int super = 0;
        pce_disc_is_game(&m_disc, &super);
        m_discSuper = super != 0;
        return true;
    }

    // The console with this card, switched on; false: the one before stays
    bool Make(const std::vector<uint8_t>& kept)
    {
        const uint8_t* k = kept.empty() ? nullptr : kept.data();
        PceMachine* m = m_image ? pce_machine_new_cd(&m_card, &m_disc, 1, m_super, k, (uint32_t)kept.size()) : pce_machine_new(&m_card, m_super, k, (uint32_t)kept.size());
        if (!m) return false;
        if (m_pce) (void)Code();   // (what the one before noted)
        pce_machine_free(m_pce);
        m_pce = m;
        if (m_game) pce_machine_code(m_pce, m_game->blocks, m_game->count);
        return true;
    }

    static uint16_t Buttons(const RaPad& p)
    {
        constexpr int kStick = 14000;   // (a little under half way)
        const auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
        unsigned b = 0;
        if (held(0x0001) || p.ly > kStick) b |= PCE_UP;
        if (held(0x0002) || p.ly < -kStick) b |= PCE_DOWN;
        if (held(0x0004) || p.lx < -kStick) b |= PCE_LEFT;
        if (held(0x0008) || p.lx > kStick) b |= PCE_RIGHT;
        if (held(0x0010)) b |= PCE_RUN;
        if (held(0x0020)) b |= PCE_SELECT;
        // The console's I is the right one of its two buttons, II the left one. A controller with six has III to the left of
        // them and IV, V, VI in the row above. An Xbox controller's four and its two shoulders, as they lie:
        if (held(0x2000)) b |= PCE_I;      // B
        if (held(0x1000)) b |= PCE_II;     // A
        if (held(0x4000)) b |= PCE_III;    // X
        if (held(0x8000)) b |= PCE_IV;     // Y
        if (held(0x0100)) b |= PCE_V;      // left shoulder
        if (held(0x0200)) b |= PCE_VI;     // right shoulder
        // (a real pad can't press both sides at once; some games go wrong when a keyboard does)
        if ((b & (PCE_LEFT | PCE_RIGHT)) == (PCE_LEFT | PCE_RIGHT)) b &= ~(unsigned)(PCE_LEFT | PCE_RIGHT);
        if ((b & (PCE_UP | PCE_DOWN)) == (PCE_UP | PCE_DOWN)) b &= ~(unsigned)(PCE_UP | PCE_DOWN);
        return (uint16_t)b;
    }

    const RaHost* m_host = nullptr;
    PceMachine* m_pce = nullptr;
    PceCard m_card = {};
    std::shared_ptr<DiscSource> m_image;   // a CD game's; nullptr: m_card is the game
    std::vector<PceDiscTrack> m_tracks;
    PceDisc m_disc = {};
    bool m_discSuper = false;
    const PceGame* m_game = nullptr;
    RetroCode* m_code = nullptr;
    PcePicture m_picture = { 256, PCE_LINES, 4.0f / 3 };
    std::vector<uint32_t> m_pixels = std::vector<uint32_t>(PCE_MAX_WIDTH * PCE_LINES, 0xFF000000u);
    std::vector<int16_t> m_sound;
    std::string m_tap = "auto";
    bool m_super = false, m_edges = false, m_six = false;
};

std::unique_ptr<RetroConsole> Make() { return std::make_unique<PceFamilyConsole>(); }
constexpr RetroFamilyDef kPce = { "pce", "TurboGrafx-16", "core_pce", kRaPceSettings, RA_PCE_SETTING_COUNT, Make, true };

const RaFamily* Pce_Family(uint32_t hostAbi)
{
    const RaFamily* made = RetroFamily<kPce>(hostAbi);
    if (!made) return nullptr;
    // A library is asked by the console's id (runtime/install/library_consoles.h), a family in the program by its core
    static const RaFamily table = [&] {
        RaFamily t = *made;
        t.probe = [](const RaHost*, const RaGameInfo* g) -> int { return g && g->console && !std::strcmp(g->console, "pce") ? 1 : 0; };
        return t;
    }();
    return &table;
}
}   // namespace

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t host_abi) { return Pce_Family(host_abi); }
