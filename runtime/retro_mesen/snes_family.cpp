// SPDX-License-Identifier: GPL-3.0-or-later
// snes_family.cpp: the SNES as a console family of the hub: snes_machine.h (the console itself) behind
// runtime/retro's RetroConsole.
#include "retro_mesen/snes_family.h"
#include "retro_mesen/snes_code.h"
#include "retro_mesen/snes_library.h"
#include "retro_mesen/snes_machine.h"
#include "retro_mesen/snes_settings.h"
#include "retro/retro_family.h"
#include "snes/snes_cartridge.h"

#include <algorithm>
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

constexpr SnesCodeBus kBus = { snes_cpu_rd, snes_cpu_rd_known, snes_cpu_wr, snes_cpu_idle, snes_cpu_sync };

class SnesFamilyConsole final : public RetroConsole
{
public:
    ~SnesFamilyConsole() override
    {
        snes_machine_free(m_snes);
        retro_code_free(m_code);
    }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        m_host = game.host;
        m_file = game.file;
        m_code = retro_code_new("w65816", nullptr, 0, nullptr, 0);
        const char* why = nullptr;
        if (!Make(why))
        {
            error = why ? why : "The game can't be started.";
            return false;
        }
        snes_cartridge_read(m_file.data(), m_file.size(), &m_cart);   // (Make has read it too, so it is one)
        note = UseLibrary(game);
        for (uint32_t c = 0; c < 0x8000; c++)   // 5 bits each, red lowest; the upper bits come again below, so that white is white
        {
            const auto full = [&](uint32_t v) { return (v & 31) << 3 | (v & 31) >> 2; };
            m_colours[c] = 0xFF000000u | full(c) << 16 | full(c >> 5) << 8 | full(c >> 10);
        }
        return true;
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        uint16_t held[2] = {};
        for (uint32_t p = 0; p < count && p < 2; p++)
            if (pads[p].connected) held[p] = Buttons(pads[p]);
        const SnesRun result = snes_machine_frame(m_snes, held);
        if (result != SNES_RUN_OK && !m_said)   // (the game goes on without its sound: said once, not in every picture)
        {
            m_said = true;
            const char* words = snes_machine_words(result);
            m_host->log(m_host, RA_LOG_ERROR, "snes", words);
            if (m_host->notice) m_host->notice(m_host, RA_NOTICE_WARNING, "SNES", words);
        }
        const uint16_t* from = snes_machine_picture(m_snes, &m_width, &m_height);
        m_pixels.resize((size_t)m_width * m_height);
        for (size_t i = 0; i < m_pixels.size(); i++) m_pixels[i] = m_colours[from[i] & 0x7FFF];
    }

    RetroPicture Picture() const override
    {
        // The console draws 224 lines, or 239 when the game asks; MesenCE puts the 224 behind 7 empty ones. In its finer modes
        // everything is there twice. (A point is a little wider than high, 8 to 7, on an American television.)
        if (m_pixels.empty()) return {};
        const uint32_t twice = m_height > 239 ? 2 : 1, first = m_edges ? 0 : 7 * twice, lines = m_edges ? m_height : 224 * twice;
        return { m_pixels.data() + (size_t)first * m_width, m_width, lines, m_width, 256.0f * 8 / 7 / (float)(lines / twice) };
    }
    RetroSound Sound() override
    {
        uint32_t pairs = 0;
        const int16_t* s = snes_machine_sound(m_snes, &pairs);
        return { s, pairs, 32000 };
    }
    // The console's clock over a picture's length in it: 262 lines of 1364 (an American one leaves out 4 every other picture),
    // a European one 312
    double PicturesPerSecond() const override { return m_cart.pal ? 21281370.0 / (312 * 1364) : 21477270.0 / (262 * 1364 - 2); }
    uint32_t Pads() const override { return 2; }
    void ApplySettings(const RetroGame& game) override { m_edges = game.Setting("edges") == "1"; }

    // snes_machine.h has no reset button: a new console with the same cartridge. The cartridge's memory and the console's own
    // 128 KB stay as they are, as on a real one: a few games look there for what they left before a reset.
    void Reset() override
    {
        uint32_t size = 0;
        const uint8_t* ram = snes_machine_save(m_snes, &size);
        const std::vector<uint8_t> kept(ram, ram + size);
        ram = snes_machine_ram(m_snes, &size);
        const std::vector<uint8_t> own(ram, ram + size);
        const char* why = nullptr;
        if (!Make(why)) return;
        if (m_game) snes_machine_use_code(m_snes, m_game->blocks, m_game->count, nullptr, 0);
        Fill(kept);
        std::copy(own.begin(), own.end(), snes_machine_ram(m_snes, &size));
    }

    // The save file: the cartridge's RAM as it is, if there is a battery (a Super FX's own RAM too, which its games also
    // work in: then the file is written every few seconds)
    uint64_t SaveMark() const override
    {
        uint32_t size = 0;
        const uint8_t* ram = m_cart.battery ? snes_machine_save(m_snes, &size) : nullptr;
        uint64_t h = 14695981039346656037ull;
        for (uint32_t i = 0; i < size; i += 8)
        {
            uint64_t w = 0;
            std::memcpy(&w, ram + i, std::min(8u, size - i));
            h = (h ^ w) * 1099511628211ull;
            h ^= h >> 29;
        }
        return h;
    }
    std::vector<uint8_t> SaveRead() override
    {
        uint32_t size = 0;
        const uint8_t* ram = m_cart.battery ? snes_machine_save(m_snes, &size) : nullptr;
        return { ram, ram + size };
    }
    void SaveWrite(const std::vector<uint8_t>& data) override { Fill(data); }

    // The main processor's instructions. The console doesn't say whether an interpreted one lay in the cartridge or in RAM:
    // all of them stand under "from the cartridge". The sound processor's (always interpreted here) aren't among them.
    RetroCounts Counts() const override
    {
        RetroCounts n;
        n.compiled = m_game ? *m_game->instructions - m_before : 0;
        n.missed_rom = m_interpreted + snes_machine_counts(m_snes).cpu_interpreted;
        n.missed_ram = n.events = 0;
        return n;
    }
    std::vector<RetroCode*> Code() override
    {
        NoteMissed();
        return { m_code };
    }

