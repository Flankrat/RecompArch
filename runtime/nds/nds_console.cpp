// SPDX-License-Identifier: GPL-3.0-or-later
// nds_console.cpp: see nds_console.h
#include "nds_console.h"
#include "nds_code.h"
#include "nds_platform.h"

#include "Args.h"
#include "NDS.h"
#include "NDSCart.h"
#include "NDSCart/CartRetail.h"
#include "RTC.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>

namespace
{
constexpr uint32_t kPlainMark = 0xE7FFDEFF;   // what a cartridge's plain code begins with (tools/nds_rom.py)

uint32_t Word(const std::vector<uint8_t>& d, size_t at)
{
    return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | (uint32_t)d[at + 3] << 24;
}

// A program of the game: inside the file, and loaded to memory a program can be in. melonDS copies
// it without asking, so a damaged file is stopped here.
bool ProgramFits(const std::vector<uint8_t>& rom, size_t header, bool second)
{
    const uint64_t offset = Word(rom, header), entry = Word(rom, header + 4), to = Word(rom, header + 8), size = Word(rom, header + 12);
    if (offset < 0x200 || offset % 4 || to % 4 || offset + size > rom.size()) return false;
    const auto in = [&](uint64_t from, uint64_t end) { return to >= from && to + size <= end && entry >= from && entry < end; };
    return in(0x02000000, 0x02400000) || (second && in(0x037F8000, 0x03810000));
}

// The first 2 KB of a cartridge game's code can be encrypted. The same rule as tools/nds_rom.py's
// secure_area, which says why: marks, homebrew's game codes, then how evenly the bytes are spread.
bool LooksEncrypted(const std::vector<uint8_t>& rom)
{
    constexpr uint32_t kSize = 0x800;
    const uint32_t at = Word(rom, 0x20), gameCode = Word(rom, 0x0C);
    if (at < 0x4000 || at >= 0x8000 || Word(rom, 0x2C) < kSize) return false;
    const uint32_t a = Word(rom, at), b = Word(rom, at + 4);
    if ((a == kPlainMark && b == kPlainMark) || (a == 0 && b == 0) || gameCode == 0 || gameCode == 0x23232323) return false;   // ("####")
    uint32_t count[256] = {}, pairs = 0;
    for (uint32_t i = 0; i < kSize; i++) count[rom[at + i]]++;
    for (const uint32_t n : count) pairs += n * (n - (n ? 1 : 0));
    return pairs * 256.0 < 1.2 * kSize * (kSize - 1);
}

const char* WhyNot(const std::vector<uint8_t>& rom)
{
    if (rom.size() < 0x1000 || rom.size() > 512u * 1024 * 1024) return "This isn't a Nintendo DS game file.";
    if (rom[0x12] == 3) return "This game needs a Nintendo DSi, which RecompArch can't play yet.";
    if (!ProgramFits(rom, 0x20, false) || !ProgramFits(rom, 0x30, true)) return "This game file is damaged, or it isn't a Nintendo DS game.";
    return LooksEncrypted(rom) ? "This game file looks encrypted and can't be used." : nullptr;
}

// melonDS's console reads some of its own fields before anything has set them (GPU::SyncAllVRAMCaptures
// while it is being built, NDS::Reset, Mic::Reset). In memory another console has used that is a crash now
// and then, and a different result otherwise. Here it always starts from zeros.
struct Hardware final : melonDS::NDS
{
    using melonDS::NDS::NDS;
    static void* operator new(size_t size)
    {
        void* p = std::calloc(1, size);
        if (!p) throw std::bad_alloc();
        return p;
    }
    static void operator delete(void* p) { std::free(p); }
};
static_assert(alignof(Hardware) <= alignof(std::max_align_t));

class Console final : public NdsConsole, private NdsPlatformEvents
{
public:
    Console(const std::vector<uint8_t>& rom, const std::vector<uint8_t>& save, const Clock& clock, const std::vector<uint8_t>& saveNotes, size_t saveSize,
            const NdsCodeModule* code) : m_clock(clock), m_picture(kWidth * kHeight)
    {
        melonDS::NDSArgs args;
        args.JIT = std::nullopt;
        args.OutputSampleRate = kSoundRate;
        auto& user = args.Firmware.GetEffectiveUserData();
        static constexpr char16_t kName[] = u"Player";   // (the hub's player name later)
        std::memset(user.Nickname, 0, sizeof(user.Nickname));
        std::memcpy(user.Nickname, kName, sizeof(kName) - sizeof(kName[0]));
        user.NameLength = std::size(kName) - 1;
        user.UpdateChecksum();
        m_nds.reset(new Hardware(std::move(args), static_cast<NdsPlatformEvents*>(this)));
        if (code)
        {
            m_code = NdsCode::Make(*m_nds, *code);
            m_nds->JIT.Code = m_code.get();
        }

        melonDS::NDSCart::NDSCartArgs cart;
        if (!save.empty())
        {
            cart.SRAM = std::make_unique<melonDS::u8[]>(save.size());
            std::memcpy(cart.SRAM.get(), save.data(), save.size());
            cart.SRAMLength = (melonDS::u32)save.size();
        }
        m_cart = melonDS::NDSCart::ParseROM(rom.data(), (melonDS::u32)rom.size(), static_cast<NdsPlatformEvents*>(this), std::move(cart));
        if (auto* retail = dynamic_cast<melonDS::NDSCart::CartRetail*>(m_cart.get())) retail->Chip = NdsSaveChip(save, saveNotes, saveSize);
    }

