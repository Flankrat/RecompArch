// SPDX-License-Identifier: GPL-3.0-or-later
// ps1_family.cpp: the PlayStation as a console family of the hub: ps1_play.h and ps1_machine.h behind runtime/retro's
// RetroConsole: programs (PS-X EXE) without a disc, such as tools/tests/ps1/game.c, and discs, when the hub hands over an image
// (it installs programs only so far). The save is the first memory
// card, 128 KB, in the form other programs use too. The second slot is empty unless a setting puts a card in; once a game has
// written to that one, it lies behind the first in the same file (256 KB), so both are kept, backed up and loaded together.
#include "ps1/ps1_family.h"
#include "ps1/ps1_family_settings.h"
#include "ps1/ps1_image.h"
#include "retro/retro_family.h"

extern "C"
{
#include "ps1/ps1_machine.h"
#include "ps1/ps1_play.h"
}

#include <cstdio>
#include <cstring>

namespace
{
constexpr double kClock = 33868800.0;
Ps1BiosSource s_biosSource = nullptr;

class Ps1Console final : public RetroConsole
{
public:
    ~Ps1Console() override
    {
        if (s_running == this) Close();
    }

    bool Open(const RetroGame& game, std::string& error, std::string& note) override
    {
        const Ps1Library* code = nullptr;
        if (game.Setting("compiled") == "0") note = "that is what its settings ask for";
        else if (game.library)
        {
            const auto get = (Ps1GetLibrary)game.symbol(game.library, PS1_LIBRARY_EXPORT);
            code = get ? get(PS1_LIBRARY_ABI) : nullptr;
            if (!get) note = "the library holds no PlayStation code";
            else if (!code || code->abi != PS1_LIBRARY_ABI) note = "the code was made by another version: build the game again", code = nullptr;
        }
        // (the core has one console per program; a second one is only ever opened by a test, after the first)
        if (s_running) s_running->Close();
        s_running = this;
        m_host = game.host;
        m_told = false;
        m_disc.reset();
        if (!game.image.empty() && !(m_disc = Ps1Image_Open(game.image, error))) return false;
        m_file = m_disc ? m_disc->program : game.file;
        const std::string region = game.Setting("region");
        m_pal = region == "pal" || (region != "ntsc" && (m_disc ? m_disc->european : ps1_play_is_european(m_file.data(), (uint32_t)m_file.size()) != 0));
        // (the player's own BIOS: for a disc with the console maker's licence text only. A console starts no other, and homebrew
        // plays with our own version of the system)
        m_bios.clear();
        if (std::string said; m_disc && s_biosSource && game.Setting("bios") != "never")
        {
            if (m_disc->region.empty()) said = "this disc has no licence text: a BIOS file isn't used for it";
            else if (!s_biosSource(m_disc->region, m_bios, said) || m_bios.size() != 512 * 1024) m_bios.clear();
            if (!said.empty()) Tell(RA_LOG_INFO, m_bios.empty() ? said : "starts with " + said);
        }
        ps1_machine_card_slot(0, true);
        ps1_machine_card_slot(1, game.Setting("card2") == "1");
        m_code = code;
        return Start(error);
    }

