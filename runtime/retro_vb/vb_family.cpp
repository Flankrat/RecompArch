// SPDX-License-Identifier: GPL-3.0-or-later
// vb_family.cpp: the Virtual Boy as a console family of the hub: vb_console.h (the console itself) behind
// runtime/retro's RetroConsole.
#include "retro_vb/vb_family.h"
#include "retro/retro_family.h"
#include "retro_vb/vb_cartridge.h"
#include "retro_vb/vb_console.h"
#include "retro_vb/vb_library.h"
#include "retro_vb/vb_picture.h"
#include "retro_vb/vb_settings.h"

#include <algorithm>
#include <cstring>

namespace
{
constexpr uint32_t kRate = 48000;
constexpr size_t kSaveSize = 0x10000;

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

class VbFamilyConsole final : public RetroConsole
{
public:
    ~VbFamilyConsole() override
    {
        vb::Close(m_vb);
        retro_code_free(m_code);
    }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        if (!vb::IsCartridge(game.file.data(), game.file.size()))
        {
            error = "This doesn't look like a Virtual Boy game.";
            return false;
        }
        m_vb = vb::Open(game.file.data(), game.file.size(), kRate);
        m_code = retro_code_new("v810", nullptr, 0, nullptr, 0);
        if (!m_vb || !m_code)
        {
            error = "The game can't be started: there isn't enough memory.";
            return false;
        }
        note = UseLibrary(game);
        // (switched off in the settings, code that is there would be noted as missing)
        if (game.Setting("compiled") != "0") vb::OnMissed(m_vb, Missed, m_code);
        return true;
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        vb::RunPicture(m_vb, count && pads[0].connected ? Buttons(pads[0]) : 0);
        m_pairs = vb::Sound(m_vb, m_sound.data(), m_sound.size() / 2);
        vb::MakePicture(vb::Eye(m_vb, 0), vb::Eye(m_vb, 1), m_options, m_picture);
    }

    RetroPicture Picture() const override   // (the console's dots are square)
    {
        return { m_picture.pixels.data(), (uint32_t)m_picture.width, (uint32_t)m_picture.height, 0, 0 };
    }
    RetroSound Sound() override { return { m_sound.data(), m_pairs, kRate }; }
    double PicturesPerSecond() const override { return vb::kPicturesPerSecond; }
    void Reset() override
    {
        m_before = Counts();
        vb::Reset(m_vb);
    }

    // The cartridge's memory. Nothing in the file says whether there is any; the kit writes a save only once the game has
    // changed something in it.
    uint64_t SaveMark() const override
    {
        const uint8_t* ram = vb::Save(m_vb);
        uint64_t h = 14695981039346656037ull;
        for (size_t i = 0; i < kSaveSize; i += 8)
        {
            uint64_t w;
            std::memcpy(&w, ram + i, 8);
            h = (h ^ w) * 1099511628211ull;
            h ^= h >> 29;
        }
        return h;
    }
    std::vector<uint8_t> SaveRead() override { return { vb::Save(m_vb), vb::Save(m_vb) + kSaveSize }; }
    void SaveWrite(const std::vector<uint8_t>& data) override   // (other programs keep the 8 KB most cartridges have)
    {
        std::copy_n(data.begin(), std::min(kSaveSize, data.size()), vb::Save(m_vb));
    }

    void ApplySettings(const RetroGame& game) override
    {
        const std::string view = game.Setting("view");
        m_options.view = view == "side" ? vb::View::kSideBySide : view == "glasses" ? vb::View::kGlasses : vb::View::kFlat;
        m_options.swap_eyes = view == "right";
        m_options.color = game.Setting("colour") == "grey" ? 0xFFFFFF : 0xFF0000;
        m_options.right_glass = 0x00FFFF;
    }