    bool Start()
    {
        if (!m_cart) return false;
        m_nds->Reset();
        m_nds->SetNDSCart(std::move(m_cart));
        PowerOn();
        return true;
    }

    void Run(const Input& in) override
    {
        if (m_stopped) return;
        m_nds->SetKeyMask(~in.buttons & 0xFFF);
        if (in.touching) m_nds->TouchScreen((melonDS::u16)std::clamp(in.touchX, 0, kWidth - 1), (melonDS::u16)std::clamp(in.touchY, 0, kScreenHeight - 1));
        else m_nds->ReleaseScreen();
        m_nds->RunFrame();
        if (NdsSaveChip* chip = Chip())
        {
            if (chip->Changes() != m_kindChanges) m_kindChanges = chip->Changes(), m_saveMark++;   // (the save file changes with it)
            if (chip->WantsRestart())
            {
                // the save there is belongs to another kind of memory than it seemed: the game has read it wrongly
                chip->Restarted();
                if (auto d = chip->TakeDropped(); !d.empty()) m_dropped = std::move(d);
                m_restarts++;
                Reset();
                return;
            }
        }
        void *upper = nullptr, *lower = nullptr;
        if (m_nds->GPU.GetFramebuffers(&upper, &lower) && upper && lower)
        {
            constexpr size_t kScreen = kWidth * kScreenHeight;
            std::memcpy(m_picture.data(), upper, kScreen * 4);
            std::memcpy(m_picture.data() + kScreen, lower, kScreen * 4);
        }
    }

    const uint32_t* Picture() const override { return m_picture.data(); }

    const int16_t* Sound(size_t& pairs) override
    {
        pairs = (size_t)m_nds->SPU.GetOutputSize();
        m_sound.resize(std::max<size_t>(pairs, 1) * 2);
        if (pairs) pairs = (size_t)m_nds->SPU.ReadOutput(m_sound.data(), (int)pairs);
        return m_sound.data();
    }

    void Reset() override
    {
        m_stopped = nullptr;
        m_nds->Reset();
        PowerOn();
    }