    void Run(const RaPad* pads, uint32_t count) override
    {
        if (!m_open) return;
        for (uint32_t p = 0; p < Pads(); p++) ps1_machine_pad(p, p < count && pads[p].connected ? Buttons(pads[p]) : 0);
        Ps1Frame f = {};
        ps1_machine_frame(&f);
        TellUnknown();
        KeepCards();
        m_sound = { f.sound, f.sound_frames, 44100 };
        if (f.cycles > 0) m_seconds += (f.cycles / kClock - m_seconds) / 64;   // (a picture ends a little early or late: the core's events)
        uint32_t pc = 0;
        if (!m_told && ps1_play_stopped(&pc))
        {
            m_told = true;
            char text[80];
            std::snprintf(text, sizeof(text), "the program stopped at %08X", (unsigned)pc);
            if (m_host->log) m_host->log(m_host, RA_LOG_ERROR, "ps1", text);
            if (m_host->notice) m_host->notice(m_host, RA_NOTICE_WARNING, "PlayStation", "The game has stopped: it did something this console can't do.");
        }
        m_pictures++;
        if (f.width <= 0 || f.height <= 0) return Look(true);   // (before the first one)
        // The console draws narrow and wide pictures over the same width of the screen, so the shape is always 4 : 3.
        const uint32_t width = (uint32_t)f.width, height = (uint32_t)f.height;
        m_pixels.resize((size_t)width * height);
        for (uint32_t y = 0; y < height; y++)
        {
            const uint32_t* from = f.pixels + (size_t)(f.y + (int32_t)y) * f.pitch + f.x;
            for (uint32_t x = 0; x < width; x++) m_pixels[(size_t)y * width + x] = 0xFF000000u | from[x];
        }
        m_picture = { m_pixels.data(), width, height, width, 4.0f / 3.0f };
        Look(false);
    }

    RetroPicture Picture() const override { return m_picture; }
    RetroSound Sound() override { return m_sound; }
    double PicturesPerSecond() const override { return 1.0 / m_seconds; }
    uint32_t Pads() const override { return 2; }
    void Reset() override
    {
        std::string error;
        KeepCards();
        if (m_open) ps1_play_close();
        Start(error);
    }

