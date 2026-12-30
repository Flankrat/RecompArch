// SPDX-License-Identifier: GPL-3.0-or-later
// nds_console.cpp: see nds_console.h
#include "nds_console.h"
#include "nds_code.h"
#include "nds_file.h"
#include "nds_platform.h"

#include "Args.h"
#include "GPU.h"
#include "GPU_Soft.h"
#include "NDS.h"
#include "NDSCart.h"
#include "NDSCart/CartRetail.h"
#include "NDSCart/CartRetailNavi.h"
#include "RTC.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>
#include <utility>

namespace
{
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

// Kuruma de DS talks to a car navigation unit over the Bluetooth chip in its cartridge (melonds/NDSCart/CarNavi.h).
// Here is what lies around the unit: a parked car by Tokyo Station, no map pictures (a plain sheet with lines, at
// once, instead of a wait of some seconds for each), and the car's speakers, which are mixed into the console's sound
class Car final : public melonDS::NDSCart::NaviHost
{
public:
    static constexpr uint32_t kRate = 11025;   // what the unit's voices have
    void RequestMap(melonDS::u32, double, double) override {}
    bool TakeMap(melonDS::u32, std::vector<melonDS::u8>& pixels) override
    {
        using melonDS::NDSCart::CarNavi;
        constexpr size_t n = CarNavi::MapSize;
        pixels.assign(n * n, CarNavi::NearestColor(255, 246, 222));
        const melonDS::u8 line = CarNavi::NearestColor(205, 189, 238);
        for (size_t i = 0; i < n; i++)
            for (size_t j = 32; j < n; j += 64) pixels[i * n + j] = pixels[j * n + i] = line;
        return true;
    }
    void PlaySound(const melonDS::s16* samples, melonDS::u32 count, melonDS::u32) override
    {
        if (m_at) m_voice.erase(m_voice.begin(), m_voice.begin() + (ptrdiff_t)m_at), m_at = 0;
        if (m_voice.size() < 60 * kRate) m_voice.insert(m_voice.end(), samples, samples + count);
    }
    void StopSound() override { m_voice.clear(), m_at = 0, m_part = 0; }
    void MixInto(int16_t* sound, size_t pairs)
    {
        for (size_t i = 0; i < pairs && m_at + 1 < m_voice.size(); i++)
        {
            const int a = m_voice[m_at], b = m_voice[m_at + 1], v = a + (int)((int64_t)(b - a) * m_part / NdsConsole::kSoundRate);
            for (int side = 0; side < 2; side++) sound[2 * i + side] = (int16_t)std::clamp(sound[2 * i + side] + v, -32768, 32767);
            if ((m_part += kRate) >= NdsConsole::kSoundRate) m_part -= NdsConsole::kSoundRate, m_at++;
        }
    }

private:
    std::vector<int16_t> m_voice;
    size_t m_at = 0;
    uint32_t m_part = 0;
};

// What is kept beside that game's save: whose it is. No other kind of save memory is possible for it, so nds_save.h has no part in it
struct CarNotes
{
    char mark[8] = { 'R', 'A', 'N', 'A', 'V', 'I', '1', 0 };
    uint64_t size = 0, sum = 0, own = 0;
    static CarNotes Of(const std::vector<uint8_t>& save, bool own)
    {
        CarNotes n;
        n.size = save.size(), n.own = own, n.sum = 0xCBF29CE484222325ull;
        for (const uint8_t b : save) n.sum = (n.sum ^ b) * 0x100000001B3ull;
        return n;
    }
};

class Console final : public NdsConsole, private NdsPlatformEvents
{
public:
    Console(NdsFileData&& rom, const std::vector<uint8_t>& save, const Clock& clock, const std::vector<uint8_t>& saveNotes, size_t saveSize,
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
        DrawBeside(std::thread::hardware_concurrency() > 1);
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
        m_cart = melonDS::NDSCart::ParseROM(std::move(rom.bytes), (melonDS::u32)rom.room, static_cast<NdsPlatformEvents*>(this), std::move(cart));
        if (auto* navi = dynamic_cast<melonDS::NDSCart::CartRetailNavi*>(m_cart.get()))
        {
            navi->SetNaviHost(&m_car);
            CarNotes notes;
            const CarNotes wanted = CarNotes::Of(save, true);
            for (size_t at = 0; at + sizeof(notes) <= saveNotes.size(); at += sizeof(notes))   // (two: the program was ended while it saved, SaveNotesJoin)
                if (std::memcpy(&notes, &saveNotes[at], sizeof(notes)); !std::memcmp(&notes, &wanted, sizeof(notes))) m_carNotes = Notes::UsedAndOwn;
        }
        else if (auto* retail = dynamic_cast<melonDS::NDSCart::CartRetail*>(m_cart.get())) retail->Chip = NdsSaveChip(save, saveNotes, saveSize);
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
        m_car.MixInto(m_sound.data(), pairs);
        return m_sound.data();
    }

    void Reset() override
    {
        m_stopped = nullptr;
        m_nds->Reset();
        PowerOn();
    }