    bool HasSaveMemory() const { return Chip() != nullptr; }
    const char* Stopped() const override { return m_stopped; }
    uint64_t SaveMark() const override { return m_saveMark; }
    std::vector<uint8_t> Save() const override
    {
        const NdsSaveChip* chip = Chip();
        return chip && (chip->Sure() || !chip->New()) ? chip->File() : std::vector<uint8_t>();
    }
    bool SaveKnown() const override
    {
        const NdsSaveChip* chip = Chip();
        return !chip || !chip->Written() || chip->Sure();
    }
    bool SaveCertain() const override
    {
        const NdsSaveChip* chip = Chip();
        return !chip || chip->Certain();
    }
    bool SaveDoubtful() const override
    {
        const NdsSaveChip* chip = Chip();
        return chip && chip->Doubtful();
    }
    std::vector<uint8_t> SaveDropped() override { return std::exchange(m_dropped, {}); }
    std::vector<uint8_t> SaveNotes(const std::vector<uint8_t>& saveFile, bool own) const override
    {
        const NdsSaveChip* chip = Chip();
        return chip ? chip->Notes(saveFile, own) : std::vector<uint8_t>();
    }
    Notes NotesTaken() const override
    {
        const NdsSaveChip* chip = Chip();
        return !chip || !chip->NotesUsed() ? Notes::None : chip->NotesOwn() ? Notes::UsedAndOwn : Notes::Used;
    }
    int SaveKindChanges() const override { return m_kindChanges; }
    int SaveRestarts() const override { return m_restarts; }

    CodeCounts Counts() const override
    {
        CodeCounts c;
        if (m_code) for (int i = 0; i < 2; i++) c.compiled[i] = m_code->counts.compiled[i], c.interpreted[i] = m_code->counts.interpreted[i];
        return c;
    }

    uint32_t MemoryWord(uint32_t address) const override
    {
        uint32_t v;
        std::memcpy(&v, &m_nds->MainRAM[address & 0x3FFFFC], 4);
        return v;
    }
    uint64_t MemoryHash() const override
    {
        uint64_t h = 0xCBF29CE484222325ull;   // FNV-1a, eight bytes at a time
        for (size_t i = 0; i < 0x400000; i += 8)
        {
            uint64_t v;
            std::memcpy(&v, &m_nds->MainRAM[i], 8);
            h = (h ^ v) * 0x100000001B3ull;
            h ^= h >> 32;
        }
        return h;
    }

private:
    NdsSaveChip* Chip() const
    {
        auto* cart = dynamic_cast<melonDS::NDSCart::CartRetail*>(m_nds->NDSCartSlot.GetCart());
        return cart ? &cart->Chip : nullptr;
    }
    void PowerOn()
    {
        m_nds->RTC.SetDateTime(m_clock.year, m_clock.month, m_clock.day, m_clock.hour, m_clock.minute, m_clock.second);
        m_nds->SetupDirectBoot("game.nds");
        m_nds->Start();
    }
    void SaveChanged() override { m_saveMark++; }
    void SwitchedOff(const char* why) override { m_stopped = why; }

    Clock m_clock;
    std::vector<uint32_t> m_picture;
    std::vector<int16_t> m_sound;
    std::unique_ptr<NdsCode> m_code;     // (before the console, which points to it)
    std::unique_ptr<melonDS::NDS> m_nds;
    std::unique_ptr<melonDS::NDSCart::CartCommon> m_cart;
    uint64_t m_saveMark = 0;
    std::vector<uint8_t> m_dropped;
    int m_kindChanges = 0, m_restarts = 0;
    const char* m_stopped = nullptr;
};
}   // namespace

std::unique_ptr<NdsConsole> NdsConsole::Open(const std::vector<uint8_t>& rom, const std::vector<uint8_t>& save, const Clock& clock, std::string& error,
                                             const std::vector<uint8_t>& saveNotes, size_t saveSize, const NdsCodeModule* code)
{
    if (const char* why = WhyNot(rom))
    {
        error = why;
        return nullptr;
    }
    auto console = std::make_unique<Console>(rom, save, clock, saveNotes, saveSize, code);
    if (!console->Start())
    {
        error = "This game file is damaged, or it isn't a Nintendo DS game.";
        return nullptr;
    }
    // (a program without save memory leaves the file alone altogether)
    if (!save.empty() && console->HasSaveMemory() && !NdsSaveChip::KnownSize(save.size()))
    {
        error = "The game's save has a size RecompArch can't use (" + std::to_string(save.size()) + " bytes). It was left as it is, and the game wasn't started. "
                "What fits is a plain save as the cartridge holds it, without anything added by another program.";
        return nullptr;
    }
    return console;
}