    uint64_t SaveMark() const override { return m_mark; }
    // The host asks this right after Open to learn whether the game keeps a save, and reads the player's file only when the
    // answer isn't empty. Before the game has written, the card in the console is a new, formatted one: that is what is
    // handed over then, so the file is read and put in (an empty answer would leave the old save out and write over it).
    std::vector<uint8_t> SaveRead() override
    {
        if (m_card[0].empty() && m_open)
        {
            std::vector<uint8_t> card(PS1_CARD_SIZE);
            bool all = true;
            for (uint32_t n = 0; all && n < PS1_CARD_SIZE / 128; n++) all = ps1_machine_card_sector(0, n, card.data() + n * 128, false) != 0;
            if (all) m_card[0] = std::move(card);
        }
        std::vector<uint8_t> both = m_card[0];
        if (!both.empty()) both.insert(both.end(), m_card[1].begin(), m_card[1].end());   // (also when its slot is empty now: it isn't thrown away)
        return both;
    }
    void SaveWrite(const std::vector<uint8_t>& data) override
    {
        if (data.size() != PS1_CARD_SIZE && data.size() != 2 * PS1_CARD_SIZE)
        {
            // (not a memory card of this console: the game gets a new, empty card; say so, the host keeps a copy of the file)
            char text[96];
            std::snprintf(text, sizeof(text), "the save is %zu bytes, not one or two memory cards of 131072: not used", data.size());
            if (m_host && m_host->log) m_host->log(m_host, RA_LOG_WARN, "ps1", text);
            if (m_host && m_host->notice) m_host->notice(m_host, RA_NOTICE_WARNING, "PlayStation", "The save file isn't a memory card, so the game starts with an empty one.");
            return;
        }
        m_card[0].assign(data.begin(), data.begin() + PS1_CARD_SIZE);
        m_card[1].assign(data.begin() + PS1_CARD_SIZE, data.end());
        m_mark++;
        PutCards();
        // (a file of one card: what the game has in the second slot now isn't in it)
        if (m_open && m_card[1].empty() && !m_fresh.empty()) ps1_machine_card_put(1, m_fresh.data());
    }

private:
    void Tell(RaLogLevel level, const std::string& text)
    {
        if (m_host && m_host->log) m_host->log(m_host, level, "ps1", text.c_str());
    }
    // What a game asks of our own system that isn't written yet, each once: a game that stops or misbehaves without a word shows here
    // what it needed. Numbers only
    void TellUnknown()
    {
        for (const Ps1UnknownCall* c; (c = ps1_play_unknown_call(m_unknown)) != nullptr; m_unknown++)
        {
            char text[200];
            std::snprintf(text, sizeof(text), "the game asks the console's system for something RecompArch's own doesn't have yet: %c(%02X) with %08X %08X %08X %08X, from %08X, picture %u",
                          'A' + (int)c->table, (unsigned)c->n, (unsigned)c->a[0], (unsigned)c->a[1], (unsigned)c->a[2], (unsigned)c->a[3], (unsigned)c->from, m_pictures);
            Tell(RA_LOG_WARN, text);
        }
    }
    // How a start went, for the log: 10 seconds, 30 seconds and 2 minutes after it. A game that stays black shows here whether it is
    // still in the system, whether it reads its disc, and what it waits with. Addresses and numbers only, nothing of a game or a BIOS
    void Look(bool nothing)
    {
        if (m_pictures != 600 && m_pictures != 1800 && m_pictures != 7200) return;
        uint32_t pc = 0, status = 0, interrupts = 0;
        uint64_t compiled = 0, interpreted = 0;
        ps1_play_where(&pc, &status, &interrupts);
        ps1_play_counts(&compiled, &interpreted);
        for (size_t i = 0; !nothing && i < m_pixels.size(); i++)
            if (m_pixels[i] & 0xFFFFFF) break;
            else nothing = i + 1 == m_pixels.size();
        const uint32_t at = pc & 0x1FFFFFFF;
        char text[320];
        std::snprintf(text, sizeof(text), "after %u pictures: %s, %s, the picture is %s, %llu sectors read, %.0f %% of the time in compiled code; at %08X, status %08X, interrupts %04X of %04X",
                      m_pictures, m_bios.empty() ? "RecompArch's own system" : "the player's BIOS", at >= 0x1FC00000 ? "the processor is in the BIOS" : at < 0x10000 ? "the processor is in the system's memory" : "the processor is in the program",
                      nothing ? "black" : "there", (unsigned long long)(Ps1Image_SectorsRead() - m_readBefore), 100.0 * (double)compiled / ((double)m_pictures * m_seconds * kClock), (unsigned)pc, (unsigned)status,
                      (unsigned)(interrupts >> 16), (unsigned)(interrupts & 0xFFFF));
        Tell(RA_LOG_INFO, text);
        std::string calls;
        for (unsigned i = 0; const Ps1UnknownCall* c = ps1_play_unknown_call(i); i++)
        {
            char one[40];
            std::snprintf(one, sizeof(one), "%s%c(%02X) %u x", i ? ", " : "", 'A' + (int)c->table, (unsigned)c->n, (unsigned)c->times);
            calls += one;
        }
        if (!calls.empty()) Tell(RA_LOG_INFO, "asked for and not there so far: " + calls);
    }
    bool Start(std::string& error)
    {
        m_pictures = m_unknown = 0;
        m_readBefore = Ps1Image_SectorsRead();
        const char* why = !m_bios.empty() ? ps1_play_open_bios(&m_disc->reader, m_disc->Region(), m_bios.data(), m_code, m_pal)
                        : m_disc ? ps1_play_open_disc(&m_disc->reader, m_disc->Region(), m_disc->stack, m_file.data(), (uint32_t)m_file.size(), m_code, m_pal, nullptr)
                                 : ps1_play_open(m_file.data(), (uint32_t)m_file.size(), m_code, m_pal, nullptr);
        m_open = !why;
        m_seconds = m_pal ? 1 / 50.0 : 1 / 60.0;
        if (why) error = std::string("The game can't be started: ") + why + ".";
        else
        {
            m_fresh.assign(ps1_machine_card_here(1) ? PS1_CARD_SIZE : 0, 0);
            for (uint32_t n = 0; n < m_fresh.size() / 128; n++) ps1_machine_card_sector(1, n, m_fresh.data() + n * 128, false);
            PutCards();
        }
        return m_open;
    }
    void Close()
    {
        if (m_open) ps1_play_close();
        m_open = false;
        s_running = nullptr;
    }
    // (a slot without a card takes none)
    void PutCards()
    {
        for (unsigned slot = 0; m_open && slot < 2; slot++)
            if (!m_card[slot].empty()) ps1_machine_card_put(slot, m_card[slot].data());
    }
    void KeepCards()
    {
        for (unsigned slot = 0; slot < 2; slot++)
        {
            const uint8_t* card = m_open ? ps1_machine_card_changed(slot) : nullptr;
            if (!card) continue;
            m_card[slot].assign(card, card + PS1_CARD_SIZE);
            m_mark++;
        }
    }

