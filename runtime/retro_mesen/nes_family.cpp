// SPDX-License-Identifier: GPL-3.0-or-later
// nes_family.cpp: the NES as a console family of the hub: nes_machine.h (the console itself) behind
// runtime/retro's RetroConsole.
#include "retro_mesen/nes_family.h"
#include "retro_mesen/nes_library.h"
#include "retro_mesen/nes_machine.h"
#include "retro_mesen/nes_settings.h"
#include "retro/retro_family.h"

#include <algorithm>
#include <cstdlib>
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

class NesFamilyConsole final : public RetroConsole
{
public:
    ~NesFamilyConsole() override
    {
        nes_machine_free(m_nes);
        retro_code_free(m_code);
    }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        if (game.Setting("compiled") == "0") note = "that is what its settings ask for";
        else if (game.library)
        {
            const auto get = (NesGetGame)game.symbol(game.library, NES_LIBRARY_EXPORT);
            m_game = get ? get(NES_LIBRARY_ABI) : nullptr;
            if (!get) note = "the library holds no NES code";
            else if (!m_game || m_game->abi != NES_LIBRARY_ABI) note = "the code was made by another version: build the game again", m_game = nullptr;
            else if (m_game->file_size != game.file.size() || m_game->file_crc32 != Crc32(game.file))
                note = "the code was made from another file", m_game = nullptr;
        }
        m_file = game.file;
        m_host = game.host;
        nes_machine_colours(m_colours);
        for (uint32_t& c : m_colours) c |= 0xFF000000u;
        m_code = retro_code_new("nes", nullptr, 0, nullptr, 0);
        const char* why = nullptr;
        if (Make({}, why)) return true;
        error = why ? why : "The game can't be started.";
        return false;
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        uint8_t held[2] = {};
        for (uint32_t p = 0; p < count && p < 2; p++)
            if (pads[p].connected) held[p] = Buttons(pads[p]);
        nes_machine_frame(m_nes, held);
        const uint16_t* from = nes_machine_picture(m_nes);
        for (size_t i = 0; i < m_pixels.size(); i++) m_pixels[i] = m_colours[from[i] & 511];
        uint32_t n = 0;
        const int16_t* s = nes_machine_sound(m_nes, &n);
        m_sound.resize((size_t)n * 2);
        for (uint32_t i = 0; i < n; i++) m_sound[(size_t)i * 2] = m_sound[(size_t)i * 2 + 1] = s[i];
    }

    RetroPicture Picture() const override
    {
        // (a point is a little wider than high, 8 to 7, on an American television)
        const uint32_t hidden = m_edges ? 0 : kHiddenLines, lines = 240 - 2 * hidden;
        return { m_pixels.data() + (size_t)hidden * 256, 256, lines, 256, 256.0f * 8 / 7 / (float)lines };
    }
    RetroSound Sound() override { return { m_sound.data(), m_sound.size() / 2, NES_SOUND_RATE }; }
    double PicturesPerSecond() const override { return nes_machine_rate(m_nes) / 1000.0; }
    void Reset() override { nes_machine_reset(m_nes); }
    uint32_t Pads() const override { return 2; }
    void ApplySettings(const RetroGame& game) override { m_edges = game.Setting("edges") == "1"; }

    // The save file: what the battery keeps, nearly always one piece of 8 KB. A cartridge with several (a board's own
    // memory chips) has them one behind the other, in the order of their names. One that keeps its save in its program chip has a
    // single part, NES_KEPT_FLASH.
    uint64_t SaveMark() const override
    {
        uint64_t h = 14695981039346656037ull;
        NesKept k;
        for (uint32_t part = 0; nes_machine_kept(m_nes, part, &k); part++)
            for (uint32_t i = 0; i < k.size; i += 8)
            {
                uint64_t w = 0;
                std::memcpy(&w, k.bytes + i, std::min(8u, k.size - i));
                h = (h ^ w) * 1099511628211ull;
                h ^= h >> 29;
            }
        return h;
    }
    std::vector<uint8_t> SaveRead() override
    {
        std::vector<uint8_t> all;
        NesKept k;
        for (uint32_t part = 0; nes_machine_kept(m_nes, part, &k); part++) all.insert(all.end(), k.bytes, k.bytes + k.size);
        return all;
    }
    // The console takes them when it is switched on, so it is switched on again: this comes before the first picture
    void SaveWrite(const std::vector<uint8_t>& data) override
    {
        std::vector<std::pair<std::string, std::vector<uint8_t>>> parts;
        size_t at = 0;
        NesKept k;
        bool flash = false;
        for (uint32_t part = 0; nes_machine_kept(m_nes, part, &k); part++)
        {
            if (!std::strcmp(k.name, NES_KEPT_FLASH))   // (as long as it is: how much a game has changed by now says nothing about the file)
            {
                flash = true;
                parts.emplace_back(k.name, std::vector<uint8_t>(data.begin() + (std::ptrdiff_t)at, data.end()));
                at = data.size();
                continue;
            }
            std::vector<uint8_t> bytes(k.bytes, k.bytes + k.size);   // (a shorter file: the rest stays as it is when new)
            const size_t n = std::min(bytes.size(), data.size() - at);
            std::copy_n(data.begin() + (std::ptrdiff_t)at, n, bytes.begin());
            at += n;
            parts.emplace_back(k.name, std::move(bytes));
        }
        const char* why = nullptr;
        Make(parts, why);
        if (!flash || !nes_machine_kept(m_nes, 0, &k) || k.size != kNoChanges || data.size() <= kNoChanges) return;
        // (the console didn't take it. The kit copies the old file before the game's first save goes over it)
        const char* text = "The save file isn't this game's, or it is damaged, so the game starts without it. A copy is kept with the backups when the game saves.";
        if (m_host && m_host->log) m_host->log(m_host, RA_LOG_WARN, "nes", text);
        if (m_host && m_host->notice) m_host->notice(m_host, RA_NOTICE_WARNING, "NES", text);
    }

    RetroCounts Counts() const override
    {
        NesMachineTime t;
        nes_machine_time(m_nes, &t);
        RetroCounts n = {};   // (in cycles, not instructions: only their proportions are shown; no events of their own)
        n.compiled = t.compiled;
        n.missed_ram = t.in_ram;
        n.missed_rom = t.all - t.compiled - t.in_ram;
        return n;
    }
    std::vector<RetroCode*> Code() override
    {
        // "place address" lines. In the game's list: the place in the cartridge's program, and which of the
        // address space's 64 pieces of 1 KB it was seen in (the same bank may be mapped elsewhere)
        std::string text(nes_machine_missed(m_nes, nullptr, 0) + 1, 0);
        nes_machine_missed(m_nes, text.data(), text.size());
        for (const char* p = text.c_str(); *p;)
        {
            char* end;
            const uint32_t place = (uint32_t)std::strtoul(p, &end, 10), addr = (uint32_t)std::strtoul(end, &end, 10);
            if (end == p) break;
            if ((place & 0x3FF) == (addr & 0x3FF)) retro_code_miss(m_code, place, (uint8_t)(addr >> 10));
            p = *end ? end + 1 : end;
        }
        return { m_code };
    }