    // The processor's time, not instructions: compiled code doesn't count those. The time it sleeps (HALT) isn't in it.
    RetroCounts Counts() const override
    {
        const vb::Counts& c = vb::Counted(m_vb);
        RetroCounts n = m_before;
        n.compiled += c.compiled_clocks;
        n.missed_rom += c.missed_clocks;
        n.missed_ram += c.outside_clocks;
        n.events += c.interpreted_clocks - c.missed_clocks - c.outside_clocks;
        return n;
    }
    std::vector<RetroCode*> Code() override { return { m_code }; }

private:
    // "" if the game's library is used, else why not
    std::string UseLibrary(const RetroGame& game)
    {
        if (game.Setting("compiled") == "0") return "that is what its settings ask for";
        if (!game.library) return "";   // (the kit knows why)
        const auto get = (VbGetGame)game.symbol(game.library, VB_LIBRARY_EXPORT);
        if (!get) return "the library holds no Virtual Boy code";
        const VbGame* g = get(VB_LIBRARY_ABI);
        if (!g || g->abi != VB_LIBRARY_ABI) return "the code was made by another version: build the game again";
        if (g->file_size != game.file.size() || g->file_crc32 != Crc32(game.file)) return "the code was made from another file";
        if (!vb::SetCode(m_vb, g->blocks, g->count)) return "none of the code fits: build the game again";
        return "";
    }

    // In the game's list: the address as the processor has it, which is what recompile.py starts from
    static void Missed(void* code, uint32_t address) { retro_code_miss((RetroCode*)code, address, 0); }

    static uint16_t Buttons(const RaPad& p)
    {
        constexpr int kStick = 14000, kTrigger = 100;   // (a little under half way)
        const auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
        unsigned b = 0;
        if (held(0x0001) || p.ly > kStick) b |= vb::kLeftPadUp;
        if (held(0x0002) || p.ly < -kStick) b |= vb::kLeftPadDown;
        if (held(0x0004) || p.lx < -kStick) b |= vb::kLeftPadLeft;
        if (held(0x0008) || p.lx > kStick) b |= vb::kLeftPadRight;
        // the console's second cross, under the right thumb
        if (p.ry > kStick) b |= vb::kRightPadUp;
        if (p.ry < -kStick) b |= vb::kRightPadDown;
        if (p.rx < -kStick) b |= vb::kRightPadLeft;
        if (p.rx > kStick) b |= vb::kRightPadRight;
        // A and B as on the other small consoles here (nes_family.cpp)
        if (held(0x1000) || held(0x2000)) b |= vb::kA;
        if (held(0x4000) || held(0x8000)) b |= vb::kB;
        if (held(0x0100) || p.lt > kTrigger) b |= vb::kL;
        if (held(0x0200) || p.rt > kTrigger) b |= vb::kR;
        if (held(0x0010)) b |= vb::kStart;
        if (held(0x0020)) b |= vb::kSelect;
        // (a real cross can't be pressed on both sides at once; some games go wrong when a keyboard does)
        for (const unsigned both : { vb::kLeftPadLeft | vb::kLeftPadRight, vb::kLeftPadUp | vb::kLeftPadDown,
                                     vb::kRightPadLeft | vb::kRightPadRight, vb::kRightPadUp | vb::kRightPadDown })
            if ((b & both) == both) b &= ~both;
        return (uint16_t)b;   // (never kBatteryLow: games stop and ask for batteries)
    }

    vb::Console* m_vb = nullptr;
    RetroCode* m_code = nullptr;
    RetroCounts m_before = {};   // counted before the last reset
    vb::PictureOptions m_options;
    vb::Picture m_picture;
    std::vector<int16_t> m_sound = std::vector<int16_t>(2 * 4096);   // (a picture's is 955 pairs, and two at most are waiting)
    size_t m_pairs = 0;
};

std::unique_ptr<RetroConsole> Make() { return std::make_unique<VbFamilyConsole>(); }
constexpr RetroFamilyDef kVirtualBoy = { "vb", "Virtual Boy", "core_vb", kRaVbSettings, RA_VB_SETTING_COUNT, Make };
}   // namespace

const RaFamily* Vb_Family(uint32_t hostAbi) { return RetroFamily<kVirtualBoy>(hostAbi); }