    // The console's own order: Select, L3, R3, Start, up, right, down, left, L2, R2, L1, R1, triangle, circle, cross, square
    static uint16_t Buttons(const RaPad& p)
    {
        constexpr int kStick = 14000;   // (a little under half way)
        const auto held = [&](unsigned bit) { return (p.buttons & bit) != 0; };
        unsigned b = 0;
        if (held(0x0020)) b |= 0x0001;
        if (held(0x0010)) b |= 0x0008;
        if (held(0x0001) || p.ly > kStick) b |= 0x0010;
        if (held(0x0008) || p.lx > kStick) b |= 0x0020;
        if (held(0x0002) || p.ly < -kStick) b |= 0x0040;
        if (held(0x0004) || p.lx < -kStick) b |= 0x0080;
        if (p.lt > 64) b |= 0x0100;
        if (p.rt > 64) b |= 0x0200;
        if (held(0x0100)) b |= 0x0400;
        if (held(0x0200)) b |= 0x0800;
        if (held(0x8000)) b |= 0x1000;
        if (held(0x2000)) b |= 0x2000;
        if (held(0x1000)) b |= 0x4000;
        if (held(0x4000)) b |= 0x8000;
        // (a real pad can't press both sides at once; some games go wrong when a keyboard does)
        if ((b & 0x0050) == 0x0050) b &= ~0x0050u;
        if ((b & 0x00A0) == 0x00A0) b &= ~0x00A0u;
        return (uint16_t)b;
    }

    static Ps1Console* s_running;
    const RaHost* m_host = nullptr;
    std::unique_ptr<Ps1Image> m_disc;        // (the drive reads it until ps1_play_close)
    std::vector<uint8_t> m_file, m_card[2];   // (the cards: empty until the game or a save writes one)
    std::vector<uint8_t> m_fresh;             // the second slot's card as the console makes it, formatted and empty (no slot: nothing)
    const Ps1Library* m_code = nullptr;
    std::vector<uint32_t> m_pixels;
    RetroPicture m_picture;
    RetroSound m_sound;
    uint64_t m_mark = 0;
    double m_seconds = 1 / 60.0;
    std::vector<uint8_t> m_bios;             // the player's own, for this disc; empty: our system
    uint32_t m_pictures = 0;                 // since the start or the last reset
    uint32_t m_unknown = 0;                  // how many of the calls our system doesn't have are in the log
    uint64_t m_readBefore = 0;
    bool m_open = false, m_pal = false, m_told = false;
};

Ps1Console* Ps1Console::s_running = nullptr;

std::unique_ptr<RetroConsole> Make() { return std::make_unique<Ps1Console>(); }
constexpr RetroFamilyDef kPlayStation = { "ps1", "PlayStation", "core_ps1", kRaPs1Settings, RA_PS1_SETTING_COUNT, Make, true };
}   // namespace

void Ps1Family_SetBiosSource(Ps1BiosSource source) { s_biosSource = source; }
const RaFamily* Ps1_Family(uint32_t hostAbi) { return RetroFamily<kPlayStation>(hostAbi); }