    void DrawBeside(bool on) override
    {
        melonDS::RendererSettings settings{ 1, on, false, false };
        m_nds->GetRenderer().SetRenderSettings(settings);
    }
    bool DrawsBeside() const override
    {
        auto* renderer = dynamic_cast<const melonDS::SoftRenderer*>(&m_nds->GetRenderer());
        return renderer && renderer->DrawsBeside();
    }

    bool TakesSave(size_t size) const   // (a program without save memory leaves the file alone altogether)
    {
        if (const auto* navi = Navi()) return size == navi->GetSaveMemoryLength();
        return !Chip() || NdsSaveChip::KnownSize(size);
    }
    const char* Stopped() const override { return m_stopped; }
    uint64_t SaveMark() const override { return m_saveMark; }
    // (the car navigation game's save is a flash chip of 32 MB, blank until the game has prepared it)
    std::vector<uint8_t> Save() const override
    {
        if (const auto* navi = Navi())
        {
            const uint8_t* flash = navi->GetSaveMemory();
            const size_t size = navi->GetSaveMemoryLength();
            const bool blank = flash[0] == 0xFF && !std::memcmp(flash, flash + 1, size - 1);
            return blank ? std::vector<uint8_t>() : std::vector<uint8_t>(flash, flash + size);
        }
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
        if (Navi())
        {
            const CarNotes notes = CarNotes::Of(saveFile, own);
            std::vector<uint8_t> bytes(sizeof(notes));
            std::memcpy(bytes.data(), &notes, sizeof(notes));
            return bytes;
        }
        const NdsSaveChip* chip = Chip();
        return chip ? chip->Notes(saveFile, own) : std::vector<uint8_t>();
    }
    bool SaveNotesJoin() const override { return Navi() != nullptr; }
    Notes NotesTaken() const override
    {
        if (Navi()) return m_carNotes;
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
    melonDS::NDSCart::CartRetailNavi* Navi() const { return dynamic_cast<melonDS::NDSCart::CartRetailNavi*>(m_nds->NDSCartSlot.GetCart()); }
    NdsSaveChip* Chip() const
    {
        if (Navi()) return nullptr;
        auto* cart = dynamic_cast<melonDS::NDSCart::CartRetail*>(m_nds->NDSCartSlot.GetCart());
        return cart ? &cart->Chip : nullptr;
    }
    void PowerOn()
    {
        m_nds->RTC.SetDateTime(m_clock.year, m_clock.month, m_clock.day, m_clock.hour, m_clock.minute, m_clock.second);
        m_car.StopSound();
        if (auto* navi = Navi()) navi->SetNavi(true, {});   // (the unit is on, the car where every start finds it)
        m_nds->SetupDirectBoot("game.nds");
        m_nds->Start();
    }
    void SaveChanged() override { m_saveMark++; }
    void SwitchedOff(const char* why) override { m_stopped = why; }

    Clock m_clock;
    std::vector<uint32_t> m_picture;
    std::vector<int16_t> m_sound;
    Car m_car;                           // (before the console: its cartridge points to it)
    Notes m_carNotes = Notes::None;
    std::unique_ptr<NdsCode> m_code;     // (before the console, which points to it)
    std::unique_ptr<melonDS::NDS> m_nds;
    std::unique_ptr<melonDS::NDSCart::CartCommon> m_cart;
    uint64_t m_saveMark = 0;
    std::vector<uint8_t> m_dropped;
    int m_kindChanges = 0, m_restarts = 0;
    const char* m_stopped = nullptr;
};
}   // namespace

NdsFileData NdsFileData::Make(size_t size)
{
    NdsFileData d;
    d.size = size;
    for (d.room = 1; d.room < size;) d.room <<= 1;
    d.bytes = std::make_unique<uint8_t[]>(d.room);
    return d;
}

std::unique_ptr<NdsConsole> NdsConsole::Open(const std::vector<uint8_t>& rom, const std::vector<uint8_t>& save, const Clock& clock, std::string& error,
                                             const std::vector<uint8_t>& saveNotes, size_t saveSize, const NdsCodeModule* code)
{
    NdsFileData data = NdsFileData::Make(rom.size());
    std::copy(rom.begin(), rom.end(), data.bytes.get());
    return Open(std::move(data), save, clock, error, saveNotes, saveSize, code);
}

std::unique_ptr<NdsConsole> NdsConsole::Open(NdsFileData&& rom, const std::vector<uint8_t>& save, const Clock& clock, std::string& error,
                                             const std::vector<uint8_t>& saveNotes, size_t saveSize, const NdsCodeModule* code)
{
    if (const char* why = nds_file::WhyNot(rom.bytes.get(), rom.size))
    {
        error = why;
        return nullptr;
    }
    auto console = std::make_unique<Console>(std::move(rom), save, clock, saveNotes, saveSize, code);
    if (!console->Start())
    {
        error = "This game file is damaged, or it isn't a Nintendo DS game.";
        return nullptr;
    }
    if (!save.empty() && !console->TakesSave(save.size()))
    {
        error = "The game's save has a size RecompArch can't use (" + std::to_string(save.size()) + " bytes). It was left as it is, and the game wasn't started. "
                "What fits is a plain save as the cartridge holds it, without anything added by another program.";
        return nullptr;
    }
    return console;
}