private:
    // "" if the game's library is used, else why not
    std::string UseLibrary(const RetroGame& game)
    {
        if (game.Setting("compiled") == "0") return "that is what its settings ask for";
        if (!game.library) return "";   // (the kit knows why)
        const auto get = (SnesGetGame)game.symbol(game.library, SNES_LIBRARY_EXPORT);
        if (!get) return "the library holds no SNES code";
        const SnesGame* g = get(SNES_LIBRARY_ABI, &kBus);
        if (!g || g->abi != SNES_LIBRARY_ABI) return "the code was made by another version: build the game again";
        if (g->file_size != m_file.size() || g->file_crc32 != Crc32(m_file)) return "the code was made from another file";
        if (!snes_machine_use_code(m_snes, g->blocks, g->count, nullptr, 0)) return "none of the code fits: build the game again";
        m_game = g;
        m_before = *g->instructions;
        return "";
    }

    // A console with this cartridge, switched on; false: the one before stays
    bool Make(const char*& why)
    {
        SnesMachine* m = snes_machine_new(m_file.data(), m_file.size(), &why);
        if (!m) return false;
        if (m_snes)
        {
            NoteMissed();
            m_interpreted += snes_machine_counts(m_snes).cpu_interpreted;
            snes_machine_free(m_snes);
        }
        m_snes = m;
        return true;
    }
    void Fill(const std::vector<uint8_t>& data)   // (a shorter file: the rest stays as it is when new)
    {
        uint32_t size = 0;
        uint8_t* ram = snes_machine_save(m_snes, &size);
        std::copy_n(data.begin(), std::min<size_t>(size, data.size()), ram);
    }
    // In the game's list: the 24-bit address and the register widths (W65816_KEY), which is what recompile.py starts from
    void NoteMissed()
    {
        std::vector<uint32_t> places(65536);
        places.resize(snes_machine_missed(m_snes, places.data(), (uint32_t)places.size()));
        for (const uint32_t key : places) retro_code_miss(m_code, key & 0xFFFFFF, (uint8_t)(key >> 24));
    }

    static uint16_t Buttons(const RaPad& p)
    {
        constexpr int kStick = 14000, kTrigger = 100;   // (a little under half way)
        const auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
        unsigned b = 0;
        if (held(0x0001) || p.ly > kStick) b |= SNES_UP;
        if (held(0x0002) || p.ly < -kStick) b |= SNES_DOWN;
        if (held(0x0004) || p.lx < -kStick) b |= SNES_LEFT;
        if (held(0x0008) || p.lx > kStick) b |= SNES_RIGHT;
        // by where they lie, as the console has the same four: its B is the lowest one, its A the right one
        if (held(0x1000)) b |= SNES_B;
        if (held(0x2000)) b |= SNES_A;
        if (held(0x4000)) b |= SNES_Y;
        if (held(0x8000)) b |= SNES_X;
        if (held(0x0100) || p.lt > kTrigger) b |= SNES_L;
        if (held(0x0200) || p.rt > kTrigger) b |= SNES_R;
        if (held(0x0010)) b |= SNES_START;
        if (held(0x0020)) b |= SNES_SELECT;
        // (a real pad can't press both sides at once; some games go wrong when a keyboard does)
        if ((b & (SNES_LEFT | SNES_RIGHT)) == (SNES_LEFT | SNES_RIGHT)) b &= ~(unsigned)(SNES_LEFT | SNES_RIGHT);
        if ((b & (SNES_UP | SNES_DOWN)) == (SNES_UP | SNES_DOWN)) b &= ~(unsigned)(SNES_UP | SNES_DOWN);
        return (uint16_t)b;
    }

    const RaHost* m_host = nullptr;
    SnesMachine* m_snes = nullptr;
    const SnesGame* m_game = nullptr;   // the library's, while its code is used
    RetroCode* m_code = nullptr;
    SnesCartridge m_cart = {};
    std::vector<uint8_t> m_file;
    uint64_t m_before = 0, m_interpreted = 0;   // instructions the library had run already; interpreted before the last reset
    uint32_t m_width = 0, m_height = 0;
    std::vector<uint32_t> m_colours = std::vector<uint32_t>(0x8000), m_pixels;
    bool m_edges = false, m_said = false;
};

std::unique_ptr<RetroConsole> Make() { return std::make_unique<SnesFamilyConsole>(); }
constexpr RetroFamilyDef kSnes = { "snes", "SNES", "core_snes", kRaSnesSettings, RA_SNES_SETTING_COUNT, Make };
}   // namespace

const RaFamily* Snes_Family(uint32_t hostAbi) { return RetroFamily<kSnes>(hostAbi); }