private:
    static constexpr uint32_t kHiddenLines = 8;
    static constexpr size_t kNoChanges = 8;   // a NES_KEPT_FLASH that lists nothing

    // A console with this cartridge, switched on; false: the one before stays
    bool Make(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& parts, const char*& why)
    {
        std::vector<NesKept> kept;
        for (const auto& p : parts) kept.push_back({ p.first.c_str(), p.second.data(), (uint32_t)p.second.size() });
        NesMachine* m = nes_machine_new(m_file.data(), m_file.size(), kept.data(), (uint32_t)kept.size(), &why);
        if (!m) return false;
        nes_machine_free(m_nes);
        m_nes = m;
        if (m_game) nes_machine_code(m_nes, m_game->blocks, m_game->count);
        return true;
    }

    static uint8_t Buttons(const RaPad& p)
    {
        constexpr int kStick = 14000;   // (a little under half way)
        const auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
        unsigned b = 0;
        if (held(0x0001) || p.ly > kStick) b |= NES_UP;
        if (held(0x0002) || p.ly < -kStick) b |= NES_DOWN;
        if (held(0x0004) || p.lx < -kStick) b |= NES_LEFT;
        if (held(0x0008) || p.lx > kStick) b |= NES_RIGHT;
        // the console's A is the right one of its two buttons: on A and B, and on X and Y above them for thumbs that lie across
        if (held(0x1000) || held(0x2000)) b |= NES_A;
        if (held(0x4000) || held(0x8000)) b |= NES_B;
        if (held(0x0010)) b |= NES_START;
        if (held(0x0020)) b |= NES_SELECT;
        // (a real pad can't press both sides at once; some games go wrong when a keyboard does)
        if ((b & (NES_LEFT | NES_RIGHT)) == (NES_LEFT | NES_RIGHT)) b &= ~(unsigned)(NES_LEFT | NES_RIGHT);
        if ((b & (NES_UP | NES_DOWN)) == (NES_UP | NES_DOWN)) b &= ~(unsigned)(NES_UP | NES_DOWN);
        return (uint8_t)b;
    }

    NesMachine* m_nes = nullptr;
    const RaHost* m_host = nullptr;
    const NesGame* m_game = nullptr;
    RetroCode* m_code = nullptr;
    std::vector<uint8_t> m_file;
    uint32_t m_colours[512] = {};
    std::vector<uint32_t> m_pixels = std::vector<uint32_t>(256 * 240, 0xFF000000u);
    std::vector<int16_t> m_sound;
    bool m_edges = false;
};

std::unique_ptr<RetroConsole> Make() { return std::make_unique<NesFamilyConsole>(); }
constexpr RetroFamilyDef kNes = { "nes", "NES", "core_nes", kRaNesSettings, RA_NES_SETTING_COUNT, Make };
}   // namespace

const RaFamily* Nes_Family(uint32_t hostAbi) { return RetroFamily<kNes>(hostAbi); }
