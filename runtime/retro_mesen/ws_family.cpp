// SPDX-License-Identifier: GPL-3.0-or-later
// ws_family.cpp: the WonderSwan and WonderSwan Color as a console family of the hub: ws_machine.h (the console itself) behind
// runtime/retro's RetroConsole.
#include "retro_mesen/ws_family.h"
#include "retro/retro_family.h"
#include "retro_mesen/ws_cartridge.h"
#include "retro_mesen/ws_library.h"
#include "retro_mesen/ws_machine.h"
#include "retro_mesen/ws_settings.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace
{
constexpr uint32_t kWide = 224, kHigh = 144;
constexpr uint64_t kPictureTime = 256 * 159;   // clocks, as long as the game leaves the number of lines alone
constexpr double kClock = 3072000;
typedef std::vector<uint8_t> Bytes;
typedef std::map<std::string, Bytes> Parts;    // by ws_machine_kept's names

uint32_t Crc32(const Bytes& data)
{
    uint32_t crc = ~0u;
    for (const uint8_t b : data)
    {
        crc ^= b;
        for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

// The cartridge's clock as MesenCE keeps it, in 19 bytes: year, month, day, weekday, hour, minute, second in BCD, its status, the
// alarm's time, a zero, and when (the PC's time, 8 bytes, the highest first) that was. The clock runs on by itself, so what the game
// has set is the difference.
uint64_t ClockSetting(const Bytes& b)
{
    if (b.size() < 18) return 0;
    const auto n = [&](int i, int mask) { return (b[i] & mask & 15) + (b[i] & mask) / 16 * 10; };
    const int64_t y = 2000 + n(0, 0xFF) - (n(1, 0x1F) <= 2), m = (n(1, 0x1F) + 9) % 12;   // (years that begin in March)
    const int64_t days = 365 * y + y / 4 - y / 100 + y / 400 + (153 * m + 2) / 5 + n(2, 0x3F);
    // (in 12 and in 24 hours alike: 80h is set in the afternoon)
    const int64_t hour = n(4, 0x3F) % 12 + (b[4] & 0x80 || n(4, 0x3F) >= 12 ? 12 : 0);
    int64_t was = 0;
    for (size_t i = b.size() - 8; i < b.size(); i++) was = was << 8 | b[i];
    const int64_t apart = (days * 24 + hour) * 3600 + n(5, 0x7F) * 60 + n(6, 0x7F) - was;
    return (uint64_t)apart << 24 ^ (uint64_t)((days + 7 - b[3] % 7) % 7) << 16 ^ (uint64_t)b[7] << 8 ^ (uint64_t)b[8] << 48 ^ b[9];
}

class WsFamilyConsole final : public RetroConsole
{
public:
    ~WsFamilyConsole() override
    {
        ws_machine_free(m_ws);
        retro_code_free(m_code);
    }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        if (!WsCartridge(game.file.data(), game.file.size()))
        {
            error = "This isn't a WonderSwan game file, or it is cut off.";
            return false;
        }
        m_file = game.file;
        m_model = game.Setting("model") == "mono" ? WS_MONO : WS_COLOR;
        m_compiled = game.Setting("compiled") != "0";
        m_code = retro_code_new("v30mz", nullptr, 0, nullptr, 0);
        note = FindLibrary(game);
        const char* why = nullptr;
        if (m_code && Make({}, why))
        {
            m_fresh = Kept();
            return true;
        }
        error = why ? why : "The game can't be started: there isn't enough memory.";
        return false;
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        const uint16_t held = count && pads[0].connected ? Buttons(pads[0], Tall()) : 0;
        m_sound.clear();
        // A game may set the number of lines in a picture, and with it how many come in a second. The host asks for 75.47 a second:
        // as much time as that passes here, in one picture nearly always, else in two or none.
        m_due += kPictureTime;
        for (;;)
        {
            WsMachineTime t;
            ws_machine_time(m_ws, &t);
            if (t.all + kPictureTime / 2 > m_due) break;
            ws_machine_frame(m_ws, held);
            uint32_t n = 0;
            const int16_t* s = ws_machine_sound(m_ws, &n);
            m_sound.insert(m_sound.end(), s, s + (size_t)n * 2);
        }
        Draw();
    }

    RetroPicture Picture() const override   // (the console's dots are square)
    {
        return { m_pixels.data(), m_turned ? kHigh : kWide, m_turned ? kWide : kHigh, 0, 0 };
    }
    RetroSound Sound() override { return { m_sound.data(), m_sound.size() / 2, WS_SOUND_RATE }; }
    double PicturesPerSecond() const override { return kClock / (double)kPictureTime; }
    void Reset() override   // (the console has no such button: switched off and on)
    {
        const char* why = nullptr;
        Make(Kept(), why);
    }

    void ApplySettings(const RetroGame& game) override
    {
        const std::string hold = game.Setting("hold");
        m_hold = hold == "wide" ? 0 : hold == "tall" ? 1 : -1;
        m_tinted = game.Setting("shades") == "screen";
    }

    // The save file: first the cartridge's own memory (SRAM or EEPROM), as other programs keep it. Behind it the cartridge's clock
    // (19 bytes), where there is one, and the console's EEPROM (settings a few games keep there), if the game has changed it or
    // the cartridge keeps nothing itself.
    uint64_t SaveMark() const override
    {
        uint64_t h = 14695981039346656037ull;
        const auto mix = [&](uint64_t w) {
            h = (h ^ w) * 1099511628211ull;
            h ^= h >> 29;
        };
        WsKept k;
        for (uint32_t part = 0; ws_machine_kept(m_ws, part, &k); part++)
            if (!std::strcmp(k.name, kClockPart)) mix(ClockSetting({ k.bytes, k.bytes + k.size }));
            else
                for (uint32_t i = 0; i < k.size; i += 8)
                {
                    uint64_t w = 0;
                    std::memcpy(&w, k.bytes + i, std::min(8u, k.size - i));
                    mix(w);
                }
        return h;
    }
    std::vector<uint8_t> SaveRead() override
    {
        const Parts now = Kept();
        Bytes all = Of(now, kCartridge);
        if (all.empty()) all = Of(now, kCartridgeEeprom);
        const bool keeps = !all.empty();
        const Bytes clock = Of(now, kClockPart);
        all.insert(all.end(), clock.begin(), clock.end());
        Bytes own = Of(now, kConsole);
        const bool changed = own != Of(m_fresh, kConsole) || !m_own.empty();
        if (own.size() < m_own.size()) own.insert(own.end(), m_own.begin() + (std::ptrdiff_t)own.size(), m_own.end());   // (the Color's is larger)
        if (!keeps || changed) all.insert(all.end(), own.begin(), own.end());
        return all;
    }
    // The console takes them when it is switched on, so it is switched on again: this comes before the first picture
    void SaveWrite(const std::vector<uint8_t>& data) override
    {
        Parts parts = m_fresh;
        size_t at = 0;
        for (const char* name : { kCartridge, kCartridgeEeprom, kClockPart })
        {
            Bytes& b = parts[name];
            const size_t n = std::min(b.size(), data.size() - at);   // (a shorter file: the rest stays as it is when new)
            if (name == kClockPart && n < b.size()) break;
            std::copy_n(data.begin() + (std::ptrdiff_t)at, n, b.begin());
            at += n;
        }
        const size_t left = data.size() - at;
        if (left == 0x80 || left == 0x800)   // (anything else is another program's)
        {
            m_own.assign(data.begin() + (std::ptrdiff_t)at, data.end());
            Bytes& b = parts[kConsole];
            std::copy_n(m_own.begin(), std::min(b.size(), left), b.begin());
        }
        const char* why = nullptr;
        Make(parts, why);
    }

    // The processor's time, not instructions. The time it sleeps isn't in it.
    RetroCounts Counts() const override
    {
        WsMachineTime t;
        ws_machine_time(m_ws, &t);
        RetroCounts n = m_before;
        n.compiled += t.compiled;
        n.missed_rom += t.missed;
        n.missed_ram += t.in_ram;
        n.events += t.all - t.asleep - t.compiled - t.missed - t.in_ram;
        return n;
    }
    std::vector<RetroCode*> Code() override { return { m_code }; }

private:
    static constexpr const char *kCartridge = ".sav", *kCartridgeEeprom = ".eeprom", *kClockPart = ".rtc", *kConsole = ".ieeprom";

    static Bytes Of(const Parts& p, const char* name)
    {
        const auto it = p.find(name);
        return it == p.end() ? Bytes() : it->second;
    }
    Parts Kept() const
    {
        Parts p;
        WsKept k;
        for (uint32_t part = 0; ws_machine_kept(m_ws, part, &k); part++) p[k.name].assign(k.bytes, k.bytes + k.size);
        return p;
    }

    // "" if the game's library is used, else why not
    std::string FindLibrary(const RetroGame& game)
    {
        if (!m_compiled) return "that is what its settings ask for";
        if (!game.library) return "";   // (the kit knows why)
        const auto get = (WsGetGame)game.symbol(game.library, WS_LIBRARY_EXPORT);
        if (!get) return "the library holds no WonderSwan code";
        const WsGame* g = get(WS_LIBRARY_ABI);
        if (!g || g->abi != WS_LIBRARY_ABI) return "the code was made by another version: build the game again";
        if (g->file_size != m_file.size() || g->file_crc32 != Crc32(m_file)) return "the code was made from another file";
        m_game = g;
        return "";
    }

    // A console with this cartridge, switched on; false: the one before stays
    bool Make(const Parts& parts, const char*& why)
    {
        std::vector<WsKept> kept;
        for (const auto& p : parts)
            if (!p.second.empty()) kept.push_back({ p.first.c_str(), p.second.data(), (uint32_t)p.second.size() });
        WsMachine* m = ws_machine_new(m_file.data(), m_file.size(), kept.data(), (uint32_t)kept.size(), m_model, &why);
        if (!m) return false;
        if (m_ws) m_before = Counts();
        ws_machine_free(m_ws);
        m_ws = m;
        m_due = 0;
        if (m_game) ws_machine_code(m_ws, m_game->blocks, m_game->count);
        // (switched off in the settings, code that is there would be noted as missing)
        if (m_compiled) ws_machine_on_missed(m_ws, Missed, m_code);
        return true;
    }

    // In the game's list: tools/ws/recompile.py's read_list says how the place and the offset are packed
    static void Missed(void* code, uint32_t place, uint16_t ip)
    {
        retro_code_miss((RetroCode*)code, place | (uint32_t)(ip >> 12) << 24, (uint8_t)(ip >> 4));
    }

    bool Tall() const { return m_hold < 0 ? ws_machine_upright(m_ws) != 0 : m_hold != 0; }

    void Draw()
    {
        const uint16_t* from = ws_machine_picture(m_ws);
        uint32_t shade[16];   // the first console's: from its screen's light to its darkest
        for (uint32_t i = 0; i < 16; i++)
            shade[i] = m_tinted ? 0xFF000000u | (0x28 + i * 0x9A / 15) << 16 | (0x30 + i * 0x9F / 15) << 8 | (0x2C + i * 0x74 / 15) : 0xFF000000u | i * 0x111111u;
        const bool colour = ws_machine_in_colour(m_ws) != 0;
        const auto paint = [&](uint16_t v) {
            if (!colour) return shade[v & 15];
            return 0xFF000000u | (uint32_t)(v >> 8 & 15) * 0x110000u | (uint32_t)(v >> 4 & 15) * 0x1100u | (uint32_t)(v & 15) * 0x11u;
        };
        m_turned = Tall();
        if (!m_turned)
            for (uint32_t i = 0; i < kWide * kHigh; i++) m_pixels[i] = paint(from[i]);
        else   // held upright, the console's left side is at the bottom
            for (uint32_t y = 0; y < kHigh; y++)
                for (uint32_t x = 0; x < kWide; x++) m_pixels[(size_t)(kWide - 1 - x) * kHigh + y] = paint(from[y * kWide + x]);
    }

    static uint16_t Buttons(const RaPad& p, bool tall)
    {
        constexpr int kStick = 14000, kTrigger = 100;   // (a little under half way)
        const auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
        const bool cross[4] = { held(0x0001) || p.ly > kStick, held(0x0008) || p.lx > kStick,    // up, right, down, left
                                held(0x0002) || p.ly < -kStick, held(0x0004) || p.lx < -kStick };
        const bool right[4] = { p.ry > kStick, p.rx > kStick, p.ry < -kStick, p.rx < -kStick };
        static constexpr unsigned kX[4] = { WS_X1, WS_X2, WS_X3, WS_X4 }, kY[4] = { WS_Y1, WS_Y2, WS_Y3, WS_Y4 };   // the same way round
        unsigned b = held(0x0010) ? (unsigned)WS_START : 0;
        if (!tall)
        {
            // The X group is under the left thumb, the Y group above it. A game that wants both as directions gets the right stick for Y;
            // one that has them for single commands finds them on the shoulders too.
            const bool shoulder[4] = { held(0x0100), held(0x0200), p.rt > kTrigger, p.lt > kTrigger };
            for (int i = 0; i < 4; i++) b |= (cross[i] ? kX[i] : 0) | (right[i] || shoulder[i] ? kY[i] : 0);
            // A and B as on the other small consoles here (nes_family.cpp)
            if (held(0x1000) || held(0x2000)) b |= WS_A;
            if (held(0x4000) || held(0x8000)) b |= WS_B;
        }
        else
        {
            // Turned with its left side down, the Y group is under the left thumb and the X group under the right one; what was right is up
            // now. The face buttons are the X group as they lie. A and B are at the top: the shoulders.
            const bool face[4] = { held(0x8000), held(0x2000), held(0x1000), held(0x4000) };
            for (int i = 0; i < 4; i++) b |= (cross[i] ? kY[(i + 1) % 4] : 0) | (right[i] || face[i] ? kX[(i + 1) % 4] : 0);
            if (held(0x0200) || p.rt > kTrigger) b |= WS_A;
            if (held(0x0100) || p.lt > kTrigger) b |= WS_B;
        }
        // (a real cross can't be pressed on both sides at once; some games go wrong when a keyboard does. The X buttons of a console held
        // upright are single ones)
        const unsigned* directions = tall ? kY : kX;
        for (int i = 0; i < 2; i++)
            if ((b & directions[i]) && (b & directions[i + 2])) b &= ~(directions[i] | directions[i + 2]);
        return (uint16_t)b;
    }

    WsMachine* m_ws = nullptr;
    const WsGame* m_game = nullptr;
    RetroCode* m_code = nullptr;
    RetroCounts m_before = {};   // counted before the console was last switched on
    Bytes m_file, m_own;         // m_own: the console's EEPROM as it was loaded
    Parts m_fresh;               // what a new console and cartridge keep
    int m_model = WS_COLOR, m_hold = -1;
    bool m_compiled = true, m_tinted = false, m_turned = false;
    uint64_t m_due = 0;
    std::vector<uint32_t> m_pixels = std::vector<uint32_t>(kWide * kHigh, 0xFF000000u);
    std::vector<int16_t> m_sound;
};

std::unique_ptr<RetroConsole> MakeConsole() { return std::make_unique<WsFamilyConsole>(); }
constexpr RetroFamilyDef kWonderSwan = { "ws", "WonderSwan", "core_ws", kRaWsSettings, RA_WS_SETTING_COUNT, MakeConsole };
}   // namespace

const RaFamily* Ws_Family(uint32_t hostAbi) { return RetroFamily<kWonderSwan>(hostAbi); }
